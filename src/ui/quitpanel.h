#pragma once
#include "../../plugin/nolivearea/quitpanel_format.h"

/* ---- the NoLiveArea plugin's "quit the game?" panel ----
 * The plugin shows it over a paused game when the PS button is pressed. It has no fonts and no languages, so VitaXMB draws the
 * panel for it like its own dialogs, once for each answer, and leaves the pictures in QP_IMAGE. */

static void quitpanel_draw(int yes)
{
	draw_rule(0, SCREEN_W, QP_Y + 3, 200);
	draw_rule(0, SCREEN_W, QP_Y + QP_H - 5, 200);
	const char *q = T("Do you want to quit the game?");
	ptext_vc(480 - ptext_width(28, q) / 2.0f, 212, WHITE(255), 28, q);
	const char *opts[2] = { T("Yes"), T("No") };
	for (int i = 0; i < 2; i++) {
		float cx = i ? 580.0f : 380.0f;
		int on = i == !yes;
		if (on) {
			vita2d_draw_rectangle(cx - 80, 290 - 22, 160, 44, WHITE(255 * 18 / 100));
			draw_rule(cx - 80, cx + 80, 290 + 18, 255);
		}
		ptext_vc(cx - ptext_width(28, opts[i]) / 2.0f, 290, WHITE(on ? 255 : 128), 28, opts[i]);
	}
	glyph_cross(405, 358, 8, 255);
	ptext_vc(424, 358, BTN_LABEL(255), 24, T("OK"));
	glyph_ring(515, 358, 9, 255);
	ptext_vc(534, 358, BTN_LABEL(255), 24, T("Cancel"));
}

/* What the pictures depend on. */
static uint32_t quitpanel_key(void)
{
	char s[96];
	snprintf(s, sizeof(s), "1|%s|%s|%d|%d|%d|%d", APP_VERSION, lang_code[lang_cur], confirm_circle, pt_active,
	         pt_font == pt_stock_font, pt_font ? (int)pt_font->fdsize : 0);
	return lang_hash(s);
}

static int quitpanel_make(uint32_t key)
{
	uint8_t *file = malloc(QP_FILE_SIZE);
	vita2d_texture *rt = vita2d_create_empty_texture_rendertarget(SCREEN_W, SCREEN_H, SCE_GXM_TEXTURE_FORMAT_A8B8G8R8);
	int ok = file && rt;
	if (ok) {
		*(QpHeader *)file = (QpHeader){ QP_MAGIC, key, (uint32_t)confirm_circle, 0 };
		uint8_t *o = file + sizeof(QpHeader);
		for (int yes = 0; yes < 2; yes++) {
			vita2d_wait_rendering_done();
			vita2d_start_drawing_advanced(rt, 0);
			vita2d_clear_screen();
			quitpanel_draw(yes);
			vita2d_end_drawing();
			vita2d_wait_rendering_done();
			const uint8_t *px = vita2d_texture_get_datap(rt);
			unsigned stride = vita2d_texture_get_stride(rt);
			for (int y = QP_Y; y < QP_Y + QP_H; y++)
				for (int x = 0; x < QP_W; x++) {
					const uint8_t *p = px + y * stride + x * 4;
					uint8_t v = p[0] > p[1] ? p[0] : p[1];
					*o++ = v > p[2] ? v : p[2];
				}
		}
		ok = nla_write(NLA_QUITIMG, file, QP_FILE_SIZE) == 0;
		if (!ok) sceIoRemove(NLA_QUITIMG);                 /* never a half-written one */
	}
	if (rt) vita2d_free_texture(rt);
	free(file);
	return ok;
}

/* Called every frame, outside the frame's own drawing: draws the pictures when the panel is on and they are missing or out of date. */
static void quitpanel_refresh(void)
{
	static uint32_t have;
	static int frames, known, tries;
	if (frames < 120) { frames++; return; }                /* not while VitaXMB is starting */
	if (!nla_on || !nla_quitpanel()) { known = 0; tries = 0; return; }
	if (!known) {
		QpHeader h = { 0 };
		SceIoStat st;
		SceUID fd = sceIoOpen(NLA_QUITIMG, SCE_O_RDONLY, 0);
		if (fd >= 0) { if (sceIoRead(fd, &h, sizeof(h)) != sizeof(h)) h.magic = 0; sceIoClose(fd); }
		have = h.magic == QP_MAGIC && sceIoGetstat(NLA_QUITIMG, &st) >= 0 && st.st_size == QP_FILE_SIZE ? h.key : 0;
		known = 1;
	}
	uint32_t key = quitpanel_key();
	if (key == have || tries >= 3) return;
	if (quitpanel_make(key)) { have = key; tries = 0; }
	else tries++;                                           /* a full card: do not try at every frame */
}
