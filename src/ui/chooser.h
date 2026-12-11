#pragma once

/* ---- chooser: Color and Custom Theme (the PSP's list on the right with a picture of the choice beside it) ---- */
static int calendar_month(void)
{
	SceDateTime d;
	sceRtcGetCurrentClockLocalTime(&d);
	return d.month >= 1 && d.month <= 12 ? d.month - 1 : 0;
}
#define theme_now_month calendar_month()

static int ch_open, ch_kind, ch_sel, ch_n, ch_theme_before;      /* kind 0: Custom Theme, 1: Color, 2: a retro game's core, 3: the confirm button */
#define CH_CORE_MAX 64
static int ch_core_idx[CH_CORE_MAX], ch_core_rec, ch_core_sys;
static float ch_t, ch_top;
static vita2d_texture *ch_prev[PT_MAX + 1];
static unsigned char ch_prev_tried[PT_MAX + 1];

static void ch_name(int i, char *out, size_t n)
{
	if (ch_kind == 2) {
		if (i == 0) snprintf(out, n, "%s", T("Default"));
		else {
			const char *c = retro_core_list[ch_core_idx[i - 1]].core;
			snprintf(out, n, "%s%s", retro_core_list[ch_core_idx[i - 1]].name, strstr(c, "_libretro") ? "" : " (Emu4Vita+)");
		}
		return;
	}
	if (ch_kind == 3) snprintf(out, n, "%s", i ? T("Circle") : T("Cross"));
	else if (ch_kind == 1) snprintf(out, n, "%s", T(theme_names[i]));
	else if (i == 0) snprintf(out, n, "%s", T("Off"));
	else if (i == pt_n + 1) snprintf(out, n, "%s", T("Random"));        /* a theme picked at every start (CXMB's random.ctf) */
	else snprintf(out, n, "%.40s", pt_list[i - 1].name);
}

static int ch_current(void)
{
	if (ch_kind == 2) {
		char key[72];
		cores_key(&retro_rec[ch_core_rec], ch_core_sys, key, sizeof(key));
		const char *c = cores_get(key);
		for (int i = 1; c && i < ch_n; i++) if (!strcmp(retro_core_list[ch_core_idx[i - 1]].core, c)) return i;
		return 0;
	}
	if (ch_kind == 3) return confirm_circle;
	return ch_kind == 1 ? theme : (pt_random ? pt_n + 1 : pt_active + 1);
}

/* Options > Core for This Game / This System */
static void ch_start_core(const Item *it, int whole_system)
{
	if (!it || it->rix < 1 || it->rix > n_retro) return;
	ch_kind = 2;
	ch_core_rec = it->rix - 1;
	ch_core_sys = whole_system;
	ch_n = 1 + retro_cores_for(&retro_rec[ch_core_rec], ch_core_idx, CH_CORE_MAX);
	ch_sel = ch_current();
	ch_top = 0.0f;
	ch_open = 1;
}

static void ch_start(int kind)
{
	ch_kind = kind;
	if (kind == 0) pt_scan();
	for (int i = 0; i <= PT_MAX; i++) { if (ch_prev[i]) { defer_free(ch_prev[i]); ch_prev[i] = NULL; } ch_prev_tried[i] = 0; }
	ch_n = kind == 3 ? 2 : kind == 1 ? 14 : pt_n + (pt_n > 0 ? 2 : 1);
	ch_sel = ch_current();
	if (ch_sel < 0 || ch_sel >= ch_n) ch_sel = 0;
	ch_theme_before = theme;
	ch_top = 0.0f;
	ch_open = 1;
}

/* The picture shown for choice i: a theme's preview, or the sky of a colour. */
static vita2d_texture *ch_picture(int i)
{
	if (ch_kind == 1) {
		int mi = i == 0 ? theme_now_month : i - 1;
		return month_sky_tex(mi);
	}
	if (i == 0) return month_sky_tex(theme_now_month);
	if (i < 0 || i > PT_MAX || i > pt_n) return NULL;                 /* Random has no preview */
	if (!ch_prev_tried[i]) {
		ch_prev_tried[i] = 1;
		ch_prev[i] = pt_peek(i - 1);
	}
	return ch_prev[i];
}

static void ch_apply(void)
{
	if (ch_kind == 2) {
		char key[72];
		cores_key(&retro_rec[ch_core_rec], ch_core_sys, key, sizeof(key));
		cores_set(key, ch_sel > 0 ? retro_core_list[ch_core_idx[ch_sel - 1]].core : NULL);
		return;
	}
	if (ch_kind == 3) {
		confirm_circle = ch_sel;
		config_save();
	} else if (ch_kind == 1) {
		theme = ch_sel;
		config_save();
	} else {
		pt_random = pt_n > 0 && ch_sel == pt_n + 1;
		if (ch_sel == 0) pt_unload(); else if (pt_random) pt_pick_random(); else pt_load(ch_sel - 1);
		pt_save_selection();
	}
	theme_item_update();                        /* the Settings rows show the new Color / Custom Theme name */
}

static void draw_chooser(float t, const Palette *pal)
{
	if (t <= 0.01f) return;
	float e = ease_out(t);
	int a = (int)(255 * e);
	/* the picture: large, left of the list */
	vita2d_texture *pic = ch_kind >= 2 ? NULL : ch_picture(ch_sel);
	const float pw = 600.0f, ph = 340.0f, pxl = 30.0f - (1.0f - e) * 80.0f, pyt = 102.0f;
	if (ch_kind != 3) vita2d_draw_rectangle(pxl + 4, pyt + 5, pw, ph, RGBA8(0, 0, 0, a * 28 / 100));      /* the button list has no picture */
	if (pic) {
		vita2d_draw_texture_tint_scale(pic, pxl, pyt, pw / (float)vita2d_texture_get_width(pic), ph / (float)vita2d_texture_get_height(pic), RGBA8(255, 255, 255, a));
		if (ch_kind == 1) vita2d_draw_rectangle(pxl, pyt, pw, ph, bga(WHITE((int)(a * SKY_VEIL))));
	} else if (ch_kind == 2) {                                         /* what the core is being chosen for */
		const RetroRec *r = &retro_rec[ch_core_rec];
		vita2d_draw_rectangle(pxl, pyt, pw, ph, RGBA8(0, 0, 0, a * 35 / 100));
		ptext_vc_fit(pxl + 30, pyt + ph / 2 - 22, WHITE(a), 30, ch_core_sys ? retro_sys[r->sys].label : r->title, pw - 60);
		ptext_vc_fit(pxl + 30, pyt + ph / 2 + 22, WHITE(a * 7 / 10), 24, ch_core_sys ? T("All games of this system") : retro_sys[r->sys].label, pw - 60);
	} else if (ch_kind != 3) {
		vita2d_draw_rectangle(pxl, pyt, pw, ph, RGBA8(0, 0, 0, a * 35 / 100));
		ptext_vc(pxl + pw / 2 - ptext_width(26, T("No preview")) / 2.0f, pyt + ph / 2, WHITE(a * 7 / 10), 26, T("No preview"));
	}
	/* the list on the right */
	float px = 660.0f + (1.0f - e) * 300.0f;
	draw_side_panel(px, a, pal);
	ptext_vc_fit(px + 14, 36, WHITE(a), 30, ch_kind == 3 ? T("Confirm Button") : ch_kind == 2 ? T("Core") : (ch_kind == 1 ? T("Color") : T("Custom Theme (beta)")), SCREEN_W - px - 28);
	vita2d_draw_rectangle(px + 10, 64, SCREEN_W - px - 20, 2, WHITE(a * 35 / 100));
	const float row = 40.0f, y0 = 100.0f;
	int visible = 9;
	if (ch_sel < ch_top) ch_top = (float)ch_sel;
	if (ch_sel > ch_top + visible - 1) ch_top = (float)(ch_sel - visible + 1);
	for (int i = 0; i < ch_n; i++) {
		float y = y0 + (i - ch_top) * row;
		if (y < y0 - 20.0f || y > y0 + visible * row - 10.0f) continue;
		char nm[48];
		ch_name(i, nm, sizeof(nm));
		int sel = i == ch_sel;
		if (sel) vita2d_draw_rectangle(px + 3, y - 19, SCREEN_W - px - 3, 38, RGBA8(255, 255, 255, a * 20 / 100));
		ptext_vc_fit(px + 26, y, WHITE(sel ? a : a * 78 / 100), 26, nm, SCREEN_W - px - 56);
		if (i == ch_current()) glyph_triangle(px + 13, y, 5, a);              /* the one in use */
		if (ch_kind == 3) {                                                   /* the button itself, whichever of the two confirms now */
			if (i) glyph_circle_shape(SCREEN_W - 40, y, 9, a); else glyph_cross_shape(SCREEN_W - 40, y, 9, a);
		}
	}
	if (ch_top > 0.5f) ptext_vc(px + 14, y0 - 30, WHITE(a * 6 / 10), 20, "...");
	if (ch_top + visible < ch_n) ptext_vc(px + 14, y0 + visible * row - 14, WHITE(a * 6 / 10), 20, "...");
	glyph_cross(px + 24, 506, 8, a);
	ptext_vc(px + 40, 506, BTN_LABEL(a), 22, T("Select"));
	glyph_ring(px + 150, 506, 8, a);
	ptext_vc(px + 166, 506, BTN_LABEL(a), 22, T("Back"));
}
