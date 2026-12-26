#pragma once

/*
 * snap.h - coming back from a game lands straight in the menu, as the PSP's home menu does.
 *
 * When a game is started from here, the menu's last picture and where the cursor was are kept in ux0:data/VitaXMB/cache/snap.bin. The next time
 * VitaXMB starts and the console has not just been switched on, the very first thing main() does is to put that picture on the screen (the
 * display is given a memory block of its own, before vita2d exists) and to tell the NoLiveArea plugin it may lift its cover. The rest of the
 * start-up runs behind the picture; the first real frame replaces it. The file is deleted as soon as it is read: a picture is shown once.
 * A picture is only used when it still matches what it shows: the same config file (theme, wallpaper, language and every other setting live
 * there), the same calendar month (the monthly wave), and the same program version. Anything else and the normal start-up runs.
 */

#define SNAP_PATH  CONFIG_DIR "/cache/snap.bin"
#define SNAP_MAGIC 0x31504E53u              /* "SNP1" */
#define SNAP_VER   1u
#define SNAP_BYTES ((uint32_t)(SCREEN_W * SCREEN_H * 4))

typedef struct {
	uint32_t magic, ver, appver;
	uint64_t cfg;                           /* the config file's size and time */
	int32_t  month, theme;
	uint32_t custom_rgb, px_bytes;          /* px_bytes 0: only the cursor position was kept, no picture */
	int32_t  cat, cur, depth, stack0, sel_cat, sel_cur, open_folder, open_col, open_vcol;
} SnapHdr;

static SnapHdr snap_h;
static int snap_pos_ok;                     /* the cursor position of the last launch is known and still valid: main() restores it */
static SceUID snap_blk = -1;                /* the memory block the display shows the picture from */
static void *snap_base;

static uint32_t snap_appver(void)
{
	uint32_t h = 2166136261u;
	for (const char *v = APP_VERSION; *v; v++) h = (h ^ (uint8_t)*v) * 16777619u;
	return h;
}

static uint64_t snap_cfg_stamp(void)
{
	SceIoStat st;
	if (sceIoGetstat(CONFIG_PATH, &st) < 0) return 0;
	uint64_t x = 1469598103934665603ull;
	uint32_t v[8] = { (uint32_t)st.st_size, st.st_mtime.year, st.st_mtime.month, st.st_mtime.day, st.st_mtime.hour, st.st_mtime.minute, st.st_mtime.second, st.st_mtime.microsecond };
	for (int i = 0; i < 8; i++) x = (x ^ v[i]) * 1099511628211ull;
	return x ? x : 1;
}

static int snap_month_now(void)
{
	SceDateTime dt;
	sceRtcGetCurrentClockLocalTime(&dt);
	return dt.month;
}

static void snap_show(void)
{
	if (!snap_base) return;
	SceDisplayFrameBuf fb;
	memset(&fb, 0, sizeof(fb));
	fb.size = sizeof(fb); fb.base = snap_base; fb.pitch = SCREEN_W; fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
	fb.width = SCREEN_W; fb.height = SCREEN_H;
	sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
}

/* The very first thing a non-cold start does. Reads the file once, shows the picture when it still matches, always deletes the file. */
static void snap_early(void)
{
	SceUID fd = sceIoOpen(SNAP_PATH, SCE_O_RDONLY, 0);
	if (fd < 0) return;
	SnapHdr h;
	int ok = sceIoRead(fd, &h, sizeof(h)) == (int)sizeof(h) && h.magic == SNAP_MAGIC && h.ver == SNAP_VER && h.appver == snap_appver() &&
	         h.cfg && h.cfg == snap_cfg_stamp() && h.month == snap_month_now() &&
	         h.cat >= 0 && h.cat < CAT_COUNT && h.depth >= 0 && h.depth <= 1 && h.sel_cat >= 0 && h.sel_cur >= 0;
	if (ok) { SceIoStat st; ok = sceIoGetstat(SNAP_PATH, &st) >= 0 && (h.px_bytes == 0 ? st.st_size == (SceOff)sizeof(h) : (h.px_bytes == SNAP_BYTES && st.st_size == (SceOff)(sizeof(h) + SNAP_BYTES))); }
	if (ok) {
		snap_h = h;
		snap_pos_ok = 1;
		if (h.px_bytes) {
			snap_blk = sceKernelAllocMemBlock("vxsnap", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 0x200000, NULL);
			if (snap_blk >= 0 && sceKernelGetMemBlockBase(snap_blk, &snap_base) < 0) snap_base = NULL;
			if (snap_base && sceIoRead(fd, snap_base, (SceSize)h.px_bytes) == (int)h.px_bytes) { snap_show(); vx_ready(); }
			else snap_base = NULL;
		}
	}
	sceIoClose(fd);
	sceIoRemove(SNAP_PATH);
}

/* the real first frame is out: the picture's memory goes back */
static void snap_release(void)
{
	if (snap_blk >= 0) { sceKernelFreeMemBlock(snap_blk); snap_blk = -1; snap_base = NULL; }
}

static SnapHdr snap_pend;
static uint8_t *snap_px;
static int snap_have;

/* Keeps, in memory, where the cursor is and (with_picture) the frame just rendered: call after vita2d_end_drawing, before the swap.
 * snap_write() puts it on the card once the game boot movie is over: 2 MB written during the movie would make it stutter. */
static void snap_take(int cat, int cur, int depth, const int *stack, int with_picture)
{
	if (depth > 1 || (depth == 1 && cur != M_MEMCARD && cur != M_FOLDER && cur != M_VCOL)) return;
	SnapHdr h;
	memset(&h, 0, sizeof(h));
	h.magic = SNAP_MAGIC; h.ver = SNAP_VER; h.appver = snap_appver(); h.month = snap_month_now();
	h.theme = theme; h.custom_rgb = custom_rgb;
	h.cat = cat; h.cur = cur; h.depth = depth; h.stack0 = depth ? stack[0] : cat;
	h.sel_cat = menus[cat].sel; h.sel_cur = menus[cur].sel;
	h.open_folder = open_folder; h.open_col = open_col; h.open_vcol = open_vcol;
	uint8_t *px = NULL;
	if (with_picture) {
		vita2d_wait_rendering_done();
		SceDisplayFrameBuf fbi;
		memset(&fbi, 0, sizeof(fbi));
		fbi.size = sizeof(fbi);
		if (sceDisplayGetFrameBuf(&fbi, SCE_DISPLAY_SETBUF_NEXTFRAME) >= 0 && fbi.base && fbi.pitch >= SCREEN_W) {
			px = malloc(SNAP_BYTES);
			if (px) {
				for (int y = 0; y < SCREEN_H; y++) {
					const uint32_t *src = (const uint32_t *)fbi.base + (size_t)y * fbi.pitch;
					uint32_t *dst = (uint32_t *)px + (size_t)y * SCREEN_W;
					for (int x = 0; x < SCREEN_W; x++) dst[x] = src[x] | 0xFF000000u;
				}
				h.px_bytes = SNAP_BYTES;
			}
		}
	}
	snap_pend = h;
	snap_px = px;
	snap_have = 1;
}

static void snap_write(void)
{
	sceIoRemove(SNAP_PATH);                                  /* a half-written file is never taken: its size would not match */
	if (!snap_have) return;
	snap_have = 0;
	snap_pend.cfg = snap_cfg_stamp();
	sceIoMkdir(CONFIG_DIR, 0777);
	sceIoMkdir(CONFIG_DIR "/cache", 0777);
	SceUID fd = sceIoOpen(SNAP_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (fd >= 0) {
		int ok = sceIoWrite(fd, &snap_pend, sizeof(snap_pend)) == (int)sizeof(snap_pend);
		if (ok && snap_px) ok = sceIoWrite(fd, snap_px, SNAP_BYTES) == (int)SNAP_BYTES;
		sceIoClose(fd);
		if (!ok) sceIoRemove(SNAP_PATH);
	}
	free(snap_px); snap_px = NULL;
}
