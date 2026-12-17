#pragma once

/*
 * appdb.h - the titles LiveArea shows, from the system's app database (ur0:shell/db/app.db, table tbl_appinfo_icon).
 *
 * The bubbles that Adrenaline's tools make for PSP and PS1 games carry a placeholder in param.sfo: TITLE is one letter ("L", "R", "T"),
 * and the name that LiveArea shows lives only in this database. The database is copied first (SceShell keeps it open), then read with the
 * system's SceSqlite module, whose C API is the usual sqlite3 one.
 */

#include <psp2/sysmodule.h>
#include <psp2/sqlite.h>

typedef struct sqlite3 sqlite3;
typedef struct sqlite3_stmt sqlite3_stmt;
int sqlite3_open_v2(const char *file, sqlite3 **db, int flags, const char *vfs);
int sqlite3_close(sqlite3 *db);
int sqlite3_prepare_v2(sqlite3 *db, const char *sql, int nbytes, sqlite3_stmt **stmt, const char **tail);
int sqlite3_bind_text(sqlite3_stmt *stmt, int idx, const char *text, int nbytes, void (*destructor)(void *));
int sqlite3_step(sqlite3_stmt *stmt);
const unsigned char *sqlite3_column_text(sqlite3_stmt *stmt, int col);
int sqlite3_finalize(sqlite3_stmt *stmt);
int sqlite3_column_int(sqlite3_stmt *stmt, int col);
#define APPDB_SQLITE_ROW 100
#define APPDB_SQLITE_OPEN_READONLY 1
#define APPDB_TRANSIENT ((void (*)(void *))-1)

#define APPDB_SRC  "ur0:shell/db/app.db"
#define APPDB_COPY CONFIG_DIR "/app.db.copy"

static void *appdb_malloc(int n) { return malloc((size_t)n); }
static void *appdb_realloc(void *p, int n) { return realloc(p, (size_t)n); }
static void appdb_free(void *p) { free(p); }

static int appdb_state;                 /* 0 not tried, 1 database open, -1 not available */
static sqlite3 *appdb;

#define APPDB_STAMP CONFIG_DIR "/app.db.stamp"

/* "size year-month-day hour:minute:second.micro" of the system's database: when it is the same as when the copy was made, the copy is still good
 * (copying several MB took most of a start-up). Any doubt (no stamp, no copy, other size) copies again. */
static int appdb_stamp(char *out, size_t n)
{
	SceIoStat st;
	if (sceIoGetstat(APPDB_SRC, &st) < 0) return 0;
	snprintf(out, n, "%u %d-%d-%d %d:%d:%d.%u", (unsigned)st.st_size, st.st_mtime.year, st.st_mtime.month, st.st_mtime.day,
	         st.st_mtime.hour, st.st_mtime.minute, st.st_mtime.second, (unsigned)st.st_mtime.microsecond);
	return 1;
}

static int appdb_copy_fresh(const char *stamp)
{
	SceIoStat cs, ss;
	char saved[80] = "";
	if (sceIoGetstat(APPDB_COPY, &cs) < 0 || cs.st_size <= 0) return 0;
	if (sceIoGetstat(APPDB_SRC, &ss) < 0 || (SceOff)cs.st_size != ss.st_size) return 0;
	SceUID f = sceIoOpen(APPDB_STAMP, SCE_O_RDONLY, 0);
	if (f < 0) return 0;
	int n = sceIoRead(f, saved, sizeof(saved) - 1);
	sceIoClose(f);
	if (n <= 0) return 0;
	saved[n] = 0;
	return strcmp(saved, stamp) == 0;
}

static int appdb_copy(void)
{
	char stamp[80];
	int have_stamp = appdb_stamp(stamp, sizeof(stamp));
	if (have_stamp && appdb_copy_fresh(stamp)) { TL("  appdb: copy still current"); return 1; }
	SceUID in = sceIoOpen(APPDB_SRC, SCE_O_RDONLY, 0);
	if (in < 0) return 0;
	sceIoRemove(APPDB_STAMP);                        /* a copy that is being made is never taken for a good one */
	SceUID out = sceIoOpen(APPDB_COPY, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
	if (out < 0) { sceIoClose(in); return 0; }
	static uint8_t buf[128 * 1024];
	int n, ok = 1;
	while ((n = sceIoRead(in, buf, sizeof(buf))) > 0)
		if (sceIoWrite(out, buf, n) != n) { ok = 0; break; }
	sceIoClose(in);
	sceIoClose(out);
	ok = ok && n >= 0;
	if (ok && have_stamp) {
		char again[80];
		if (appdb_stamp(again, sizeof(again)) && !strcmp(again, stamp)) {      /* the database did not change while it was copied */
			SceUID sf = sceIoOpen(APPDB_STAMP, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
			if (sf >= 0) { sceIoWrite(sf, stamp, strlen(stamp)); sceIoClose(sf); }
		}
	}
	return ok;
}

/* Opens the database (a copy of it, else the original) once per call of appdb_begin(). */
static void appdb_tc_reset(void);
static void appdb_begin(void)
{
	appdb_tc_reset();
	if (appdb) { sqlite3_close(appdb); appdb = NULL; }
	appdb_state = 0;
}

/* Loads the system's SQLite module once (the app database and the trophy database both use it). */
static int sql_ready;
static int sql_init(void)
{
	if (sql_ready) return sql_ready > 0;
	sql_ready = -1;
	if (sceSysmoduleLoadModule(SCE_SYSMODULE_SQLITE) < 0) { trace("appdb: SceSqlite did not load\n"); return 0; }
	/* the module has no allocator of its own: without one every open fails with SQLITE_NOMEM (7) */
	static SceSqliteMallocMethods mm = { appdb_malloc, appdb_realloc, appdb_free };
	int cr = sceSqliteConfigMallocMethods(&mm);
	trace("appdb: allocator set -> %08x\n", cr);
	sql_ready = 1;
	return 1;
}

static int appdb_open(void)
{
	if (appdb_state) return appdb_state > 0;
	appdb_state = -1;
	if (!sql_init()) return 0;
	const char *path = appdb_copy() ? APPDB_COPY : APPDB_SRC;
	int r = sqlite3_open_v2(path, &appdb, APPDB_SQLITE_OPEN_READONLY, NULL);
	trace("appdb: open %s -> %d\n", path, r);
	if (r != 0) { if (appdb) { sqlite3_close(appdb); appdb = NULL; } return 0; }
	appdb_state = 1;
	return 1;
}

/* The titles already read from the database, kept in a file next to the copy for as long as the database's stamp is the same: the next start
 * does not even load the SQLite module (the module and the open cost ~300 ms). Format: the stamp on line 1, then "titleid<TAB>title". */
#define APPDB_TITLES CONFIG_DIR "/app.titles"
#define APPDB_TMAX 48
static struct { char id[16]; char title[64]; } appdb_tc[APPDB_TMAX];
static int appdb_tn, appdb_tc_loaded, appdb_tc_ok;
static char appdb_tc_stamp[80];

static void appdb_tc_reset(void) { appdb_tc_loaded = 0; }

static void appdb_tc_load(void)
{
	appdb_tc_loaded = 1;
	appdb_tn = 0;
	appdb_tc_ok = appdb_stamp(appdb_tc_stamp, sizeof(appdb_tc_stamp));
	if (!appdb_tc_ok) return;
	FILE *f = fopen(APPDB_TITLES, "rb");
	if (!f) return;
	char line[160];
	if (!fgets(line, sizeof(line), f) || (line[strcspn(line, "\r\n")] = 0, strcmp(line, appdb_tc_stamp) != 0)) { fclose(f); return; }
	while (appdb_tn < APPDB_TMAX && fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		char *tab = strchr(line, '\t');
		if (!tab || tab == line || !tab[1] || tab - line >= (int)sizeof(appdb_tc[0].id)) continue;
		*tab = 0;
		snprintf(appdb_tc[appdb_tn].id, sizeof(appdb_tc[0].id), "%s", line);
		snprintf(appdb_tc[appdb_tn].title, sizeof(appdb_tc[0].title), "%s", tab + 1);
		appdb_tn++;
	}
	fclose(f);
}

static void appdb_tc_add(const char *id, const char *title)
{
	if (!appdb_tc_ok || appdb_tn >= APPDB_TMAX || strlen(id) >= sizeof(appdb_tc[0].id) || strchr(title, '\t') || strchr(title, '\n') || strchr(title, '\r')) return;
	snprintf(appdb_tc[appdb_tn].id, sizeof(appdb_tc[0].id), "%s", id);
	snprintf(appdb_tc[appdb_tn].title, sizeof(appdb_tc[0].title), "%s", title);
	appdb_tn++;
	FILE *f = fopen(APPDB_TITLES, "wb");
	if (!f) return;
	fprintf(f, "%s\n", appdb_tc_stamp);
	for (int i = 0; i < appdb_tn; i++) fprintf(f, "%s\t%s\n", appdb_tc[i].id, appdb_tc[i].title);
	fclose(f);
}

/* The title LiveArea shows for a title id; 1 and out filled when the database knows it. */
static int appdb_title_db(const char *titleid, char *out, size_t n);
static int appdb_title(const char *titleid, char *out, size_t n)
{
	if (!appdb_tc_loaded) appdb_tc_load();
	for (int i = 0; i < appdb_tn; i++)
		if (!strcmp(appdb_tc[i].id, titleid)) { snprintf(out, n, "%s", appdb_tc[i].title); return 1; }
	if (!appdb_title_db(titleid, out, n)) return 0;
	appdb_tc_add(titleid, out);
	return 1;
}

static int appdb_title_db(const char *titleid, char *out, size_t n)
{
	if (!appdb_open()) return 0;
	sqlite3_stmt *st = NULL;
	if (sqlite3_prepare_v2(appdb, "SELECT title FROM tbl_appinfo_icon WHERE titleId = ?1 LIMIT 1", -1, &st, NULL) != 0 || !st) return 0;
	int found = 0;
	sqlite3_bind_text(st, 1, titleid, -1, APPDB_TRANSIENT);
	if (sqlite3_step(st) == APPDB_SQLITE_ROW) {
		const unsigned char *t = sqlite3_column_text(st, 0);
		if (t && t[0]) { snprintf(out, n, "%s", (const char *)t); found = 1; }
	}
	sqlite3_finalize(st);
	trace("appdb: %s -> %s\n", titleid, found ? out : "(none)");
	return found;
}
