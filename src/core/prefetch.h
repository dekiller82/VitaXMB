#pragma once

/*
 * prefetch.h - what start-up needs from app0: is read and decoded on helper threads while the main thread does the work that cannot be shared
 * (vita2d_init, menus...). Nothing here changes what is loaded, only when and where:
 *   thread A: the UI font (3.7 MB), the PSP's Latin font, the stock status RCO    -> text_init / stock_clock_font / res_fg use them
 *   thread B: the PNGs of the start-up icons and of the status pictures (decoded) -> xicon / res_hires turn them into textures
 *   thread C: the sounds, then the 33 system pictures of the column icon list    -> sound_load_all is done before the audio thread starts
 * Textures are only ever created on the main thread. A picture that is not (yet) decoded is read from its file as before.
 */

typedef struct { const char *path; uint8_t *pix; int w, h; volatile int st; int once; } PreImg;     /* st: 0 waiting, 1 busy, 2 decoded, 3 taken / given up */
#define PRE_MAX 112
static PreImg pre_img[PRE_MAX];
static char pre_names[PRE_MAX][64];
static int pre_n, pre_nb;                                     /* [0, pre_nb) the start-up pictures (thread B), the rest the system pictures (thread C) */
static SceUID pre_th_a = -1, pre_th_b = -1, pre_th_b2 = -1, pre_th_c = -1;
static volatile int pre_sound_done;
static volatile int pre_b_left;                              /* start-up decoding threads (B, B2) still running */

static void pre_add(const char *path, int once)
{
	if (pre_n >= PRE_MAX) return;
	for (int i = 0; i < pre_n; i++) if (!strcmp(pre_names[i], path)) return;
	snprintf(pre_names[pre_n], sizeof(pre_names[0]), "%s", path);
	pre_img[pre_n].path = pre_names[pre_n];
	pre_img[pre_n].once = once;
	pre_n++;
}

/* ---- the decoded pictures, kept in one file per thread ----
 * Decoding the ~70 start-up PNGs took most of the time of load_icons: the RGBA pixels are kept in ux0:data/VitaXMB/cache/pre_<tag>.bin and read back
 * with a single read. The file's key is the program's version plus the name and size of every picture in its range; a file that does not match
 * (other version, other size, cut short) is ignored and made again. A picture that failed to decode is stored with width 0. */
#define PRE_CACHE_MAGIC 0x31435856u         /* "VXC1" */
#define PRE_CACHE_VER 1u
#define PRE_CACHE_MAX (24 * 1024 * 1024)
typedef struct { uint32_t magic, ver, sig, count; } PreCacheHdr;

static uint32_t pre_sig(int from, int to)
{
	uint32_t h = 2166136261u;
	for (const char *v = APP_VERSION; *v; v++) h = (h ^ (uint8_t)*v) * 16777619u;
	for (int i = from; i < to; i++) {
		SceIoStat st;
		int ok = sceIoGetstat(pre_img[i].path, &st) >= 0;
		uint32_t sz = ok ? (uint32_t)st.st_size : 0;
		for (const char *c = pre_img[i].path; *c; c++) h = (h ^ (uint8_t)*c) * 16777619u;
		for (int k = 0; k < 4; k++) h = (h ^ ((sz >> (8 * k)) & 255)) * 16777619u;
	}
	return h;
}

static void pre_cache_path(char *out, size_t n, int from) { snprintf(out, n, CONFIG_DIR "/cache/pre_%d.bin", from); }

static int pre_read_all(SceUID fd, void *dst, int n)
{
	uint8_t *d = dst;
	while (n > 0) { int r = sceIoRead(fd, d, n > 0x40000 ? 0x40000 : n); if (r <= 0) return 0; d += r; n -= r; }
	return 1;
}

static int pre_cache_load(int from, int to, uint32_t sig)
{
	char path[96];
	pre_cache_path(path, sizeof(path), from);
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0) { xlog("pre %d: no cache file (%08x)\n", from, (unsigned)fd); return 0; }
	PreCacheHdr h;
	if (!pre_read_all(fd, &h, sizeof(h))) { sceIoClose(fd); xlog("pre %d: cache header unreadable\n", from); return 0; }
	if (h.magic != PRE_CACHE_MAGIC || h.ver != PRE_CACHE_VER || h.sig != sig || h.count != (uint32_t)(to - from)) {
		sceIoClose(fd);
		xlog("pre %d: cache key differs (sig %08x want %08x, count %u want %d)\n", from, (unsigned)h.sig, (unsigned)sig, (unsigned)h.count, to - from);
		return 0;
	}
	for (int i = from; i < to; i++) {
		PreImg *p = &pre_img[i];
		uint16_t wh[2];
		if (!pre_read_all(fd, wh, 4)) goto bad;
		if (!wh[0]) { p->st = 3; continue; }
		if (wh[0] > 1024 || wh[1] == 0 || wh[1] > 1024) goto bad;
		uint8_t *pix = malloc((size_t)wh[0] * wh[1] * 4);
		if (!pix) goto bad;
		if (!pre_read_all(fd, pix, wh[0] * wh[1] * 4)) { free(pix); goto bad; }
		p->pix = pix; p->w = wh[0]; p->h = wh[1];
		__sync_synchronize();
		p->st = 2;
	}
	sceIoClose(fd);
	return 1;
bad:                                                         /* pictures already given stay valid; the rest are decoded from their files */
	sceIoClose(fd);
	xlog("pre %d: cache file cut short or bad, decoding the rest\n", from);
	for (int i = from; i < to; i++) if (pre_img[i].st == 0) return -i - 1;
	return 1;
}

static void pre_cache_save(const uint8_t *blob, size_t n, int from)
{
	char path[96], tmp[104];
	pre_cache_path(path, sizeof(path), from);
	snprintf(tmp, sizeof(tmp), "%s.tmp", path);
	sceIoMkdir(CONFIG_DIR, 0777);
	sceIoMkdir(CONFIG_DIR "/cache", 0777);
	SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (fd < 0) return;
	int ok = sceIoWrite(fd, blob, (SceSize)n) == (int)n;
	sceIoClose(fd);
	if (ok) { sceIoRemove(path); sceIoRename(tmp, path); } else sceIoRemove(tmp);
}

/* Measured on the console (15/12): the cache file missed on every start and was written again (3.5 MB), which made load_icons 1.5 s slower
 * than decoding the PNGs on this thread. Off until it is shown to be faster; the code stays for that test. */
#define PRE_CACHE_ON 0                      /* 15/12: even a hit took 0.9 s for 1.75 MB (the card is the bottleneck): smaller PNG files decode faster than raw pixels read back */
static void pre_decode_range(int from, int to)
{
	const uint64_t pre_t0 = sceKernelGetProcessTimeWide();
	uint32_t sig = PRE_CACHE_ON ? pre_sig(from, to) : 0;
	if (PRE_CACHE_ON) {
		int r = pre_cache_load(from, to, sig);
		if (r == 1) { xlog("pre %d-%d: cache hit, %u ms\n", from, to, (unsigned)((sceKernelGetProcessTimeWide() - pre_t0) / 1000)); return; }
		if (r < 0) {                                         /* half read: decode what is missing, no new file */
			for (int i = -r - 1; i < to; i++) {
				PreImg *p = &pre_img[i];
				if (p->st == 2 || p->st == 3) continue;
				int w = 0, hh = 0; uint8_t *pix = png_decode(p->path, &w, &hh);
				if (!pix) { p->st = 3; continue; }
				p->pix = pix; p->w = w; p->h = hh; __sync_synchronize(); p->st = 2;
			}
			return;
		}
	}
	size_t cap = sizeof(PreCacheHdr), len = sizeof(PreCacheHdr);
	uint8_t *blob = PRE_CACHE_ON ? malloc(cap) : NULL;
	for (int i = from; i < to; i++) {
		PreImg *p = &pre_img[i];
		p->st = 1;
		int w = 0, h = 0;
		uint8_t *pix = png_decode(p->path, &w, &h);
		if (blob) {                                         /* (a copy for the cache file; a failed picture is stored empty) */
			size_t need = 4 + (pix ? (size_t)w * h * 4 : 0);
			if (len + need > cap) {
				size_t nc = (len + need) * 2 > PRE_CACHE_MAX ? PRE_CACHE_MAX : (len + need) * 2;
				uint8_t *nb = nc >= len + need ? realloc(blob, nc) : NULL;
				if (nb) { blob = nb; cap = nc; } else { free(blob); blob = NULL; }
			}
			if (blob) {
				uint16_t cw = pix ? (uint16_t)w : 0, ch = pix ? (uint16_t)h : 0;
				memcpy(blob + len, &cw, 2); memcpy(blob + len + 2, &ch, 2);
				if (pix) memcpy(blob + len + 4, pix, (size_t)w * h * 4);
				len += need;
			}
		}
		if (!pix) { p->st = 3; continue; }
		p->pix = pix; p->w = w; p->h = h;
		__sync_synchronize();
		p->st = 2;
	}
	if (blob) {
		PreCacheHdr hd = { PRE_CACHE_MAGIC, PRE_CACHE_VER, sig, (uint32_t)(to - from) };
		memcpy(blob, &hd, sizeof(hd));
		pre_cache_save(blob, len, from);
		free(blob);
	}
	xlog("pre %d-%d: %d pictures decoded, %u ms\n", from, to, to - from, (unsigned)((sceKernelGetProcessTimeWide() - pre_t0) / 1000));
}

static uint8_t *pre_read(const char *path, size_t *n)
{
	SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
	if (fd < 0) return NULL;
	int size = sceIoLseek32(fd, 0, SCE_SEEK_END);
	sceIoLseek32(fd, 0, SCE_SEEK_SET);
	uint8_t *b = size > 0 && size < 16 * 1024 * 1024 ? malloc((size_t)size) : NULL;
	if (b && sceIoRead(fd, b, size) != size) { free(b); b = NULL; }
	sceIoClose(fd);
	*n = b ? (size_t)size : 0;
	return b;
}

static int pre_thread_a(SceSize args, void *argp)
{
	(void)args; (void)argp;
	/* (the UI font is no longer read here: render/text.h opens it from the file, 15/12) */
	pre_pgf = pre_read("app0:assets/psp/ltn0.pgf", &pre_pgf_n);
	pre_fg_rco = pre_read("app0:assets/psp/system_plugin_fg.rco", &pre_fg_n);
	return 0;
}

static int pre_thread_b(SceSize args, void *argp)
{
	(void)args; (void)argp;
	pre_decode_range(0, pre_nb / 2);
	__sync_fetch_and_sub(&pre_b_left, 1);
	return 0;
}

/* the second half of the start-up pictures, on another core: 37 PNGs took 1.1 s on one thread (15/12) */
static int pre_thread_b2(SceSize args, void *argp)
{
	(void)args; (void)argp;
	pre_decode_range(pre_nb / 2, pre_nb);
	__sync_fetch_and_sub(&pre_b_left, 1);
	return 0;
}

static int pre_thread_c(SceSize args, void *argp)
{
	(void)args; (void)argp;
	sound_load_all();
	__sync_synchronize();
	pre_sound_done = 1;
	pre_decode_range(pre_nb, pre_n);
	return 0;
}

static void pre_start(void)
{
	static const char *const start[] = { "system", "photo", "music", "video", "game", "network", "emulator", "utility", "trophy", "trophy_cup", "cnf_theme", "cnf_psp",
	                                     "cnf_save_energy", "cnf_photo", "cnf_sound", "cnf_video", "cnf_network", "savedata", "folder", "ms", "cnf_update", "badge",
	                                     "browser", "remote", "sharing", "cnf_date", "cnf_usb", "rss", "manual", "lftv", "umd" };
	static const char *const stat[] = { "battery", "battery_shadow", "mute", "mute_shadow", "busy", "busy_shadow" };
	char p[64];
	for (unsigned i = 0; i < sizeof(start) / sizeof(start[0]); i++) { snprintf(p, sizeof(p), "app0:assets/icons/tex_%s.png", start[i]); pre_add(p, 0); }
	for (unsigned i = 0; i < sizeof(stat) / sizeof(stat[0]); i++) { snprintf(p, sizeof(p), "app0:assets/psp/status_%s.png", stat[i]); pre_add(p, 0); }
	pre_nb = pre_n;
	for (int i = 0; i < N_SYS_ICONS; i++) { snprintf(p, sizeof(p), "app0:assets/icons/tex_sys_%s.png", sys_icon_slug[i]); pre_add(p, 1); }

	pre_th_a = sceKernelCreateThread("xmb_pre_a", pre_thread_a, 0x10000110, 0x10000, 0, 0, NULL);
	if (pre_th_a >= 0) sceKernelStartThread(pre_th_a, 0, NULL);
	pre_th_b = sceKernelCreateThread("xmb_pre_b", pre_thread_b, 0x10000110, 0x40000, 0, 0x20000, NULL);       /* core 1 */
	if (pre_th_b >= 0) { __sync_fetch_and_add(&pre_b_left, 1); if (sceKernelStartThread(pre_th_b, 0, NULL) < 0) __sync_fetch_and_sub(&pre_b_left, 1); }
	pre_th_b2 = sceKernelCreateThread("xmb_pre_b2", pre_thread_b2, 0x10000110, 0x40000, 0, 0x40000, NULL);    /* core 2 */
	if (pre_th_b2 >= 0) { __sync_fetch_and_add(&pre_b_left, 1); if (sceKernelStartThread(pre_th_b2, 0, NULL) < 0) __sync_fetch_and_sub(&pre_b_left, 1); }
	else pre_th_b2 = -1;
	pre_th_c = sceKernelCreateThread("xmb_pre_c", pre_thread_c, 0x10000130, 0x40000, 0, 0, NULL);
	if (pre_th_c >= 0) sceKernelStartThread(pre_th_c, 0, NULL);
}

/* waits for one helper thread to finish (it is deleted); a thread that never started counts as finished */
static void pre_join(SceUID *th)
{
	if (th == &pre_th_b && pre_th_b2 >= 0) {            /* (thread B is two threads, one per half) */
		sceKernelWaitThreadEnd(pre_th_b2, NULL, NULL);
		sceKernelDeleteThread(pre_th_b2);
		pre_th_b2 = -1;
	}
	if (*th < 0) return;
	sceKernelWaitThreadEnd(*th, NULL, NULL);
	sceKernelDeleteThread(*th);
	*th = -1;
}

static void text_wait_font(void) { pre_join(&pre_th_a); }

/* the sounds are loaded (by thread C, or here when it could not start) */
static void pre_wait_sounds(int cold)
{
	if (pre_th_c < 0) {                                       /* (always the case: its priority 0x10000130 is refused, and running it slowed the icons) */
		unsigned later = (1u << SND_STARTGAME) | (cold ? 0u : 1u << SND_OPENING);
		sound_load_mask(later);
		return;
	}
	while (!pre_sound_done) sceKernelDelayThread(1000);
}

/* a texture from a decoded picture, or NULL when it is not (yet) there: the caller reads the file */
static vita2d_texture *pre_tex(const char *path)
{
	for (int i = 0; i < pre_n; i++) {
		PreImg *p = &pre_img[i];
		if (strcmp(p->path, path) != 0) continue;
		if (p->st != 2 || !p->pix) return NULL;
		vita2d_texture *t = texture_from_rgba(p->pix, p->w, p->h);
		if (p->once) { free(p->pix); p->pix = NULL; p->st = 3; }
		return t;
	}
	return NULL;
}

/* the start-up pictures have been turned into textures: their pixels are not needed any more */
static void pre_release_start(void)
{
	pre_join(&pre_th_b);
	for (int i = 0; i < pre_nb; i++)
		if (pre_img[i].st == 2) { free(pre_img[i].pix); pre_img[i].pix = NULL; pre_img[i].st = 3; }
}
