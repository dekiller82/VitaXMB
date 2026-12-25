#pragma once

/* Each app's param.sfo was opened twice on every start (about 40 files on the memory card, 0.6 s) and LiveArea's database was opened
 * whenever its stamp moved, which every game launch does. The result is now kept per folder in apps.cache, keyed by the folder's own date:
 * a folder that is the same as last time is not read at all. A bubble whose real name could not be found is not kept, so it is looked up again. */
#define APPS_CACHE CONFIG_DIR "/apps.cache"
#define APPS_CMAX 1024
typedef struct { char dir[16]; char key[24]; char title[64]; char tid[16]; } AppC;
static AppC *apps_c;
static int apps_cn;
static void apps_cache_load(void)
{
	if (!apps_c) apps_c = calloc(APPS_CMAX, sizeof(AppC));
	apps_cn = 0;
	if (!apps_c) return;
	FILE *f = fopen(APPS_CACHE, "rb");
	if (!f) return;
	char line[160];
	if (!fgets(line, sizeof(line), f) || strncmp(line, "VXAPPS1", 7)) { fclose(f); return; }
	while (apps_cn < APPS_CMAX && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		char *f1 = line, *f2 = strchr(f1, '\t'); if (!f2) continue; *f2++ = 0;
		char *f3 = strchr(f2, '\t'); if (!f3) continue; *f3++ = 0;
		char *f4 = strchr(f3, '\t'); if (!f4) continue; *f4++ = 0;
		AppC *c = &apps_c[apps_cn++];
		snprintf(c->dir, sizeof(c->dir), "%s", f1); snprintf(c->key, sizeof(c->key), "%s", f2);
		snprintf(c->title, sizeof(c->title), "%s", f3); snprintf(c->tid, sizeof(c->tid), "%s", f4);
	}
	fclose(f);
}
static void app_key(char *out, size_t n, const SceDateTime *d)
{
	snprintf(out, n, "%04u%02u%02u%02u%02u%02u%06u", d->year, d->month, d->day, d->hour, d->minute, d->second, (unsigned)d->microsecond);
}

static void scan_apps(void)
{
	clear_menu(M_MEMCARD);
	Menu *mn = &menus[M_MEMCARD];
	if (!all_apps) all_apps = (Item *)calloc(GAME_MAX, sizeof(Item));
	appdb_begin();                                   /* a fresh copy of LiveArea's database for this scan, if a title needs it */
	TL("  scan_apps: start (appdb_begin)");

	apps_cache_load();
	AppC *nw = malloc(APPS_CMAX * sizeof(AppC));
	int nwn = 0, changed = 0, next = 0;
	SceUID dfd = sceIoDopen("ux0:app");
	if (dfd >= 0) {
		SceIoDirent ent;
		memset(&ent, 0, sizeof(ent));
		while (sceIoDread(dfd, &ent) > 0) {
			if (strcmp(ent.d_name, OWN_TITLEID) != 0 && strlen(ent.d_name) < 16 &&
			    SCE_S_ISDIR(ent.d_stat.st_mode)) {
				char path[128], title[64] = "", tid[16] = "", key[24];
				app_key(key, sizeof(key), &ent.d_stat.st_mtime);
				int have = 0, keep = 1, fresh = 0;
				for (int k = 0; k < apps_cn; k++) {                 /* the folders come in the same order as last time: look where the last one was found first */
					int ci = (next + k) % apps_cn;
					if (!strcmp(apps_c[ci].dir, ent.d_name) && !strcmp(apps_c[ci].key, key)) {
						snprintf(title, sizeof(title), "%s", apps_c[ci].title); snprintf(tid, sizeof(tid), "%s", apps_c[ci].tid); have = 1; next = ci + 1; break;
					}
				}
				snprintf(path, sizeof(path), "ux0:app/%s/sce_sys/param.sfo", ent.d_name);
				if (!have && sfo_get_string(path, "TITLE", title, sizeof(title))) {
					/* the bubbles Adrenaline's tools make for PSP and PS1 games keep one letter in param.sfo; LiveArea's own database has the name */
					if (strlen(title) <= 1 || !strncmp(ent.d_name, "PSPEMU", 6)) {
						char real[64];
						if (appdb_title(ent.d_name, real, sizeof(real))) snprintf(title, sizeof(title), "%s", real);
						else keep = 0;
					}
					clean_title(title);
					if (!sfo_get_string(path, "TITLE_ID", tid, sizeof(tid)))
						snprintf(tid, sizeof(tid), "%s", ent.d_name);
					have = 1; fresh = 1;
				}
				if (have && keep && nw && nwn < APPS_CMAX && !strchr(title, '\t')) {
					AppC *c = &nw[nwn++];
					changed |= fresh;
					snprintf(c->dir, sizeof(c->dir), "%s", ent.d_name); snprintf(c->key, sizeof(c->key), "%s", key);
					snprintf(c->title, sizeof(c->title), "%s", title); snprintf(c->tid, sizeof(c->tid), "%s", tid);
				}
				if (have) {
					Item *it = add_item(M_MEMCARD, KIND_APP, title, tid, ent.d_name, tex_game_s);
					if (it) {
						/* LiveArea's plain copy lives in ur0:appmeta; the files under ux0:app
						 * and ux0:appmeta are encrypted for retail titles. */
						snprintf(it->icon_path, sizeof(it->icon_path),
						         "ur0:appmeta/%s/icon0.png", ent.d_name);
						snprintf(it->icon_path2, sizeof(it->icon_path2),
						         "ux0:app/%s/sce_sys/icon0.png", ent.d_name);
						snprintf(it->pic_path, sizeof(it->pic_path),
						         "ur0:appmeta/%s/pic0.png", ent.d_name);
						snprintf(it->meta_dir, sizeof(it->meta_dir),
						         "ur0:appmeta/%s/livearea/contents/", ent.d_name);
					}
				}
			}
			memset(&ent, 0, sizeof(ent));
		}
		sceIoDclose(dfd);
		if (nw && (changed || nwn != apps_cn)) {                    /* an app came, went or changed: the cache is written again */
			FILE *cf = fopen(APPS_CACHE ".tmp", "wb");
			if (cf) {
				fprintf(cf, "VXAPPS1\n");
				for (int i = 0; i < nwn; i++) fprintf(cf, "%s\t%s\t%s\t%s\n", nw[i].dir, nw[i].key, nw[i].title, nw[i].tid);
				fclose(cf);
				sceIoRemove(APPS_CACHE); sceIoRename(APPS_CACHE ".tmp", APPS_CACHE);
			}
		}
	}
	free(nw);
	free(apps_c); apps_c = NULL; apps_cn = 0;
	TL(appdb_state ? "  scan_apps: ux0:app dir+sfo done (appdb used)" : "  scan_apps: ux0:app dir+sfo done (appdb not used)");
	scan_psp_games();                                 /* the games of Adrenaline's folders, with or without a bubble */
	TL("  scan_apps: scan_psp_games");
	scan_psm_games();                                 /* PlayStation Mobile games: ux0:psm, with a bubble in ur0:appmeta */
	TL("  scan_apps: scan_psm_games");
	qsort(mn->items, mn->count, sizeof(Item), item_cmp);
	n_all = mn->count;
	if (all_apps) memcpy(all_apps, mn->items, n_all * sizeof(Item));
	else n_all = 0;
	TL("  scan_apps: sorted");
	retro_scan();                                     /* the ROMs of RetroArch's playlists and RetroFlow's folders wait as records; the placed ones become apps */
	TL("  scan_apps: retro_scan");
	retro_add_placed();
	psp_place_new();                                  /* PSP / PS1 games seen for the first time go where the others are */
	renames_apply();                                  /* the names the user gave */
	if (all_apps) qsort(all_apps, n_all, sizeof(Item), item_cmp);
	TL("  scan_apps: renames+placed");
	rebuild_game_lists();
	TL("  scan_apps: rebuild_game_lists");
}

static void scan_saves(void)
{
	clear_menu(M_SAVES);
	Menu *mn = &menus[M_SAVES];

	SceUID dfd = sceIoDopen("ux0:user/00/savedata");
	if (dfd >= 0) {
		SceIoDirent ent;
		memset(&ent, 0, sizeof(ent));
		while (sceIoDread(dfd, &ent) > 0) {
			if (strlen(ent.d_name) < 16 && SCE_S_ISDIR(ent.d_stat.st_mode)) {
				char path[128], title[64] = "", sub[48] = "";
				snprintf(path, sizeof(path), "ux0:user/00/savedata/%s/sce_sys/param.sfo", ent.d_name);
				if (sfo_get_string(path, "TITLE", title, sizeof(title))) {
					clean_title(title);
					if (!sfo_get_string(path, "SUB_TITLE", sub, sizeof(sub)))
						snprintf(sub, sizeof(sub), "%s", ent.d_name);
					clean_title(sub);
					Item *it = add_item(M_SAVES, KIND_INFO, title, sub, ent.d_name, tex_savedata_s);
					if (it) {
						snprintf(it->icon_path, sizeof(it->icon_path),
						         "ux0:user/00/savedata/%s/sce_sys/icon0.png", ent.d_name);
						snprintf(it->icon_path2, sizeof(it->icon_path2),
						         "ur0:appmeta/%s/icon0.png", ent.d_name);
					}
				}
			}
			memset(&ent, 0, sizeof(ent));
		}
		sceIoDclose(dfd);
	}
	qsort(mn->items, mn->count, sizeof(Item), item_cmp);
	if (mn->count == 0)
		{ int keep = items_tr; items_tr = 3; add_item(M_SAVES, KIND_INFO, "No saved data", "Nothing in ux0:user/00/savedata", NULL, tex_savedata_s); items_tr = keep; }
	if (mn->sel >= mn->count) mn->sel = 0;
}

/* Secondary storage that shows up next to ux0: when a storage manager (StorageMgr, YAMT, ...) mounts
 * an SD2Vita or the original memory card elsewhere. A device counts if the system can report its size. */
static int extra_devs(char devs[4][8])
{
	/* A card is "there" when its root can be opened. (sceAppMgrGetDevInfo only answers for ux0:, and
	 * the names of the missing devices fail with ENODEV, so this is a reliable test.) */
	static const char *cand[4] = { "uma0:", "imc0:", "xmc0:", "grw0:" };
	int n = 0;
	for (int i = 0; i < 4; i++) {
		SceUID d = sceIoDopen(cand[i]);
		if (d >= 0) { sceIoDclose(d); snprintf(devs[n++], 8, "%s", cand[i]); }
	}
	return n;
}

/* Capacity and free space of any mounted device (VitaShell uses the same devctl). */
static int dev_space(const char *dev, uint64_t *max_size, uint64_t *free_size)
{
	if (sceAppMgrGetDevInfo(dev, max_size, free_size) >= 0 && *max_size) return 1;
	SceIoDevInfo info;
	memset(&info, 0, sizeof(info));
	if (sceIoDevctl(dev, 0x3001, NULL, 0, &info, sizeof(info)) >= 0 && info.max_size) {
		*max_size = info.max_size;
		*free_size = info.free_size;
		return 1;
	}
	return 0;
}
