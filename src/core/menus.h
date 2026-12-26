#pragma once

static void build_menus(void)
{
	items_tr = 3;                                                   /* the UI's own words: shown through T() */
	/* Settings: the PSP's own groups, wired to what exists on a Vita */
	Item *nu = add_item(CAT_SETTINGS, KIND_PAGE, "Network Update", "", NULL, tex_launch);      /* first in Settings, as on the PSP */
	if (nu) nu->value_id = PAGE_UPDATE;
	add_folder(CAT_SETTINGS, "System Settings", "", M_SYSSET, tex_psp);
	add_folder(CAT_SETTINGS, "Theme Settings", "", M_THEMESET, tex_theme);
	add_folder(CAT_SETTINGS, "Network Settings", "", M_NETSET, tex_net_s);
	add_folder(CAT_SETTINGS, "VitaXMB Settings", "", M_VITAXMB, tex_launch);
	add_item(CAT_SETTINGS, KIND_EXIT, "Exit to LiveArea", "", NULL, tex_exit);

	Item *pg = add_item(M_SYSSET, KIND_PAGE, "System Information", "", NULL, tex_psp);
	if (pg) pg->value_id = PAGE_SYSINFO;
	add_value(M_SYSSET, "System Language", SET_LANG, tex_psp);
	add_uri(M_SYSSET, "Vita System Settings", "settings_dlg:", tex_psp);
	add_uri(M_SYSSET, "System Update", "settings_dlg:updater", tex_psp);

	add_value(M_THEMESET, "Color", SET_THEME, tex_theme);
	add_value(M_THEMESET, "Custom Theme (beta)", SET_CUSTOM, tex_theme);
	add_uri(M_THEMESET, "Vita Themes", "settings_dlg:custom_themes", tex_theme);

	add_uri(M_NETSET, "Wi-Fi Settings", "settings_dlg:wifi", tex_net_s);
	add_uri(M_NETSET, "Sign In to PlayStation Network", "settings_dlg:signin", tex_net_s);

	add_value(M_VITAXMB, "Clock Format", SET_CLOCK, tex_date);
	add_value(M_VITAXMB, "Battery Percentage", SET_BATTPCT, tex_date);
	add_value(M_VITAXMB, "Sound Effects", SET_SOUND, tex_music_s);
	add_value(M_VITAXMB, "Startup Animation", SET_STARTUP, tex_launch);
	add_value(M_VITAXMB, "Game Boot Logo", SET_BOOTLOGO, tex_launch);
	add_value(M_VITAXMB, "No LiveArea Plugin (beta)", SET_NOLA, tex_launch);
	add_value(M_VITAXMB, "Skip Lock Screen", SET_LOCKSKIP, tex_launch);
	add_value(M_VITAXMB, "Quit Game Panel (beta)", SET_QUITPANEL, tex_launch);
	add_value(M_VITAXMB, "Arrange Columns", SET_COLUMNS, tex_folder);
	add_value(M_VITAXMB, "Organize Apps", SET_ORGANIZE, tex_folder);
	add_value(M_VITAXMB, "Sort Apps into Columns", SET_SORT, tex_folder);
	add_value(M_VITAXMB, "Confirmation Dialogs", SET_CONFIRM, tex_usb);
	add_value(M_VITAXMB, "Confirm Button", SET_CONFIRMBTN, tex_usb);
	add_value(M_VITAXMB, "Game Launch Method", SET_LAUNCH, tex_launch);
	add_value(M_VITAXMB, "Retro Games Launcher", SET_RETRO, tex_launch);
	add_value(M_VITAXMB, "Photo Category", SET_SHOW + CAT_PHOTO, tex_photo_s);
	add_value(M_VITAXMB, "Music Category", SET_SHOW + CAT_MUSIC, tex_music_s);
	add_value(M_VITAXMB, "Video Category", SET_SHOW + CAT_VIDEO, tex_video_s);
	add_value(M_VITAXMB, "Network Category", SET_SHOW + CAT_NETWORK, tex_net_s);
	add_value(M_VITAXMB, "Emulators Category", SET_SHOW + CAT_EMU, tex_game_s);
	add_value(M_VITAXMB, "Utilities Category", SET_SHOW + CAT_UTIL, tex_psp);
	add_value(M_VITAXMB, "Extra Storage (beta)", SET_EXTRA, tex_ms_s);
	add_value(M_VITAXMB, "Check for Updates at Start", SET_AUTOUPDATE, tex_launch);
	add_value(M_VITAXMB, "Decrypt Artwork (beta)", SET_ART, tex_photo_s);
	theme_item_update();

	/* Photo / Music / Video open the Vita's own apps */
	{
		Item *ph = add_uri(CAT_PHOTO, "Memory Stick™", "photo:browse?category=ALL", tex_ms_s);
		if (ph) snprintf(ph->sub, sizeof(ph->sub), "Open in Photos");
	}
	add_folder(CAT_MUSIC, "Memory Stick™", "", M_TRACKS, tex_ms_s);
	/* the music and video lists are read after the first frame (late_scan_tick, main.c) */
	TL(" menus: scan_music");
	add_folder(CAT_VIDEO, "Memory Stick™", "", M_VIDEOS, tex_ms_s);
	TL(" menus: scan_videos");

	/* Network: the Vita's online apps */
	/* System apps are opened with their own URI schemes: starting them by title ID
	 * (psgm:play?titleid=NPXS...) makes the system show error C2-12570-5. */
	add_uri(CAT_NETWORK, "Internet Browser", "wbapp0:", tex_browser);
	add_uri(CAT_NETWORK, "PlayStation Store", "psns:browse?category=STORE-MSF73008-VITAGAMES", tex_net_s);
	add_uri(CAT_NETWORK, "Party", "pspy:", tex_sharing);
	add_uri(CAT_NETWORK, "Messages", "psnmsg:", tex_rss);
	add_uri(CAT_NETWORK, "Near", "near:", tex_remote);

	Item *it;
	it = add_item(CAT_GAME, KIND_FOLDER, "Saved Data Utility", "", NULL, tex_savedata_s);
	if (it) it->submenu = M_SAVES;
	it = add_item(CAT_GAME, KIND_FOLDER, "Memory Stick™", "", NULL, tex_ms_s);
	if (it) it->submenu = M_MEMCARD;
	it = add_item(CAT_GAME, KIND_FOLDER, "Trophy Collection", "", NULL, tex_trophy);
	if (it) it->submenu = M_TROPHY;
	menus[CAT_GAME].sel = 1;
	items_tr = 0;
	for (int c = 0; c < CAT_COUNT; c++) col_fixed[c] = menus[c].count;       /* what each column has of its own: the placed folders and apps come after it */


	TL(" menus: lists built");
	columns_load();
	folders_load();
	TL(" menus: columns+folders loaded");
	scan_apps();
	TL(" menus: scan_apps total");
	/* the saved-data list is read after the first frame as well (late_scan_tick, main.c) */
	update_game_counts();
	TL(" menus: update_game_counts");
}

/* Icon art is decoded on a worker thread (file I/O + PNG decode + downscale are far too slow for
 * the render thread: they caused 40-370 ms hitches while scrolling). This function only decides
 * which rows want art, and uploads finished pixels, a couple per frame. */
