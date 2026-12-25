#pragma once

/* ---- Options > Search Games: every app and game of the lists whose name has the words typed, shown like a folder (M_SEARCH) ----
 * The words can be in any order and anywhere in the name; capitals, accents and punctuation do not count ("pokemon" finds "Pokémon",
 * "spiderman" finds "Spider-Man"). Retro games that were never placed are in no list, so they are not found either. */

#define SEARCH_WORDS 8
static char search_q[64];                  /* what the list shows now; empty: nothing was searched yet */
static int search_owner = CAT_GAME;        /* the column the search was opened from: the results sit in it */

/* U+00C0..U+017F without their accents */
static const char search_latin[] =
	"aaaaaaaceeeeiiiidnooooo ouuuuypsaaaaaaaceeeeiiiidnooooo ouuuuypy"
	"aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";

/* One character as it is compared: 0 for one that does not count, ' ' between words. */
static unsigned search_fold_char(unsigned c)
{
	if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0;                            /* full-width letters and digits */
	if (c >= 'A' && c <= 'Z') return c + 32;
	if (c < 0x80) return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ? c : (c == ' ' || c == '_' ? ' ' : 0);
	if (c >= 0xC0 && c <= 0x17F) return (unsigned char)search_latin[c - 0xC0];
	if (c == 0xA0 || c == 0x3000) return ' ';
	if (c < 0xC0 || (c >= 0x300 && c <= 0x36F) || (c >= 0x2000 && c <= 0x214F) || c == 0x3001 || c == 0x3002 || c == 0x30FB) return 0;       /* signs, combining accents, (TM) */
	if (c >= 0x391 && c <= 0x3A9) return c + 0x20;                          /* Greek and Cyrillic capitals */
	if (c >= 0x410 && c <= 0x42F) return c + 0x20;
	if (c == 0x401 || c == 0x451) return 0x435;
	if (c >= 0x400 && c <= 0x40F) return c + 0x50;
	if (c >= 0x30A1 && c <= 0x30F6) return c - 0x60;                        /* katakana as hiragana */
	return c;
}

static void search_fold(char *d, size_t n, const char *s)
{
	size_t o = 0;
	const unsigned char *u = (const unsigned char *)s;
	while (*u && o + 4 < n) {
		unsigned c;
		if (u[0] < 0x80) { c = u[0]; u += 1; }
		else if ((u[0] & 0xE0) == 0xC0 && u[1]) { c = ((u[0] & 0x1Fu) << 6) | (u[1] & 0x3Fu); u += 2; }
		else if ((u[0] & 0xF0) == 0xE0 && u[1] && u[2]) { c = ((u[0] & 0x0Fu) << 12) | ((u[1] & 0x3Fu) << 6) | (u[2] & 0x3Fu); u += 3; }
		else { u += 1; continue; }
		c = search_fold_char(c);
		if (!c) continue;
		if (c < 0x80) d[o++] = (char)c;
		else if (c < 0x800) { d[o++] = (char)(0xC0 | (c >> 6)); d[o++] = (char)(0x80 | (c & 0x3F)); }
		else { d[o++] = (char)(0xE0 | (c >> 12)); d[o++] = (char)(0x80 | ((c >> 6) & 0x3F)); d[o++] = (char)(0x80 | (c & 0x3F)); }
	}
	d[o] = 0;
}

/* Cuts the folded query into its words; returns how many (0: nothing to look for). */
static int search_words(char *q, const char **w)
{
	int n = 0;
	for (char *p = strtok(q, " "); p && n < SEARCH_WORDS; p = strtok(NULL, " ")) w[n++] = p;
	return n;
}

static int search_match(const char *title, const char *const *w, int nw)
{
	char t[160];
	search_fold(t, sizeof(t), title);
	for (int i = 0; i < nw; i++) if (!strstr(t, w[i])) return 0;
	return nw > 0;
}

static int search_count(const char *query)
{
	char q[160];
	const char *w[SEARCH_WORDS];
	int n = 0;
	search_fold(q, sizeof(q), query);
	int nw = search_words(q, w);
	for (int i = 0; i < n_all; i++) n += search_match(all_apps[i].title, w, nw);
	return n;
}

/* (Re)fills the list from search_q, in the order of the other lists (by name). */
static void search_fill(void)
{
	Menu *mn = &menus[M_SEARCH];
	char q[160];
	const char *w[SEARCH_WORDS];
	int need = search_count(search_q);
	search_fold(q, sizeof(q), search_q);
	int nw = search_words(q, w);
	clear_menu(M_SEARCH);
	loader_pause = 1;
	while (loader_busy) sceKernelDelayThread(1000);
	if (need > mn->cap) {                      /* a larger array takes over; the old one stays allocated, as in rebuild_host_col */
		int ncap = mn->cap > 0 ? mn->cap : MAX_ITEMS;
		while (ncap < need) ncap *= 2;
		Item *nb = (Item *)calloc((size_t)ncap, sizeof(Item));
		if (nb) { mn->items = nb; mn->cap = ncap; }
	}
	for (int i = 0; i < n_all; i++)
		if (search_match(all_apps[i].title, w, nw)) menu_add_app(M_SEARCH, &all_apps[i]);
	if (mn->count == 0)                        /* the last result was uninstalled or renamed while the list is open */
		{ int keep = items_tr; items_tr = 3; add_item(M_SEARCH, KIND_INFO, "No games found", "", NULL, tex_folder); items_tr = keep; }
	if (mn->sel >= mn->count) mn->sel = mn->count - 1;
	if (mn->sel < 0) mn->sel = 0;
	mn->pos = (float)mn->sel;
	loader_pause = 0;
}

/* A new search. Returns 0, and leaves the list as it was, when no name fits. */
static int search_start(const char *query)
{
	if (!search_count(query)) return 0;
	snprintf(search_q, sizeof(search_q), "%s", query);
	menus[M_SEARCH].sel = 0;
	search_fill();
	return 1;
}

/* The installed apps changed (a move, a rename, an uninstall, a new scan): the results follow. */
static void search_refresh(void)
{
	if (search_q[0]) search_fill();
}
