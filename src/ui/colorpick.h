#pragma once

/* ---- Custom colour: the "Custom" entry of Theme Settings > Color. Red, green and blue bars, or a typed hex code; the background follows live. ---- */

/* where the panel's parts are (the touch screen uses the same numbers) */
#define CE_PX    560.0f
#define CE_BX    (CE_PX + 54.0f)       /* a bar's left end */
#define CE_BW    270.0f
#define CE_ROW_Y 130.0f                /* the first bar's middle; the others follow every CE_ROW_H */
#define CE_ROW_H 60.0f

static int ce_open, ce_sel;
static float ce_t;
static unsigned int ce_rgb_before;
static int ce_theme_before;

static void ce_start(int theme_before)
{
	ce_rgb_before = custom_rgb;
	ce_theme_before = theme_before;
	theme = THEME_CUSTOM;
	ce_sel = 0;
	ce_open = 1;
}

static void ce_close(int keep)
{
	if (keep) config_save();
	else { custom_rgb = ce_rgb_before; theme = ce_theme_before; }
	ce_open = 0;
	theme_item_update();
}

static void ce_add(int channel, int d)
{
	int shift = 16 - 8 * channel;
	int v = (int)((custom_rgb >> shift) & 255) + d;
	if (v < 0) v = 0;
	if (v > 255) v = 255;
	custom_rgb = (custom_rgb & ~(255u << shift)) | ((unsigned)v << shift);
}

/* "#1E90FF", "1E90FF", "19F" or "30,144,255" */
static int ce_parse(const char *s)
{
	int r, g, b;
	if (strchr(s, ',')) {
		if (sscanf(s, "%d , %d , %d", &r, &g, &b) != 3 || r < 0 || r > 255 || g < 0 || g > 255 || b < 0 || b > 255) return 0;
		custom_rgb = (unsigned)(r << 16 | g << 8 | b);
		return 1;
	}
	while (*s == ' ' || *s == '#') s++;
	size_t n = strspn(s, "0123456789abcdefABCDEF");
	if ((n != 6 && n != 3) || (s[n] && s[n] != ' ')) return 0;
	char h[8];
	snprintf(h, sizeof(h), "%.*s", (int)n, s);
	unsigned v = (unsigned)strtoul(h, NULL, 16);
	if (n == 3) v = ((v >> 8) & 15) * 0x110000u + ((v >> 4) & 15) * 0x1100u + (v & 15) * 0x11u;
	custom_rgb = v;
	return 1;
}

static void draw_colorpick(float t, const Palette *pal)
{
	if (t <= 0.01f) return;
	float e = ease_out(t);
	int a = (int)(255 * e);
	float px = CE_PX + (1.0f - e) * 400.0f;
	draw_side_panel(px, a, pal);
	ptext_vc_fit(px + 14, 36, WHITE(a), 30, T("Custom color"), SCREEN_W - px - 28);
	vita2d_draw_rectangle(px + 10, 64, SCREEN_W - px - 20, 2, WHITE(a * 35 / 100));
	static const char *const letter[3] = { "R", "G", "B" };
	const float bx = px + (CE_BX - CE_PX), bw = CE_BW;
	for (int i = 0; i < 3; i++) {
		float y = CE_ROW_Y + i * CE_ROW_H;
		int v = (int)((custom_rgb >> (16 - 8 * i)) & 255), sel = i == ce_sel;
		if (sel) vita2d_draw_rectangle(px + 3, y - 24, SCREEN_W - px - 3, 48, RGBA8(255, 255, 255, a * 20 / 100));
		ptext_vc(px + 22, y, WHITE(a), 26, letter[i]);
		vita2d_draw_rectangle(bx, y - 5, bw, 10, RGBA8(0, 0, 0, a * 45 / 100));
		vita2d_draw_rectangle(bx, y - 5, bw * v / 255.0f, 10, RGBA8(i == 0 ? 235 : 90, i == 1 ? 215 : 90, i == 2 ? 255 : 90, a));
		vita2d_draw_rectangle(bx + bw * v / 255.0f - 2, y - 12, 4, 24, WHITE(a));
		char num[8];
		snprintf(num, sizeof(num), "%d", v);
		ptext_vc(bx + bw + 16, y, WHITE(a), 24, num);
	}
	char hex[16];
	snprintf(hex, sizeof(hex), "#%06X", custom_rgb & 0xFFFFFFu);
	vita2d_draw_rectangle(px + 22, 306, 70, 44, RGBA8((custom_rgb >> 16) & 255, (custom_rgb >> 8) & 255, custom_rgb & 255, a));
	ptext_vc(px + 108, 328, WHITE(a), 30, hex);
	glyph_square(px + 30, 466, 8, a);
	ptext_vc(px + 46, 466, BTN_LABEL(a), 22, T("Enter hex code"));
	glyph_cross(px + 30, 506, 8, a);
	ptext_vc(px + 46, 506, BTN_LABEL(a), 22, T("Select"));
	glyph_ring(px + 190, 506, 8, a);
	ptext_vc(px + 206, 506, BTN_LABEL(a), 22, T("Back"));
}
