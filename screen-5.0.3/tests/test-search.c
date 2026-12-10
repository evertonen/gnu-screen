/*
 * This file is part of GNU screen.
 *
 * GNU screen is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3, or (at your option)
 * any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program (see the file COPYING); if not, see
 * <http://www.gnu.org/licenses>.
 *
 ****************************************************************
 */

/*
 * Copy mode search tests. The real search.o runs against a fake window
 * and every search is checked against an oracle that works on whole
 * lines of text, sharing nothing with how search.c walks the window.
 *
 * Literal search always runs. Its oracle compares the pattern at every
 * offset of a line. Regex search runs when it's enabled and libc is glibc;
 * its oracle only uses plain anchored regexec() calls on whole lines, so
 * it shares nothing with the line building, offsets or REG_STARTEND and
 * REG_NOTBOL handling either. It counts positions in the characters
 * regexec() sees, while search.c works with bytes, which matters for the
 * UTF-8 windows searched in both the C and a UTF-8 locale.
 *
 * SEARCH_TEST_SEED and SEARCH_TEST_ROUNDS override the random stress.
 */

#include "config.h"

#include <ctype.h>
#include <locale.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../search.h"
#include "../mark.h"
#include "../layer.h"
#include "signature.h"
#include "macros.h"

/*
 * Regex tests need glibc: the malloc mock, "\<" and "\b", and the exact
 * word boundaries that REG_STARTEND gives are all expected there.
 */
#if defined(ENABLE_REGEX_SEARCH) && defined(__GLIBC__)
#define REGEX_TESTS 1
#include <dlfcn.h>
#include <regex.h>
#endif

SIGNATURE_CHECK(Search, void, (int));

/* What search.o needs from the rest of screen */

Layer *flayer;
Window *fore;
char strnomem[] = "Out of memory.";

static struct markdata md;
static void (*input_fin)(char *, size_t, void *);
static char lastmsg[512];
static bool moved;

void Input(char *prompt, size_t len, int mode, void (*fin)(char *, size_t, void *), char *priv, int data)
{
	(void)prompt; (void)len; (void)mode; (void)priv; (void)data;
	input_fin = fin;
}

void inp_setprompt(char *p, char *s)
{
	(void)p; (void)s;
}

void LGotoPos(Layer *l, int x, int y)
{
	(void)l; (void)x; (void)y;
}

void LMsg(int err, const char *fmt, ...)
{
	va_list ap;

	(void)err;
	va_start(ap, fmt);
	vsnprintf(lastmsg, sizeof(lastmsg), fmt, ap);
	va_end(ap);
}

void revto(int tx, int ty)
{
	md.cx = tx;
	md.cy = ty;
	moved = true;
}

void revto_line(int tx, int ty, int line)
{
	(void)line;
	revto(tx, ty);
}

/* Combining sequences live in cells as 0xd800 + index, like in encoding.c */
static struct {
	uint32_t c1, c2;
} combs[256];
static int ncombs;

static size_t utf8_put(char *p, uint32_t c)
{
	if (c < 0x80) {
		if (p)
			p[0] = c;
		return 1;
	}
	if (c < 0x800) {
		if (p) {
			p[0] = 0xc0 | c >> 6;
			p[1] = 0x80 | (c & 0x3f);
		}
		return 2;
	}
	if (c < 0x10000) {
		if (p) {
			p[0] = 0xe0 | c >> 12;
			p[1] = 0x80 | (c >> 6 & 0x3f);
			p[2] = 0x80 | (c & 0x3f);
		}
		return 3;
	}
	if (p) {
		p[0] = 0xf0 | c >> 18;
		p[1] = 0x80 | (c >> 12 & 0x3f);
		p[2] = 0x80 | (c >> 6 & 0x3f);
		p[3] = 0x80 | (c & 0x3f);
	}
	return 4;
}

size_t ToUtf8_comb(char *p, uint32_t c)
{
	size_t l;

	if (c >= 0xd800 && c < 0xd800 + (uint32_t)ncombs) {
		l = ToUtf8_comb(p, combs[c - 0xd800].c1);
		return l + utf8_put(p ? p + l : NULL, combs[c - 0xd800].c2);
	}
	return utf8_put(p, c);
}

/* Decode the character at s into *c and return its length */
static int utf8_get(const char *s, uint32_t *c)
{
	const unsigned char *u = (const unsigned char *)s;

	if (u[0] < 0x80) {
		*c = u[0];
		return 1;
	}
	if (u[0] < 0xe0) {
		*c = (u[0] & 0x1f) << 6 | (u[1] & 0x3f);
		return 2;
	}
	if (u[0] < 0xf0) {
		*c = (u[0] & 0x0f) << 12 | (u[1] & 0x3f) << 6 | (u[2] & 0x3f);
		return 3;
	}
	*c = (u[0] & 0x07) << 18 | (u[1] & 0x3f) << 12 | (u[2] & 0x3f) << 6 | (u[3] & 0x3f);
	return 4;
}

/* Enough of the double width ranges for the characters used here */
static bool is_wide(uint32_t c)
{
	return (c >= 0x1100 && c <= 0x115f) || (c >= 0x2e80 && c <= 0xa4cf)
	    || (c >= 0xac00 && c <= 0xd7a3) || (c >= 0xf900 && c <= 0xfaff)
	    || (c >= 0xff00 && c <= 0xff60) || (c >= 0x1f300 && c <= 0x1f64f);
}

static bool is_combining(uint32_t c)
{
	return c >= 0x300 && c <= 0x36f;
}

/* Screen model: logical lines laid out into rows of the fake window */

struct model {
	int w, h, hist, histidx, rows;
	bool utf8;		/* a UTF-8 window */
	int nlines;
	int *sy, *ey;		/* rows spanned by each logical line */
	uint32_t **cells;	/* each line padded with blanks to whole rows */
	char **text;		/* the cells as bytes, for literal search */
	int *len;		/* cells in each line */
};

static Layer layer;
static Window win;
static struct model m;
static const char *cur_pat = "";
static bool use_oracle = true;
static uint64_t rng_state, round_seed;

static uint64_t rng(void)
{
	rng_state ^= rng_state << 13;
	rng_state ^= rng_state >> 7;
	rng_state ^= rng_state << 17;
	return rng_state;
}

static int rnd(int n)
{
	return n > 0 ? (int)(rng() % (uint64_t)n) : 0;
}

static void free_model(void)
{
	int i;

	for (i = 0; i < m.hist; i++) {
		free(win.w_hlines[i].image);
		free(win.w_hlines[i].font);
	}
	for (i = 0; i < m.h; i++) {
		free(win.w_mlines[i].image);
		free(win.w_mlines[i].font);
	}
	free(win.w_hlines);
	free(win.w_mlines);
	for (i = 0; i < m.nlines; i++) {
		free(m.text[i]);
		free(m.cells[i]);
	}
	free(m.text);
	free(m.cells);
	free(m.sy);
	free(m.ey);
	free(m.len);
	memset(&m, 0, sizeof(m));
	win.w_hlines = win.w_mlines = NULL;
}

/*
 * Lay the given lines out from the top, cutting off whatever doesn't fit.
 * In a UTF-8 window lines are UTF-8, and like in screen double width
 * characters take two cells and move to the next row rather than straddle
 * two, while combining marks join the cell before them.
 */
static void load_model(int w, int h, int hist, int histidx, const char **lines, int nlines, bool utf8)
{
	int i, y, x, k, last, rows, n, ncells, cap = nlines + hist + h;
	uint32_t *cells, c;

	free_model();
	m.w = w;
	m.h = h;
	m.hist = hist;
	m.histidx = hist ? histidx % hist : 0;
	m.rows = hist + h;
	m.utf8 = utf8;
	m.sy = calloc(cap, sizeof(int));
	m.ey = calloc(cap, sizeof(int));
	m.len = calloc(cap, sizeof(int));
	m.text = calloc(cap, sizeof(char *));
	m.cells = calloc(cap, sizeof(uint32_t *));
	ncombs = 0;

	memset(&win, 0, sizeof(win));
	win.w_width = w;
	win.w_height = h;
	win.w_histheight = hist;
	win.w_histidx = m.histidx;
	win.w_encoding = utf8 ? UTF8 : 0;
	win.w_hlines = calloc(hist ? hist : 1, sizeof(struct mline));
	win.w_mlines = calloc(h, sizeof(struct mline));
	fore = &win;

	/* blank lines fill whatever rows the given lines leave */
	for (i = 0, y = 0; y < m.rows; i++) {
		const char *s = i < nlines ? lines[i] : "";
		int slen = strlen(s);

		/* no character takes more cells than bytes, plus a row of blanks */
		cells = malloc((slen + w) * sizeof(uint32_t));
		ncells = 0;
		for (k = 0; k < slen; ) {
			if (!utf8) {
				cells[ncells++] = (unsigned char)s[k++];
				continue;
			}
			k += utf8_get(s + k, &c);
			if (is_combining(c) && ncells > 0 && ncombs < (int)SIZEOF(combs)) {
				last = ncells - 1;
				if (cells[last] == UCS_HIDDEN)
					last--;
				combs[ncombs].c1 = cells[last];
				combs[ncombs].c2 = c;
				cells[last] = 0xd800 + ncombs++;
			} else if (is_wide(c)) {
				if (ncells % w == w - 1)
					cells[ncells++] = ' ';
				cells[ncells++] = c;
				cells[ncells++] = UCS_HIDDEN;
			} else
				cells[ncells++] = c;
		}
		rows = ncells ? (ncells + w - 1) / w : 1;
		if (rows > m.rows - y)
			rows = m.rows - y;
		n = rows * w;
		while (ncells < n)
			cells[ncells++] = ' ';
		m.cells[i] = cells;
		m.text[i] = malloc(n + 1);
		for (k = 0; k < n; k++)
			m.text[i][k] = cells[k] < 0x80 ? (char)cells[k] : '?';
		m.text[i][n] = '\0';
		m.len[i] = n;
		m.sy[i] = y;
		m.ey[i] = y + rows - 1;
		for (; y <= m.ey[i]; y++) {
			struct mline *ml = WIN(y);

			ml->image = malloc((w + 1) * sizeof(uint32_t));
			ml->font = calloc(w + 1, sizeof(uint32_t));
			for (x = 0; x < w; x++) {
				c = cells[(y - m.sy[i]) * w + x];
				/* screen stores a code point's high bits in font too */
				ml->image[x] = c == UCS_HIDDEN ? 0xff : c;
				ml->font[x] = c == UCS_HIDDEN ? 0xff : utf8 ? c >> 8 : 0;
			}
			ml->image[w] = y < m.ey[i] ? 0 : ' ';
		}
	}
	m.nlines = i;

	memset(&layer, 0, sizeof(layer));
	layer.l_width = w;
	layer.l_height = h;
	layer.l_data = &md;
	flayer = &layer;

#ifdef ENABLE_REGEX_SEARCH
	if (md.isregex_valid)
		regfree(&md.isregex_buf);
#endif
	memset(&md, 0, sizeof(md));
	md.md_window = &win;
	md.hist_offset = hist;
}

static int line_of_row(int y)
{
	int i;

	for (i = 0; i < m.nlines; i++)
		if (y >= m.sy[i] && y <= m.ey[i])
			return i;
	ASSERT(0);
	return -1;
}

/* Literal oracle */

/* Same chars, or with ignorecase letters that only differ in case */
static bool lit_char_eq(char c, char p, bool icase)
{
	return c == p || (icase && isalpha((unsigned char)c) && tolower((unsigned char)c) == tolower((unsigned char)p));
}

static bool lit_match_at(const char *pat, bool icase, const char *s, int p)
{
	int i, n = strlen(pat);

	if (p + n > (int)strlen(s))
		return false;
	for (i = 0; i < n; i++)
		if (!lit_char_eq(s[p + i], pat[i], icase))
			return false;
	return true;
}

/* First position in [lo, hi] where a match starts, or -1 */
static int lit_first(const char *pat, bool icase, const char *s, int lo, int hi)
{
	for (; lo <= hi; lo++)
		if (lit_match_at(pat, icase, s, lo))
			return lo;
	return -1;
}

/* Last position in [lo, hi] where a match starts, or -1 */
static int lit_last(const char *pat, bool icase, const char *s, int lo, int hi)
{
	for (; hi >= lo; hi--)
		if (lit_match_at(pat, icase, s, hi))
			return hi;
	return -1;
}

#ifdef REGEX_TESTS

/* Count regexec() calls, to check that long lines aren't rescanned per row */

#if __GLIBC__ > 2 || __GLIBC_MINOR__ >= 34
#define COUNT_REGEXEC 1
static int regexec_calls;

int regexec(const regex_t *re, const char *s, size_t n, regmatch_t pm[n], int eflags)
{
	static int (*real)(const regex_t *, const char *, size_t, regmatch_t *, int);

	if (!real)
		real = (int (*)(const regex_t *, const char *, size_t, regmatch_t *, int))dlsym(RTLD_NEXT, "regexec");
	regexec_calls++;
	return real(re, s, n, pm, eflags);
}
#endif

/* Regex oracle */

/*
 * Does a match of pat start anywhere in [lo, hi] of s?
 * Not REG_NOSUB: glibc's shortcut for it wrongly matches e.g.
 * "^.*((b^|b-.){2})" against "bb-a".
 */
static bool match_in(const char *pat, bool icase, const char *s, int lo, int hi)
{
	char *wrapped;
	regex_t re;
	regmatch_t pm;
	int rc;
	size_t n = strlen(pat) + 64;

	if (lo > hi)
		return false;
	wrapped = malloc(n);
	snprintf(wrapped, n, "^.{%d}.{0,%d}(%s)", lo, hi - lo, pat);
	rc = regcomp(&re, wrapped, REG_EXTENDED | (icase ? REG_ICASE : 0));
	if (rc != 0) {
		fprintf(stderr, "oracle cannot compile %s\n", wrapped);
		abort();
	}
	rc = regexec(&re, s, 1, &pm, 0);
	regfree(&re);
	free(wrapped);
	return rc == 0;
}

/* A range said yes but no position in it does: glibc disagrees with itself */
#define ORACLE_SANE(cond) do { \
	if (!(cond)) { \
		fprintf(stderr, "oracle inconsistent for '%s' on '%s'\n", pat, s); \
		abort(); \
	} \
} while (0)

static int re_first(const char *pat, bool icase, const char *s, int lo, int hi)
{
	int mid;

	if (!match_in(pat, icase, s, lo, hi))
		return -1;
	while (lo < hi) {
		mid = lo + (hi - lo) / 2;
		if (match_in(pat, icase, s, lo, mid))
			hi = mid;
		else
			lo = mid + 1;
	}
	ORACLE_SANE(match_in(pat, icase, s, lo, lo));
	return lo;
}

static int re_last(const char *pat, bool icase, const char *s, int lo, int hi)
{
	int mid;

	if (!match_in(pat, icase, s, lo, hi))
		return -1;
	while (lo < hi) {
		mid = lo + (hi - lo + 1) / 2;
		if (match_in(pat, icase, s, mid, hi))
			lo = mid;
		else
			hi = mid - 1;
	}
	ORACLE_SANE(match_in(pat, icase, s, lo, lo));
	return lo;
}

#endif /* REGEX_TESTS */

#ifdef REGEX_TESTS
/*
 * Line i as the text a regex sees, with ustart[c] the position where cell c
 * starts, counted in the characters regexec() works with: code points in a
 * UTF-8 locale and bytes otherwise.
 */
static char *regex_text(int i, int *ustart)
{
	bool mb = MB_CUR_MAX > 1;
	size_t n, size = 1;
	char *t, *p;
	int c, u = 0;

	for (c = 0; c < m.len[i]; c++)
		size += m.utf8 ? ToUtf8_comb(NULL, m.cells[i][c]) : 1;
	t = p = malloc(size);
	for (c = 0; c < m.len[i]; c++) {
		uint32_t v = m.cells[i][c];

		ustart[c] = u;
		if (!m.utf8) {
			*p++ = (char)v;
			u++;
			continue;
		}
		if (v == UCS_HIDDEN)
			continue;
		n = ToUtf8_comb(p, v);
		for (size_t b = 0; b < n; b++)
			if (!mb || (p[b] & 0xc0) != 0x80)
				u++;
		p += n;
	}
	ustart[c] = u;
	*p = '\0';
	return t;
}
#endif

/* The cell of line i where the first (dir > 0) or last match starting in cells [from, to) is */
static int find(int i, const char *pat, bool icase, int dir, int from, int to)
{
	if (from >= to)
		return -1;
#ifdef REGEX_TESTS
	if (md.isregex) {
		int *ustart = malloc((m.len[i] + 1) * sizeof(int));
		char *t = regex_text(i, ustart);
		int lo = ustart[from], hi = ustart[to] - 1, p, c = -1;

		p = dir > 0 ? re_first(pat, icase, t, lo, hi) : re_last(pat, icase, t, lo, hi);
		/* the cell whose characters include p */
		if (p >= 0)
			for (c = from; !(p >= ustart[c] && p < ustart[c + 1]); c++)
				;
		free(t);
		free(ustart);
		return c;
	}
#endif
	return dir > 0 ? lit_first(pat, icase, m.text[i], from, to - 1) : lit_last(pat, icase, m.text[i], from, to - 1);
}

/*
 * Where a search from (cx, cy) should land: the first match starting
 * after the cursor, or the last one starting before it, in reading order.
 */
static bool oracle(const char *pat, bool icase, int dir, int cx, int cy, int *x, int *y)
{
	int i = line_of_row(cy);
	int cur = (cy - m.sy[i]) * m.w + cx;
	int c;

	if (dir > 0) {
		for (c = find(i, pat, icase, 1, cur + 1, m.len[i]); c < 0 && ++i < m.nlines; )
			c = find(i, pat, icase, 1, 0, m.len[i]);
	} else {
		for (c = find(i, pat, icase, -1, 0, cur); c < 0 && --i >= 0; )
			c = find(i, pat, icase, -1, 0, m.len[i]);
	}
	if (c < 0)
		return false;
	*x = c % m.w;
	*y = m.sy[i] + c / m.w;
	return true;
}

/* Driving the real search */

/* Search for pat, or repeat the last search like n and N when pat is NULL */
static bool search(int dir, const char *pat)
{
	moved = false;
	lastmsg[0] = '\0';
	if (pat) {
		cur_pat = pat;
		input_fin = NULL;
		Search(dir);
		ASSERT(input_fin != NULL);
		input_fin((char *)pat, strlen(pat), NULL);
	} else if (dir == md.isdir)
		Search(0);
	else {
		md.isdir = -md.isdir;
		Search(0);
		md.isdir = -md.isdir;
	}
	ASSERT(md.cx >= 0 && md.cx < m.w);
	ASSERT(md.cy >= 0 && md.cy < m.rows);
	return moved;
}

static void dump(const char *what, int dir, int cx, int cy)
{
	const char *mode = "literal";
	int i;

#ifdef ENABLE_REGEX_SEARCH
	if (md.isregex)
		mode = "regex";
#endif
	fprintf(stderr, "\nFAILED: %s\n", what);
	fprintf(stderr, "rerun with SEARCH_TEST_SEED=%llu SEARCH_TEST_ROUNDS=1\n", (unsigned long long)round_seed);
	fprintf(stderr, "width %d, height %d, hist %d, histidx %d, %s window, locale %s\n", m.w, m.h,
		m.hist, m.histidx, m.utf8 ? "UTF-8" : "byte", setlocale(LC_CTYPE, NULL));
	fprintf(stderr, "%s pattern '%s', %s, ignorecase %d, cursor x=%d y=%d\n",
		mode, cur_pat, dir > 0 ? "forward" : "backward", search_ic, cx, cy);
	fprintf(stderr, "got: %s x=%d y=%d msg='%s'\n", moved ? "moved" : "stayed", md.cx, md.cy, lastmsg);
	for (i = 0; i < m.nlines; i++)
		fprintf(stderr, "line %d rows %d-%d: '%s'\n", i, m.sy[i], m.ey[i], m.text[i]);
	abort();
}

/* Search from (cx, cy) and compare with the oracle */
static void check(int dir, const char *pat, bool icase, int cx, int cy)
{
	int ex = 0, ey = 0;
	bool want;

	search_ic = icase;
	md.cx = cx;
	md.cy = cy;
	want = oracle(pat, icase, dir, cx, cy, &ex, &ey);
	if (search(dir, pat) != want)
		dump(want ? "match not found" : "found a match that shouldn't exist", dir, cx, cy);
	if (want && (md.cx != ex || md.cy != ey)) {
		fprintf(stderr, "expected x=%d y=%d\n", ex, ey);
		dump("wrong position", dir, cx, cy);
	}
	if (!want && (md.cx != cx || md.cy != cy || strcmp(lastmsg, "Pattern not found") != 0))
		dump("not found should keep the cursor and say so", dir, cx, cy);
}

/* Repeat the last search (n) and compare with the oracle */
static void check_repeat(int dir, bool icase)
{
	int cx = md.cx, cy = md.cy, ex = 0, ey = 0;
	bool want = oracle(cur_pat, icase, dir, cx, cy, &ex, &ey);

	if (search(dir, NULL) != want || (want && (md.cx != ex || md.cy != ey))) {
		fprintf(stderr, "repeat, expected %s x=%d y=%d\n", want ? "match" : "none", ex, ey);
		dump("repeated search", dir, cx, cy);
	}
}

/* Expect a search from (cx, cy) to land on (x, y), or nowhere when x < 0 */
static void expect(int dir, const char *pat, int cx, int cy, int x, int y)
{
	md.cx = cx;
	md.cy = cy;
	search(dir, pat);
	if (x < 0 ? moved : (!moved || md.cx != x || md.cy != y)) {
		fprintf(stderr, "expected x=%d y=%d\n", x, y);
		dump("fixed case", dir, cx, cy);
	}
	/* the oracle must agree with every fixed case too */
	if (use_oracle)
		check(dir, pat, search_ic, cx, cy);
}

/* Expect repeating the last search (n or N) to land on (x, y), or nowhere when x < 0 */
static void expect_repeat(int dir, int x, int y)
{
	int cx = md.cx, cy = md.cy;

	search(dir, NULL);
	if (x < 0 ? (moved || md.cx != cx || md.cy != cy) : (!moved || md.cx != x || md.cy != y)) {
		fprintf(stderr, "expected x=%d y=%d\n", x, y);
		dump("fixed repeat", dir, cx, cy);
	}
}

static void random_screen(void)
{
	static const int widths[] = { 1, 2, 3, 4, 5, 7, 8, 13, 80 };
	const char *alpha = "aabbc  -A.@`";
	const char **lines;
	char *buf;
	int w = widths[rnd(SIZEOF(widths))];
	int h = 1 + rnd(6);
	int hist = rnd(4) ? rnd(30) : 0;
	int nlines = 1 + rnd(20), i, j, len;

	lines = calloc(nlines, sizeof(char *));
	for (i = 0; i < nlines; i++) {
		len = rnd(4) ? rnd(3 * w + 2) : rnd(12 * w + 2);
		buf = malloc(len + 1);
		for (j = 0; j < len; j++)
			buf[j] = alpha[rnd(strlen(alpha))];
		buf[len] = '\0';
		lines[i] = buf;
	}
	load_model(w, h, hist, rnd(1000), lines, nlines, rnd(2));
	for (i = 0; i < nlines; i++)
		free((char *)lines[i]);
	free(lines);
}

/* Literal search */

static void test_literal(void)
{
	const char *lines[] = {
		"foo",
		"barfoo",	/* fills its row without wrapping */
		"bar",
		"abcdefghijkl",	/* rows 3-4 */
		"A-b @x`X",	/* rows 5-6 */
	};

	search_ic = false;
	load_model(6, 4, 4, 3, lines, 5, false);
	/* matches follow wrapped rows, but never run into the next line */
	expect(1, "efgh", 0, 0, 4, 3);
	expect(1, "kl", 0, 0, 4, 4);
	expect(1, "foobar", 0, 0, -1, -1);
	expect(1, "kl A", 0, 0, -1, -1);
	/* matches start after the cursor, or before it going backward */
	expect(1, "o", 1, 0, 2, 0);
	expect(1, "o", 2, 0, 4, 1);
	expect(-1, "o", 4, 1, 2, 0);
	expect(-1, "foo", 3, 1, 0, 0);
	/* the cursor on the very first and very last cell */
	expect(1, "X", 5, 7, -1, -1);
	expect(-1, "f", 0, 0, -1, -1);
	/* not found says so and leaves the cursor alone */
	md.cx = 3;
	md.cy = 2;
	ASSERT(!search(1, "nothere"));
	ASSERT(STREQ(lastmsg, "Pattern not found"));
	ASSERT(md.cx == 3 && md.cy == 2);

	/* ignorecase only folds letters, not e.g. '@' and '`' */
	expect(1, "a-B", 0, 0, -1, -1);
	expect(1, "@X", 0, 0, -1, -1);
	search_ic = true;
	expect(1, "a-B", 0, 0, 0, 5);
	expect(1, "@X", 0, 0, 4, 5);
	expect(1, "`x", 0, 0, 0, 6);
	expect(1, "`X", 5, 5, 0, 6);
	search_ic = false;

	/* n repeats in the same direction and N turns around */
	expect(1, "o", 0, 0, 1, 0);
	expect_repeat(1, 2, 0);
	expect_repeat(1, 4, 1);
	expect_repeat(1, 5, 1);
	expect_repeat(1, -1, -1);
	expect_repeat(-1, 4, 1);
	expect_repeat(-1, 2, 0);
	expect_repeat(-1, 1, 0);
	expect_repeat(-1, -1, -1);
	expect_repeat(1, 2, 0);

	/* n without any search yet */
	load_model(6, 4, 4, 3, lines, 5, false);
	lastmsg[0] = '\0';
	Search(0);
	ASSERT(STREQ(lastmsg, "No previous pattern"));
	ASSERT(md.cx == 0 && md.cy == 0);
}

static void test_literal_long_line(void)
{
	static const char *lines[3];
	char *big, pat[100];
	int n = 100000, i;

	big = malloc(n + 1);
	for (i = 0; i < n; i++)
		big[i] = "abcdefgh"[i % 8];
	memcpy(big, "START", 5);
	memcpy(big + n - 3, "END", 3);
	big[n] = '\0';
	lines[0] = "";
	lines[1] = big;
	lines[2] = "after";

	search_ic = false;
	/* 1250 rows at width 80 */
	load_model(80, 24, 1250, 77, lines, 3, false);
	expect(1, "STARTfgh", 0, 0, 0, 1);
	expect(1, "END", 0, 0, 77, 1250);
	expect(1, "ENDafter", 0, 0, -1, -1);
	expect(-1, "START", 0, 1260, 0, 1);
	expect(1, "after", 0, 1, 0, 1251);

	/* the longest pattern copy mode takes, across a row boundary */
	memcpy(pat, big + 50070, 99);
	pat[99] = '\0';
	expect(1, pat, 0, 0, 6, 1);
	expect(-1, pat, 0, 1251, 54, 1249);
	free(big);
}

static void stress_literal(int rounds)
{
	const char *alpha = "abAB -@`";
	char pat[100];
	int r, k, n, i, l, p, dir;
	bool icase;

	for (r = 0; r < rounds; r++) {
		round_seed = rng_state;
		random_screen();
		for (k = 0; k < 6; k++) {
			if (rnd(2)) {
				n = 1 + rnd(5);
				for (i = 0; i < n; i++)
					pat[i] = alpha[rnd(strlen(alpha))];
			} else {
				/* a piece of the screen, so it often matches across rows */
				l = rnd(m.nlines);
				n = 1 + rnd(m.len[l] < 12 ? m.len[l] : 12);
				p = rnd(m.len[l] - n + 1);
				for (i = 0; i < n; i++) {
					pat[i] = m.text[l][p + i];
					if (rnd(4) == 0)
						pat[i] = isupper((unsigned char)pat[i]) ? tolower((unsigned char)pat[i]) : toupper((unsigned char)pat[i]);
				}
			}
			pat[n] = '\0';
			dir = rnd(2) ? 1 : -1;
			icase = rnd(3) == 0;
			check(dir, pat, icase, rnd(m.w), rnd(m.rows));
			/* keep going with n, sometimes turning around */
			for (int t = rnd(4); t > 0; t--)
				check_repeat(rnd(4) ? dir : -dir, icase);
		}
	}
}

#ifdef REGEX_TESTS

/* Regex search */

static void test_anchors(void)
{
	const char *lines[] = {
		"foo1 abc",
		"xxxxxxxxxxfoo2 bar",	/* foo2 starts a wrapped row */
		"foo3",
		"  bar",
	};

	search_ic = false;
	load_model(10, 4, 3, 1, lines, 4, false);
	md.isregex = 1;
	/* "^" only at the start of a line, not of a wrapped row */
	expect(1, "^foo", 0, 0, 0, 3);
	expect(-1, "^foo", 0, 3, 0, 0);
	expect(1, "^foo", 9, 3, -1, -1);
	/* a search starting mid line must not see "^" there */
	expect(1, "^abc", 4, 0, -1, -1);
	expect(1, "^ +bar", 0, 3, 0, 4);
	/* "$" sees the blanks padding the last row */
	expect(1, "bar$", 0, 0, -1, -1);
	expect(1, "bar *$", 0, 0, 5, 2);
	expect(1, "foo3 *$", 0, 0, 0, 3);
	/* word boundaries look at the text before the search start */
	expect(1, "\\<bc", 5, 0, -1, -1);
	expect(1, "\\bbar", 0, 0, 5, 2);
	expect(1, "\\Bbc", 5, 0, 6, 0);
}

static void test_wrapping(void)
{
	const char *lines[] = {
		"",
		"abcdefghijklmnopqrstuvwxyz",	/* rows 1-6 at width 5 */
		"z",
	};

	search_ic = false;
	load_model(5, 3, 5, 2, lines, 3, false);
	md.isregex = 1;
	/* matches spanning row boundaries */
	expect(1, "efghij", 0, 0, 4, 1);
	expect(1, "e.*y", 0, 0, 4, 1);
	expect(-1, "xyz", 4, 7, 3, 5);
	/* matches start after the cursor, even when the cursor is on the line */
	expect(1, "[a-z]", 2, 1, 3, 1);
	expect(1, "[a-z]", 4, 1, 0, 2);
	expect(-1, "[a-z]", 0, 2, 4, 1);
	/* the cursor on the last column of the last row */
	expect(1, ".", 4, 7, -1, -1);
	expect(-1, ".", 0, 0, -1, -1);
}

static void test_long_line(void)
{
	static const char *lines[3];
	char *big;
	int n = 100000, i;

	big = malloc(n + 1);
	for (i = 0; i < n; i++)
		big[i] = "abcdefgh"[i % 8];
	memcpy(big, "START", 5);
	memcpy(big + n - 3, "END", 3);
	big[n] = '\0';
	lines[0] = "";
	lines[1] = big;
	lines[2] = "after";

	/* too long for the oracle's {n} bounds, see RE_DUP_MAX */
	use_oracle = false;
	search_ic = false;
	/* 1250 rows at width 80, way past the old 768 byte limit */
	load_model(80, 24, 1250, 77, lines, 3, false);
	md.isregex = 1;
	expect(1, "START.*END", 0, 0, 0, 1);
	expect(1, "END", 0, 0, 77, 1250);
	expect(-1, "START[a-h]*END", 0, 1252, 0, 1);
	expect(1, "Dafter", 0, 0, -1, -1);
	expect(1, "^after", 0, 0, 0, 1251);
	expect(-1, "^START", 0, 1260, 0, 1);
	/* "$" is only at the real end of the line, not at any byte limit */
	expect(1, "h$", 0, 0, -1, -1);
	expect(1, "END$", 0, 0, 77, 1250);

#ifdef COUNT_REGEXEC
	/* one regexec() per logical line, not one per row */
	md.cx = 0;
	md.cy = 0;
	search_ic = false;
	regexec_calls = 0;
	search(1, "nomatch");
	ASSERT(!moved);
	ASSERT(regexec_calls <= m.nlines);
	regexec_calls = 0;
	md.cx = 0;
	md.cy = m.rows - 1;
	search(-1, "nomatch");
	ASSERT(!moved);
	ASSERT(regexec_calls <= m.nlines);
#endif
	use_oracle = true;
	free(big);
}

static void test_errors(void)
{
	const char *lines[] = { "one two", "Three" };

	/* wide enough that only the line buffer reaches the realloc limit */
	load_model(20000, 2, 0, 0, lines, 2, false);
	md.isregex = 1;
	search_ic = false;

	/* an invalid pattern leaves the cursor alone and says why */
	md.cx = 0;
	md.cy = 0;
	ASSERT(!search(1, "two("));
	ASSERT(strncmp(lastmsg, "Regex error: ", 13) == 0);
	ASSERT(md.cx == 0 && md.cy == 0);
	/* and a valid one afterwards works */
	ASSERT(search(1, "t[wx]o"));
	ASSERT(md.cx == 4 && md.cy == 0);

	/* ignorecase is honored on repeat searches */
	md.cx = 0;
	md.cy = 0;
	ASSERT(!search(1, "three"));
	search_ic = true;
	ASSERT(search(1, NULL));
	ASSERT(md.cx == 0 && md.cy == 1);
	search_ic = false;

	/* out of memory while collecting a line cancels the search */
	md.cx = 0;
	md.cy = 0;
	_mallocmock_realloc_fail_min = 20000;
	search(1, "Three");
	_mallocmock_realloc_fail_min = 0;
	ASSERT(!moved);
	ASSERT(STREQ(lastmsg, strnomem));
	ASSERT(md.cx == 0 && md.cy == 0);
	ASSERT(search(1, "Three"));
}

static void random_pattern(char *buf, size_t size, int depth, bool anchors_ok);

/* Atoms mixed into random patterns now and then, when set */
static const char **extra_atoms;
static int nextra_atoms;

static void random_piece(char *buf, size_t size, int depth, bool anchors_ok)
{
	static const char *atoms[] = {
		"a", "b", "c", " ", "-", "A", ".", "[ab]", "[^a ]", "[[:alpha:]]",
		"[[:space:]]", "[a-c]", "\\.", "ab", "ba",
	};
	/*
	 * glibc gets anchors wrong next to some repetitions, e.g. "a*\B" matches
	 * "Aa " at offset 2 and "(\b-){0,2}b" matches "-b" at offset 0, so "\B"
	 * is left out and repeated groups never contain anchors.
	 */
	static const char *anchors[] = { "^", "$", "\\<", "\\>", "\\b" };
	static const char *quants[] = { "*", "+", "?", "{2}", "{0,2}", "{1,3}" };
	const char *quant = rnd(3) == 0 ? quants[rnd(SIZEOF(quants))] : "";
	int r = rnd(10);

	if (r == 0 && anchors_ok) {
		strncat(buf, anchors[rnd(SIZEOF(anchors))], size - strlen(buf) - 1);
		return;
	}
	if (r == 1 && depth > 0) {
		anchors_ok = anchors_ok && !*quant;
		strncat(buf, "(", size - strlen(buf) - 1);
		random_pattern(buf, size, depth - 1, anchors_ok);
		if (rnd(2)) {
			strncat(buf, "|", size - strlen(buf) - 1);
			random_pattern(buf, size, depth - 1, anchors_ok);
		}
		strncat(buf, ")", size - strlen(buf) - 1);
	} else if (nextra_atoms && rnd(3) == 0)
		strncat(buf, extra_atoms[rnd(nextra_atoms)], size - strlen(buf) - 1);
	else
		strncat(buf, atoms[rnd(SIZEOF(atoms))], size - strlen(buf) - 1);
	strncat(buf, quant, size - strlen(buf) - 1);
}

static void random_pattern(char *buf, size_t size, int depth, bool anchors_ok)
{
	int i, n = 1 + rnd(4);

	for (i = 0; i < n; i++)
		random_piece(buf, size, depth, anchors_ok);
}

static void stress_regex(int rounds)
{
	char pat[512];
	int r, k, dir;
	bool icase;

	for (r = 0; r < rounds; r++) {
		round_seed = rng_state;
		random_screen();
		md.isregex = 1;
		for (k = 0; k < 6; k++) {
			/* patterns are at most 99 characters in copy mode */
			do {
				pat[0] = '\0';
				random_pattern(pat, sizeof(pat), 2, true);
			} while (strlen(pat) > 99);
			dir = rnd(2) ? 1 : -1;
			icase = rnd(4) == 0;
			check(dir, pat, icase, rnd(m.w), rnd(m.rows));
			/* keep going with n, sometimes turning around */
			for (int t = rnd(4); t > 0; t--)
				check_repeat(rnd(4) ? dir : -dir, icase);
		}
	}
}

/*
 * A pattern without special characters must find exactly what upstream's
 * literal search finds, which is the behavior regex search extends.
 */
static void stress_regex_vs_literal(int rounds)
{
	const char *alpha = "abAB -@`";
	char pat[8];
	int r, k, n, i, dir, cx, cy, lx, ly;
	bool lmoved, icase;

	for (r = 0; r < rounds; r++) {
		round_seed = rng_state;
		random_screen();
		for (k = 0; k < 6; k++) {
			n = 1 + rnd(4);
			for (i = 0; i < n; i++)
				pat[i] = alpha[rnd(strlen(alpha))];
			pat[n] = '\0';
			dir = rnd(2) ? 1 : -1;
			icase = rnd(3) == 0;
			cx = rnd(m.w);
			cy = rnd(m.rows);
			search_ic = icase;

			md.isregex = 0;
			md.cx = cx;
			md.cy = cy;
			lmoved = search(dir, pat);
			lx = md.cx;
			ly = md.cy;

			md.isregex = 1;
			md.cx = cx;
			md.cy = cy;
			if (search(dir, pat) != lmoved || md.cx != lx || md.cy != ly) {
				fprintf(stderr, "literal search: %s x=%d y=%d\n", lmoved ? "moved" : "stayed", lx, ly);
				dump("regex and literal search disagree", dir, cx, cy);
			}
			check(dir, pat, icase, cx, cy);
		}
	}
}

/* UTF-8 windows, searched in whatever locale is set */

static void test_utf8(void)
{
	const char *lines[] = {
		"ascii: this is a test",
		"between: this café is a test",	/* the reported bug */
		"中文 this is wide",		/* two double width characters */
		"café ok",			/* e and a combining acute share a cell */
		"x\U0001f600y šÿz",		/* 4 bytes and double width; then U+0161 and U+00FF */
	};
	/* the double width character can't start on the last column of a row */
	const char *edge[] = { "abcde中x" };
	bool mb = MB_CUR_MAX > 1;

	search_ic = false;
	load_model(40, 6, 2, 1, lines, 5, true);
	md.isregex = 1;
	/* ".*" and "." go across non-ASCII characters, "." is one byte in the C locale */
	expect(1, "this.*test", 7, 0, 9, 1);
	expect(-1, "this.*test", 0, 5, 9, 1);
	expect(1, mb ? "caf. is" : "caf.. is", 0, 0, 14, 1);
	expect(1, "é is", 0, 0, 17, 1);
	/* double width characters take two cells */
	expect(1, "this", 0, 2, 5, 2);
	expect(1, "文 t", 0, 2, 2, 2);
	expect(-1, "中", 5, 2, 0, 2);
	/* from the right half of one, forward is the next one and backward itself */
	expect(1, ".", 1, 2, 2, 2);
	expect(-1, ".", 3, 2, 2, 2);
	/* a combining mark belongs to the cell of its base character */
	expect(1, "é ok", 0, 3, 3, 3);
	expect(1, "́", 0, 3, 3, 3);
	expect(1, "ok", 3, 3, 5, 3);
	/* 4 byte characters */
	expect(1, "\U0001f600y", 0, 4, 1, 4);
	expect(1, "y", 1, 4, 3, 4);
	/* U+0161 isn't 'a' and U+00FF isn't the right half of a wide character */
	expect(1, "a", 4, 4, -1, -1);
	expect(1, "šÿz", 0, 4, 5, 4);
	expect(1, "ÿ", 0, 4, 6, 4);
	/* ignorecase folds non-ASCII letters, when the locale knows them */
	if (mb) {
		search_ic = true;
		expect(1, "CAFÉ", 0, 0, 14, 1);
		search_ic = false;
	}

	load_model(6, 3, 0, 0, edge, 1, true);
	md.isregex = 1;
	expect(1, "e 中x", 0, 0, 4, 0);
	expect(1, "中x", 0, 0, 0, 1);
	expect(-1, "e", 2, 1, 4, 0);
}

static void random_utf8_screen(void)
{
	/* kept small: glibc is slow with the oracle's ".{n}" in a UTF-8 locale */
	static const int widths[] = { 2, 3, 4, 5, 7, 13, 40 };
	static const char *chars[] = {
		"a", "b", " ", "-", "A", "e", "é", "É", "ü", "š",
		"ÿ", "中", "\U0001f600", "́",
	};
	const char **lines;
	char *buf;
	int w = widths[rnd(SIZEOF(widths))];
	int h = 1 + rnd(6);
	int hist = rnd(4) ? rnd(30) : 0;
	int nlines = 1 + rnd(20), i, j, n;

	lines = calloc(nlines, sizeof(char *));
	for (i = 0; i < nlines; i++) {
		n = rnd(4) ? rnd(3 * w + 2) : rnd(6 * w + 2);
		buf = malloc(4 * n + 1);
		buf[0] = '\0';
		for (j = 0; j < n; j++)
			strcat(buf, chars[rnd(SIZEOF(chars))]);
		lines[i] = buf;
	}
	load_model(w, h, hist, rnd(1000), lines, nlines, true);
	for (i = 0; i < nlines; i++)
		free((char *)lines[i]);
	free(lines);
}

static void stress_utf8(int rounds, const char *utf8_locale)
{
	static const char *atoms[] = {
		"é", "É", "ü", "š", "ÿ", "中", "\U0001f600",
		"́", "é", "[éü]", "[^é ]",
	};
	char pat[512];
	int r, k, dir;
	bool icase;

	extra_atoms = atoms;
	nextra_atoms = SIZEOF(atoms);
	for (r = 0; r < rounds; r++) {
		round_seed = rng_state;
		setlocale(LC_ALL, rnd(2) ? utf8_locale : "C");
		random_utf8_screen();
		md.isregex = 1;
		for (k = 0; k < 6; k++) {
			do {
				pat[0] = '\0';
				random_pattern(pat, sizeof(pat), 2, true);
			} while (strlen(pat) > 99);
			dir = rnd(2) ? 1 : -1;
			icase = rnd(4) == 0;
			check(dir, pat, icase, rnd(m.w), rnd(m.rows));
			for (int t = rnd(4); t > 0; t--)
				check_repeat(rnd(4) ? dir : -dir, icase);
		}
	}
	nextra_atoms = 0;
	setlocale(LC_ALL, "C");
}

/* A UTF-8 locale to test with, or NULL */
static const char *find_utf8_locale(void)
{
	static const char *names[] = { "C.UTF-8", "C.utf8", "en_US.UTF-8", "en_US.utf8" };
	const char *found = NULL;
	size_t i;

	for (i = 0; i < SIZEOF(names) && !found; i++)
		if (setlocale(LC_ALL, names[i]) && MB_CUR_MAX > 1)
			found = names[i];
	setlocale(LC_ALL, "C");
	return found;
}

#endif /* REGEX_TESTS */

int main(void)
{
	const char *env;
	uint64_t seed = 0x9e3779b97f4a7c15ULL;
	int rounds = 500;
#ifdef REGEX_TESTS
	const char *utf8_locale;
#endif

	if ((env = getenv("SEARCH_TEST_SEED")) && *env && strtoull(env, NULL, 0))
		seed = strtoull(env, NULL, 0);
	if ((env = getenv("SEARCH_TEST_ROUNDS")) && *env)
		rounds = atoi(env);
	printf("seed %llu, %d rounds\n", (unsigned long long)seed, rounds);

	test_literal();
	test_literal_long_line();
	rng_state = seed;
	stress_literal(rounds);

#ifdef REGEX_TESTS
	test_anchors();
	test_wrapping();
	test_long_line();
	test_errors();
	rng_state = seed;
	stress_regex(rounds);
	rng_state = seed;
	stress_regex_vs_literal(rounds);

	test_utf8();
	if ((utf8_locale = find_utf8_locale())) {
		setlocale(LC_ALL, utf8_locale);
		test_utf8();
		setlocale(LC_ALL, "C");
		rng_state = seed;
		stress_utf8(rounds, utf8_locale);
	} else
		printf("UTF-8 locale tests skipped, no UTF-8 locale found\n");
#elif defined(ENABLE_REGEX_SEARCH)
	printf("regex tests skipped, they need glibc\n");
#endif

	free_model();
	return 0;
}
