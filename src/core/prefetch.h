#pragma once

/*
 * prefetch.h - what start-up needs from app0: is read and decoded on helper threads while the main thread does the work that cannot be shared
 * (vita2d_init, menus...). Nothing here changes what is loaded, only when and where:
 *   thread A: the PSP's Latin font, the stock status RCO                          -> stock_clock_font / res_fg use them
 *   thread B: the PNGs of the start-up icons and of the status pictures (decoded) -> xicon / res_hires turn them into textures
 * Textures are only ever created on the main thread. A picture that is not (yet) decoded is read from its file as before.
 */

typedef struct { const char *path; uint8_t *pix; int w, h; volatile int st; } PreImg;     /* st: 0 waiting, 1 busy, 2 decoded, 3 taken / given up */
#define PRE_MAX 48
static PreImg pre_img[PRE_MAX];
static char pre_names[PRE_MAX][64];
static int pre_n;
static SceUID pre_th_a = -1, pre_th_b = -1, pre_th_b2 = -1;
static volatile int pre_b_left;                              /* start-up decoding threads (B, B2) still running */

static void pre_add(const char *path)
{
	if (pre_n >= PRE_MAX) return;
	for (int i = 0; i < pre_n; i++) if (!strcmp(pre_names[i], path)) return;
	snprintf(pre_names[pre_n], sizeof(pre_names[0]), "%s", path);
	pre_img[pre_n].path = pre_names[pre_n];
	pre_n++;
}

static void pre_decode_range(int from, int to)
{
	for (int i = from; i < to; i++) {
		PreImg *p = &pre_img[i];
		p->st = 1;
		int w = 0, h = 0;
		uint8_t *pix = png_decode(p->path, &w, &h);
		if (!pix) { p->st = 3; continue; }
		p->pix = pix; p->w = w; p->h = h;
		__sync_synchronize();
		p->st = 2;
	}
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
	pre_pgf = pre_read("app0:assets/psp/ltn0.pgf", &pre_pgf_n);
	pre_fg_rco = pre_read("app0:assets/psp/system_plugin_fg.rco", &pre_fg_n);
	return 0;
}

static int pre_thread_b(SceSize args, void *argp)
{
	(void)args; (void)argp;
	pre_decode_range(0, pre_n / 2);
	__sync_fetch_and_sub(&pre_b_left, 1);
	return 0;
}

/* the second half of the start-up pictures, on another core: 37 PNGs took 1.1 s on one thread */
static int pre_thread_b2(SceSize args, void *argp)
{
	(void)args; (void)argp;
	pre_decode_range(pre_n / 2, pre_n);
	__sync_fetch_and_sub(&pre_b_left, 1);
	return 0;
}

static void pre_start(void)
{
	static const char *const start[] = { "system", "photo", "music", "video", "game", "network", "emulator", "utility", "trophy", "trophy_cup", "cnf_theme", "cnf_psp",
	                                     "cnf_save_energy", "cnf_photo", "cnf_sound", "cnf_video", "cnf_network", "savedata", "folder", "ms", "cnf_update", "badge",
	                                     "browser", "remote", "sharing", "cnf_date", "cnf_usb", "rss", "manual", "lftv", "umd" };
	static const char *const stat[] = { "battery", "battery_shadow", "mute", "mute_shadow", "busy", "busy_shadow" };
	char p[64];
	for (unsigned i = 0; i < sizeof(start) / sizeof(start[0]); i++) { snprintf(p, sizeof(p), "app0:assets/icons/tex_%s.png", start[i]); pre_add(p); }
	for (unsigned i = 0; i < sizeof(stat) / sizeof(stat[0]); i++) { snprintf(p, sizeof(p), "app0:assets/psp/status_%s.png", stat[i]); pre_add(p); }

	pre_th_a = sceKernelCreateThread("xmb_pre_a", pre_thread_a, 0x10000110, 0x10000, 0, 0, NULL);
	if (pre_th_a >= 0) sceKernelStartThread(pre_th_a, 0, NULL);
	pre_th_b = sceKernelCreateThread("xmb_pre_b", pre_thread_b, 0x10000110, 0x40000, 0, 0x20000, NULL);       /* core 1 */
	if (pre_th_b >= 0) { __sync_fetch_and_add(&pre_b_left, 1); if (sceKernelStartThread(pre_th_b, 0, NULL) < 0) __sync_fetch_and_sub(&pre_b_left, 1); }
	pre_th_b2 = sceKernelCreateThread("xmb_pre_b2", pre_thread_b2, 0x10000110, 0x40000, 0, 0x40000, NULL);    /* core 2 */
	if (pre_th_b2 >= 0) { __sync_fetch_and_add(&pre_b_left, 1); if (sceKernelStartThread(pre_th_b2, 0, NULL) < 0) __sync_fetch_and_sub(&pre_b_left, 1); }
	else pre_th_b2 = -1;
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

/* a texture from a decoded picture, or NULL when it is not (yet) there: the caller reads the file */
static vita2d_texture *pre_tex(const char *path)
{
	for (int i = 0; i < pre_n; i++) {
		PreImg *p = &pre_img[i];
		if (strcmp(p->path, path) != 0) continue;
		if (p->st != 2 || !p->pix) return NULL;
		vita2d_texture *t = texture_from_rgba(p->pix, p->w, p->h);
		return t;
	}
	return NULL;
}

/* the start-up pictures have been turned into textures: their pixels are not needed any more */
static void pre_release_start(void)
{
	pre_join(&pre_th_b);
	for (int i = 0; i < pre_n; i++)
		if (pre_img[i].st == 2) { free(pre_img[i].pix); pre_img[i].pix = NULL; pre_img[i].st = 3; }
}
