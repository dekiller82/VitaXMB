#pragma once

/* ---- Options panel (triangle) ---- */
enum { OPT_START, OPT_INFO, OPT_REFRESH, OPT_NEWFOLDER, OPT_SELECT, OPT_RENAME, OPT_DELFOLDER, OPT_REMOVE, OPT_MOVE, OPT_MOVEFOLDER, OPT_ORGANIZE, OPT_TROPHIES, OPT_COLUMNS, OPT_ICON, OPT_UNINSTALL, OPT_RENAMEAPP, OPT_CORE, OPT_SYSCORE, OPT_SEARCH };
static const char *opt_names[19] = { "Start", "Information", "Refresh List", "New Folder", "Select Games",
                                     "Rename Folder", "Delete Folder", "Remove from Folder", "Move to...", "Move Folder to...", "Organize Apps", "Trophies", "Arrange Columns", "Change Icon", "Uninstall", "Rename", "Core for This Game", "Core for This System", "Search Games" };
#define OPT_MAX 18

/* a column that holds apps and folders (everything on the bar but Settings and Game, whose lists are Memory Stick) */
static int is_host_col(int m) { return m < CAT_COUNT && m != CAT_SETTINGS && m != CAT_GAME; }

/* The Options of a row: fills ids and returns how many. *folder is the folder they act on (-1 none), *newcol the column a new folder goes in. */
static int options_for(int m, const Item *it, int *ids, int *folder, int *newcol)
{
	int n = 0;
	char cid[16];
	int app = it->kind == KIND_APP, troph = app && trophy_commid_for_app(it->id, cid, sizeof(cid));
	*folder = -1;
	*newcol = m == M_FOLDER || m == M_VCOL ? open_col : (is_host_col(m) ? m : CAT_GAME);
	if (it->kind == KIND_FOLDER && it->submenu == M_FOLDER) {                 /* a user folder */
		*folder = it->value_id;
		*newcol = folder_col[it->value_id];
		ids[n++] = OPT_SELECT; ids[n++] = OPT_RENAME; ids[n++] = OPT_ICON; ids[n++] = OPT_MOVEFOLDER; ids[n++] = OPT_DELFOLDER; ids[n++] = OPT_NEWFOLDER;
	} else if (m == CAT_GAME && it->kind == KIND_FOLDER) {                     /* the Memory Stick row of the Game column: where a folder under Game is made */
		ids[n++] = OPT_NEWFOLDER; ids[n++] = OPT_ORGANIZE; ids[n++] = OPT_COLUMNS; ids[n++] = OPT_REFRESH;
	} else if (m == CAT_GAME) {                                                /* the last played game under Memory Stick */
		ids[n++] = OPT_START; ids[n++] = OPT_INFO;
		if (troph) ids[n++] = OPT_TROPHIES;
		ids[n++] = OPT_MOVE; ids[n++] = OPT_RENAMEAPP;
	} else if (m == M_MEMCARD) {
		ids[n++] = OPT_START; ids[n++] = OPT_INFO;
		if (troph) ids[n++] = OPT_TROPHIES;
		ids[n++] = OPT_MOVE; ids[n++] = OPT_RENAMEAPP; if (app_can_uninstall(it)) ids[n++] = OPT_UNINSTALL; ids[n++] = OPT_NEWFOLDER; ids[n++] = OPT_ORGANIZE; ids[n++] = OPT_COLUMNS; ids[n++] = OPT_REFRESH;
	} else if (m == M_VCOL) {                                                  /* a column the theme has no panel for, shown as a folder */
		if (app) {
			ids[n++] = OPT_START; ids[n++] = OPT_INFO;
			if (troph) ids[n++] = OPT_TROPHIES;
			ids[n++] = OPT_MOVE; ids[n++] = OPT_RENAMEAPP; if (app_can_uninstall(it)) ids[n++] = OPT_UNINSTALL;
		}
		ids[n++] = OPT_NEWFOLDER; ids[n++] = OPT_ORGANIZE;
	} else if (m == M_FOLDER) {
		*folder = open_folder;
		if (app) {
			ids[n++] = OPT_START; ids[n++] = OPT_INFO;
			if (troph) ids[n++] = OPT_TROPHIES;
			ids[n++] = OPT_MOVE; ids[n++] = OPT_RENAMEAPP; ids[n++] = OPT_REMOVE; if (app_can_uninstall(it)) ids[n++] = OPT_UNINSTALL;
		}
		ids[n++] = OPT_SELECT; ids[n++] = OPT_RENAME; ids[n++] = OPT_ICON; ids[n++] = OPT_MOVEFOLDER; ids[n++] = OPT_DELFOLDER;
	} else if (m == M_SEARCH) {                                                /* a search result, wherever the app lives */
		if (app) {
			ids[n++] = OPT_START; ids[n++] = OPT_INFO;
			if (troph) ids[n++] = OPT_TROPHIES;
			ids[n++] = OPT_MOVE; ids[n++] = OPT_RENAMEAPP; if (app_can_uninstall(it)) ids[n++] = OPT_UNINSTALL;
		}
	} else if (is_host_col(m)) {
		if (app) {
			ids[n++] = OPT_START; ids[n++] = OPT_INFO;
			if (troph) ids[n++] = OPT_TROPHIES;
			ids[n++] = OPT_MOVE; ids[n++] = OPT_RENAMEAPP; if (app_can_uninstall(it)) ids[n++] = OPT_UNINSTALL;
		}
		ids[n++] = OPT_NEWFOLDER; ids[n++] = OPT_ORGANIZE; ids[n++] = OPT_COLUMNS;
	} else {
		ids[n++] = OPT_INFO; ids[n++] = OPT_REFRESH;
	}
	if (app && it->rix > 0 && n + 2 <= OPT_MAX) {                              /* a retro game: its core, after Start and Information */
		int at = 0;
		while (at < n && (ids[at] == OPT_START || ids[at] == OPT_INFO)) at++;
		memmove(ids + at + 2, ids + at, (size_t)(n - at) * sizeof(ids[0]));
		ids[at] = OPT_CORE; ids[at + 1] = OPT_SYSCORE;
		n += 2;
	}
	if (n < OPT_MAX && m != M_SAVES && (app || is_game_folder(m) || (m < CAT_COUNT && (m == CAT_GAME || m >= CAT_EMU)))) {      /* Search Games: after what is about the app itself; last on a folder (its first entries are its own) */
		int at = 0;
		while (at < n && (ids[at] == OPT_START || ids[at] == OPT_INFO || ids[at] == OPT_TROPHIES || ids[at] == OPT_CORE || ids[at] == OPT_SYSCORE)) at++;
		if (*folder >= 0 && !app) at = n;
		memmove(ids + at + 1, ids + at, (size_t)(n - at) * sizeof(ids[0]));
		ids[at] = OPT_SEARCH;
		n++;
	}
	return n;
}

/* The panel at the right edge (Options, and the chooser): a theme's own picture when it has one (system_plugin.rco: tex_optionmenu_base,
 * a one-pixel row stretched over the panel), else the sky colours darkened. */
static void draw_side_panel(float px, int a, const Palette *pal)
{
	vita2d_texture *base = res_theme("system_plugin", "tex_optionmenu_base");
	if (base) {
		vita2d_draw_texture_tint_scale(base, px, 0, (SCREEN_W - px) / (float)vita2d_texture_get_width(base), SCREEN_H / (float)vita2d_texture_get_height(base), WHITE(a));
		return;
	}
	unsigned int ct = RGBA8(pal->sky_top[0] * 7 / 10, pal->sky_top[1] * 6 / 10, pal->sky_top[2] * 4 / 10, a * 90 / 100);
	unsigned int cb = RGBA8(pal->sky_top[0] * 5 / 10, pal->sky_top[1] * 4 / 10, pal->sky_top[2] * 3 / 10, a * 92 / 100);
	vita2d_color_vertex *v = vita2d_pool_memalign(4 * sizeof(*v), sizeof(*v));
	if (v) {
		v[0] = (vita2d_color_vertex){ px, 0, 0.5f, ct };
		v[1] = (vita2d_color_vertex){ SCREEN_W, 0, 0.5f, ct };
		v[2] = (vita2d_color_vertex){ px, SCREEN_H, 0.5f, cb };
		v[3] = (vita2d_color_vertex){ SCREEN_W, SCREEN_H, 0.5f, cb };
		vita2d_draw_array(SCE_GXM_PRIMITIVE_TRIANGLE_STRIP, v, 4);
	}
	vita2d_draw_rectangle(px, 0, 2, SCREEN_H, RGBA8(255, 255, 255, a * 30 / 100));
}

static void draw_options_panel(float t, const int *ids, int n, int sel, const Palette *pal, int ctx)
{
	if (t <= 0.01f) return;
	float e = ease_out(t);
	float px = clampf(640.0f + pt_opt[ctx].dx, 480.0f, 760.0f) + (1.0f - e) * 330.0f;
	int a = (int)(255 * e);
	if (!pt_opt_hidden[ctx]) draw_side_panel(px, a, pal);
	const float os = pt_opt[ctx].scale > 0.1f ? pt_opt[ctx].scale : 1.0f, row = 40.0f * os, fs = 28.0f * os * pt_opt_k;
	float y0 = fminf(353.0f + pt_opt[ctx].dy - (n - 1) * row / 2.0f, 524.0f - (n - 1) * row);
	for (int i = 0; i < n; i++) {
		float y = y0 + i * row;
		if (i == sel) vita2d_draw_rectangle(px + 3, y - row / 2 + 1, SCREEN_W - px - 3, row - 2, RGBA8(255, 255, 255, a * 20 / 100));
		ptext_vc(px + 11, y, WHITE(i == sel ? a : a * 78 / 100), ptext_width(fs, T(opt_names[ids[i]])) > SCREEN_W - px - 22 ? fs * 0.86f : fs, T(opt_names[ids[i]]));
		if (ids[i] == OPT_START && i == sel) {
			float bx = px + 11 + ptext_width((unsigned)fs, T("Start")) + 12;
			vita2d_draw_rectangle(bx, y - 11, 66, 22, RGBA8(0, 0, 0, a * 55 / 100));
			ptext_vc(bx + 6, y, WHITE(a), 17, "START");
		}
	}
}
