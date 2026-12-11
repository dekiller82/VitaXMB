#pragma once

/* ---- PSP button glyphs: a theme's own pictures (system_plugin_fg.rco), else drawn from primitives (the font has none) ---- */
static int glyph_tex(const char *label, float cx, float cy, float r, int a)
{
	vita2d_texture *t = res_theme("system_plugin_fg", label);
	if (!t) return 0;
	float w = (float)vita2d_texture_get_width(t), h = (float)vita2d_texture_get_height(t), s = (2.0f * r + 2.0f) / (w > h ? w : h);
	char sl[40];
	snprintf(sl, sizeof(sl), "%s_shadow", label);                      /* tex_cross_shadow ...: centred, two pixels down and right */
	vita2d_texture *sh = res_theme("system_plugin_fg", sl);
	if (sh) vita2d_draw_texture_tint_scale(sh, cx + 2.0f * s - vita2d_texture_get_width(sh) * s / 2.0f, cy + 2.0f * s - vita2d_texture_get_height(sh) * s / 2.0f, s, s, WHITE(a));
	vita2d_draw_texture_tint_scale(t, cx - w * s / 2.0f, cy - h * s / 2.0f, s, s, BTN_ICON(a));
	return 1;
}

/* The callers draw "cross" for confirm and "ring" for back; with Circle as confirm the two pictures change places. */
static void glyph_circle_shape(float cx, float cy, float r, int a)
{
	if (glyph_tex("tex_circle", cx, cy, r, a)) return;
	for (int i = 0; i < 40; i++) {
		float ang = i * (6.2831853f / 40);
		vita2d_draw_fill_circle(cx + cosf(ang) * r, cy + sinf(ang) * r, 1.7f, WHITE(a));
	}
}
static void glyph_cross_shape(float cx, float cy, float r, int a)
{
	if (glyph_tex("tex_cross", cx, cy, r, a)) return;
	for (int k = -1; k <= 1; k++) {
		vita2d_draw_line(cx - r, cy - r + k, cx + r, cy + r + k, WHITE(a));
		vita2d_draw_line(cx - r, cy + r + k, cx + r, cy - r + k, WHITE(a));
	}
}
static void glyph_ring(float cx, float cy, float r, int a) { if (confirm_circle) glyph_cross_shape(cx, cy, r, a); else glyph_circle_shape(cx, cy, r, a); }
static void glyph_cross(float cx, float cy, float r, int a) { if (confirm_circle) glyph_circle_shape(cx, cy, r, a); else glyph_cross_shape(cx, cy, r, a); }

/* A hint that names the buttons ("Cross", the two symbols) with confirm and back exchanged when Circle confirms. */
static const char *btn_text(const char *s, char *out, size_t n)
{
	if (!confirm_circle) return s;
	size_t o = 0;
	while (*s && o + 8 < n) {
		const char *r = NULL;
		size_t l = 0;
		if (!strncmp(s, "\xE2\x9C\x95", 3)) { r = "\xE2\x97\x8B"; l = 3; }
		else if (!strncmp(s, "\xE2\x97\x8B", 3)) { r = "\xE2\x9C\x95"; l = 3; }
		else if (!strncmp(s, "Cross", 5)) { r = "Circle"; l = 5; }
		if (r) { o += (size_t)snprintf(out + o, n - o, "%s", r); s += l; }
		else out[o++] = *s++;
	}
	out[o] = 0;
	return out;
}
static void glyph_triangle(float cx, float cy, float r, int a)
{
	if (glyph_tex("tex_triangle", cx, cy, r, a)) return;
	float x0 = cx - r, x1 = cx + r, x2 = cx, y0 = cy + r * 0.8f, y2 = cy - r;
	for (int k = 0; k < 2; k++) {
		vita2d_draw_line(x0, y0 + k, x1, y0 + k, WHITE(a));
		vita2d_draw_line(x0, y0 + k, x2, y2 + k, WHITE(a));
		vita2d_draw_line(x1, y0 + k, x2, y2 + k, WHITE(a));
	}
}
static void glyph_square(float cx, float cy, float r, int a)
{
	if (glyph_tex("tex_square", cx, cy, r, a)) return;
	for (int k = 0; k < 2; k++) {
		vita2d_draw_rectangle(cx - r, cy - r + k, 2 * r, 1.0f, WHITE(a));
		vita2d_draw_rectangle(cx - r, cy + r - k, 2 * r, 1.0f, WHITE(a));
		vita2d_draw_rectangle(cx - r + k, cy - r, 1.0f, 2 * r, WHITE(a));
		vita2d_draw_rectangle(cx + r - k, cy - r, 1.0f, 2 * r, WHITE(a));
	}
}
static void glyph_arrow_left(float cx, float cy, float h, int a)
{
	vita2d_texture *t = res_theme("system_plugin", "tex_arrow_left");          /* a theme's own arrow */
	if (t) {
		float s = h / (float)vita2d_texture_get_height(t);
		vita2d_texture *sh = res_theme("system_plugin", "tex_arrow_left_shadow");
		if (sh) vita2d_draw_texture_tint_scale(sh, cx + 2.0f * s - vita2d_texture_get_width(sh) * s / 2.0f, cy + 2.0f * s - vita2d_texture_get_height(sh) * s / 2.0f, s, s, WHITE(a));
		vita2d_draw_texture_tint_scale(t, cx - vita2d_texture_get_width(t) * s / 2.0f, cy - h / 2.0f, s, s, WHITE(a));
		return;
	}
	for (int i = 0; i < (int)h; i++) {
		float half = (i < h / 2 ? i : h - i);
		vita2d_draw_rectangle(cx - half * 0.7f, cy - h / 2 + i, half * 0.7f + 1, 1.0f, WHITE(a));
	}
}
