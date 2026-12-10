/* Copyright (c) 2008, 2009
 *      Juergen Weigert (jnweiger@immd4.informatik.uni-erlangen.de)
 *      Michael Schroeder (mlschroe@immd4.informatik.uni-erlangen.de)
 *      Micah Cowan (micah@cowan.name)
 *      Sadrul Habib Chowdhury (sadrul@users.sourceforge.net)
 * Copyright (c) 1993-2002, 2003, 2005, 2006, 2007
 *      Juergen Weigert (jnweiger@immd4.informatik.uni-erlangen.de)
 *      Michael Schroeder (mlschroe@immd4.informatik.uni-erlangen.de)
 * Copyright (c) 1987 Oliver Laumann
 *
 * This program is free software; you can redistribute it and/or modify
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
 * https://www.gnu.org/licenses/, or contact Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA  02111-1301  USA
 *
 ****************************************************************
 */

#include "config.h"

#include "search.h"

#include <stdint.h>
#include <sys/types.h>
#ifdef ENABLE_REGEX_SEARCH
#include <regex.h>
#endif

#include "mark.h"
#include "misc.h"
#include "input.h"
#ifdef ENABLE_REGEX_SEARCH
#include "encoding.h"
#endif

#define INPUTLINE (flayer->l_height - 1)

bool search_ic;
#ifdef ENABLE_REGEX_SEARCH
bool search_regex;
#endif

/********************************************************************
 *  VI style Search
 */

static int matchword(char *, int, int, int);
#ifdef ENABLE_REGEX_SEARCH
struct search_line;
static size_t cell_text(char *, struct mline *, int, bool);
static int build_search_line(int, struct search_line *);
static int cell_at(struct search_line *, int);
static int regex_match(regex_t *, const char *, int, int);
static void regex_search(struct markdata *, int);
#endif
static void searchend(char *, size_t, void *);
static void backsearchend(char *, size_t, void *);

#ifdef ENABLE_REGEX_SEARCH
/* A logical line: physical rows sy..ey joined by line wraps */
struct search_line {
	char	*buf;
	size_t	 size;	/* allocated size of buf */
	int	 len;	/* bytes in buf, excluding the terminator */
	int	*off;	/* offset in buf where each cell's text starts, plus len */
	size_t	 offsize;	/* allocated entries of off */
	int	 ncells;
	int	 sy, ey;
};

/*
 * Write the text of cell x of ml to p (when not NULL) and return its length.
 * UTF-8 windows give UTF-8, combining characters included, the way copy
 * mode pastes it, so that regcomp() in a UTF-8 locale sees whole characters.
 * Other encodings keep one byte per cell.
 */
static size_t cell_text(char *p, struct mline *ml, int x, bool utf8)
{
	uint32_t c = ml->image[x];

	if (!utf8) {
		if (p)
			*p = (char)c;
		return 1;
	}
	c |= ml->font[x] << 8;
	/* the right half of a double width character */
	if (c == UCS_HIDDEN)
		return 0;
	return ToUtf8_comb(p, c);
}

/*
 * Collect the logical line containing window row y into line->buf, growing
 * it as needed. Cell i of the line, row line->sy + i / l_width and column
 * i % l_width, starts at line->buf + line->off[i].
 * Returns 0 on success, or -1 if the buffers could not be grown.
 */
static int build_search_line(int y, struct search_line *line)
{
	Window *p;
	char *buf;
	int *off;
	size_t need;
	bool utf8;
	int cy, x, i, lasty, width = flayer->l_width;

	p = ((struct markdata *)flayer->l_data)->md_window;
	fore = p;
	lasty = p->w_histheight + flayer->l_height - 1;

	/* the cell just past a row's width is a space unless the row wraps */
	for (line->sy = y; line->sy > 0 && WIN(line->sy - 1)->image[width] != ' '; line->sy--)
		;
	for (line->ey = y; line->ey < lasty && WIN(line->ey)->image[width] != ' '; line->ey++)
		;

	line->ncells = (line->ey - line->sy + 1) * width;
	if ((size_t)line->ncells + 1 > line->offsize) {
		if ((off = realloc(line->off, (line->ncells + 1) * sizeof(int))) == NULL)
			return -1;
		line->off = off;
		line->offsize = line->ncells + 1;
	}

	/* a cell can hold several characters, so measure before copying */
	utf8 = p->w_encoding == UTF8;
	need = 1;
	for (cy = line->sy; cy <= line->ey; cy++)
		for (x = 0; x < width; x++)
			need += cell_text(NULL, WIN(cy), x, utf8);
	if (need > line->size) {
		if ((buf = realloc(line->buf, need)) == NULL)
			return -1;
		line->buf = buf;
		line->size = need;
	}

	line->len = 0;
	for (i = 0, cy = line->sy; cy <= line->ey; cy++)
		for (x = 0; x < width; x++, i++) {
			line->off[i] = line->len;
			line->len += cell_text(line->buf + line->len, WIN(cy), x, utf8);
		}
	line->off[i] = line->len;
	line->buf[line->len] = '\0';
	return 0;
}

/* The cell whose text contains buffer offset o */
static int cell_at(struct search_line *line, int o)
{
	int lo = 0, hi = line->ncells - 1, mid;

	/* the last cell starting at or before o; empty cells start where the next one does */
	while (lo < hi) {
		mid = lo + (hi - lo + 1) / 2;
		if (line->off[mid] <= o)
			lo = mid;
		else
			hi = mid - 1;
	}
	return lo;
}

/*
 * Return the offset of the leftmost match starting at or after start,
 * or -1 if there's none.
 *
 * When start > 0 the match must not be treated as starting at the beginning
 * of the line, otherwise "^" would match at start. REG_STARTEND (where
 * available) also keeps the preceding text visible for word boundaries
 * like "\<".
 */
static int regex_match(regex_t *regex, const char *buf, int len, int start)
{
	regmatch_t pmatch;
	int eflags = start > 0 ? REG_NOTBOL : 0;
	int m;

	if (start >= len)
		return -1;
#ifdef REG_STARTEND
	pmatch.rm_so = start;
	pmatch.rm_eo = len;
	if (regexec(regex, buf, 1, &pmatch, eflags | REG_STARTEND) != 0)
		return -1;
	m = (int)pmatch.rm_so;
#else
	if (regexec(regex, buf + start, 1, &pmatch, eflags) != 0)
		return -1;
	m = start + (int)pmatch.rm_so;
#endif
	/* an empty match at the very end ("$") has no cell to move to */
	return m < len ? m : -1;
}

/*
 * Regex counterpart of searchend() and backsearchend(). Each logical line is
 * collected and matched once, so long wrapped lines don't get rescanned for
 * every row they span.
 */
static void regex_search(struct markdata *markdata, int dir)
{
	struct search_line line = { NULL, 0, 0, NULL, 0, 0, 0, 0 };
	regex_t *re = &markdata->isregex_buf;
	int width = flayer->l_width;
	int lasty = markdata->md_window->w_histheight + flayer->l_height - 1;
	int y, m, start, limit, cell, found = -1;

	if (dir > 0) {
		/* first match right of the cursor */
		for (y = markdata->cy; y <= lasty; y = line.ey + 1) {
			if (build_search_line(y, &line) < 0)
				goto nomem;
			start = 0;
			if (y == markdata->cy)
				start = line.off[(y - line.sy) * width + markdata->cx + 1];
			if ((found = regex_match(re, line.buf, line.len, start)) >= 0)
				break;
		}
	} else {
		/* last match left of the cursor */
		for (y = markdata->cy; y >= 0; y = line.sy - 1) {
			if (build_search_line(y, &line) < 0)
				goto nomem;
			limit = line.len;
			if (y == markdata->cy)
				limit = line.off[(y - line.sy) * width + markdata->cx];
			for (start = 0; (m = regex_match(re, line.buf, line.len, start)) >= 0 && m < limit; start = m + 1)
				found = m;
			if (found >= 0)
				break;
		}
	}
	if (found < 0) {
		LGotoPos(flayer, markdata->cx, W2D(markdata->cy));
		LMsg(0, "Pattern not found");
	} else {
		cell = cell_at(&line, found);
		revto(cell % width, line.sy + cell / width);
	}
	free(line.buf);
	free(line.off);
	return;
nomem:
	free(line.buf);
	free(line.off);
	LMsg(0, "%s", strnomem);
}

/*
 * (Re)compile markdata's regex pattern from markdata->isstr, honoring the
 * current "ignorecase" setting (search_ic). Returns 0 on success, or a
 * regcomp() error code on failure (in which case an error message has
 * already been shown to the user via LMsg()).
 */
static int compile_search_regex(struct markdata *markdata)
{
	int regex_err;
	char errbuf[256];
	int cflags = REG_EXTENDED;

	if (markdata->isregex_valid) {
		regfree(&markdata->isregex_buf);
		markdata->isregex_valid = 0;
	}
	if (search_ic)
		cflags |= REG_ICASE;
	regex_err = regcomp(&markdata->isregex_buf, markdata->isstr, cflags);
	if (regex_err != 0) {
		regerror(regex_err, &markdata->isregex_buf, errbuf, sizeof(errbuf));
		LMsg(0, "Regex error: %s", errbuf);
		return regex_err;
	}
	markdata->isregex_valid = 1;
	return 0;
}
#endif

void Search(int dir)
{
	struct markdata *markdata;
	if (dir == 0) {
		markdata = (struct markdata *)flayer->l_data;
		if (markdata->isdir > 0)
			searchend(NULL, 0, NULL);
		else if (markdata->isdir < 0)
			backsearchend(NULL, 0, NULL);
		else
			LMsg(0, "No previous pattern");
	} else
		Input((dir > 0 ? "/" : "?"), ARRAY_SIZE(markdata->isstr) - 1, INP_COOKED,
		      (dir > 0 ? searchend : backsearchend), NULL, 0);
}

static void searchend(char *buf, size_t len, void *data)
{
	int x = 0, sx, ex, y;
	struct markdata *markdata;
	Window *p;

	(void)data; /* unused */

	markdata = (struct markdata *)flayer->l_data;
	p = markdata->md_window;
	markdata->isdir = 1;
	if (len)
		strcpy(markdata->isstr, buf);
#ifdef ENABLE_REGEX_SEARCH
	/*
	 * (Re)compile on every search (not just when a new pattern is
	 * entered) so that changes to the "ignorecase" setting are honored
	 * even on repeat searches (n/N) that reuse the current pattern.
	 */
	if (markdata->isregex) {
		if (compile_search_regex(markdata) == 0)
			regex_search(markdata, 1);
		return;
	}
#endif
	sx = markdata->cx + 1;
	ex = flayer->l_width - 1;
	for (y = markdata->cy; y < p->w_histheight + flayer->l_height; y++, sx = 0) {
		if ((x = matchword(markdata->isstr, y, sx, ex)) >= 0)
			break;
	}
	if (y >= p->w_histheight + flayer->l_height) {
		LGotoPos(flayer, markdata->cx, W2D(markdata->cy));
		LMsg(0, "Pattern not found");
	} else
		revto(x, y);
}

static void backsearchend(char *buf, size_t len, void *data)
{
	int sx, ex, x = -1, y;
	struct markdata *markdata;

	(void)data; /* unused */

	markdata = (struct markdata *)flayer->l_data;
	markdata->isdir = -1;
	if (len)
		strcpy(markdata->isstr, buf);
#ifdef ENABLE_REGEX_SEARCH
	/*
	 * (Re)compile on every search (not just when a new pattern is
	 * entered) so that changes to the "ignorecase" setting are honored
	 * even on repeat searches (n/N) that reuse the current pattern.
	 */
	if (markdata->isregex) {
		if (compile_search_regex(markdata) == 0)
			regex_search(markdata, -1);
		return;
	}
#endif
	ex = markdata->cx - 1;
	for (y = markdata->cy; y >= 0; y--, ex = flayer->l_width - 1) {
		sx = 0;
		while ((sx = matchword(markdata->isstr, y, sx, ex)) >= 0)
			x = sx++;
		if (x >= 0)
			break;
	}
	if (y < 0) {
		LGotoPos(flayer, markdata->cx, W2D(markdata->cy));
		LMsg(0, "Pattern not found");
	} else
		revto(x, y);
}

/*
 * Search for a string that matches pattern.  The first character of the
 * match must be on line y, between columns sx and ex (inclusive), but
 * the rest of the match can extend beyond column ex and even onto the
 * following line.  Returns the starting column of the first match found,
 * or -1 if there's no match.
 */
static int matchword(char *pattern, int y, int sx, int ex)
{
	uint32_t *cp, *cpe;
	unsigned char *pp;
	int cy;

	fore = ((struct markdata *)flayer->l_data)->md_window;

	for (; sx <= ex; sx++) {
		cy = y;
		cp = WIN(cy)->image + sx;
		cpe = WIN(cy)->image + flayer->l_width;
		pp = (unsigned char *)pattern;
		for (;;) {
			if ((char)*cp != *pp)
				if (!search_ic || ((*cp ^ *pp) & 0xdf) || (*cp | 0x20) < 'a' || (*cp | 0x20) > 'z')
					break;
			cp++;
			pp++;
			if (*pp == 0)
				return sx;
			if (cp == cpe) {
				/*
				 * We have a partial match, but we've hit
				 * the end of this line.  Does it wrap onto
				 * the following line?  If not, we're done.
				 */
				if (*cp == ' ' || cy >= fore->w_histheight + flayer->l_height - 1)
					break;

				/*
				 * This line does wrap, so look on the next
				 * line for the rest of our match.
				 */
				cy++;
				cp = WIN(cy)->image;
				cpe = WIN(cy)->image + flayer->l_width;
			}
		}
	}
	return -1;
}

/********************************************************************
 *  Emacs style ISearch
 */

static char *isprompts[] = {
	"I-search backward: ", "failing I-search backward: ",
	"I-search: ", "failing I-search: "
};

static int is_redo(struct markdata *);
static void is_process(char *, size_t, void *);
static int is_bm(char *, int, int, int, int);

static int is_bm(char *str, int l, int p, int end, int dir)
{
	int tab[256];
	int i, q;
	unsigned char *s, c;
	int w = flayer->l_width;

	/* *sigh* to make WIN work */
	fore = ((struct markdata *)flayer->l_next->l_data)->md_window;
	if (p < 0 || p + l > end)
		return -1;
	if (l == 0)
		return p;
	if (dir < 0)
		str += l - 1;
	for (i = 0; i < 256; i++)
		tab[i] = l * dir;
	for (i = 0; i < l - 1; i++, str += dir) {
		q = *(unsigned char *)str;
		tab[q] = (l - 1 - i) * dir;
		if (search_ic && (q | 0x20) >= 'a' && ((q | 0x20) <= 'z'))
			tab[q ^ 0x20] = (l - 1 - i) * dir;
	}
	if (dir > 0)
		p += l - 1;
	while (p >= 0 && p < end) {
		q = p;
		s = (unsigned char *)str;
		for (i = 0;;) {
			c = (WIN(q / w))->image[q % w];
			if (i == 0)
				p += tab[(int)(unsigned char)c];
			if (c != *s)
				if (!search_ic || ((c ^ *s) & 0xdf) || (c | 0x20) < 'a' || (c | 0x20) > 'z')
					break;
			q -= dir;
			s -= dir;
			if (++i == l)
				return q + (dir > 0 ? 1 : -l);
		}
	}
	return -1;
}

static void is_process(char *p, size_t len, void *data)
{				/* i-search */
	int pos, x, y, dir;
	struct markdata *markdata;

	(void)data; /* unused */

	if (len == 0)
		return;
	markdata = (struct markdata *)flayer->l_next->l_data;

	pos = markdata->cx + markdata->cy * flayer->l_width;
	LGotoPos(flayer, markdata->cx, W2D(markdata->cy));

	switch (*p) {
	case '\007':		/* CTRL-G */
		pos = markdata->isstartpos;
	 /*FALLTHROUGH*/ case '\033':	/* ESC */
		*p = 0;
		break;
	case '\013':		/* CTRL-K */
	case '\027':		/* CTRL-W */
		markdata->isistrl = 1;
	 /*FALLTHROUGH*/ case '\b':
	case '\177':
		if (markdata->isistrl == 0)
			return;
		markdata->isistrl--;
		pos = is_redo(markdata);
		*p = '\b';
		break;
	case '\023':		/* CTRL-S */
	case '\022':		/* CTRL-R */
		if (markdata->isistrl >= (int)ARRAY_SIZE(markdata->isistr))
			return;
		dir = (*p == '\023') ? 1 : -1;
		pos += dir;
		if (markdata->isdir == dir && markdata->isistrl == 0) {
			strcpy(markdata->isistr, markdata->isstr);
			markdata->isistrl = markdata->isstrl = strlen(markdata->isstr);
			break;
		}
		markdata->isdir = dir;
		markdata->isistr[markdata->isistrl++] = *p;
		break;
	default:
		if (*p < ' ' || markdata->isistrl >= (int)ARRAY_SIZE(markdata->isistr)
		    || markdata->isstrl >= (int)ARRAY_SIZE(markdata->isstr) - 1)
			return;
		markdata->isstr[markdata->isstrl++] = *p;
		markdata->isistr[markdata->isistrl++] = *p;
		markdata->isstr[markdata->isstrl] = 0;
	}
	if (*p && *p != '\b')
		pos =
		    is_bm(markdata->isstr, markdata->isstrl, pos,
			  flayer->l_width * (markdata->md_window->w_histheight + flayer->l_height), markdata->isdir);
	if (pos >= 0) {
		x = pos % flayer->l_width;
		y = pos / flayer->l_width;
		LAY_CALL_UP
		    (LayRedisplayLine(INPUTLINE, 0, flayer->l_width - 1, 0);
		     revto(x, y); if (W2D(markdata->cy) == INPUTLINE)
		     revto_line(markdata->cx, markdata->cy, INPUTLINE > 0 ? INPUTLINE - 1 : 1);) ;
	}
	if (*p)
		inp_setprompt(isprompts[markdata->isdir + (pos < 0) + 1], markdata->isstrl ? markdata->isstr : "");
	flayer->l_x = markdata->cx;
	flayer->l_y = W2D(markdata->cy);
	LGotoPos(flayer, flayer->l_x, flayer->l_y);
	if (!*p) {
		/* we are about to finish, keep cursor position */
		flayer->l_next->l_x = markdata->cx;
		flayer->l_next->l_y = W2D(markdata->cy);
	}
}

static int is_redo(struct markdata *markdata)
{
	int i, pos, npos, dir;
	char c;

	npos = pos = markdata->isstartpos;
	dir = markdata->isstartdir;
	markdata->isstrl = 0;
	for (i = 0; i < markdata->isistrl; i++) {
		c = markdata->isistr[i];
		if (c == '\022')	/* ^R */
			pos += (dir = -1);
		else if (c == '\023')	/* ^S */
			pos += (dir = 1);
		else
			markdata->isstr[markdata->isstrl++] = c;
		if (pos >= 0) {
			npos =
			    is_bm(markdata->isstr, markdata->isstrl, pos,
				  flayer->l_width * (markdata->md_window->w_histheight + flayer->l_height), dir);
			if (npos >= 0)
				pos = npos;
		}
	}
	markdata->isstr[markdata->isstrl] = 0;
	markdata->isdir = dir;
	return npos;
}

void ISearch(int dir)
{
	struct markdata *markdata;

	markdata = (struct markdata *)flayer->l_data;
	markdata->isdir = markdata->isstartdir = dir;
	markdata->isstartpos = markdata->cx + markdata->cy * flayer->l_width;
	markdata->isistrl = markdata->isstrl = 0;
	if (W2D(markdata->cy) == INPUTLINE)
		revto_line(markdata->cx, markdata->cy, INPUTLINE > 0 ? INPUTLINE - 1 : 1);
	Input(isprompts[dir + 1], ARRAY_SIZE(markdata->isstr) - 1, INP_RAW, is_process, NULL, 0);
	LGotoPos(flayer, markdata->cx, W2D(markdata->cy));
	flayer->l_x = markdata->cx;
	flayer->l_y = W2D(markdata->cy);
}
