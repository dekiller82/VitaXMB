/*
 * VitaXMB - a PSP-style XMB launcher for the PS Vita.
 * Scans ux0:app for installed games/homebrew and launches them.
 *
 * The program is one translation unit built from the modules below, included in dependency order:
 *   core/    data, config, scanning, items, folders, settings, menus, icons
 *   media/   sound effects, music player, video and music scanning
 *   render/  textures, text, background, the wave and the sky
 *   theme/   PSP themes (.ctf/.ptf), the RCO engine, the boot animation
 *   ui/      layout, lists, dialogs, panels, pickers, keyboard
 */
#include "core/common.h"
#include "render/xform.h"
#include "theme/paf.h"
#include "core/lang.h"
#include "core/data.h"
#include "core/assets.h"
#include "media/sound.h"
#include "core/config.h"
#include "core/sfo.h"
#include "render/texture.h"
#include "render/sky_tex.h"
#include "render/wave_stock.h"
#include "render/wave.h"
#include "theme/psptheme.h"
#include "theme/rco.h"
#include "theme/resources.h"
#include "theme/bgscene.h"
#include "theme/themesound.h"
#include "theme/menuscale.h"
#include "theme/boot.h"
#include "core/pngload.h"
#include "core/items.h"
#include "core/vitashell.h"
#include "core/appinfo.h"
#include "core/artwork.h"
#include "core/folders.h"
#include "core/prefetch.h"
#include "core/lastplayed.h"
#include "core/appdb.h"
#include "core/trophy.h"
#include "core/pspimg.h"
#include "core/pspgames.h"
#include "core/psm.h"
#include "core/retro.h"
#include "core/renames.h"
#include "core/sortwiz.h"
#include "core/scan.h"
#include "core/nolivearea.h"
#include "core/snap.h"
#include "core/settings.h"
#include "core/updater.h"
#include "core/uninstall.h"
#include "media/media_scan.h"
#include "core/menus.h"
#include "core/icons.h"
#include "render/draw.h"
#include "render/text.h"
#include "render/swave.h"
#include "render/background.h"
#include "ui/layout.h"
#include "ui/sublist.h"
#include "ui/glyphs.h"
#include "ui/info.h"
#include "ui/updatepage.h"
#include "ui/dialog.h"
#include "ui/options.h"
#include "ui/chooser.h"
#include "ui/colorpick.h"
#include "ui/picker.h"
#include "ui/sortui.h"
#include "ui/trophypage.h"
#include "ui/mover.h"
#include "ui/arrange.h"
#include "ui/iconpick.h"
#include "ui/touch.h"
#include "media/music.h"
#include "media/video.h"
#include "media/avp.h"
#include "media/gameboot.h"
#include "media/pspmedia.h"
#include <psp2/shellutil.h>
#include "ui/videoui.h"
#include "core/remote.h"
#include "ui/ime.h"

/* frame-section timing for the debug build's slow-frame trace; nothing in a release build */
#define PNOW() sceKernelGetProcessTimeWide()      /* always on (15/12): a frame over 150 ms logs where its time went */
static uint64_t pm_us, col_us;                              /* this frame's pm_tick time */

/* What the first screen does not show is read after the first frame, one job per frame, on the main thread (the lists are only ever touched there):
 * the saved data, then the music and the videos. A menu is empty for those few frames, long before anyone can open it. */
static int late_stage;
/* The game boot movie (file read, decoder, picture) is opened on a helper thread a couple of seconds after the first frame, so that pressing Start Game
 * does not open it then (that was a visible stall at the very moment of the press). */
static SceUID gb_pre_th = -1;
static int gb_pre_thread(SceSize args, void *argp) { (void)args; (void)argp; uint64_t t = sceKernelGetProcessTimeWide(); gb_open(); xlog("gbpre: launch movie pre-opened in %u ms (ok %d)\n", (unsigned)((sceKernelGetProcessTimeWide() - t) / 1000), gb_ok); return 0; }
static void gb_pre_wait(void)
{
	if (gb_pre_th < 0) return;
	sceKernelWaitThreadEnd(gb_pre_th, NULL, NULL);
	sceKernelDeleteThread(gb_pre_th);
	gb_pre_th = -1;
}
static void late_scan_tick(void)
{
	if (late_stage == 0) { late_stage = 1; return; }
	if (late_stage == 1) {
		late_stage = 2;
		scan_saves(); update_game_counts();
		menus[M_SAVES].pos = (float)menus[M_SAVES].sel;
	} else if (late_stage == 3) {
		late_stage = 4;
		snap_release();                                   /* the return picture is long gone from the screen */
		rescan_media();                                   /* scan_videos and scan_music_wrapper */
	} else if (late_stage < 3) late_stage++;
}

/* what start-up does once the settings and the theme are known and before the first frame; see the overlap with the opening animation in main() */
static void startup_rest(void)
{
	nla_on = nla_enabled();
	TL("nla_enabled");
	if (nla_on && nla_bundled()) { nla_refresh(); nla_keep_alone(); }   /* a VitaXMB update brings a new plugin file: copy it over, a restart follows */
	TL("nla bundled/refresh check");
	psp_autorun_restore();                                 /* Adrenaline's Autorun, switched on to start a PSP game, goes back */
	TL("psp_autorun_restore");
	build_menus();
	TL("build_menus");
	for (int mi = 0; mi < M_COUNT; mi++)
		for (int ji = 0; ji < menus[mi].count; ji++)
			if (menus[mi].items[ji].stock) glow_for(menus[mi].items[ji].stock);
	TL("glow_for loop");
	/* the status pictures are read from their RCO on first use (79 ms on the device): do it before the first frame */
	res_fg("tex_mute"); res_fg("tex_mute_shadow"); res_fg("tex_busy"); res_fg("tex_busy_shadow");
	res_hires("battery"); res_hires("battery_shadow"); res_hires("mute"); res_hires("mute_shadow"); res_hires("busy"); res_hires("busy_shadow");
	pre_release_start();
	TL("res_fg/res_hires status pictures");
}
static int startup_rest_thread(SceSize args, void *argp) { (void)args; (void)argp; startup_rest(); return 0; }

/* Cold start (15/12): the opening animation needs neither the icons nor the menus, so it starts as soon as the theme is known. The icons are
 * turned into textures (main thread only) on the first animation frame after their decoding threads are done, and only then does the helper
 * thread start the rest (build_menus uses the icons). */
static int icons_loaded;
static SceUID rest_th = -1;
static void icons_now(void) { if (icons_loaded) return; pre_join(&pre_th_b); load_icons(); icons_loaded = 1; TL("load_icons"); }
static void rest_start(void)
{
	nla_write(CONFIG_DIR "/bootpar.run", "1", 1);
	rest_th = sceKernelCreateThread("xmb_rest", startup_rest_thread, 0x10000110, 0x40000, 0, 0, NULL);
	if (rest_th >= 0 && sceKernelStartThread(rest_th, 0, NULL) < 0) { sceKernelDeleteThread(rest_th); rest_th = -1; }
	if (rest_th < 0) sceIoRemove(CONFIG_DIR "/bootpar.run");
	TL("rest thread started (during the animation)");
}
static int rest_tried;
static void boot_tick_fn(void)
{
	if (rest_tried || pre_b_left > 0) return;
	icons_now();
	rest_tried = 1;
	rest_start();
}

int main(void)
{
	clocks_boost();
	const int cold = console_first_run();                     /* the console was just switched on: the opening jingle and animation play; any other start lands straight in the menu */
	if (!cold) snap_early();                                  /* the menu's picture from the last game start goes on the screen at once */
	TL("---- main() entry (= time before main)");
	pre_start();                                              /* the files of the first screen are read and decoded on helper threads from now on */
	vita2d_init();
	snap_show();                                              /* (in case the graphics start-up touched the display) */
	TL("vita2d_init");
#ifdef VITAXMB_DEBUG
	{ SceIoStat pst; prof_mode = sceIoGetstat(CONFIG_DIR "/prof", &pst) >= 0; }      /* measuring: no helper thread, no file access until frame 3900 */
	if (prof_mode) remote_poll(); else
	{ SceUID dbt = sceKernelCreateThread("xmb_dbg", dbg_thread, 0x10000110, 0x10000, 0, 0, NULL); if (dbt >= 0) sceKernelStartThread(dbt, 0, NULL); }
#endif
#ifndef VITAXMB_DEBUG
	{   /* remote screenshot (15/12, testing over Wi-Fi): ux0:data/VitaXMB/shot.req, checked twice a second by a thread; the frame loop saves
	     * the next frame as ux0:data/VitaXMB/<name in the file, else "shot">.png. Nothing else of the debug remote is in a normal build. */
		SceUID sth = sceKernelCreateThread("xmb_shotreq", shot_req_thread, 0x10000110, 0x2000, 0, 0, NULL);
		if (sth >= 0 && sceKernelStartThread(sth, 0, NULL) < 0) sceKernelDeleteThread(sth);
	}
#endif
	sceShellUtilInitEvents(0);
	sceShellUtilLock(SCE_SHELL_UTIL_LOCK_TYPE_PS_BTN);        /* the PS button does nothing here, like the XMB: it no longer drops to LiveArea (a long press still opens the quick menu; the lock ends with the process) */
	wave_set_model(NULL, 0);
	vita2d_set_clear_color(RGBA8(0, 0, 0, 255));
	TL("shell/wave init");
	text_init("app0:assets/font.otf");
	TL("text_init");
	pt_font = pt_stock_font = stock_clock_font();            /* the PSP's own font for all Latin text */
	TL("stock_clock_font");
	if (!cold) icons_now();                                   /* a cold start may load them during the opening animation (below) */
	pre_wait_sounds(cold);
	TL("sound_load_all");
	sys_poll_once();                                          /* the first frame has real values; a thread keeps them current */
	{ SceUID sth = sceKernelCreateThread("xmb_sys", sys_thread, 0x10000110, 0x10000, 0, 0, NULL); if (sth >= 0) sceKernelStartThread(sth, 0, NULL); }
	SceUID athread = sceKernelCreateThread("xmb_audio", audio_thread, 0x10000100, 0x10000, 0, 0, NULL);
	if (athread >= 0) sceKernelStartThread(athread, 0, NULL);
	TL("sys_poll_once + sys/audio threads");

	menus_init();
	TL("menus_init");
	ensure_dirs();
	config_load();
	TL("ensure_dirs + config_load");
	lang_apply();
	TL("lang_apply");
	pt_init();
	TL("pt_init");
	/* On the console's first start the opening animation plays while the rest is loaded by a helper thread (the animation is what the user waits
	 * for anyway); the thread is the only one that touches the menus and the pictures until it is joined. A marker file guards against a crash in
	 * that overlap: if the last start died with it present, the overlap stays off (delete ux0:data/VitaXMB/bootpar.off to try again). */
	int early_boot = 0;
	{
		SceIoStat bst;
		FILE *nb = fopen(CONFIG_DIR "/noboot", "rb");      /* an empty file called noboot turns the start-up animation off */
		if (nb) fclose(nb);
		if (sceIoGetstat(CONFIG_DIR "/bootpar.run", &bst) >= 0) { nla_write(CONFIG_DIR "/bootpar.off", "1", 1); sceIoRemove(CONFIG_DIR "/bootpar.run"); }
		early_boot = !nb && startup_anim && cold && sceIoGetstat(CONFIG_DIR "/bootpar.off", &bst) < 0;
	}
	int adn_wait = 0;
	if (cold && !early_boot) { SceIoStat ast; if (sceIoGetstat("ux0:data/kfreeze/adn", &ast) >= 0) { boot_played = 1; adn_wait = sceIoGetstat("ux0:data/kfreeze/pending", &ast) >= 0; xlog("adn: boot animation on screen, wave waits %d\n", adn_wait); } }   /* 18/12: kfreeze played the boot animation, which ends on this very background: no fade from black */
	if (early_boot) boot_tick = boot_tick_fn;               /* icons and the rest start from inside the animation */
	else { icons_now(); startup_rest(); rest_tried = 1; }
	if (cold && !adn_wait) sound_play(SND_OPENING);         /* the jingle starts with the animation (after the kfreeze boot animation: when the menu shows, below) */
	TL("sound_play opening");
	if (early_boot) {
		SceDateTime bdt;
		sceRtcGetCurrentClockLocalTime(&bdt);
		boot_month = theme ? theme - 1 : (bdt.month >= 1 && bdt.month <= 12 ? bdt.month - 1 : 0);
		Palette bp = get_palette(boot_month);
		boot_play(boot_month == MONTH_CUSTOM ? calendar_month() : boot_month, boot_backdrop, bp.wave_top, NULL);
		boot_tick = NULL;
		TL("opening animation done");
		rest_tried = 1;
		icons_now();
		if (rest_th < 0) startup_rest();                       /* skipped early, the animation could not play, or no helper thread: done here */
	}
	if (rest_th >= 0) {
		sceKernelWaitThreadEnd(rest_th, NULL, NULL);
		sceKernelDeleteThread(rest_th);
		sceIoRemove(CONFIG_DIR "/bootpar.run");
		TL("start-up work joined");
	}

	int cat = CAT_GAME;
	int cur = cat;                      /* menu currently shown */
	int stack[MAX_DEPTH], depth = 0;    /* parents when inside a folder */
	float cat_pos = (float)cat_slot(cat);
	float cat_ms = 200.0f;                         /* duration of the current category move, from the theme */

	/* column transition: new list slides in from slide_dir, old one slides out */
	int prev_menu = -1;
	float in_t = 1.0f, out_t = 1.0f;
	int folder_trans = 0;               /* 1: in/out animation is a folder open/close */
	float slide_dir = 1.0f;

	for (int i = 0; i < M_COUNT; i++) menus[i].pos = (float)menus[i].sel;

	SceCtrlData pad, prev;
	memset(&pad, 0, sizeof(pad));
	memset(&prev, 0, sizeof(prev));
	int hold_frames = 0;
	unsigned int hold_btn = 0;

	float t = boot_hand_abs ? (float)(sceKernelGetProcessTimeWide() - boot_hand_abs) / 1.0e6f : 0.0f;       /* after the opening animation the wave carries on in real time from where it began it */
	float folder_t = 0.0f;              /* 1 inside a game folder (wide icons) */
	float sub_t = 0.0f;                 /* 1 inside a Settings-style sub list */

	if (snap_pos_ok) {                  /* back from a game: the cursor is where it was (the picture shown meanwhile is of that state) */
		cat_refresh_hidden(snap_h.cat);
		if (cat_hidden[snap_h.cat]) cat_refresh_hidden(-1);
		else {
			cat = snap_h.cat; cat_now = cat; cur = cat; cat_pos = (float)cat_slot(cat);
			if (menus[cat].count) menus[cat].sel = snap_h.sel_cat < menus[cat].count ? snap_h.sel_cat : menus[cat].count - 1;
			menus[cat].pos = (float)menus[cat].sel;
			if (snap_h.depth == 1) {
				int cm = snap_h.cur, fok = 0;
				if (cm == M_MEMCARD) fok = 1;
				else if (cm == M_FOLDER && snap_h.open_folder >= 0 && snap_h.open_folder < MAX_FOLDERS && folder_name[snap_h.open_folder][0]) {
					open_folder = snap_h.open_folder; open_col = folder_col[open_folder];
					menus[M_FOLDER].sel = 0; fill_folder_menu(open_folder); fok = 1;
				} else if (cm == M_VCOL && snap_h.open_vcol >= 0) {
					open_vcol = snap_h.open_vcol; open_col = open_vcol;
					menus[M_VCOL].sel = 0; fill_vcol_menu(open_vcol); fok = 1;
				}
				if (fok) {
					stack[0] = cat; depth = 1; cur = cm;
					if (menus[cur].count) menus[cur].sel = snap_h.sel_cur < menus[cur].count ? snap_h.sel_cur : menus[cur].count - 1;
					menus[cur].pos = (float)menus[cur].sel;
					folder_t = 1.0f;
				}
			}
		}
	}
	float startup_t = startup_anim && cold ? 0.0f : 1.0f;
	const Item *launching = NULL;       /* set once Start Game has begun */
	float launch_fade = 0.0f;
	float launch_t = 0.0f;
	int launch_sent = 0;
	int snap_left = 12;                 /* frames left to take the picture the next return lands on (core/snap.h) */
	float launch_wait = 0.0f;

	/* overlays */
	int page_open = PAGE_NONE; float page_t = 0.0f;       /* System Information / game Information */
	int page_shown = PAGE_NONE;                           /* last page opened, kept while it fades out */
	int dlg_open = 0; float dlg_t = 0.0f;                 /* confirmation dialog */
	char dlg_l1[96] = "", dlg_l2[640] = "";
	int dlg_sel = 0, dlg_action = ACT_NONE, dlg_force = 0;      /* dlg_force: a single "Restart now" button, no cancel */
	const Item *dlg_item = NULL;
	int opt_open = 0; float opt_t = 0.0f;                 /* Options panel */
	int opt_ids[OPT_MAX], opt_n = 0, opt_sel = 0;
	char ren_id[16] = "";                                 /* the app the Rename keyboard is for */
	char un_id[16] = "";                                  /* the app the Uninstall dialog asks about */
	int opt_folder = -1;                                  /* the folder the options act on */
	int opt_col = CAT_GAME;                               /* the column a new folder goes in */
	const Item *opt_item = NULL;
	int opt_menu = 0;

	/* dwell background (PSP's "hold on a game" effect, using the app's pic0.png) */
	vita2d_texture *pic_tex = NULL;
	char pic_loaded[112] = "";
	float pic_alpha = 0.0f;
	const Item *dwell_item = NULL;
	float dwell_t = 0.0f;
	SceUID bgthread = sceKernelCreateThread("xmb_bg", bg_thread, 0x10000110, 0x40000, 0, 0, NULL);
	if (bgthread >= 0) sceKernelStartThread(bgthread, 0, NULL);
	SceUID decthread = sceKernelCreateThread("xmb_dec", dec_thread, 0x10000110, 0x40000, 0, 0, NULL);
	if (decthread >= 0) sceKernelStartThread(decthread, 0, NULL);
	TL("bg/dec threads started");
	int seen_dec_gen = 0;
	SceUID musicthread = sceKernelCreateThread("xmb_music", music_thread, 0x10000110, 0x40000, 0, 0, NULL);
	{ int sr = musicthread >= 0 ? sceKernelStartThread(musicthread, 0, NULL) : -1; trace("music thread create=%08x start=%08x\n", musicthread, sr); }
	TL("music thread started");
	vid_init();
	TL("vid_init");
	SceUID iconthread = sceKernelCreateThread("xmb_icons", icon_thread, 0x10000110, 0x40000, 0, 0, NULL);
	if (iconthread >= 0) sceKernelStartThread(iconthread, 0, NULL);
	TL("icon thread started");

	TL("startup animation block done");
	upd_read_result();
	TL("upd_read_result");
	if (!nla_asked && nla_bundled() && !nla_on) {      /* first start: offer the NoLiveArea plugin once */
		nla_asked = 1;
		config_save();
		snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Install the NoLiveArea plugin?"));
		snprintf(dlg_l2, sizeof(dlg_l2), "%s", T(NLA_ASK_TEXT));
		dlg_action = ACT_NLA_DO; dlg_item = NULL; dlg_sel = 1; dlg_open = 1;
	}
	if (nla_on && nla_restart_pending()) {              /* the plugin file was replaced by an update: the old build is still loaded */
		snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Restart required"));
		snprintf(dlg_l2, sizeof(dlg_l2), "%s", T(NLA_NEWS));
		dlg_action = ACT_REBOOT_DO; dlg_item = NULL; dlg_sel = 0; dlg_open = 1; dlg_force = 1;
	}
	if (!sort_asked && !dlg_open && sw_scan() > 0) {      /* the first start with columns: offer to sort what is installed, once */
		sort_asked = 1;
		config_save();
		snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Sort your apps into columns?"));
		snprintf(dlg_l2, sizeof(dlg_l2), "%s", T(SORT_ASK_TEXT));
		dlg_action = ACT_SORT_OPEN; dlg_item = NULL; dlg_sel = 0; dlg_open = 1;
	}
	TL("dialog checks done, entering frame loop");
	for (;;) {
		uint64_t prof_t0 = PNOW();
		cat_now = cat;
		/* ---------------- input ---------------- */
		prev = pad;
		sceCtrlPeekBufferPositive(0, &pad, 1);

		unsigned int btn = pad.buttons;
		if (pad.lx < 60)  btn |= SCE_CTRL_LEFT;
		if (pad.lx > 195) btn |= SCE_CTRL_RIGHT;
		if (pad.ly < 60)  btn |= SCE_CTRL_UP;
		if (pad.ly > 195) btn |= SCE_CTRL_DOWN;

		unsigned int pb = prev.buttons;
		if (prev.lx < 60)  pb |= SCE_CTRL_LEFT;
		if (prev.lx > 195) pb |= SCE_CTRL_RIGHT;
		if (prev.ly < 60)  pb |= SCE_CTRL_UP;
		if (prev.ly > 195) pb |= SCE_CTRL_DOWN;
		if (confirm_circle) {      /* the buttons as the player holds them -> what they do: Cross is "confirm" everywhere below (touch sends actions) */
			unsigned int both = SCE_CTRL_CROSS | SCE_CTRL_CIRCLE;
			if ((btn & both) == SCE_CTRL_CROSS || (btn & both) == SCE_CTRL_CIRCLE) btn ^= both;
			if ((pb & both) == SCE_CTRL_CROSS || (pb & both) == SCE_CTRL_CIRCLE) pb ^= both;
		}
		unsigned int pressed = btn & ~pb;

		/* auto-repeat on directions */
		unsigned int dirs = btn & (SCE_CTRL_LEFT | SCE_CTRL_RIGHT | SCE_CTRL_UP | SCE_CTRL_DOWN);
		if (dirs && dirs == hold_btn) {
			hold_frames++;
			if (hold_frames > 22 && (hold_frames % 5) == 0) pressed |= dirs;
		} else {
			hold_btn = dirs;
			hold_frames = 0;
		}
		avp_flush_frees();                                    /* the system player's frames are released here, never from its own thread */
		pressed |= remote_step();
		{	/* the touch screen: its taps and drags arrive as the same button presses */
			TouchCtx tc;
			memset(&tc, 0, sizeof(tc));
			if (launching || startup_t < 0.45f || ime_active) tc.mode = TM_NONE;
			else if (dlg_open) { tc.mode = TM_DLG; tc.dlg_sel = dlg_sel; }
			else if (ce_open) tc.mode = TM_COLOR;
			else if (ch_open) tc.mode = TM_CHOOSER;
			else if (ip_open) { tc.mode = TM_ICONS; tc.ip_sel = ip_sel; tc.ip_top = ip_top; }
			else if (ac_open) { tc.mode = TM_ARRANGE; tc.ac_sel = ac_sel; tc.ac_top = ac_top; }
			else if (sw_open) { tc.mode = TM_SORT; tc.sw_sel = sw_sel; tc.sw_top = sw_top; }
			else if (mv_open) { tc.mode = TM_MOVER; tc.mv_sel = mv_sel; tc.mv_top = mv_top; }
			else if (pk_open) { tc.mode = TM_PICKER; tc.pk_sel = pk_sel; tc.pk_top = pk_top; tc.pk_org = pk_mode == PK_ORGANIZE; }
			else if (page_open == PAGE_PLAYER) tc.mode = TM_PLAYER;
			else if (page_open == PAGE_VIDEO) tc.mode = TM_VIDEO;
			else if (page_open == PAGE_UPDATE) tc.mode = TM_PAGE_UPDATE;
			else if (page_open == PAGE_TROPHY) tc.mode = TM_TROPHY;
			else if (page_open != PAGE_NONE) tc.mode = TM_PAGE;
			else if (opt_open) {
				int octx = opt_menu == M_VIDEOS ? POPT_VIDEO : (opt_menu == M_TRACKS ? POPT_MUSIC : (opt_menu == M_SAVES ? POPT_ETC : POPT_GAME));
				for (int oi = 0; oi < opt_n; oi++) if (opt_ids[oi] == OPT_DELFOLDER) octx = POPT_FOLDER;
				float os = pt_opt[octx].scale > 0.1f ? pt_opt[octx].scale : 1.0f;
				tc.mode = TM_OPT;
				tc.opt_n = opt_n; tc.opt_sel = opt_sel;
				tc.opt_px = clampf(640.0f + pt_opt[octx].dx, 480.0f, 760.0f);
				tc.opt_row = 40.0f * os;
				tc.opt_y0 = fminf(353.0f + pt_opt[octx].dy - (opt_n - 1) * tc.opt_row / 2.0f, 524.0f - (opt_n - 1) * tc.opt_row);
			} else {
				tc.mode = TM_XMB;
				tc.lay = menu_layout(cur); tc.menu = cur;
				tc.sel = menus[cur].sel; tc.count = menus[cur].count; tc.pos = menus[cur].pos;
				tc.depth = depth; tc.cat = cat; tc.cat_n = cat_slot(cat);
			}
			pressed |= touch_poll(&tc);
		}
		if (touch_pick >= 0) {                                          /* a tap on a row of the Options panel */
				if (opt_open && !launching && !ime_active && touch_pick < opt_n) { opt_sel = touch_pick; pressed |= SCE_CTRL_CROSS; }
				touch_pick = -1;
			}
			if (launching || startup_t < 0.45f || ime_active) pressed = 0;

		int act = ACT_NONE;
		const Item *act_item = NULL;
		Menu *mn = &menus[cur];
		int lay = menu_layout(cur);

		if (ime_active) {
			/* ---- on-screen keyboard (naming a folder) ---- */
			char nm[48] = "";
			int r = ime_poll(nm, sizeof(nm));
			if (r != 0) {
				ime_active = 0;
				if (r > 0 && ime_purpose == IME_NEW) {
					int f = folder_new(nm, opt_col);
					if (f >= 0) {
						if (opt_col == CAT_GAME && opt_menu == CAT_GAME) folder_top[f] = 1;       /* made from the Game column: a row of the column itself */
						int fm = folder_col[f] == CAT_GAME ? (folder_top[f] ? CAT_GAME : M_MEMCARD) : (cur == folder_col[f] ? cur : -1);
						folders_save();
						rebuild_game_lists();
						for (int i = 0; fm >= 0 && i < menus[fm].count; i++)
							if (menus[fm].items[i].kind == KIND_FOLDER && menus[fm].items[i].value_id == f) {
								menus[fm].sel = i;
								menus[fm].pos = (float)i;
							}
						pk_start(f);
					}
				} else if (r > 0 && ime_purpose == IME_MVNEW) {
					mv_new_folder(nm);
				} else if (r > 0 && ime_purpose == IME_COLNEW) {
					int nc = col_create(nm);
					if (nc >= 0) { columns_save(); cat_refresh_hidden(cat_now); rebuild_game_lists(); ac_select_col(nc); }
				} else if (r > 0 && ime_purpose == IME_COLRENAME && ime_target >= 0 && ime_target < CAT_COUNT) {
					folder_clean_name(col_title[ime_target], sizeof(col_title[0]), nm);
					columns_save();
				} else if (r > 0 && ime_purpose == IME_HEX) {
					ce_parse(nm);                                            /* anything that is not a colour is ignored */
				} else if (r > 0 && ime_purpose == IME_RENAMEAPP && ren_id[0]) {
					char clean[64];
					folder_clean_name(clean, sizeof(clean), nm);
					rename_set(ren_id, clean);
					if (clean[0]) { renames_apply(); qsort(all_apps, n_all, sizeof(Item), item_cmp); rebuild_game_lists(); }
					else { scan_apps(); update_game_counts(); }                  /* the original name comes back with a new scan */
					ren_id[0] = 0;
				} else if (r > 0 && ime_purpose == IME_RENAME && ime_target >= 0 && ime_target < n_folders) {
					folder_clean_name(folder_name[ime_target], sizeof(folder_name[0]), nm);
					if (!folder_name[ime_target][0]) folder_default_name(folder_name[ime_target], sizeof(folder_name[0]));
					folders_save();
					rebuild_game_lists();
				}
			}
		} else if (dlg_open && dlg_force) {
			/* ---- forced restart: one button, no way out ---- */
			if (pressed & SCE_CTRL_CROSS) { act = dlg_action; act_item = dlg_item; dlg_open = 0; }
		} else if (dlg_open) {
			/* ---- confirmation dialog ---- */
			if (pressed & (SCE_CTRL_UP | SCE_CTRL_DOWN)) { dlg_sel = !dlg_sel; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_CROSS) {
				if (dlg_sel == 0) { act = dlg_action; act_item = dlg_item; }
				else sound_play(SND_CANCEL);
				dlg_open = 0;
			} else if (pressed & SCE_CTRL_CIRCLE) {
				sound_play(SND_CANCEL);
				dlg_open = 0;
			}
		} else if (ce_open) {
			/* ---- Custom color ---- */
			if ((pressed & SCE_CTRL_UP)   && ce_sel > 0) { ce_sel--; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_DOWN) && ce_sel < 2) { ce_sel++; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_LEFT)  ce_add(ce_sel, -3);
			if (pressed & SCE_CTRL_RIGHT) ce_add(ce_sel, 3);
			if (pressed & SCE_CTRL_LTRIGGER) ce_add(ce_sel, -17);
			if (pressed & SCE_CTRL_RTRIGGER) ce_add(ce_sel, 17);
			if (pressed & SCE_CTRL_SQUARE) {
				char hex[10];
				snprintf(hex, sizeof(hex), "#%06X", custom_rgb);
				ime_begin(T("Enter hex code"), hex, IME_HEX, -1);
			}
			if (pressed & SCE_CTRL_CROSS) { sound_play(SND_CONFIRM); ce_close(1); }
			else if (pressed & SCE_CTRL_CIRCLE) { sound_play(SND_CANCEL); ce_close(0); }
		} else if (ch_open) {
			/* ---- Color / Custom Theme / core chooser ---- */
			if ((pressed & SCE_CTRL_UP)   && ch_sel > 0)        { ch_sel--; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_DOWN) && ch_sel < ch_n - 1) { ch_sel++; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_LTRIGGER) { ch_sel = ch_sel - 5 < 0 ? 0 : ch_sel - 5; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_RTRIGGER) { ch_sel = ch_sel + 5 > ch_n - 1 ? ch_n - 1 : ch_sel + 5; sound_play(SND_CURSOR); }
			if (ch_kind == 1) theme = ch_sel;                    /* the colour shows live behind the list */
			if (pressed & SCE_CTRL_CROSS) {
				sound_play(SND_CURSOR);
				if (ch_kind == 1 && ch_sel == THEME_CUSTOM) ce_start(ch_theme_before);
				else ch_apply();
				ch_open = 0;
			} else if (pressed & SCE_CTRL_CIRCLE) {
				if (ch_kind == 1) theme = ch_theme_before;
				sound_play(SND_CANCEL);
				ch_open = 0;
			}
		} else if (ip_open) {
			/* ---- Choose Icon ---- */
			int n = ip_count();
			if ((pressed & SCE_CTRL_LEFT) && ip_sel > 0)          { ip_sel--; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_RIGHT) && ip_sel < n - 1)     { ip_sel++; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_UP) && ip_sel >= IP_COLS)     { ip_sel -= IP_COLS; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_DOWN) && ip_sel < n - 1)      { ip_sel = ip_sel + IP_COLS > n - 1 ? n - 1 : ip_sel + IP_COLS; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_CROSS) { sound_play(SND_CONFIRM); ip_apply(); }
			else if (pressed & SCE_CTRL_CIRCLE) { sound_play(SND_CANCEL); ip_open = 0; }
		} else if (ac_open) {
			/* ---- Arrange Columns ---- */
			int req = ac_input(pressed);
			int tc2 = ac_sel < ac_n ? ac_rows[ac_sel] : -1;
			if (req == AC_CLOSE) {
				ac_open = 0;
				cat_refresh_hidden(cat);
				if (cat_hidden[cat]) {                                           /* the column the cursor was in is gone from the bar */
					cat = CAT_GAME; cat_now = cat; cur = cat; depth = 0; prev_menu = -1; folder_trans = 0; in_t = out_t = 1.0f;
				}
			} else if (req == AC_NEW) {
				char nm[40];
				int made = 1;
				for (int k = CAT_C1; k < CAT_COUNT; k++) made += col_custom[k];
				snprintf(nm, sizeof(nm), T("Column %d"), made);
				ime_begin(T("New column"), nm, IME_COLNEW, -1);
			} else if (req == AC_RENAME && tc2 >= 0) {
				ime_begin(T("Rename column"), col_name(tc2), IME_COLRENAME, tc2);
			} else if (req == AC_ICON && tc2 >= 0) {
				ip_start(IP_COLUMN, tc2);
			} else if (req == AC_DELETE && tc2 >= CAT_C1) {
				snprintf(dlg_l1, sizeof(dlg_l1), T("Delete the column \"%.40s\"?"), col_name(tc2));
				snprintf(dlg_l2, sizeof(dlg_l2), "%s", T("Its apps move to Game."));
				dlg_action = ACT_COLDEL_DO; dlg_item = NULL; dlg_sel = 1; dlg_open = 1;
			}
		} else if (sw_open) {
			/* ---- Sort Apps into Columns ---- */
			if ((pressed & SCE_CTRL_UP)   && sw_sel > 0)             { sw_sel--; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_DOWN) && sw_sel < sw_nrows - 1)  { sw_sel++; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_LTRIGGER) { sw_sel = sw_sel - 5 < 0 ? 0 : sw_sel - 5; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_RTRIGGER) { sw_sel = sw_sel + 5 > sw_nrows - 1 ? sw_nrows - 1 : sw_sel + 5; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_CROSS) { sw_toggle(1); sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_LEFT) && sw_row[sw_sel].type == SR_LAYOUT) { sw_toggle(-1); sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_RIGHT) && sw_row[sw_sel].type == SR_LAYOUT) { sw_toggle(1); sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_SQUARE) { sw_all_none(); sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_TRIANGLE) { sound_play(SND_CONFIRM); sw_open = 0; act = ACT_SORT_DO; act_item = NULL; }
			else if (pressed & SCE_CTRL_CIRCLE) { sound_play(SND_CANCEL); sw_open = 0; }
		} else if (mv_open) {
			/* ---- Move to... ---- */
			if ((pressed & SCE_CTRL_UP)   && mv_sel > 0)        { mv_sel--; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_DOWN) && mv_sel < mv_n - 1) { mv_sel++; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_LTRIGGER) { mv_sel = mv_sel - 5 < 0 ? 0 : mv_sel - 5; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_RTRIGGER) { mv_sel = mv_sel + 5 > mv_n - 1 ? mv_n - 1 : mv_sel + 5; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_TRIANGLE) && mv_mode == MV_APPS) {          /* a new folder in the column of the highlighted row */
				char nm[40];
				folder_default_name(nm, sizeof(nm));
				sound_play(SND_CONFIRM);
				ime_begin(T("New folder"), nm, IME_MVNEW, -1);
			}
			if (pressed & SCE_CTRL_CROSS) {
				int was_folder = mv_mode == MV_FOLDER;
				sound_play(SND_CONFIRM);
				mv_apply(pk_open && pk_mode == PK_ORGANIZE ? pk_on : NULL);
				if (was_folder) {                                              /* follow the folder to its new column */
					int tcol = mv_dest_col, fm = tcol == CAT_GAME ? M_MEMCARD : tcol;
					cat = tcol; cat_now = cat; cat_refresh_hidden(cat);
					depth = 0; prev_menu = -1; folder_trans = 0; in_t = out_t = 1.0f;
					cur = cat;
					open_col = tcol;
					if (tcol == CAT_GAME) { menus[CAT_GAME].sel = game_top_n + 1; stack[0] = CAT_GAME; depth = 1; cur = M_MEMCARD; }
					for (int i = 0; i < menus[fm].count; i++)
						if (menus[fm].items[i].kind == KIND_FOLDER && menus[fm].items[i].value_id == mv_dest_folder) { menus[fm].sel = i; menus[fm].pos = (float)i; }
					cat_ms = pt_ms_right;
				}
			} else if (pressed & SCE_CTRL_CIRCLE) {
				sound_play(SND_CANCEL);
				mv_cancel();
			}
		} else if (pk_open) {
			/* ---- folder picker / Organize Apps ---- */
			if ((pressed & SCE_CTRL_UP)   && pk_sel > 0)         { pk_sel--; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_DOWN) && pk_sel < n_all - 1) { pk_sel++; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_LTRIGGER) { pk_sel = pk_sel - 5 < 0 ? 0 : pk_sel - 5; sound_play(SND_CURSOR); }
			if (pressed & SCE_CTRL_RTRIGGER) { pk_sel = pk_sel + 5 > n_all - 1 ? (n_all > 0 ? n_all - 1 : 0) : pk_sel + 5; sound_play(SND_CURSOR); }
			if ((pressed & SCE_CTRL_CROSS) && n_all) { pk_on[pk_sel] = !pk_on[pk_sel]; sound_play(SND_CURSOR); }
			if (pressed & (pk_mode == PK_ORGANIZE ? SCE_CTRL_SQUARE : SCE_CTRL_TRIANGLE)) {
				int all = pk_count() == n_all;
				for (int i = 0; i < n_all; i++) pk_on[i] = !all;
				sound_play(SND_CURSOR);
			}
			if (pk_mode == PK_ORGANIZE && (pressed & SCE_CTRL_TRIANGLE) && n_all) {          /* move what is ticked, else the highlighted app */
				sound_play(SND_CONFIRM);
				if (pk_count()) mv_start_ticked(pk_on); else mv_start_app(pk_sel);
			}
			if (pressed & SCE_CTRL_CIRCLE) {
				pk_apply();
				pk_open = 0;
				sound_play(SND_CANCEL);
			}
		} else if (page_open == PAGE_PLAYER) {
			/* ---- music player ---- */
			int total = menus[M_TRACKS].count;
			if (pressed & SCE_CTRL_CROSS) { sound_play(SND_CURSOR); music_toggle(); }
			if (pressed & SCE_CTRL_CIRCLE) { sound_play(SND_CANCEL); page_open = PAGE_NONE; }
			if ((pressed & SCE_CTRL_RTRIGGER) && total) { sound_play(SND_CURSOR); music_start((music_index + 1) % total); }
			if ((pressed & SCE_CTRL_LTRIGGER) && total) { sound_play(SND_CURSOR); music_start((music_index + total - 1) % total); }
			if (pressed & SCE_CTRL_LEFT)  music_seek_rel(-10000);
			if (pressed & SCE_CTRL_RIGHT) music_seek_rel(10000);
		} else if (page_open == PAGE_VIDEO) {
			/* ---- video player ---- */
			if (video_input(pressed, btn)) { sound_play(SND_CANCEL); page_open = PAGE_NONE; }
			if (video_after_end()) page_open = PAGE_NONE;
		} else if (page_open == PAGE_UPDATE) {
			/* ---- Network Update ---- */
			if (upd_state == UPD_AVAILABLE) {
				if (pressed & SCE_CTRL_UP) upd_scroll = upd_scroll > 0 ? upd_scroll - 1 : 0;
				if (pressed & SCE_CTRL_DOWN) upd_scroll++;                                     /* clamped when drawn */
				if (pressed & SCE_CTRL_LTRIGGER) upd_scroll = upd_scroll > 5 ? upd_scroll - 5 : 0;
				if (pressed & SCE_CTRL_RTRIGGER) upd_scroll += 5;
			}
			if (pressed & SCE_CTRL_CROSS) {
				if (upd_state == UPD_AVAILABLE) { sound_play(SND_CONFIRM); upd_request(UPD_CMD_INSTALL); }
				else if (upd_state == UPD_DONE) { sound_play(SND_CONFIRM); sceAppMgrLoadExec("app0:eboot.bin", NULL, NULL); }
				else if (upd_state == UPD_UPTODATE || upd_state == UPD_FAILED || upd_state == UPD_IDLE) { sound_play(SND_CURSOR); upd_request(UPD_CMD_CHECK); }
			}
			if (pressed & SCE_CTRL_CIRCLE) {
				sound_play(SND_CANCEL);
				if (upd_state == UPD_DOWNLOADING) upd_cancel = 1;
				else if (upd_state != UPD_INSTALLING) page_open = PAGE_NONE;
			}
		} else if (page_open == PAGE_TROPHY) {
			/* ---- a game's trophies ---- */
			trophy_page_input(pressed);
			if (pressed & SCE_CTRL_CIRCLE) { sound_play(SND_CANCEL); page_open = PAGE_NONE; }
		} else if (page_open != PAGE_NONE) {
			/* ---- information page ---- */
			if (pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_CROSS)) { sound_play(SND_CANCEL); page_open = PAGE_NONE; }
		} else if (opt_open) {
			/* ---- Options panel ---- */
			if (pressed & SCE_CTRL_UP)   { if (opt_sel > 0) { opt_sel--; sound_play(SND_CURSOR); } }
			if (pressed & SCE_CTRL_DOWN) { if (opt_sel < opt_n - 1) { opt_sel++; sound_play(SND_CURSOR); } }
			if (pressed & SCE_CTRL_CROSS) {
				int id = opt_ids[opt_sel];
				if (id == OPT_DELFOLDER) sound_play(SND_CONFIRM);
				else if (id != OPT_START) sound_play(SND_CURSOR);
				switch (id) {
				case OPT_START:     act = ACT_START; break;
				case OPT_INFO:      act = ACT_INFO; break;
				case OPT_NEWFOLDER: act = ACT_NEWFOLDER; break;
				case OPT_SELECT:    act = ACT_SELECT; break;
				case OPT_RENAME:    act = ACT_RENAME; break;
				case OPT_RENAMEAPP: act = ACT_RENAMEAPP; break;
				case OPT_DELFOLDER: act = ACT_DELFOLDER_ASK; break;
				case OPT_REMOVE:    act = ACT_REMOVE; break;
				case OPT_MOVE:      act = ACT_MOVE; break;
				case OPT_MOVEFOLDER: act = ACT_MOVEFOLDER; break;
				case OPT_ORGANIZE:  act = ACT_ORGANIZE; break;
				case OPT_TROPHIES:  act = ACT_TROPHIES; break;
				case OPT_COLUMNS:   act = ACT_COLUMNS; break;
				case OPT_ICON:      act = ACT_ICON; break;
				case OPT_UNINSTALL: act = ACT_UNINSTALL_ASK; break;
				case OPT_CORE:      act = ACT_CORE; break;
				case OPT_SYSCORE:   act = ACT_SYSCORE; break;
				default:            act = ACT_REFRESH; break;
				}
				act_item = opt_item;
				opt_open = 0;
			} else if (pressed & (SCE_CTRL_CIRCLE | SCE_CTRL_TRIANGLE)) {
				sound_play(SND_CANCEL);
				opt_open = 0;
			}
		} else {
			/* ---- the XMB itself ---- */
			int move_cat = 0, move_item = 0, go_back = 0, cycle = 0;
			if (lay == LAY_SUB) {
				if (pressed & SCE_CTRL_LEFT)  go_back = 1;     /* the arrow points back */
				if (pressed & SCE_CTRL_RIGHT) cycle = 1;
			} else {
				if (pressed & SCE_CTRL_LEFT) {
					if (lay == LAY_GAME && depth > 0) go_back = 1;   /* the arrow at the left edge points back */
					else move_cat = -1;
				}
				if ((pressed & SCE_CTRL_RIGHT) && !(lay == LAY_GAME && depth > 0)) move_cat = 1;   /* inside a game list Right does nothing */
			}
			if (pressed & SCE_CTRL_UP)    move_item = -1;
			if (pressed & SCE_CTRL_DOWN)  move_item = 1;
			if (pressed & SCE_CTRL_LTRIGGER) move_item = -5;
			if (pressed & SCE_CTRL_RTRIGGER) move_item = 5;
			if (pressed & SCE_CTRL_CIRCLE) go_back = 1;

			if (move_cat) {
				int n = cat_at_slot(cat_slot(cat) + move_cat);                 /* the next column on the bar, in the user's order */
				if (n >= 0) {
					cat_ms = move_cat > 0 ? pt_ms_right : pt_ms_left;
					cat = n;
					cat_now = cat;
					cat_refresh_hidden(cat);
					prev_menu = cur;
					cur = cat;
					depth = 0;
					slide_dir = (float)move_cat;
					folder_trans = 0;       /* the column rides along with the category bar */
					in_t = 1.0f; out_t = 1.0f;
					sound_play(SND_CATEGORY);
					mn = &menus[cur];
				}
			}
			if (move_item && mn->count) {
				int n = mn->sel + move_item;
				if (n < 0) n = 0;
				if (n >= mn->count) n = mn->count - 1;
				if (n != mn->sel) sound_play(SND_CURSOR);
				mn->sel = n;
			}

			Item *it = mn->count ? &mn->items[mn->sel] : NULL;
			if (it && ((pressed & SCE_CTRL_CROSS) || cycle)) {
				switch (it->kind) {
				case KIND_APP:
					if (pressed & SCE_CTRL_CROSS) { launching = it; sound_late_wait(); sound_play(SND_STARTGAME); }
					break;
				case KIND_FOLDER:
					if ((pressed & SCE_CTRL_CROSS) && depth < MAX_DEPTH && it->submenu >= 0) {
						sound_play(SND_CURSOR);
						if (it->submenu == M_TROPHY) {          /* Trophy Collection: read the database */
							menus[M_TROPHY].sel = 0;
							trophy_fill_menu();
						}
						if (it->submenu == M_VCOL) {            /* an extra column shown as a folder (theme without its panels) */
							open_vcol = it->value_id;
							open_col = open_vcol;
							menus[M_VCOL].sel = 0;
							fill_vcol_menu(open_vcol);
						}
						if (it->submenu == M_FOLDER) {          /* a user folder: fill its list first */
							open_folder = it->value_id;
							open_col = folder_col[open_folder];
							menus[M_FOLDER].sel = 0;
							fill_folder_menu(open_folder);
						}
						stack[depth++] = cur;
						prev_menu = cur;
						cur = it->submenu;
						slide_dir = 1.0f;
						folder_trans = 1;
						in_t = 0.0f; out_t = 0.0f;
					}
					break;
				case KIND_VALUE:
					sound_play(it->value_id == SET_ART && !art_decrypt ? SND_CONFIRM : SND_CURSOR);
					if (it->value_id == SET_ORGANIZE || it->value_id == SET_SORT || it->value_id == SET_COLUMNS) {
						if (pressed & SCE_CTRL_CROSS) act = it->value_id == SET_SORT ? ACT_SORT_ASK : (it->value_id == SET_COLUMNS ? ACT_COLUMNS : ACT_ORGANIZE);
					} else if (it->value_id == SET_ART && !art_decrypt) {
						act = ACT_ARTDEC_ASK;      /* kernel modules: ask first */
					} else if (it->value_id == SET_NOLA && !nla_on) {
						if (nla_bundled()) act = ACT_NLA_ASK;      /* it edits the system's plugin list: ask first */
					} else if (it->value_id == SET_LOCKSKIP && nla_on && !nla_lockskip()) {
						act = ACT_LOCK_ASK;         /* it also skips the passcode: ask first */
					} else if (it->value_id == SET_CONFIRMBTN) {
						ch_start(3);        /* picked from a list: flipping it at a press was confusing */
					} else if (it->value_id == SET_THEME || it->value_id == SET_CUSTOM) {
						ch_start(it->value_id == SET_THEME ? 1 : 0);        /* a list with a picture, like the PSP's */
					} else {
						setting_change(it->value_id, 1);
					}
					break;
				case KIND_URI:
					if (pressed & SCE_CTRL_CROSS) { sound_play(SND_CURSOR); act = ACT_URI; act_item = it; }
					break;
				case KIND_PAGE:
					if (pressed & SCE_CTRL_CROSS) {
						sound_play(SND_CURSOR);
						if (it->value_id == PAGE_SYSINFO) { sysinfo_gather(); page_open = PAGE_SYSINFO; }
						if (it->value_id == PAGE_TROPHY) { trophy_page_open(it->id); page_open = PAGE_TROPHY; }
						if (it->value_id == PAGE_UPDATE) {
							if (upd_state == UPD_IDLE || upd_state == UPD_UPTODATE || upd_state == UPD_FAILED) upd_request(UPD_CMD_CHECK);
							page_open = PAGE_UPDATE;
						}
					}
					break;
				case KIND_EXIT:
					if (pressed & SCE_CTRL_CROSS) { sound_play(confirm_dialogs ? SND_CONFIRM : SND_CURSOR); act = ACT_EXIT_ASK; }
					break;
				case KIND_VIDEO:
					if (pressed & SCE_CTRL_CROSS) {
						sound_play(SND_CURSOR);
						video_play_index(mn->sel);
						page_open = PAGE_VIDEO;
					}
					break;
				case KIND_TRACK:
					if (pressed & SCE_CTRL_CROSS) {
						sound_play(SND_CURSOR);
						if (!(music_index == mn->sel && mus_ready)) music_start(mn->sel);
						page_open = PAGE_PLAYER;
					}
					break;
				default:
					break;
				}
			}
			if (go_back) {
				if (depth > 0) {
					sound_play(SND_CANCEL);
					prev_menu = cur;
					cur = stack[--depth];
					slide_dir = -1.0f;
					folder_trans = 1;
					in_t = 0.0f; out_t = 0.0f;
				}
			}
			if ((pressed & SCE_CTRL_TRIANGLE) && it && item_has_options(cur, it)) {
				sound_play(SND_CONFIRM);
				opt_item = it;
				opt_menu = cur;
				opt_n = options_for(cur, it, opt_ids, &opt_folder, &opt_col);
				opt_sel = 0;
				opt_open = 1;
				sound_play(SND_OPTION);
			}
		}

		if (rc_uri[0]) {                                     /* debug: try a launch flag / URI pair and log the result */
			char *colon = strchr(rc_uri, ':');
			if (colon) {
				*colon = 0;
				unsigned fl = (unsigned)strtoul(rc_uri, NULL, 16);
				int r;
				if (!strcmp(rc_uri, "N")) {                      /* N:<titleid> -> sceAppMgrLaunchAppByName2 */
					r = sceAppMgrLaunchAppByName2(colon + 1, NULL, NULL);
					trace("TEST byname2 %s -> %08x\n", colon + 1, r);
				} else if (rc_uri[0] == 'B') {                   /* B<flags>:<titleid> -> sceAppMgrLaunchAppByName */
					fl = (unsigned)strtoul(rc_uri + 1, NULL, 16);
					r = sceAppMgrLaunchAppByName((int)fl, colon + 1, "");
					trace("TEST byname flags=%x %s -> %08x\n", fl, colon + 1, r);
				} else {
					r = sceAppMgrLaunchAppByUri((int)fl, colon + 1);
					trace("TEST flags=%x uri=%s -> %08x\n", fl, colon + 1, r);
				}
			}
			rc_uri[0] = 0;
		}

		/* ---- carry out whatever the UI asked for ---- */
		if (act == ACT_EXIT_ASK) {
			if (confirm_dialogs) {
				snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Exit VitaXMB and return to the LiveArea?"));
				dlg_l2[0] = 0;
				dlg_action = ACT_EXIT_DO; dlg_item = NULL; dlg_sel = 0; dlg_open = 1;
				act = ACT_NONE;
			} else {
				act = ACT_EXIT_DO;
			}
		} else if (act == ACT_DELFOLDER_ASK) {
			if (opt_folder >= 0 && opt_folder < n_folders) {
				snprintf(dlg_l1, sizeof(dlg_l1), T("Delete the folder \"%.40s\"?"), folder_name[opt_folder]);
				snprintf(dlg_l2, sizeof(dlg_l2), "%s", T("The games stay installed."));
				dlg_action = ACT_DELFOLDER_DO; dlg_item = NULL; dlg_sel = 1; dlg_open = 1;
			}
			act = ACT_NONE;
		} else if (act == ACT_UNINSTALL_ASK) {
			if (act_item && app_can_uninstall(act_item)) {
				snprintf(un_id, sizeof(un_id), "%s", act_item->id);
				snprintf(dlg_l1, sizeof(dlg_l1), T("Uninstall \"%.40s\"?"), item_title(act_item));
				snprintf(dlg_l2, sizeof(dlg_l2), "%s", T("The app is removed. Its saved data stays."));
				dlg_action = ACT_UNINSTALL_DO; dlg_item = NULL; dlg_sel = 1; dlg_open = 1;
			}
			act = ACT_NONE;
		} else if (act == ACT_SORT_ASK) {
			if (sw_scan() == 0) note_show("%s", T("Nothing to sort: every app is already in its place."));
			else sw_start();
			act = ACT_NONE;
		} else if (act == ACT_NLA_ASK) {
			snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Install the NoLiveArea plugin?"));
			snprintf(dlg_l2, sizeof(dlg_l2), "%s", T(NLA_ASK_TEXT));
			dlg_action = ACT_NLA_DO; dlg_item = NULL; dlg_sel = 1; dlg_open = 1;
			act = ACT_NONE;
		} else if (act == ACT_LOCK_ASK) {
			snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Skip the lock screen?"));
			snprintf(dlg_l2, sizeof(dlg_l2), "%s", T("This skips your passcode too:\nanyone who picks up the Vita can use it."));
			dlg_action = ACT_LOCK_DO; dlg_item = NULL; dlg_sel = 1; dlg_open = 1;
			act = ACT_NONE;
		} else if (act == ACT_ARTDEC_ASK) {
			snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Decrypt game artwork?"));
			snprintf(dlg_l2, sizeof(dlg_l2), "%s", T("Loads VitaShell's kernel modules. Experimental."));
			dlg_action = ACT_ARTDEC_DO; dlg_item = NULL; dlg_sel = 1; dlg_open = 1;
			act = ACT_NONE;
		}

		if (nla_reboot_ask && !dlg_open && act == ACT_NONE) {      /* the plugin list changed: taiHEN only reads it at start */
			nla_reboot_ask = 0;
			snprintf(dlg_l1, sizeof(dlg_l1), "%s", T("Restart the Vita now?"));
			snprintf(dlg_l2, sizeof(dlg_l2), "%s", T("The plugin change applies after a restart."));
			dlg_action = ACT_REBOOT_DO; dlg_item = NULL; dlg_sel = 0; dlg_open = 1;
		}

		switch (act) {
		case ACT_EXIT_DO:
			sceKernelDelayThread(300 * 1000);
			audio_run = 0;
			vs_shutdown();
			sceKernelExitProcess(0);
			break;
		case ACT_LOCK_DO:
			setting_change(SET_LOCKSKIP, 1);
			break;
		case ACT_ARTDEC_DO:
			setting_change(SET_ART, 1);
			break;
		case ACT_NLA_DO:
			setting_change(SET_NOLA, 1);
			break;
		case ACT_REBOOT_DO:
			config_save();
			sceKernelDelayThread(300 * 1000);
			audio_run = 0;
			vs_shutdown();
			scePowerRequestColdReset();
			break;
		case ACT_URI:
			if (act_item) launch_uri(act_item->uri);
			break;
		case ACT_START:
			if (act_item) { launching = act_item; sound_late_wait(); sound_play(SND_STARTGAME); }
			break;
		case ACT_INFO:
			if (act_item) { gameinfo_gather(act_item, opt_menu == M_SAVES); page_open = PAGE_GAMEINFO; }
			break;
		case ACT_NEWFOLDER: {
			char nm[40];
			folder_default_name(nm, sizeof(nm));
			ime_begin(T("New folder"), nm, IME_NEW, -1);
			break; }
		case ACT_SELECT:
			if (opt_folder >= 0 && opt_folder < n_folders) pk_start(opt_folder);
			break;
		case ACT_RENAME:
			if (opt_folder >= 0 && opt_folder < n_folders) ime_begin(T("Rename folder"), folder_name[opt_folder], IME_RENAME, opt_folder);
			break;
		case ACT_RENAMEAPP:
			if (act_item && act_item->id[0]) {
				snprintf(ren_id, sizeof(ren_id), "%s", act_item->id);
				ime_begin(T("Rename"), act_item->title, IME_RENAMEAPP, -1);
			}
			break;
		case ACT_DELFOLDER_DO:
			if (opt_folder >= 0 && opt_folder < n_folders) {
				int leaving = cur == M_FOLDER;
				folder_delete(opt_folder);
				open_folder = -1;
				folders_save();
				rebuild_game_lists();
				if (leaving && depth > 0) {
					prev_menu = cur;
					cur = stack[--depth];
					slide_dir = -1.0f;
					folder_trans = 1;
					in_t = 0.0f; out_t = 0.0f;
				}
			}
			break;
		case ACT_REMOVE:
			if (act_item) {
				char rid[16];
				snprintf(rid, sizeof(rid), "%s", act_item->id);
				app_place(rid, open_col, -1);
				folders_save();
				rebuild_game_lists();
			}
			break;
		case ACT_MOVE:
			if (act_item) mv_start_app(mv_app_index(act_item->id));
			break;
		case ACT_MOVEFOLDER:
			if (opt_folder >= 0 && opt_folder < n_folders) mv_start_folder(opt_folder);
			break;
		case ACT_ORGANIZE:
			pk_start_organize();
			break;
		case ACT_UNINSTALL_DO:
			if (un_id[0]) {
				int r = app_uninstall(un_id);
				un_id[0] = 0;
				if (r == 0) {
					scan_apps();
					update_game_counts();
					note_show("%s", T("Uninstalled."));
				} else {
					note_show("%s", T("The app could not be uninstalled."));
				}
			}
			break;
		case ACT_CORE:
		case ACT_SYSCORE:
			ch_start_core(act_item, act == ACT_SYSCORE);
			break;
		case ACT_ICON:
			if (opt_folder >= 0 && opt_folder < n_folders) ip_start(IP_FOLDER, opt_folder);
			break;
		case ACT_COLUMNS:
			ac_start();
			break;
		case ACT_COLDEL_DO:
			if (ac_sel < ac_n && ac_rows[ac_sel] >= CAT_C1) {
				col_delete(ac_rows[ac_sel]);
				columns_save();
				config_save();
				rebuild_game_lists();
				ac_build();
				if (ac_sel >= ac_n) ac_sel = ac_n - 1;
			}
			break;
		case ACT_TROPHIES:
			if (act_item) {
				char cid[16];
				if (trophy_commid_for_app(act_item->id, cid, sizeof(cid))) { trophy_page_open(cid); page_open = PAGE_TROPHY; }
			}
			break;
		case ACT_SORT_OPEN:
			sw_start();
			break;
		case ACT_SORT_DO: {
			int no_col = 0, moved = sw_apply(&no_col);
			char msg[128];
			config_save();
			rebuild_game_lists();
			snprintf(msg, sizeof(msg), T(moved == 1 ? "%d app sorted" : "%d apps sorted"), moved);
			if (no_col) { size_t l = strlen(msg); snprintf(msg + l, sizeof(msg) - l, T(" (no free column or folder for %d of the kinds)"), no_col); }
			note_show("%s", msg);
			break; }
		case ACT_REFRESH:
			if (opt_menu == M_MEMCARD) { scan_apps(); update_game_counts(); menus[M_MEMCARD].pos = (float)menus[M_MEMCARD].sel; }
			if (opt_menu == M_SAVES)   { scan_saves(); update_game_counts(); menus[M_SAVES].pos = (float)menus[M_SAVES].sel; }
			break;
		default: break;
		}

		{ static int limited; if (cols_limited() != limited) { limited = cols_limited(); rebuild_game_lists(); } }
		lay = menu_layout(cur);
		mn = &menus[cur];
		uint64_t prof_t1 = PNOW();
		update_icons(cur, out_t < 1.0f ? prev_menu : -1);
		uint64_t prof_t2 = PNOW();

		/* freshly decrypted artwork: forget the "missing" result and look again */
		if (dec_gen != seen_dec_gen) {
			seen_dec_gen = dec_gen;
			Menu *am = &menus[M_MEMCARD];
			for (int i = 0; i < am->count; i++) {
				Item *ai = &am->items[i];
				if (!ai->dec_queued) continue;
				ai->meta_resolved = 0;
				ai->gate_path[0] = ai->bg_path[0] = 0;
				if (ai->icon_rect && ai->icon) { defer_free(ai->icon); ai->icon = NULL; }
				ai->icon_rect = 0;
				ai->icon_tried = 0;
				ai->load_state = 0;
			}
			pic_loaded[0] = 0;
		}

		/* ---------------- dwell background ---------------- */
		{
			const Item *sel_it = menus[cur].count ? &menus[cur].items[menus[cur].sel] : NULL;
			if (sel_it != dwell_item) { dwell_item = sel_it; dwell_t = 0.0f; }
			else dwell_t += 1.0f / 60.0f;

			const char *want = NULL;
			if (dwell_item && dwell_item->kind == KIND_APP && !launching && dwell_t > 0.3f && !opt_open && page_open == PAGE_NONE) {
				Item *wi = (Item *)dwell_item;
				if (wi->meta_resolved == 2)
					want = wi->bg_path[0] ? wi->bg_path : (wi->pic_path[0] ? wi->pic_path : NULL);
			}
			int showing = want && pic_tex && strcmp(want, pic_loaded) == 0;

			/* pick up a finished decode */
			if (bg_state == 3) {
				if (bg_pix) {
					vita2d_texture *nt = texture_from_rgba(bg_pix, bg_w, bg_h);
					free(bg_pix); bg_pix = NULL;
					if (nt) {
						if (pic_tex) defer_free(pic_tex);
						pic_tex = nt;
						snprintf(pic_loaded, sizeof(pic_loaded), "%s", bg_done_path);
					}
				} else {
					/* failed: drop the previous texture so another game's image can't linger */
					if (pic_tex) { defer_free(pic_tex); pic_tex = NULL; }
					snprintf(pic_loaded, sizeof(pic_loaded), "%s", bg_done_path);
				}
				bg_state = 0;
			}
			/* after holding on a title for a moment, fetch its image */
			if (want && dwell_t > 0.5f && bg_state == 0 && strcmp(want, pic_loaded) != 0 && pic_alpha < 0.05f) {
				snprintf(bg_req_path, sizeof(bg_req_path), "%s", want);
				bg_state = 1;
			}
			if (dwell_item && dwell_item->kind == KIND_APP && !showing && want && !pic_tex &&
			    strcmp(want, pic_loaded) == 0 && bg_state == 0 &&
			    dwell_item->pic_path[0] && strcmp(want, dwell_item->pic_path) != 0 && dwell_t > 0.5f) {
				/* LiveArea background failed to decode: fall back to pic0.png */
				snprintf(bg_req_path, sizeof(bg_req_path), "%s", dwell_item->pic_path);
				bg_state = 1;
			}
			float target = (showing && dwell_t > 0.5f) ? 1.0f : 0.0f;
			pic_alpha = lerpf(pic_alpha, target, target > pic_alpha ? 0.07f : 0.18f);
			if (pic_alpha < 0.002f) pic_alpha = 0.0f;
		}

		uint64_t pm_t0 = PNOW();
		pm_tick(dwell_item, dwell_t, !launching && !opt_open && page_open == PAGE_NONE && !dlg_open && (cur == M_MEMCARD || cur == M_FOLDER || cur == M_VCOL || cur == CAT_GAME || (cur < CAT_COUNT && cur != CAT_SETTINGS)));      /* a PSP game bubble: its film and its sound */
		pm_us = PNOW() - pm_t0;

		/* ---------------- music upkeep ---------------- */
		if (music_index >= 0 && mus_ready && mus_eof && mus_w == mus_r) {      /* track finished: next one */
			int total = menus[M_TRACKS].count;
			if (total > 0) music_start((music_index + 1) % total);
		}
		if (page_open != PAGE_NONE) page_shown = page_open;
		if (page_shown == PAGE_PLAYER && page_t > 0.0f) spectrum_update(mus_playing && mus_ready);

		/* ---------------- animation ---------------- */
		const float dt_s = 1.0f / 60.0f;
		if (upd_handover) {                                         /* an update is ready: start the updater app the way a game is started */
			upd_handover = 0;
			clocks_normal();
			sceKernelDelayThread(10000);
			int hr = sceAppMgrLaunchAppByUri(0xFFFFF, "psgm:play?titleid=VXMBUPDTR");
			trace("update: handing over to the updater app (%08x)\n", (unsigned)hr);
			sceKernelDelayThread(1000);
			audio_run = 0;
			sceKernelExitProcess(0);
		}
		{	/* updates: look once a few seconds after start, keep the Settings row's note current */
			static int auto_started;
			static float wait_s;
			if (!auto_started && auto_update) {
				wait_s += dt_s;
				if (wait_s > 4.0f && !launching) { auto_started = 1; upd_request(UPD_CMD_CHECK); }
			}
			for (int i = 0; i < menus[CAT_SETTINGS].count; i++) {
				Item *ui = &menus[CAT_SETTINGS].items[i];
				if (ui->kind == KIND_PAGE && ui->value_id == PAGE_UPDATE) {
					if (upd_found) snprintf(ui->sub, sizeof(ui->sub), T("Update available: %s"), upd_tag); else ui->sub[0] = 0;
				}
			}
		}
		{
			float want_pos = (float)cat_slot(cat);
			/* the theme's own duration for a category change (200 ms by default): about a quarter of it is the time constant */
			cat_pos = lerpf(cat_pos, want_pos, ease4_step(cat_ms));          /* the engine's own curve for it (paf.h) */
			if (fabsf(cat_pos - want_pos) < 0.004f) cat_pos = want_pos;
		}
		for (int i = 0; i < M_COUNT; i++) {
			/* a list scrolls with the same curve; 200 ms each way unless the theme patches the XList's two durations */
			menus[i].pos = lerpf(menus[i].pos, (float)menus[i].sel, ease4_step(menus[i].sel > menus[i].pos ? xl_ms_down : xl_ms_up));
			if (fabsf(menus[i].pos - menus[i].sel) < 0.004f) menus[i].pos = (float)menus[i].sel;
		}
		for (int mi = 0; mi < M_COUNT; mi++) {
			Menu *gm = &menus[mi];
			for (int ji = 0; ji < gm->count; ji++) {
				Item *gi = &gm->items[ji];
				if (ji != gm->sel && gi->glow == 0.0f) continue;             /* the game lists can have thousands of rows: skip the resting ones */
				float tg = ji == gm->sel ? 1.0f : 0.0f;
				gi->glow += (tg - gi->glow) * ease4_step(200.0f);
				if (fabsf(tg - gi->glow) < 0.01f) gi->glow = tg;
			}
		}
		in_t  = clampf(in_t  + dt_s / 0.30f, 0.0f, 1.0f);
		out_t = clampf(out_t + dt_s / 0.22f, 0.0f, 1.0f);
		if (adn_wait) {                                    /* 18/12: kfreeze still shows the boot animation (its last picture is the wave at t = 0): the wave waits, so it starts on screen exactly where the animation left it */
			static float adn_poll; adn_poll += dt_s;
			if (adn_poll >= 0.05f) { SceIoStat pst; adn_poll = 0; if (sceIoGetstat("ux0:data/kfreeze/pending", &pst) < 0) { adn_wait = 0; sound_play(SND_OPENING); xlog("adn: menu on screen, jingle\n"); } }   /* 18/12: the jingle when the menu appears */
		} else t += dt_s;
		startup_t = clampf(startup_t + dt_s / 2.2f, 0.0f, 1.0f);
		{ ++prof_frame; unsigned frame = prof_frame;
#ifdef VITAXMB_DEBUG
		  if (prof_mode && frame == 3900) trace_flush();
#endif
		  if ((frame % 300) == 0) trace("frame %u menu=%d sel=%d\n", frame, cur, menus[cur].sel); }
		/* the bar's slide and the other categories' fade: vshmain's bar-state function (0x1d7a4) moves and fades in 200 ms, mode 4 (paf.h) */
		float bar_k = 1.0f - powf(1.0f - ease4_step(200.0f), dt_s * 60.0f);
		folder_t = lerpf(folder_t, lay == LAY_GAME ? 1.0f : 0.0f, bar_k);
		if (fabsf(folder_t - (lay == LAY_GAME)) < 0.002f) folder_t = (float)(lay == LAY_GAME);
		sub_t = lerpf(sub_t, lay == LAY_SUB ? 1.0f : 0.0f, bar_k);
		if (fabsf(sub_t - (lay == LAY_SUB)) < 0.002f) sub_t = (float)(lay == LAY_SUB);
		page_t = lerpf(page_t, page_open != PAGE_NONE ? 1.0f : 0.0f, page_open != PAGE_NONE ? 0.25f : 0.45f);
		if (page_t < 0.01f) page_t = 0.0f; else if (page_t > 0.99f) page_t = 1.0f;
		dlg_t = lerpf(dlg_t, dlg_open ? 1.0f : 0.0f, pt_dlg_rate);
		if (dlg_t < 0.01f) dlg_t = 0.0f; else if (dlg_t > 0.99f) dlg_t = 1.0f;
		ch_t = lerpf(ch_t, ch_open ? 1.0f : 0.0f, 0.3f);
		if (ch_t < 0.01f) ch_t = 0.0f; else if (ch_t > 0.99f) ch_t = 1.0f;
		ce_t = lerpf(ce_t, ce_open ? 1.0f : 0.0f, 0.3f);
		if (ce_t < 0.01f) ce_t = 0.0f; else if (ce_t > 0.99f) ce_t = 1.0f;
		ac_t = lerpf(ac_t, ac_open ? 1.0f : 0.0f, 0.3f);
		if (ac_t < 0.01f) ac_t = 0.0f; else if (ac_t > 0.99f) ac_t = 1.0f;
		mv_t = lerpf(mv_t, mv_open ? 1.0f : 0.0f, 0.3f);
		if (mv_t < 0.01f) mv_t = 0.0f; else if (mv_t > 0.99f) mv_t = 1.0f;
		pk_t = lerpf(pk_t, pk_open ? 1.0f : 0.0f, 0.3f);
		sw_t = lerpf(sw_t, sw_open ? 1.0f : 0.0f, 0.3f);
		ip_t = lerpf(ip_t, ip_open ? 1.0f : 0.0f, 0.3f);
		if (pk_t < 0.01f) pk_t = 0.0f; else if (pk_t > 0.99f) pk_t = 1.0f;
		{
			float want = pk_sel - 4.0f;
			float maxtop = n_all - 9.0f;
			if (want > maxtop) want = maxtop;
			if (want < 0.0f) want = 0.0f;
			pk_top = lerpf(pk_top, want, 0.3f);
		}
		opt_t = lerpf(opt_t, opt_open ? 1.0f : 0.0f, 0.3f);
		if (opt_t < 0.01f) opt_t = 0.0f; else if (opt_t > 0.99f) opt_t = 1.0f;
		if (launching) {
			if (launch_t == 0.0f) { gb_pre_wait(); gb_open(); }                                  /* the PSP's game boot movie, if it can be played */
			launch_t += dt_s;
			if (gb_ok) {                                                      /* its picture follows the jingle's own position */
				gb_seek_time(sound_playing(SND_STARTGAME) ? sounds[SND_STARTGAME].pos / 48000.0 : launch_t);
			} else launch_fade = clampf(launch_fade + dt_s / 1.2f, 0.0f, 1.0f);
			if (!launch_sent && snap_left <= 0 && (launch_t > 0.0f)) {      /* 15/12: the game is asked for at once (the frame the return picture is taken from is the only wait) */
				/* audio_run = 0 is done in launch_request, right after the plugin is told where the jingle is (16/12: a VitaXMB still
				 * playing sound when the system closes it brings the system's "close VitaXMB?" dialog) */
				if (gb_ok) gb_report();
				launch_request(launching);
				launch_sent = 1;
			}
			if (launch_sent) {
				launch_wait += dt_s;
				if (launch_wait > 10.0f) sceKernelExitProcess(0);   /* launch failed: give up */
			}
		}

		SceDateTime dt;
		sceRtcGetCurrentClockLocalTime(&dt);
		int month = theme ? theme - 1 : (dt.month >= 1 && dt.month <= 12 ? dt.month - 1 : 0);
		Palette pal = get_palette(month);

		/* ---------------- draw ---------------- */
		uint64_t dk[10] = { 0 }; col_us = 0; dk[0] = PNOW(); gly_us = 0; gly_n = 0; shp_us = 0; shp_n = 0; shp_hb = 0;
		flush_free();
		text_frame_begin();
		dk[1] = PNOW();
		bg_wave_prepass(t);                               /* the wave's own 480 x 272 picture, before the frame's scene */
		dk[2] = PNOW();
		vita2d_start_drawing();
		vita2d_clear_screen();

		dk[3] = PNOW();
		bg_alpha = 1.0f;
		draw_background(t, month);
		dk[4] = PNOW();
		if (pic_tex && pic_alpha > 0.0f) {
			/* cover-fit: fill the screen, cropping the overflow evenly */
			float tw = vita2d_texture_get_width(pic_tex), th = vita2d_texture_get_height(pic_tex);
			float sc = fmaxf(SCREEN_W / tw, SCREEN_H / th);
			vita2d_draw_texture_tint_scale(pic_tex, (SCREEN_W - tw * sc) / 2, (SCREEN_H - th * sc) / 2,
			                               sc, sc, RGBA8(255, 255, 255, (int)(255 * pic_alpha)));
			vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, RGBA8(0, 0, 0, (int)(70 * pic_alpha)));
		}
		dk[8] = PNOW();
		pm_pic0_draw();                              /* a PSP game's text block (PIC0.PNG), over its background */
		dk[9] = PNOW();
		if (!pt_blade_mode) draw_status(&dt);          /* with full-height panels the status bar goes on top of them, below */

		dk[5] = PNOW();
		xf_on = xf_set_up;                           /* a theme may turn the whole XMB in space (xform.h) */
		/* startup: the bar slides in from the left, the lists rise after it */
		float su_bar = ease_out(clampf((startup_t - 0.10f) / 0.55f, 0.0f, 1.0f));

		/* Category row: the open category slides left for sub lists / game folders, the rest fade */
		float fe = folder_t, se = sub_t;                      /* already a mode-4 step: no second easing on top */
		float hide = fmaxf(fe, se);
		/* A game's Options: the PSP (game_plugin OnPushOptionListCascade) sends the XMB to bar state 4 and moves the game list
		 * to x -94 (0x11828, 0x117e4; 188 Vita px); closing them returns to state 2. A folder's own Options stay in state 2. */
		float osb = 0.0f, osl = 0.0f;
		int opt_folder = 0;
		for (int oi = 0; oi < opt_n; oi++) if (opt_ids[oi] == OPT_DELFOLDER) opt_folder = 1;
		if (opt_t > 0.0f && !opt_folder && opt_menu != M_VIDEOS && opt_menu != M_TRACKS && opt_menu != M_SAVES) {
			float oe = ease_out(opt_t);
			osb = -pt_opt_bar_px * oe;
			osl = -fmaxf(188.0f + pt_list_dx, 0.0f) * oe;
		}
		if (pt_blade_mode) {
			/* A theme that draws the category bar as full-height panels (one per category, the tabs painted in).
			 * They are placed like the icons would be: at the bar's anchor plus the category's distance times the
			 * theme's spacing, so the neighbours' panels reach in from the screen edges and slide as you move. */
			for (int i = 0; i < CAT_COUNT; i++) {
				if (cat_hidden[i] || !pt_blade[i]) continue;
				float d = cat_slot(i) - cat_pos;
				int w = vita2d_texture_get_width(pt_blade[i]), h = vita2d_texture_get_height(pt_blade[i]);
				float cx = CAT_X + pt_blade_dx + CAT_OFFSET(d);
				if (cx - w >= SCREEN_W || cx + w <= 0) continue;
				vita2d_draw_texture_tint_scale(pt_blade[i], cx - w, 272.0f - h, 2.0f, 2.0f, RGBA8(255, 255, 255, (int)(255 * su_bar)));
			}
			draw_status(&dt);
		}
		if (pt_strip_mode) {
			/* A theme whose category bar is one wide strip per category (all labels painted on it, the open one
			 * lit): the strip of the open category lies along the bottom edge, fading into the next. */
			for (int i = 0; i < CAT_COUNT; i++) {
				if (cat_hidden[i] || !pt_strip[i]) continue;
				float d = fabsf(cat_slot(i) - cat_pos);
				if (d >= 1.0f) continue;
				int w = vita2d_texture_get_width(pt_strip[i]), h = vita2d_texture_get_height(pt_strip[i]);
				vita2d_draw_texture_tint_scale(pt_strip[i], (SCREEN_W - 2.0f * w) / 2.0f, SCREEN_H - 2.0f * h, 2.0f, 2.0f,
				                               RGBA8(255, 255, 255, (int)(255 * (1.0f - d) * su_bar)));
			}
		}
		for (int i = 0; i < CAT_COUNT; i++) {
			if (cat_hidden[i]) continue;
			if (pt_blade_mode || pt_strip_mode) break;
			float d = cat_slot(i) - cat_pos;
			float x = CAT_X + pt_row_dx + CAT_OFFSET(d) - 196.0f * pt_fold_ratio * fe - 118.0f * pt_sub_ratio * se + osb;
			x -= (1.0f - su_bar) * 240.0f;
			float sel = 1.0f - clampf(fabsf(d), 0.0f, 1.0f);
			float size = lerpf(98.0f, 120.0f, sel) * pt_menu_scale;
			int a = (int)(lerpf(165, 255, sel) * su_bar);
			if (i != cat) a = (int)(a * (1.0f - hide));         /* only the open category stays */
			if (a > 2) draw_icon(col_picture(i), x, CAT_Y, size, a);
			if (sel > 0.3f)
				ptext_vc(x - ptext_width(22, col_name(i)) / 2.0f, CAT_Y + 58,
				         WHITE((int)(255 * sel * (1.0f - fe) * su_bar)), 22, col_name(i));
		}

		dk[6] = PNOW();
		/* Lists. Each column is pinned to its category's x, so it travels with the bar.
		 * Opening/closing a folder adds a short slide on top. */
		{
			const float slide_px = 110.0f;
			int owner_cur = menu_owner(cur);
			float dc = cat_slot(owner_cur) - cat_pos;
			float cur_x = pt_row_dx + CAT_OFFSET(dc);
			float cur_a = (1.0f - clampf(fabsf(dc), 0.0f, 1.0f)) * su_bar;
			cur_x -= (1.0f - su_bar) * 240.0f;
			cur_x += osl;

			if (lay == LAY_SUB) {
				int par = depth > 0 ? stack[depth - 1] : menu_owner(cur);
				draw_column(par, cur_x, cur_a, 0.0f, sub_t);                 /* icon-only parent column */
				float cx = (folder_trans ? slide_dir * slide_px * (1.0f - ease_out(in_t)) : 0.0f) - (1.0f - su_bar) * 240.0f + osl;
				draw_sub_list(cur, cx, folder_trans ? ease_out(in_t) : 1.0f);
				if (prev_menu >= 0 && menu_layout(prev_menu) == LAY_SUB && out_t < 1.0f)
					draw_sub_list(prev_menu, -slide_dir * slide_px * ease_out(out_t), 1.0f - ease_out(out_t));
				if (out_t >= 1.0f || prev_menu == par) prev_menu = -1;
			} else {
				if (prev_menu >= 0) {
					int owner_prev = menu_owner(prev_menu);
					float dp = cat_slot(owner_prev) - cat_pos;
					float px = pt_row_dx + CAT_OFFSET(dp);
					float pa = 1.0f - clampf(fabsf(dp), 0.0f, 1.0f);
					if (folder_trans && owner_prev == owner_cur) {
						px += -slide_dir * slide_px * ease_out(out_t);
						pa *= 1.0f - ease_out(out_t);
					}
					if (menu_layout(prev_menu) == LAY_SUB) draw_sub_list(prev_menu, px, pa);
					else draw_column(prev_menu, px, pa, 0.0f, 0.0f);
					if (pa < 0.01f || (folder_trans && out_t >= 1.0f)) prev_menu = -1;
				}
				if (folder_trans) {
					cur_x += slide_dir * slide_px * (1.0f - ease_out(in_t));
					cur_a *= ease_out(in_t);
				}
				{ uint64_t c0 = PNOW(); draw_column(cur, cur_x, cur_a, fmaxf(pic_alpha, pm_pic0_a), sub_t); col_us = PNOW() - c0; }
			}
		}

		if (folder_t > 0.05f && depth > 0) {              /* "back" arrow at the left edge of a game folder */
			int ba = (int)(230 * folder_t);
			for (int i = 0; i < 18; i++)
				vita2d_draw_rectangle(10 + i * 0.7f, 272 - (18 - i) * 0.55f - 0.0f, 1.0f, (18 - i) * 1.1f, WHITE(ba));
		}
		if (sub_t > 0.05f) glyph_arrow_left(205, 270, 20, (int)(235 * sub_t));   /* ◀ beside the sub list */
		xf_on = 0;

		/* "Options" pill, only where the triangle does something */
		{
			const Item *sit = menus[cur].count ? &menus[cur].items[menus[cur].sel] : NULL;
			if (sit && item_has_options(cur, sit) && !dlg_open && !pk_open && !sw_open && !ip_open && !mv_open && !ac_open && !ch_open && !ce_open && !ime_active && page_open == PAGE_NONE && !launching)
				draw_options_pill((int)(255 * (1.0f - opt_t) * su_bar));
		}

		/* full-page information screens replace the XMB (the waves stay) */
		if (page_t > 0.0f) {
			if (page_shown == PAGE_VIDEO) {
				draw_video(page_t, page_open != PAGE_VIDEO);
			} else if (page_shown == PAGE_PLAYER) {
				draw_player(page_t, page_open != PAGE_PLAYER);
			} else {
				bg_alpha = page_t;
				draw_background(t, month);
				bg_alpha = 1.0f;
				draw_status(&dt);
				if (page_shown == PAGE_UPDATE) draw_update_page(page_t); else if (page_shown == PAGE_TROPHY) draw_trophy_page(page_t); else draw_info_page(page_t);
			}
		}

		if (opt_t > 0.0f) {
				int octx = opt_menu == M_VIDEOS ? POPT_VIDEO : (opt_menu == M_TRACKS ? POPT_MUSIC : (opt_menu == M_SAVES ? POPT_ETC : POPT_GAME));
				for (int oi = 0; oi < opt_n; oi++) if (opt_ids[oi] == OPT_DELFOLDER) octx = POPT_FOLDER;          /* a folder's own Options */
				draw_options_panel(opt_t, opt_ids, opt_n, opt_sel, &pal, octx);
			}
		if (pk_t > 0.0f) draw_picker(pk_t);
		if (sw_t > 0.0f) draw_sortwiz(sw_t);
		if (mv_t > 0.0f) draw_mover(mv_t);
		if (ac_t > 0.0f) draw_arrange(ac_t);
		if (ip_t > 0.0f) draw_iconpick(ip_t);
		if (ch_t > 0.0f) draw_chooser(ch_t, &pal);
		if (ce_t > 0.0f) draw_colorpick(ce_t, &pal);
		if (dlg_t > 0.0f) draw_dialog(dlg_t, dlg_l1, dlg_l2, dlg_force ? 2 : dlg_sel);

		if (test_page) {
			vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, RGBA8(40, 40, 48, 255));
			text_flat = 1;
			draw_text_grid();
			text_flat = 0;
		}

		const int snap_hold = launching && snap_left > 0;      /* the frame the return picture is taken from shows the plain menu */
		status_busy = (launching != NULL && !snap_hold) || upd_state == UPD_DOWNLOADING || upd_state == UPD_INSTALLING;
#ifdef VITAXMB_DEBUG
		{ static int fb = -1; if (fb < 0) { SceIoStat fst; fb = sceIoGetstat(CONFIG_DIR "/forcebusy", &fst) >= 0; } if (fb) status_busy = 1; }      /* debug: a file forces the spinner */
#endif
		draw_busy(dt_s);                                                  /* the PSP's spinner, bottom right */
		{ static float notice_s; if (page_open == PAGE_NONE && !launching) draw_update_notice(dt_s, &notice_s); }
		draw_note(dt_s);
		if (gb_ok && launching && !snap_hold) gb_draw(clampf(launch_t / 0.1f, 0.0f, 1.0f));       /* page_movie fades in over 100 ms */
		if (launch_fade > 0.0f && !snap_hold)
			vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, RGBA8(0, 0, 0, (int)(255 * launch_fade)));
		if (startup_t < 0.6f && !boot_played)         /* fade in from black */
			vita2d_draw_rectangle(0, 0, SCREEN_W, SCREEN_H, RGBA8(0, 0, 0, (int)(255 * (1.0f - ease_out(startup_t / 0.6f)))));

		dk[7] = PNOW();
		vita2d_end_drawing();
		if (ime_active && !ime_fake) vita2d_common_dialog_update();
		uint64_t prof_t3 = PNOW();
		if (launching && snap_left > 0) {
			snap_left--;
			if (dlg_t < 0.05f && opt_t < 0.05f && page_t < 0.05f) { snap_save(cat, cur, depth, stack, 1); snap_left = 0; }
			else if (snap_left == 0) snap_save(cat, cur, depth, stack, 0);      /* an overlay never cleared: the cursor is kept, not the picture */
		}
		vita2d_swap_buffers();
		{   /* frame study (15/12): a frame over 40 ms after start-up is logged with where the cursor is (saw a hitch on the Utilities column) */
			static uint64_t fs_last; static int fs_n;
			uint64_t fs_now = sceKernelGetProcessTimeWide();
			if (fs_last && fs_now > 8000000ull && fs_n < 60 && fs_now - fs_last > 40000ull) {
				fs_n++;
				xlog("slow frame %u ms: cat %d cur %d depth %d\n", (unsigned)((fs_now - fs_last) / 1000), cat, cur, depth);
			}
			fs_last = fs_now;
		}
		{ static int tl_fr = 0; if (tl_fr < 2) { tl_fr++; if (tl_fr == 1) xlog("first frame at %u ms since power-on\n", (unsigned)(sceKernelGetSystemTimeWide() / 1000)); TL(tl_fr == 1 ? "FIRST FRAME presented (total start-up)" : "second frame presented"); if (tl_fr == 2) { tl_flush(); pt_fb_prefetch(); sound_late_start(); }
			if (tl_fr == 1) vx_ready(); } }
		{ static uint64_t clk_t0; if (clk_boosted) { uint64_t now = sceKernelGetProcessTimeWide(); if (!clk_t0) clk_t0 = now; else if (now - clk_t0 > 4000000ull) clocks_normal(); } }      /* 4 s after the first frame the clocks go back to normal */
		late_scan_tick();
		{ static uint64_t gb_t0; if (!gb_t0) gb_t0 = sceKernelGetProcessTimeWide(); else if (gb_pre_th == -1 && !gb_ok && !launching && sceKernelGetProcessTimeWide() - gb_t0 > 2500000ull) {
			gb_pre_th = sceKernelCreateThread("xmb_gbpre", gb_pre_thread, 0x10000110, 0x40000, 0, 0, NULL);      /* NOTE 15/12: 0x10000130 is refused here (0x80028023 illegal priority), so this pre-open never runs; 0x10000110 works but is untested with a launch */
			if (gb_pre_th >= 0) sceKernelStartThread(gb_pre_th, 0, NULL); else gb_pre_th = -2; } }      /* (-2: could not start, never tried again) */
		{ static int gcf = 0; if (++gcf == 90 || gcf % 3600 == 0) glow_cache_save(); }      /* the glows made this start are kept for the next one */
		uint64_t prof_t4 = PNOW();
		if (prof_t4 - prof_t0 > 150000)      /* 15/12: the Utilities hitch, in the release log too */
			xlog("big frame %u ms: in=%u ico=%u prep=%u (psp=%u) txt=%u wprep=%u clr=%u bg=%u stat=%u cats=%u rest=%u end=%u swap=%u us | glyphs %u us / %d, shaping %u us / %d (%d hb) | col %u us\n", (unsigned)((prof_t4 - prof_t0) / 1000),
			     (unsigned)(prof_t1 - prof_t0), (unsigned)(prof_t2 - prof_t1), (unsigned)(dk[0] - prof_t2), (unsigned)pm_us, (unsigned)(dk[1] - dk[0]), (unsigned)(dk[2] - dk[1]),
			     (unsigned)(dk[3] - dk[2]), (unsigned)(dk[4] - dk[3]), (unsigned)(dk[5] - dk[4]), (unsigned)(dk[6] - dk[5]), (unsigned)(dk[7] - dk[6]),
			     (unsigned)(prof_t3 - dk[7]), (unsigned)(prof_t4 - prof_t3), (unsigned)gly_us, gly_n, (unsigned)shp_us, shp_n, shp_hb, (unsigned)col_us);
		if (prof_t4 - prof_t0 > 24000)
			trace("slow %u us @%u: in=%u ico=%u prep=%u txt=%u wprep=%u clr=%u bg=%u stat=%u(pic=%u pic0=%u) cats=%u rest=%u end=%u swap=%u | glyphs %u us / %d, shaping %u us / %d calls (%d harfbuzz)\n", (unsigned)(prof_t4 - prof_t0), prof_frame,
			      (unsigned)(prof_t1 - prof_t0), (unsigned)(prof_t2 - prof_t1), (unsigned)(dk[0] - prof_t2), (unsigned)(dk[1] - dk[0]), (unsigned)(dk[2] - dk[1]),
			      (unsigned)(dk[3] - dk[2]), (unsigned)(dk[4] - dk[3]), (unsigned)(dk[5] - dk[4]), (unsigned)(dk[8] - dk[4]), (unsigned)(dk[9] - dk[8]), (unsigned)(dk[6] - dk[5]), (unsigned)(dk[7] - dk[6]),
			      (unsigned)(prof_t3 - dk[7]), (unsigned)(prof_t4 - prof_t3), (unsigned)gly_us, gly_n, (unsigned)shp_us, shp_n, shp_hb);
		if (rc_shot[0] && !strcmp(rc_shot, "gameboot")) {      /* 15/12: kfreeze shows the real end picture of the PSP boot movie while a game starts */
			rc_shot[0] = 0;
			gb_pre_wait();
			if (gb_open()) {
				for (int i = 0; i < 200 && !gb_finished(); i++) gb_seek_time(3.0);
				if (gb_psv) { vita2d_free_texture(gb_psv); gb_psv = NULL; }   /* the console's own PSP logo (the Vita logo looked odd) */
				vita2d_start_drawing(); vita2d_clear_screen();
				gb_draw(1.0f);
				vita2d_end_drawing(); vita2d_wait_rendering_done(); vita2d_swap_buffers();
				sceDisplayWaitVblankStart(); sceDisplayWaitVblankStart();
				save_raw_frame("ux0:data/kfreeze/pic.raw");
				xlog("gameboot end picture saved for kfreeze (%d pictures)\n", gb_shown + 1);
				gb_close();                                    /* the next launch starts the movie from its first picture again */
			}
		}
		if (rc_shot[0] && (!strcmp(rc_shot, "bgonly") || !strcmp(rc_shot, "bgnow"))) {   /* bgnow: at the current time, then the whole menu at the next frame (menunow) */
			int now_ = !strcmp(rc_shot, "bgnow"); float bt_ = now_ ? t : 0.0f;        /* 17/12: the menu's background alone, as it is at t = 0 (start without the intro), for the boot animation's last picture */
			rc_shot[0] = 0;
			bg_wave_prepass(bt_);
			vita2d_start_drawing(); vita2d_clear_screen();
			bg_alpha = 1.0f; draw_background(bt_, month);
			vita2d_end_drawing(); vita2d_wait_rendering_done(); vita2d_swap_buffers();
			sceDisplayWaitVblankStart(); sceDisplayWaitVblankStart();
			if (now_) { save_screenshot("bgnow"); strcpy(rc_shot, "menunow"); t -= dt_s; }
			else { save_screenshot("bgonly"); save_raw_frame("ux0:data/VitaXMB/bgonly.raw"); }
			xlog("background alone saved (t = 0, month %d)\n", month);
		}
		{ static int ho_fc = -1; if (ho_fc < 0) { SceIoStat hst; ho_fc = sceIoGetstat(CONFIG_DIR "/hoshot", &hst) >= 0 ? 0 : 99; }   /* 18/12 diagnosis: frames 5 to 14 after a cold start, to catch the dark frame at the hand-over */
		  if (ho_fc < 99) { ho_fc++; if (ho_fc >= 5 && ho_fc <= 14 && !rc_shot[0]) { snprintf(rc_shot, sizeof(rc_shot), "ho%02d_w%d", ho_fc, adn_wait); sceKernelDelayThread(-50000 + 50000); save_screenshot(rc_shot); rc_shot[0] = 0; } if (ho_fc > 14) ho_fc = 99; } }
		if (rc_shot[0]) { sceKernelDelayThread(50000); save_screenshot(rc_shot); rc_shot[0] = 0; }
	}

	return 0;
}
