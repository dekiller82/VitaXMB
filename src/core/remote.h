#pragma once

/* ---- debug remote: ux0:data/VitaXMB/remote.txt holds space-separated commands, e.g.
 *   "right right cross w30 shot:folder"   (w<N> waits N frames; shot:<name> writes
 *   ux0:data/VitaXMB/<name>.png). The file is deleted once read. Used with tools/remote.py. */

#define REMOTE_FILE CONFIG_DIR "/remote.txt"
static int test_page;
static unsigned prof_frame;
static int prof_mode;                    /* debug: a file called prof measures the frame loop without any file access on the side */
static char rc_cmd[64][100];
static int  rc_n, rc_i, rc_wait;
static char rc_shot[48];
static char rc_uri[128];
static char rc_name[40];                 /* debug builds: stands in for typing a folder name */

static void remote_poll(void)
{
	if (rc_i < rc_n) return;                      /* the frame loop is still working through the last commands */
	SceUID fd = sceIoOpen(REMOTE_FILE, SCE_O_RDONLY, 0);
	if (fd < 0) return;
	char buf[2048];
	int n = sceIoRead(fd, buf, sizeof(buf) - 1);
	sceIoClose(fd);
	sceIoRemove(REMOTE_FILE);
	if (n <= 0) return;
	buf[n] = 0;
	rc_n = 0;                                     /* nothing for the frame loop to read while the list is rebuilt */
	rc_i = 0;
	int cnt = 0;
	for (char *tok = strtok(buf, " \r\n\t,"); tok && cnt < 64; tok = strtok(NULL, " \r\n\t,"))
		snprintf(rc_cmd[cnt++], sizeof(rc_cmd[0]), "%s", tok);
	rc_i = 0;
	__sync_synchronize();
	rc_n = cnt;                                   /* published last: the frame loop reads the commands only once rc_n is set */
}

#ifdef VITAXMB_DEBUG
/* Debug helper thread: writes the queued trace lines and looks for a remote.txt, away from the frame loop. */
static int dbg_thread(SceSize args, void *argp)
{
	(void)args; (void)argp;
	for (;;) {
		trace_flush();
		remote_poll();
		sceKernelDelayThread(100000);
	}
	return 0;
}
#endif

/* One command per frame; returns the synthetic "pressed" mask. */
static unsigned int remote_step(void)
{
#ifndef VITAXMB_DEBUG
	return 0;
#endif
	static const struct { const char *name; unsigned int btn; } map[] = {
		{ "left", SCE_CTRL_LEFT }, { "right", SCE_CTRL_RIGHT }, { "up", SCE_CTRL_UP }, { "down", SCE_CTRL_DOWN },
		{ "cross", SCE_CTRL_CROSS }, { "circle", SCE_CTRL_CIRCLE }, { "triangle", SCE_CTRL_TRIANGLE },
		{ "l", SCE_CTRL_LTRIGGER }, { "r", SCE_CTRL_RTRIGGER },
	};
	if (rc_wait > 0) { rc_wait--; return 0; }
	if (rc_i >= rc_n) return 0;
	const char *c = rc_cmd[rc_i++];
	if (c[0] == 'w' && c[1] >= '0' && c[1] <= '9') { rc_wait = atoi(c + 1); return 0; }
	if (strcmp(c, "page:text") == 0) { test_page = 1; return 0; }
	if (strcmp(c, "page:off") == 0) { test_page = 0; return 0; }
	if (strncmp(c, "name:", 5) == 0) { snprintf(rc_name, sizeof(rc_name), "%s", c + 5); return 0; }
	if (strncmp(c, "uri:", 4) == 0) { snprintf(rc_uri, sizeof(rc_uri), "%s", c + 4); return 0; }
	if (strncmp(c, "hint:", 5) == 0) { text_hint_mode = atoi(c + 5); atlas_dirty = 1; return 0; }
	if (strncmp(c, "shot:", 5) == 0) { snprintf(rc_shot, sizeof(rc_shot), "%s", c + 5); return 0; }
	for (unsigned i = 0; i < sizeof(map) / sizeof(map[0]); i++)
		if (strcmp(c, map[i].name) == 0) return map[i].btn;
	return 0;
}

static void png_file_write(png_structp png, png_bytep data, png_size_t len)
{
	SceUID fd = *(SceUID *)png_get_io_ptr(png);
	sceIoWrite(fd, data, len);
}
static void png_file_flush(png_structp png) { (void)png; }

/* Saves the frame just rendered (call after vita2d_end_drawing, before the swap). */
static void save_screenshot(const char *name)
{
	char path[96];
	snprintf(path, sizeof(path), CONFIG_DIR "/%s.png", name);
	vita2d_wait_rendering_done();
	SceDisplayFrameBuf fbi;
	memset(&fbi, 0, sizeof(fbi));
	fbi.size = sizeof(fbi);
	if (sceDisplayGetFrameBuf(&fbi, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0 || !fbi.base) return;
	const uint8_t *fb = fbi.base;
	int pitch = fbi.pitch ? fbi.pitch : 1024;
	SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (fd < 0) return;
	png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
	png_infop info = png ? png_create_info_struct(png) : NULL;
	uint8_t *row = malloc(SCREEN_W * 3);
	if (!png || !info || !row || setjmp(png_jmpbuf(png))) {
		if (png) png_destroy_write_struct(&png, info ? &info : NULL);
		free(row);
		sceIoClose(fd);
		return;
	}
	png_set_write_fn(png, &fd, png_file_write, png_file_flush);
	png_set_IHDR(png, info, SCREEN_W, SCREEN_H, 8, PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
	             PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
	png_set_compression_level(png, 1);
	png_write_info(png, info);
	for (int y = 0; y < SCREEN_H; y++) {
		const uint8_t *src = fb + (size_t)y * pitch * 4;
		for (int x = 0; x < SCREEN_W; x++) {
			row[x * 3 + 0] = src[x * 4 + 0];
			row[x * 3 + 1] = src[x * 4 + 1];
			row[x * 3 + 2] = src[x * 4 + 2];
		}
		png_write_row(png, row);
	}
	png_write_end(png, info);
	png_destroy_write_struct(&png, &info);
	free(row);
	sceIoClose(fd);
}

/* The picture on screen now, raw: 960x544, 4 bytes a pixel (R G B A, the display's own order), for the kfreeze kernel module. */
static void save_raw_frame(const char *path)
{
	SceDisplayFrameBuf fbi;
	memset(&fbi, 0, sizeof(fbi));
	fbi.size = sizeof(fbi);
	if (sceDisplayGetFrameBuf(&fbi, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0 || !fbi.base) return;
	int pitch = fbi.pitch ? fbi.pitch : 1024;
	sceIoMkdir("ux0:data/kfreeze", 0777);
	char tmp[96]; snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (fd < 0) return;
	int ok = 1;
	for (int y = 0; y < SCREEN_H && ok; y++) ok = sceIoWrite(fd, (const uint8_t *)fbi.base + (size_t)y * pitch * 4, SCREEN_W * 4) == SCREEN_W * 4;
	sceIoClose(fd);
	if (ok) { sceIoRemove(path); sceIoRename(tmp, path); } else sceIoRemove(tmp);
}

static int shot_req_thread(SceSize args, void *argp)
{
	(void)args; (void)argp;
	for (;;) {
		sceKernelDelayThread(500000);
		if (rc_shot[0]) continue;
		SceUID fd = sceIoOpen(CONFIG_DIR "/shot.req", SCE_O_RDONLY, 0);
		if (fd < 0) continue;
		char nm[40]; int n = sceIoRead(fd, nm, sizeof(nm) - 1); sceIoClose(fd);
		sceIoRemove(CONFIG_DIR "/shot.req");
		int k = 0; if (n > 0) for (int i = 0; i < n && k < 39; i++) if ((nm[i] >= 'a' && nm[i] <= 'z') || (nm[i] >= '0' && nm[i] <= '9') || nm[i] == '-') nm[k++] = nm[i];
		nm[k] = 0;
		snprintf(rc_shot, sizeof(rc_shot), "%s", k ? nm : "shot");
	}
	return 0;
}

/* Actions queued by the UI and carried out once per frame, after input. */
enum { ACT_NONE, ACT_EXIT_ASK, ACT_EXIT_DO, ACT_ARTDEC_ASK, ACT_ARTDEC_DO, ACT_URI, ACT_START, ACT_INFO, ACT_REFRESH,
       ACT_NEWFOLDER, ACT_SELECT, ACT_RENAME, ACT_DELFOLDER_ASK, ACT_DELFOLDER_DO, ACT_REMOVE, ACT_NLA_ASK, ACT_NLA_DO, ACT_REBOOT_DO,
       ACT_MOVE, ACT_MOVEFOLDER, ACT_ORGANIZE, ACT_TROPHIES, ACT_SORT_ASK, ACT_SORT_OPEN, ACT_SORT_DO, ACT_COLUMNS, ACT_COLDEL_DO, ACT_ICON, ACT_UNINSTALL_ASK, ACT_UNINSTALL_DO, ACT_RENAMEAPP, ACT_CORE, ACT_SYSCORE, ACT_LOCK_ASK, ACT_LOCK_DO };

static void launch_uri(const char *uri)
{
	vs_shutdown();
	/* psgm: starts a title (and replaces us); the rest open system apps/pages over us */
	int flags = strncmp(uri, "psgm:", 5) == 0 ? 0xFFFFF : 0x20000;
	sceKernelDelayThread(10000);
	int r = sceAppMgrLaunchAppByUri(flags, uri);
	trace("launch_uri %s flags=%x -> %08x\n", uri, flags, r);
	if (r < 0 && flags != 0xFFFFF) {                     /* some pages only answer to the other flag */
		int r2 = sceAppMgrLaunchAppByUri(0xFFFFF, uri);
		trace("  retry flags=ffff -> %08x\n", r2);
	}
	if (flags == 0xFFFFF) {
		sceKernelDelayThread(1000);
		audio_run = 0;
		sceKernelExitProcess(0);
	}
}

static int item_has_options(int m, const Item *it)
{
	if (m == CAT_GAME) return it->kind == KIND_APP || (it->kind == KIND_FOLDER && (it->submenu == M_MEMCARD || it->submenu == M_FOLDER));      /* the last played game; the Memory Stick row: New Folder, Organize Apps... */
	if (m == M_MEMCARD) return it->kind == KIND_APP || it->kind == KIND_FOLDER;
	if (m == M_FOLDER || m == M_VCOL) return 1;
	if (m < CAT_COUNT && m != CAT_SETTINGS) return 1;           /* the other columns: New Folder, Organize, Arrange Columns */
	return m == M_SAVES && it->id[0];
}
