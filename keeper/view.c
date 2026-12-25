/* A session's screen in a real terminal, see view.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gen/width.h"
#include "proto.h"
#include "view.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) < (b) ? (b) : (a))
#define LEN(a) (int)(sizeof(a) / sizeof(a)[0])

enum {
	TEXTS = 0x110000,        /* a cell's text from here on is a place in texts[] */
	MOSTTEXT = 256,          /* bytes of a cell's text: 32 characters at most */
	MOSTLINK = 3 * 4096,     /* and of an address: %XX for each byte of the longest that a frame can have */
	MOSTPICTURES = 512,      /* at a time in the terminal, */
	PLACEHOLDER = 0x10eeee,
	EMOJI = 0xfe0f,          /* the mark that makes one two cells wide */
	NOCOLOUR = -1
};
#define PICTUREBYTES (128u << 20) /* and their data */
#define NOWHERE (-1)
#define JOINER "\342\200\215" /* U+200D */
#define ANYWHERE (1 << 20)

uint16_t diacritic_to_num(uint32_t code); /* ../rowcolumn_diacritics_helpers.c */

/* A cell, or which half of a wide character. LOST: the other half was written over, and what a terminal shows there
 * then is its own idea. */
enum { NARROW, LEFT, RIGHT, LOST };

typedef struct {
	uint32_t text;           /* a character, or TEXTS + n; 0 in a right half */
	uint32_t link;           /* texts[link]; 0: none */
	int32_t fg, bg, line;    /* NOCOLOUR, 0-255, or 1 << 24 | rgb */
	uint16_t looks;          /* 1 << n for SGR n */
	uint8_t under;           /* the underline's style, 1 to 5 */
	uint8_t half;
} Cell;

typedef struct {
	Cell *c;
	int wraps;               /* the line goes on in the next row; 2: its last cell stayed empty, as a
	                          * wide character did not fit */
	int unsure;              /* it may have cells that not all terminals show alike */
	int goes;                /* so many cells the session's row has, when it does so there; 0: the line ends */
} Row;

typedef struct {
	int cols, rows;
	Row *row;
} Grid;

/* What a terminal is besides its cells. */
typedef struct {
	int alt;                 /* the alternate screen is shown */
	unsigned modes;          /* 1 << the place in passed[] */
	int cursor, keypad, shape;
	int keyboard[2];         /* the flags for keys: each of the two screens has its own */
	int32_t colour[260];     /* NOCOLOUR, or 0xRRGGBB; 256 the cursor, 258 text, 259 background */
} State;

static const int passed[] = { 1, 9, 1000, 1002, 1003, 1006 };
static const Cell blank = { ' ', 0, NOCOLOUR, NOCOLOUR, NOCOLOUR, 0, 0, NARROW };

static struct view_left nowhere;
struct view_left *view_left = &nowhere;
int view_joins;

/* the session */
static Grid grid;
static State state;
static int cx, cy, waits;        /* the cursor; waits: behind the last column */
static int top, bottom;          /* the scroll region */
static int paints;               /* the terminal is to show it */
static int pushes;               /* rows that scroll off go into its scrollback */
static int low, high;            /* the rows that may be others since the last one did, */
static int apart;                /* ... or all of them */
static int stale;                /* what is on the screen is older: a frame came that was not to be shown */
static Cell pen;

/* What the terminal's scrollback has of the session's screen: the rows above the window, as from any program in one of that
 * size. When they leave the session's screen they do not go there again. Rows that are others by then do, as they are when
 * the next row leaves the window. */
static int skip;                 /* so many rows, */
static struct { uint64_t looks; int cells; } *gone; /* ... what they were, */
static int other = ANYWHERE;     /* ... and the first one that may be another one now */
static Up rest;                  /* and so much after them, in rows that are not here yet, or are not known to be the ones */
static Up base;                  /* all that is still the same, for the keeper; */
static Up first;                 /* what is above the window */
static int ahead;                /* so many rows of the next screen are there too, before those, */
static int most = ANYWHERE;      /* ... and with the rest no more than so many */
static int anew;                 /* a frame has come: its rows count from its own top on */
static int cut;                  /* ... and the next one goes on with it, not all is here */

/* the terminal */
static Grid shown;
static Grid hidden;              /* its other screen, when that was left */
static State told;
static int newcols, newrows;     /* its window */
static int ox, oy;               /* the session's cell in its first corner */
static int atx, aty;             /* its cursor; NOWHERE: not known */
static int endx, endy;           /* ... where the last frame left it */
static int fresh;                /* what is on it now is not known: it is made empty first (shown is what was there) */
static int nowy = NOWHERE;       /* ... and its cursor is in this row */
static int lost;                 /* what is on the hidden one will not be known */
static int restores;             /* it shows its main screen again as it was, when it leaves the other one */
static int whole;                /* it had the session's rows from its top on, and nothing was cut off at the right */
/* how the last frame went about in it: rows that flow in below are right in a window of any size */
static int flowed, deepest;      /* so many flowed through; the lowest row it was in, counted from the first one before that */
static int climbs;               /* so many rows it went up from there; ANYWHERE: or down to rows that were there */
static int edges;                /* it went to the window's edges and back to a place that it remembered */
static Cell ink;                 /* how what is written now looks */
static int inked;                /* ... that is known */
static Buf *out;
static size_t began, body;       /* where in it this frame begins, and what it writes besides */
static int asks, asked;          /* a frame ends with a question; the last one did */

static void need(uint32_t number);
static int pictures;

/* what lies over the picture, and is not the session's */
static Cell *note;               /* a line that says something about the connection, a cell for each column */
static int notey = NOWHERE;      /* the terminal's row it is in */
static int hid = NOWHERE;        /* ... was in when the window got another size: what it hid went nowhere */
static int joins;                /* it became too long for a row then, and the window begins with its end */

/* ---- texts: what does not fit in a number ---- */

static struct { char *s; uint32_t len, next; int used; } *texts;
static uint32_t ntexts, freetext, bucket[4096];
static size_t textbytes, sweepat = 1 << 20;

static uint32_t
hash(const char *s, size_t n)
{
	uint32_t h = 2166136261u;

	while (n-- > 0)
		h = (h ^ (unsigned char)*s++) * 16777619u;
	return (h ^ h >> 15) % LEN(bucket);
}

static void
useall(const Grid *g)
{
	int x, y;

	for (y = 0; y < g->rows; y++) {
		for (x = 0; x < g->cols; x++) {
			if (g->row[y].c[x].text >= TEXTS)
				texts[g->row[y].c[x].text - TEXTS].used = 1;
			texts[g->row[y].c[x].link].used = 1;
		}
	}
}

/* What no cell holds any more goes. */
static void
sweep(void)
{
	uint32_t i, *p;

	for (i = 1; i < ntexts; i++)
		texts[i].used = 0;
	useall(&grid);
	useall(&shown);
	useall(&hidden);
	texts[pen.link].used = texts[ink.link].used = 1;
	for (i = 1; i < ntexts; i++) {
		if (texts[i].used || !texts[i].s)
			continue;
		for (p = &bucket[hash(texts[i].s, texts[i].len)]; *p != i; p = &texts[*p].next)
			;
		*p = texts[i].next;
		textbytes -= texts[i].len + 48;
		free(texts[i].s);
		texts[i].s = NULL;
		texts[i].next = freetext;
		freetext = i;
	}
	sweepat = MAX(2 * textbytes, 1 << 20);
}

/* The place of a text; the same text has the same place. */
static uint32_t
keep(const char *s, size_t n)
{
	uint32_t h = hash(s, n), i;

	for (i = bucket[h]; i; i = texts[i].next) {
		if (texts[i].len == n && !memcmp(texts[i].s, s, n))
			return i;
	}
	if (textbytes > sweepat)
		sweep();
	if ((i = freetext)) {
		freetext = texts[i].next;
	} else {
		if (ntexts % 1024 == 0 && !(texts = realloc(texts, (ntexts + 1024) * sizeof(*texts))))
			abort();
		if (!ntexts)
			memset(&texts[ntexts++], 0, sizeof(*texts)); /* 0 is none */
		i = ntexts++;
	}
	if (!(texts[i].s = malloc(n)))
		abort();
	memcpy(texts[i].s, s, n);
	texts[i].len = n;
	texts[i].next = bucket[h];
	bucket[h] = i;
	textbytes += n + 48;
	return i;
}

/* ---- grids ---- */

static void
clearcells(Cell *c, int n, int32_t bg)
{
	while (n-- > 0) {
		*c = blank;
		c++->bg = bg;
	}
}

static void
setsize(Grid *g, int cols, int rows)
{
	int y;

	for (y = 0; y < g->rows; y++)
		free(g->row[y].c);
	free(g->row);
	g->cols = cols;
	g->rows = rows;
	if (!(g->row = calloc(rows, sizeof(Row))))
		abort();
	for (y = 0; y < rows; y++) {
		if (!(g->row[y].c = malloc(cols * sizeof(Cell))))
			abort();
		clearcells(g->row[y].c, cols, NOCOLOUR);
	}
}

static void
cleargrid(Grid *g)
{
	int y;

	for (y = 0; y < g->rows; y++) {
		clearcells(g->row[y].c, g->cols, NOCOLOUR);
		g->row[y].wraps = g->row[y].unsure = 0;
	}
}

/* (when the frame that brought another grid is refused, the cursor is where the one before it left it) */
static void
endin(void)
{
	endx = MIN(endx, shown.cols);
	endy = MIN(endy, shown.rows - 1);
}

static void
sizeshown(int cols, int rows)
{
	setsize(&shown, cols, rows);
	endin();
}

/* Rows a to b move up n rows (down when n < 0). */
static void
scroll(Grid *g, int a, int b, int n)
{
	Row r;
	int i, y;

	n = MAX(MIN(n, b - a + 1), a - b - 1);
	for (i = 0; i < abs(n); i++) {
		r = g->row[n > 0 ? a : b];
		if (n > 0)
			memmove(&g->row[a], &g->row[a+1], (b - a) * sizeof(Row));
		else
			memmove(&g->row[a+1], &g->row[a], (b - a) * sizeof(Row));
		y = n > 0 ? b : a;
		g->row[y] = r;
		g->row[y].wraps = g->row[y].unsure = 0;
		clearcells(r.c, g->cols, NOCOLOUR);
	}
	/* what went on over the edges goes on no more */
	if (n && a > 0)
		g->row[a-1].wraps = 0;
	if (n && b - MAX(n, 0) >= a)
		g->row[b - MAX(n, 0)].wraps = 0;
}

/* Half of a wide character is overwritten: in a frame the other half is blank then, */
static void
split(Row *r, int x, int cols)
{
	if (r->c[x].half == RIGHT && x > 0)
		clearcells(&r->c[x-1], 1, r->c[x-1].bg);
	if (r->c[x].half == LEFT && x + 1 < cols)
		clearcells(&r->c[x+1], 1, r->c[x+1].bg);
}

/* ... and in the terminal it is not known, so it is written anew. */
static void
splitshown(Row *r, int x)
{
	if (r->c[x].half == RIGHT && x > 0)
		r->c[x-1].half = LOST;
	if (r->c[x].half == LEFT && x + 1 < shown.cols)
		r->c[x+1].half = LOST;
}

/* What the terminal shows in this cell is not known. */
static void
lose(Row *r, int x)
{
	splitshown(r, x);
	r->c[x].half = LOST;
}

/* ---- to the terminal ---- */

static void
say(const char *s)
{
	memcpy(buf_more(out, strlen(s)), s, strlen(s));
}

static int
same(const Cell *a, const Cell *b)
{
	return !memcmp(a, b, sizeof(*a));
}

/* What a row of the session looks like, in a number. */
static uint64_t
looksof(int y, int *cells)
{
	const Cell *c = grid.row[y].c;
	int x, n = grid.cols;
	uint64_t h = 14695981039346656037u, v[3];

	while (n > 0 && same(&c[n-1], &blank))
		n--;
	*cells = n;
	for (x = 0; x < n; x++) {
		memcpy(v, &c[x], sizeof(v));
		/* (a text's place is another one's later) */
		if (c[x].text >= TEXTS)
			v[0] = hash(texts[c[x].text - TEXTS].s, texts[c[x].text - TEXTS].len) | (uint64_t)texts[c[x].text - TEXTS].len << 32;
		if (c[x].link)
			v[0] += (uint64_t)hash(texts[c[x].link].s, texts[c[x].link].len) << 40;
		h = (h ^ v[0]) * 1099511628211u;
		h = (h ^ h >> 32 ^ v[1]) * 1099511628211u;
		h = (h ^ h >> 32 ^ v[2]) * 1099511628211u;
	}
	return h;
}

/* So many cells of a row in the terminal are not blank. */
static int
usedcells(int y)
{
	const Cell *c = shown.row[y].c;
	int n = shown.cols;

	while (n > 0 && same(&c[n-1], &blank))
		n--;
	return n;
}

/* From where the cursor is: what is written here may come to a window that has another height already, and there it is
 * still at its text. Where nothing is below that, it goes down with line feeds, as any program does it: they move the
 * screen up when it is full. */
static void
moveto(int x, int y)
{
	int n;

	if (aty == NOWHERE) {
		buf_printf(out, "\033[%d;%dH", y + 1, x + 1);
		climbs = ANYWHERE;
	} else {
		for (n = aty + 1; n <= y && !usedcells(n); n++)
			;
		deepest = MAX(deepest, aty + flowed);
		climbs = MAX(climbs, y > aty && n <= y ? ANYWHERE : deepest - y - flowed);
		if (y < aty)
			buf_printf(out, y + 1 < aty ? "\033[%dA" : "\033[A", aty - y);
		else if (n <= y)
			buf_printf(out, aty + 1 < y ? "\033[%dB" : "\033[B", y - aty);
		else
			for (n = aty; n < y; n++)
				say("\n");
		if (x != atx && x)
			buf_printf(out, "\033[%dG", x + 1);
		else if (x != atx)
			say("\r");
	}
	atx = x;
	aty = y;
}

static void
saycolour(int32_t c, int base)
{
	if (c >= 1 << 24)
		buf_printf(out, ";%d;2;%d;%d;%d", base + 8, c >> 16 & 255, c >> 8 & 255, c & 255);
	else if (c >= 0 && c < 8 && base < 50)
		buf_printf(out, ";%d", base + c);
	else if (c >= 0 && c < 16 && base < 50)
		buf_printf(out, ";%d", base + 60 + c - 8);
	else if (c >= 0)
		buf_printf(out, ";%d;5;%d", base + 8, c);
}

/* What is written next looks like this. */
static void
ink_(const Cell *c)
{
	int i;

	if (!inked || c->looks != ink.looks || c->under != ink.under || c->fg != ink.fg || c->bg != ink.bg ||
	    c->line != ink.line) {
		say("\033[0");
		for (i = 1; i < 10; i++) {
			if (c->looks >> i & 1)
				buf_printf(out, ";%d", i);
		}
		if (c->under)
			buf_printf(out, c->under > 1 ? ";4:%d" : ";4", c->under);
		saycolour(c->fg, 30);
		saycolour(c->bg, 40);
		saycolour(c->line, 50);
		say("m");
	}
	if (!inked || c->link != ink.link) {
		say("\033]8;;");
		if (c->link)
			memcpy(buf_more(out, texts[c->link].len), texts[c->link].s, texts[c->link].len);
		say("\033\\");
	}
	ink = *c;
	inked = 1;
}

/* Looks as at the beginning. */
static void
plain(void)
{
	ink_(&blank);
}

/* The terminal's window has another size, or somebody else wrote there. */
static void
empty(void)
{
	if (!fresh)
		return;
	plain();
	/* (from the cursor: rows that come back from the scrollback in this moment are above that) */
	if (nowy == NOWHERE || told.alt)
		say("\033[H\033[J");
	else if (nowy)
		buf_printf(out, "\033[%dA\r\033[J", nowy);
	else
		say("\r\033[J");
	/* (what comes now does not belong to the line above, which was not the session's) */
	if (joins && !told.alt)
		buf_printf(out, "\033[999B\n\033[%dA", newrows - 1);
	joins = 0;
	nowy = NOWHERE;
	hid = NOWHERE;
	atx = aty = fresh = climbs = deepest = flowed = 0;
	apart = 1;
	if (shown.cols != newcols || shown.rows != newrows)
		sizeshown(newcols, newrows);
	else
		cleargrid(&shown);
}

static void
saytext(uint32_t text)
{
	unsigned char *p;
	const char *s;
	size_t n;

	if (text >= TEXTS) {
		s = texts[text - TEXTS].s;
		n = texts[text - TEXTS].len;
		/* with a joiner at the end the next cell would become a part of this one */
		if (view_joins && n > 3 && !memcmp(s + n - 3, JOINER, 3))
			n -= 3;
		memcpy(buf_more(out, n), s, n);
		return;
	}
	p = buf_more(out, 4);
	out->n -= 4 - utf8_put(text, p);
}

/* ---- the picture in the terminal of the session's cells ---- */

/* The number of the picture a cell shows a piece of; 0: it is no such cell. */
static uint32_t
picturein(const Cell *c)
{
	const unsigned char *s;
	uint32_t u, marks = 0, high = 0;
	size_t n, len;

	if (c->text < TEXTS)
		return 0;
	s = (unsigned char *)texts[c->text - TEXTS].s;
	n = texts[c->text - TEXTS].len;
	for (; (len = utf8_rune(s, n, &u)); s += len, n -= len) {
		if (!marks && u != PLACEHOLDER)
			return 0;
		if (marks++ == 3)
			high = diacritic_to_num(u);
	}
	return c->fg >= 1 << 24 ? (high ? high - 1 : 0) << 24 | (c->fg & 0xffffff) : 0;
}

/* What the terminal's cell x y has to show. */
static Cell
wanted(int x, int y)
{
	const Cell *l;
	Cell c = blank;
	uint32_t number;

	if (y == notey)
		return note[x];
	x += ox;
	y += oy;
	if (x >= grid.cols || y >= grid.rows)
		return c;
	l = grid.row[y].c;
	c = l[x];
	/* no half of a wide character at the edge */
	if ((c.half == LEFT && (x + 1 >= grid.cols || l[x+1].half != RIGHT || x + 1 - ox >= shown.cols)) ||
	    (c.half == RIGHT && (x == ox || l[x-1].half != LEFT))) {
		c.text = ' ';
		c.half = NARROW;
	}
	if (c.text == PLACEHOLDER || (number = picturein(&c))) {
		if (pictures && c.text != PLACEHOLDER) {
			need(number);
		} else {
			c = blank;
			c.bg = l[x].bg;
		}
	}
	return c;
}

/* One of the letters that flags are made of: with the one before it it is one picture in some terminals. */
static int
flagletter(const Cell *c)
{
	return c->text >= 0x1f1e6 && c->text <= 0x1f1ff;
}

/* As wide in every terminal. */
static int
agreed(const Cell *c)
{
	return c->text < TEXTS && !(widthbits(c->text) & 4) && !flagletter(c);
}

/* Whether a terminal may show this cell in another way: its character has another width there, or is taken for a part of
 * the one before it. So it is with emojis, with the colour of a hand, with vowel signs and with what comes after them. */
static int
unsure(const Row *r, int x)
{
	const Cell *c = &r->c[x], *before = x > 1 && c[-1].half == RIGHT ? c - 2 : x > 0 ? c - 1 : c;

	return r->unsure && ((!agreed(c) && !picturein(c)) || (!agreed(before) && !picturein(before)));
}

/* Whether the row's line goes on in the next one, and the terminal can be made to wrap there by itself. */
static int
wrapshere(int y)
{
	const Row *r = grid.rows ? &grid.row[MIN(y + oy, grid.rows - 1)] : NULL;
	Cell c = blank;

	if (grid.cols != shown.cols || y + 1 >= shown.rows || y + oy + 1 >= grid.rows || !r->wraps)
		return 0;
	/* another one is there now, which would fit; or something in the cell that a wide one left free */
	c.bg = r->c[grid.cols-1].bg;
	if (r->wraps == 2 && (r[1].c[0].half != LEFT || !same(&r->c[grid.cols-1], &c)))
		return 0;
	if (notey != NOWHERE && (y == notey || y + 1 == notey))
		return 0;
	return agreed(&r->c[grid.cols-1]) && agreed(&r[1].c[0]) &&
		(r->c[grid.cols-1].half != RIGHT || agreed(&r->c[grid.cols-2])) ? r->wraps : 0;
}

/* A few cells that are right already are written again, if that is shorter than to go over them. */
static int
between(int x, int y)
{
	const Cell *c = shown.row[y].c;
	int i;

	if (!inked || atx == NOWHERE || atx > x || x - atx > 4)
		return 0;
	for (i = atx; i < x; i++) {
		if (c[i].text >= 0x7f || c[i].looks != ink.looks || c[i].under != ink.under || c[i].fg != ink.fg ||
		    c[i].bg != ink.bg || c[i].line != ink.line || c[i].link != ink.link || c[i].half != NARROW)
			return 0;
	}
	for (i = atx; i < x; i++)
		saytext(c[i].text);
	atx = x;
	return 1;
}

/* One cell, where the cursor is already or anywhere. */
static void
writecell(int x, int y, const Cell *c, int here)
{
	Row *r = &shown.row[y];
	int next = x + 1 + (c->half == LEFT), lost = next < shown.cols && unsure(r, next);
	/* (as wide as it may be in a terminal that counts otherwise) */
	int most = agreed(c) ? 0 : c->text >= TEXTS ? (int)texts[c->text - TEXTS].len : 2;

	if (!here && !(aty == y && between(x, y)))
		moveto(x, y);
	ink_(c);
	splitshown(r, x);
	if (c->half == LEFT)
		splitshown(r, x + 1);
	r->c[x] = *c;
	if (c->half == LEFT) {
		r->c[x+1] = *c;
		r->c[x+1].half = RIGHT;
		r->c[x+1].text = 0;
	}
	r->unsure |= !agreed(c);
	if (unsure(r, x) && !flagletter(c)) {
		/* what the terminal leaves of the cell is blank, and not what was there before */
		say(c->half == LEFT ? "  " : " ");
		atx = NOWHERE;
		moveto(x, y);
	}
	saytext(c->text);
	/* what it takes besides, or had joined to what was here, is written again */
	if (next < shown.cols && (lost || unsure(r, next)))
		lose(r, next);
	if (next == shown.cols)
		r->wraps = 0;
	aty = x + most <= shown.cols ? y : NOWHERE;
	x += c->half == LEFT ? 2 : 1;
	atx = !most && x < shown.cols ? x : NOWHERE;
}

static void
erase(int x, int y, int32_t bg)
{
	Cell c = blank;

	c.bg = bg;
	moveto(x, y);
	ink_(&c);
	say("\033[K");
	splitshown(&shown.row[y], x);
	clearcells(&shown.row[y].c[x], shown.cols - x, bg);
	shown.row[y].wraps = 0;
	shown.row[y].unsure &= x > 0;
}

/* So many cells a row of the session has, when its line goes on in the next one; 0: the line ends there. */
static int
goeson(int y)
{
	return y < grid.rows && grid.row[y].wraps ? grid.cols - (grid.row[y].wraps == 2) : 0;
}

static void
paintrow(int y)
{
	Row *r = &shown.row[y];
	int x, end, last = shown.cols - 1, wraps = wrapshere(y);
	Cell c, next, w;

	/* what a terminal may have joined to the cell before goes only with that one */
	for (x = last; x > 0 && r->unsure; x--) {
		c = wanted(x, y);
		if (!same(&c, &r->c[x]) && unsure(r, x))
			lose(r, x - 1);
	}

	r->goes = goeson(y + oy);

	/* from where on the row is blank, in the colour of its end */
	c = wanted(last, y);
	w = blank;
	w.bg = c.bg;
	for (end = shown.cols; end > 0 && !wraps; end--) {
		c = wanted(end - 1, y);
		if (!same(&c, &w))
			break;
	}
	for (x = 0; x < end; x++) {
		c = wanted(x, y);
		if (x == last && wraps)
			break;
		if (same(&c, &r->c[x]) && !(x == last && r->wraps))
			continue;
		if (c.half == RIGHT)
			c = wanted(--x, y);
		writecell(x, y, &c, 0);
		x += c.half == LEFT;
	}
	if (!wraps) {
		for (x = end; x < shown.cols && same(&r->c[x], &w); x++)
			;
		if (x < shown.cols || (r->wraps && end < shown.cols))
			erase(end, y, w.bg);
		return;
	}

	/* the last cell and the next row's first, with nothing between */
	c = wanted(last, y);
	next = wanted(0, y + 1);
	if (r->wraps == wraps && same(&c, &r->c[last]) && same(&next, &shown.row[y+1].c[0]))
		return;
	if (wraps == 2) {
		erase(last, y, c.bg);
		moveto(last, y);
	} else if (c.half == RIGHT) {
		c = wanted(last - 1, y);
		writecell(last - 1, y, &c, 0);
	} else {
		writecell(last, y, &c, 0);
	}
	writecell(0, y + 1, &next, 1);
	r->wraps = wraps;
}

static void
tellcolours(void)
{
	static const int osc[] = { 12, 0, 10, 11 };
	int i;

	for (i = 0; i < LEN(state.colour); i++) {
		/* (257, the text under the cursor, has no sequence) */
		if (state.colour[i] == told.colour[i] || i == 257)
			continue;
		if (i < 256 && state.colour[i] == NOCOLOUR)
			buf_printf(out, "\033]104;%d\033\\", i);
		else if (i < 256)
			buf_printf(out, "\033]4;%d;#%06x\033\\", i, state.colour[i]);
		else if (state.colour[i] == NOCOLOUR)
			buf_printf(out, "\033]%d\033\\", 100 + osc[i-256]);
		else
			buf_printf(out, "\033]%d;#%06x\033\\", osc[i-256], state.colour[i]);
		told.colour[i] = state.colour[i];
		view_left->colours = 1;
	}
}

static void
tellmodes(void)
{
	int i, on;

	/* off first: any of the mouse's turns all of them off */
	for (on = 0; on < 2; on++) {
		for (i = 0; i < LEN(passed); i++) {
			if ((state.modes ^ told.modes) >> i & 1 && (int)(state.modes >> i & 1) == on)
				buf_printf(out, "\033[?%d%c", passed[i], on ? 'h' : 'l');
		}
	}
	told.modes = state.modes;
	if (state.keypad != told.keypad)
		say((told.keypad = state.keypad) ? "\033=" : "\033>");
	if (state.keyboard[state.alt] != told.keyboard[state.alt])
		buf_printf(out, "\033[=%d;1u", told.keyboard[state.alt] = state.keyboard[state.alt]);
	if (state.shape != told.shape)
		buf_printf(out, "\033[%d q", told.shape = state.shape);
}

/* The terminal goes to the screen the session is on: it is empty, or is made so. */
static void
follow(void)
{
	static int x = NOWHERE, y = NOWHERE, now = NOWHERE;
	Grid g = shown;

	if (told.alt == state.alt)
		return;
	plain();
	/* nothing stays on a screen that is left */
	if (told.alt != NOWHERE && told.keyboard[told.alt]) {
		say("\033[=0;1u");
		told.keyboard[told.alt] = 0;
	}
	say(state.alt ? "\033[?1049h" : "\033[?1049l");
	told.alt = view_left->alt = state.alt;
	shown = hidden;
	hidden = g;
	if (state.alt) {
		x = atx;
		y = aty;
		now = nowy;
		lost = fresh;
		fresh = 1;
	} else {
		endx = atx = x;
		endy = aty = y;
		nowy = now;
		fresh = !restores || lost || y == NOWHERE;
	}
	endin();
}

/* What is written up to finish() appears in one go, in terminals that know how to do that. In others no cursor runs
 * around. */
static void
begin(Buf *b)
{
	out = b;
	began = b->n;
	say("\033[?2026h");
	if (told.cursor)
		say("\033[?25l");
	body = out->n;
	/* (if the terminal can be asked where that is) */
	atx = asks ? endx : NOWHERE;
	aty = asks ? endy : NOWHERE;
	climbs = flowed = edges = 0;
	deepest = aty;
}

static void
finish(void)
{
	int visible = state.cursor && cx - ox < shown.cols && cy - oy < shown.rows;

	plain();
	tellcolours();
	tellmodes();
	if (out->n == body && visible == told.cursor && (!visible || (endx == cx - ox && endy == cy - oy))) {
		out->n = began;
		asked = 0;
		return;
	}
	/* (also when nobody sees it: rows that flow in begin there. Out of sight it is at the edge) */
	endx = MAX(MIN(cx - ox, shown.cols), 0);
	endy = MAX(MIN(cy - oy, shown.rows - 1), 0);
	moveto(endx, endy);
	if (visible)
		say("\033[?25h");
	/* (how large was it when it did that?) */
	if (asked && edges)
		say("\033[18t");
	if (asked)
		say(asked > 1 ? "\033[?6n" : "\033[6n");
	told.cursor = visible;
	say("\033[?2026l");
}

void
view_ask(int on)
{
	asks = on;
}

int
view_asked(void)
{
	int was = asked;

	asked = 0;
	return was ? endy + 1 : 0;
}

int
view_climbed(void)
{
	return climbs;
}

int
view_edges(void)
{
	return edges;
}

int
view_folds(int cols)
{
	int y;

	for (y = 0; y <= endy && cols != shown.cols; y++) {
		if (shown.row[y].wraps || usedcells(y) > cols)
			return 1;
	}
	return 0;
}

void
view_restores(int does)
{
	restores = does;
}

int
view_unknown(void)
{
	return fresh;
}

/* The rows above the cursor as the terminal has them now, when nothing moved: with lines wrapped anew, or each as long as it
 * was. up: what the first n of them are for the session. */
static int
rowsabove(int wraps, int n, Up *up)
{
	const Row *r;
	int x, y, wide, used, col = 0, above = 0, parts = 0;
	uint32_t before;
	Up u = first;

	for (y = 0; y < endy || (y == endy && wraps); y++) {
		if (y == hid && above < n) {
			*up = u;
			parts = n;
			n = 0;
		}
		r = &shown.row[y];
		before = u.cells;
		/* (a cursor behind the last cell of a full row may be in it still) */
		used = !wraps ? 0 : y == endy ? endx : r->wraps ? shown.cols - (r->wraps == 2) : usedcells(y);
		for (x = 0; x < used; x += wide) {
			wide = 1 + (r->c[x].half == LEFT);
			if (col + wide > newcols) {
				col = 0;
				if (++above == n)
					*up = u;
			}
			col += wide;
			u.cells += wide;
		}
		if (y == endy)
			break;
		if (parts)
			joins = above >= parts;
		parts = 0;
		u.cells = r->goes ? before + r->goes : 0;
		u.lines += !r->goes;
		if (!wraps || !r->wraps) {
			col = 0;
			if (++above == n)
				*up = u;
		}
	}
	return above;
}

static int
further(Up a, Up b)
{
	return a.lines != b.lines ? a.lines > b.lines : a.cells > b.cells;
}

int
view_moved(int now, int wraps, Up *up)
{
	Up u = base, v = base;
	int above = rowsabove(wraps != 0, 0, &u), as = rowsabove(0, 0, &u), n;

	/* (when nobody knows, rather too few: they come twice, and not never) */
	if (wraps < 0 && as < above) {
		above = as;
		wraps = 0;
	}
	n = above + 1 - now;
	joins = 0;
	if (n > 0)
		rowsabove(wraps != 0, n, &v);
	/* (rows that are not the next ones, or only pieces, are in the way there) */
	if (n > 0 && whole)
		u = v;
	*up = further(u, base) ? u : base;
	nowy = now - 1;
	return MAX(-n, 0);
}

void
view_lift(int rows, Buf *b)
{
	if (rows <= 0)
		return;
	out = b;
	plain();
	/* (right in a window of any size, should it have another one again. The cursor stays in its row) */
	say(nowy == NOWHERE ? "\033[999;1H" : "\0337\033[999B");
	while (rows-- > 0)
		say("\n");
	if (nowy == NOWHERE)
		nowy = newrows - 1;
	else
		say("\0338");
	joins = 0;
}

/* The first rows of the session's screen, in lines and cells. */
static Up
upto(int n)
{
	Up u = { 0, 0 };
	int y, cells;

	for (y = 0; y < n; y++) {
		cells = goeson(y);
		u.cells = cells ? u.cells + cells : 0;
		u.lines += !cells;
	}
	return u;
}

/* The scrollback has one more of them. */
static void
isgone(void)
{
	static int room;

	if (skip == room && !(gone = realloc(gone, (room += 256) * sizeof(*gone))))
		abort();
	gone[skip].looks = looksof(skip, &gone[skip].cells);
	skip++;
}

/* So many of those are what they were. */
static int
unchanged(void)
{
	int y, n;

	for (y = MIN(other, skip); y < skip && gone[y].looks == looksof(y, &n); y++)
		;
	other = y < skip ? y : ANYWHERE;
	return y;
}

/* Which rows the rest are: of the first n, which are all here. */
static void
restin(int n)
{
	int cells, until = MIN(n, most);

	for (; ahead > 0 && skip < until; ahead--)
		isgone();
	while ((rest.lines || rest.cells) && skip < until) {
		cells = goeson(skip);
		if (rest.lines) {
			rest.lines -= !cells;
		} else if (cells && (uint32_t)cells <= rest.cells) {
			rest.cells -= cells;
		} else {
			/* a part of it: it goes there whole */
			rest.cells = 0;
			break;
		}
		isgone();
	}
	if (until < n) {
		/* what comes now a program wrote since */
		rest = (Up){ 0, 0 };
		ahead = 0;
	}
}

/* They will be others, by number or by length. */
static void
asrest(void)
{
	int n = unchanged();
	Up u = upto(n);

	if (n < skip)
		rest = (Up){ 0, 0 };
	rest = (Up){ u.lines + rest.lines, rest.lines ? rest.cells : u.cells + rest.cells };
	skip = 0;
}

void
view_skip(Up up)
{
	/* (what the session has now is not what was on the screen) */
	skip = ahead = 0;
	rest = stale ? (Up){ 0, 0 } : up;
	restin(grid.rows);
	rest = (Up){ 0, 0 };
	base = up;
}

int
view_unskip(int rows)
{
	int n = newcols >= grid.cols ? MIN(rows, skip) : 0;

	if (n) {
		skip -= n;
		base = upto(skip);
	}
	return rows - n;
}

int
view_strays(int cols)
{
	int y, n = 0;

	for (y = state.alt ? skip : unchanged(); y < skip; y++)
		n += MAX((gone[y].cells + cols - 1) / cols, 1);
	return n;
}

Up
view_has(void)
{
	return base;
}

void
view_back(Buf *b)
{
	out = b;
	state.alt = 0;
	follow();
}

/* Nothing of the rows in the window is cut off at its right edge. */
static int
fits(void)
{
	int x, y;

	for (y = oy; y < MIN(oy + shown.rows, grid.rows); y++) {
		for (x = shown.cols; x < grid.cols; x++) {
			if (!same(&grid.row[y].c[x], &blank))
				return 0;
		}
	}
	return 1;
}

static void
touch(int a, int b)
{
	low = MIN(low, a);
	high = MAX(high, b);
	other = MIN(other, a);
}

/* The terminal's first row goes into its scrollback. flows: rows come in below and go out above, all of them and in
 * order, as with any program. Otherwise they pass through that first row. Both is right in a window of any size. */
static void
pushone(int flows)
{
	int x, y, wasx, wasy;
	Cell c;

	if (aty == NOWHERE) {
		atx = endx;
		aty = endy;
	}
	for (x = 0; x < shown.cols && !flows; x++) {
		c = wanted(x, 0);
		if (same(&c, &shown.row[0].c[x]))
			continue;
		wasx = atx;
		wasy = aty;
		plain();
		say("\0337\033[H\033[K");
		clearcells(shown.row[0].c, shown.cols, NOCOLOUR);
		shown.row[0].wraps = atx = aty = 0;
		paintrow(0);
		plain();
		say("\033[999B\n\0338");
		atx = wasx;
		aty = wasy;
		scroll(&shown, 0, shown.rows - 1, 1);
		flowed++;
		edges = apart = 1;
		return;
	}
	paintrow(0);
	for (y = apart ? 1 : MAX(low - oy, 1); flows && y <= (apart ? shown.rows - 1 : MIN(high - oy, shown.rows - 1)); y++)
		paintrow(y);
	apart = !flows;
	low = grid.rows;
	high = NOWHERE;
	plain(); /* (the row that appears has the background there is) */
	if (aty == NOWHERE)
		moveto(0, shown.rows - 1);
	/* (the window's last row, whichever that is, moves it all; the session's may be above that) */
	if (aty < shown.rows - 1) {
		say("\0337\033[999B\n\0338");
		edges = 1;
	} else {
		say("\n");
	}
	scroll(&shown, 0, shown.rows - 1, 1);
	flowed++;
}

/* A row of the session goes into the terminal's scrollback. If it is wider than the terminal it goes there as several,
 * joined: what is cut off on the screen is nowhere else later. (A picture cannot be folded.) */
static void
pushrow(int at)
{
	static Grid pieces;
	Grid session = grid;
	const Cell *c = grid.row[at].c;
	int used = grid.cols, wasx = ox, wasy = oy, flows = !ox && oy <= at, x, y, n;

	while (used > shown.cols && same(&c[used-1], &blank))
		used--;
	for (x = 0; x < used && c[x].text != PLACEHOLDER && !picturein(&c[x]); x++)
		;
	ox = 0;
	if (used <= shown.cols || x < used || shown.cols < 2) {
		/* the window is there, or goes down to it */
		apart |= oy != at;
		oy = at;
		pushone(flows);
		oy = flows ? at + 1 : wasy;
		ox = wasx;
		if (at + shown.rows < grid.rows)
			touch(at + shown.rows - 1, at + shown.rows);
		return;
	}
	n = used / (shown.cols - 1) + 2;
	if (pieces.cols != shown.cols || pieces.rows < n)
		setsize(&pieces, shown.cols, n);
	else
		cleargrid(&pieces);
	for (x = y = 0; x < used; x += n, y++) {
		n = MIN(shown.cols, used - x);
		if (c[x+n-1].half == LEFT)
			n--;
		memcpy(pieces.row[y].c, &c[x], n * sizeof(*c));
		pieces.row[y].wraps = x + n >= used ? 0 : n < shown.cols ? 2 : 1;
	}
	grid = pieces;
	for (oy = 0; oy < y; oy++)
		pushone(0);
	grid = session;
	ox = wasx;
	oy = wasy;
}

/* All rows above this one are in the terminal's scrollback. */
static void
flow(int n)
{
	while (skip < n) {
		pushrow(skip);
		isgone();
	}
}

/* All that differs. */
static void
paint(void)
{
	int y, to, had;
	Up u;

	follow();
	empty();
	if (!state.alt && !cut) {
		restin(grid.rows);
		/* (what is still to come then never comes: empty rows below the cursor, when the session's screen got smaller) */
		rest = (Up){ 0, 0 };
		ahead = 0;
	}
	had = state.alt ? 0 : unchanged();
	/* the cursor is always in sight, when the terminal is smaller than the session, and rows that are in the scrollback
	 * are not shown again */
	y = MAX(MIN(ox, cx), cx - shown.cols + 1);
	to = MAX(MIN(oy, cy), cy - shown.rows + 1);
	to = MAX(MIN(to, grid.rows - shown.rows), MIN(had, cy));
	if (!state.alt && !stale && !cut && notey == NOWHERE && (to > skip || (to > had && to != oy))) {
		if (pushes) {
			skip = had;
			flow(to);
		}
		while (skip < to)
			isgone();
		had = to;
	}
	ox = MAX(MIN(y, grid.cols - shown.cols), 0);
	oy = to;
	if (!state.alt) {
		u = upto(had);
		base = anew || further(u, base) ? u : base;
		first = upto(oy);
		whole = !stale && !ox && oy == had && fits();
		anew = 0;
	}
	for (y = 0; y < shown.rows; y++)
		paintrow(y);
}

/* ---- frames ---- */

static int
number(const char **p, const char *e, int *n)
{
	const char *s = *p;

	for (*n = 0; *p < e && **p >= '0' && **p <= '9' && *p - s < 6; (*p)++)
		*n = *n * 10 + **p - '0';
	return *p == s;
}

static int
colour(const char **p, const char *e, int32_t *c)
{
	int v[4], i, n;

	if (*p >= e || *(*p)++ != ';' || number(p, e, &v[0]) || (v[0] != 5 && v[0] != 2))
		return -1;
	n = v[0] == 5 ? 1 : 3;
	for (i = 1; i <= n; i++) {
		if (*p >= e || *(*p)++ != ';' || number(p, e, &v[i]) || v[i] > 255)
			return -1;
	}
	*c = n == 1 ? v[1] : 1 << 24 | v[1] << 16 | v[2] << 8 | v[3];
	return 0;
}

static int
looks(const char *p, const char *e)
{
	Cell k = blank;
	int n;

	k.link = pen.link;
	if (number(&p, e, &n) || n)
		return -1;
	while (p < e) {
		if (*p++ != ';' || number(&p, e, &n))
			return -1;
		if (n == 4 && p < e && *p == ':') {
			p++;
			if (number(&p, e, &n) || n < 2 || n > 5)
				return -1;
			k.under = n;
		} else if (n == 4) {
			k.under = 1;
		} else if (n >= 1 && n <= 9 && n != 6) {
			k.looks |= 1 << n;
		} else if (n >= 30 && n <= 37) {
			k.fg = n - 30;
		} else if (n >= 90 && n <= 97) {
			k.fg = n - 90 + 8;
		} else if (n >= 40 && n <= 47) {
			k.bg = n - 40;
		} else if (n >= 100 && n <= 107) {
			k.bg = n - 100 + 8;
		} else if (n == 38 || n == 48 || n == 58) {
			if (colour(&p, e, n == 38 ? &k.fg : n == 48 ? &k.bg : &k.line))
				return -1;
		} else {
			return -1;
		}
	}
	pen = k;
	return 0;
}

static int
mode(int n, int on)
{
	int i;

	for (i = 0; i < LEN(passed); i++) {
		if (passed[i] == n) {
			state.modes = (state.modes & ~(1u << i)) | (unsigned)on << i;
			return 0;
		}
	}
	if (n == 25) {
		state.cursor = on;
	} else if (n == 1049) {
		if (on && !state.alt)
			asrest();
		state.alt = on;
		cleargrid(&grid);
		touch(0, grid.rows - 1);
	} else if (n != 1004 && n != 2004) { /* (these are always on in the terminal) */
		return -1;
	}
	return 0;
}

static void
move(int n)
{
	scroll(&grid, top, bottom, n);
	if (!paints)
		return;
	/* the terminal does the same, if it shows all of it */
	follow();
	if (fresh || oy || bottom >= shown.rows || abs(n) > bottom - top)
		return;
	plain();
	buf_printf(out, "\033[%d;%dr\033[%d%c\033[r", top + 1, bottom + 1, abs(n), n > 0 ? 'S' : 'T');
	atx = aty = NOWHERE;
	scroll(&shown, top, bottom, n);
}

static int
csi(const char *p, const char *e, int final)
{
	int n = 0, m = 0, private = p < e && (*p == '?' || *p == '=') ? *p++ : 0;

	if (final == 'm')
		return private ? -1 : looks(p, e);
	if (p == e && !private && (final == 'K' || final == 'r')) {
		n = final == 'K' ? grid.cols - cx : 1;
		m = grid.rows;
	} else if (final == 'K' || number(&p, e, &n)) {
		return -1;
	}
	if (p < e && *p == ';') {
		p++;
		if (number(&p, e, &m))
			return -1;
	}
	if (private == '?')
		return p != e || m || (final != 'h' && final != 'l') ? -1 : mode(n, final == 'h');
	if (private) {
		if (p != e || final != 'u' || m != 1 || n > 31)
			return -1;
		state.keyboard[state.alt] = n;
		return 0;
	}
	if (final == 'q') {
		if (e - p != 1 || *p != ' ' || n > 7)
			return -1;
		state.shape = n;
		return 0;
	}
	if (p != e)
		return -1;
	waits = 0;
	switch (final) {
	case 'H':
		if (n < 1 || m < 1 || n > grid.rows || m > grid.cols)
			return -1;
		cy = n - 1;
		cx = m - 1;
		return 0;
	case 'X':
	case 'K':
		if (n < 1 || n > grid.cols - cx)
			return -1;
		split(&grid.row[cy], cx, grid.cols);
		split(&grid.row[cy], cx + n - 1, grid.cols);
		clearcells(&grid.row[cy].c[cx], n, pen.bg);
		if (cx + n == grid.cols)
			grid.row[cy].wraps = 0;
		touch(cy, cy);
		return 0;
	case 'r':
		if (n < 1 || m < n || m > grid.rows)
			return -1;
		top = n - 1;
		bottom = m - 1;
		cx = cy = 0;
		return 0;
	case 'S':
	case 'T':
		if (n < 1)
			return -1;
		move(final == 'S' ? n : -n);
		touch(MAX(top - 1, 0), bottom);
		return 0;
	}
	return -1;
}

static int
osc(const char *p, const char *e)
{
	const char *s;
	int n, i, k;
	int32_t v;

	if (number(&p, e, &n))
		return -1;
	if (n == 8) {
		if (e - p < 2 || p[0] != ';' || p[1] != ';' || e - p > 2 + MOSTLINK)
			return -1;
		for (s = p += 2; s < e; s++) {
			if (*s <= ' ' || *s > '~')
				return -1;
		}
		pen.link = e > p ? keep(p, e - p) : 0;
		return 0;
	}
	if (n == 104 && p == e) {
		for (i = 0; i < 256; i++)
			state.colour[i] = NOCOLOUR;
		return 0;
	}
	i = n % 100 == 10 ? 258 : n % 100 == 11 ? 259 : n % 100 == 12 ? 256 : NOWHERE;
	if (n >= 110 && n <= 112 && p == e) {
		state.colour[i] = NOCOLOUR;
		return 0;
	}
	if (n == 4) {
		if (p >= e || *p++ != ';' || number(&p, e, &i) || i > 255)
			return -1;
	} else if (n < 10 || n > 12) {
		return -1;
	}
	if (e - p != 8 || p[0] != ';' || p[1] != '#')
		return -1;
	for (k = 2, v = 0; k < 8; k++) {
		if (!memchr("0123456789abcdef", p[k], 16))
			return -1;
		v = v << 4 | (p[k] <= '9' ? p[k] - '0' : p[k] - 'a' + 10);
	}
	state.colour[i] = v;
	return 0;
}

/* A mark joins the cell the cursor is behind. */
static int
join(uint32_t u)
{
	char s[MOSTTEXT + 8];
	int x = waits ? cx : cx - 1, n;
	Row *r = &grid.row[cy];
	Cell *c;

	if (x > 0 && r->c[x].half == RIGHT)
		x--;
	if (x < 0)
		return -1;
	c = &r->c[x];
	if (c->text >= TEXTS) {
		n = texts[c->text - TEXTS].len;
		memcpy(s, texts[c->text - TEXTS].s, n);
	} else {
		n = utf8_put(c->text, (unsigned char *)s);
	}
	if (n > MOSTTEXT - 4)
		return -1;
	touch(cy, cy);
	n += utf8_put(u, (unsigned char *)s + n);
	c->text = TEXTS + keep(s, n);
	if (u == EMOJI && c->half == NARROW && x + 1 < grid.cols) {
		split(r, x + 1, grid.cols);
		c->half = LEFT;
		r->c[x+1] = *c;
		r->c[x+1].text = 0;
		r->c[x+1].half = RIGHT;
		waits = x + 2 >= grid.cols;
		cx = MIN(x + 2, grid.cols - 1);
	}
	return 0;
}

/* The screen moves up by one row; the first one goes into the scrollback. */
static int
linefeed(void)
{
	if (cy != grid.rows - 1 || top || bottom != grid.rows - 1)
		return -1;
	if (paints && !state.alt) {
		restin(grid.rows - 1);
		if (pushes) {
			follow();
			empty();
			if (other < skip)
				skip = unchanged();
			flow(MAX(grid.rows - shown.rows, 0) + 1);
		} else {
			apart = 1;
		}
		if (skip)
			memmove(gone, gone + 1, --skip * sizeof(*gone));
		if (other && other < ANYWHERE)
			other--;
		if (most && most < ANYWHERE)
			most--;
		oy = MAX(oy - 1, 0);
	}
	scroll(&grid, 0, grid.rows - 1, 1);
	low--;
	high--;
	return 0;
}

static int
put(uint32_t u)
{
	int bits = widthbits(u), wide = (bits & 3) == 2;
	Row *r;

	if (bits & 8)
		return join(u);
	if (waits || (wide && cx == grid.cols - 1)) {
		if (grid.cols < 1 + wide)
			return -1;
		/* a line that goes on in the last row moves the screen up */
		if (cy == grid.rows - 1 && linefeed())
			return -1;
		else if (cy < grid.rows - 1)
			cy++;
		if (cy) {
			grid.row[cy-1].wraps = waits ? 1 : 2;
			touch(cy - 1, cy);
		}
		cx = waits = 0;
	}
	touch(cy, cy);
	r = &grid.row[cy];
	split(r, cx, grid.cols);
	r->c[cx] = pen;
	r->c[cx].text = u;
	r->c[cx].half = wide ? LEFT : NARROW;
	if (wide) {
		split(r, ++cx, grid.cols);
		r->c[cx] = pen;
		r->c[cx].text = 0;
		r->c[cx].half = RIGHT;
	}
	if (cx == grid.cols - 1) {
		waits = 1;
		r->wraps = 0;
	} else {
		cx++;
	}
	return 0;
}

static int
escape(const char *p, const char *e, size_t *used)
{
	const char *s = p + 2;

	if (e - p < 2)
		return -1;
	if (p[1] == '=' || p[1] == '>') {
		state.keypad = p[1] == '=';
		*used = 2;
		return 0;
	}
	if (p[1] == '[') {
		while (s < e && *s >= ' ' && *s < '@')
			s++;
		if (s == e || *s < 0)
			return -1;
		*used = s + 1 - p;
		return csi(p + 2, s, *s);
	}
	if (p[1] != ']')
		return -1;
	for (; s < e && *s != '\033'; s++)
		;
	if (e - s < 2 || s[1] != '\\')
		return -1;
	*used = s + 2 - p;
	return osc(p + 2, s);
}

int
view_frame(const unsigned char *p, size_t n, const Frame *f, Buf *b)
{
	const unsigned char *e = p + n;
	int cols = f->cols, rows = f->rows, i;
	uint32_t u;
	size_t len;

	if ((paints = f->show))
		begin(b);
	notey = NOWHERE; /* (nothing of it goes into the scrollback) */
	pushes = f->push && paints;
	stale = !paints;
	apart = 1;
	cut = f->cut;
	/* (one that is not shown is followed by one that goes on from what the keeper was told) */
	if (stale || f->told) {
		skip = 0;
		rest = (Up){ 0, 0 };
	} else if (f->reset || f->early) {
		asrest();
	}
	ahead = f->early;
	most = f->same < 0 ? ANYWHERE : f->same;
	low = rows;
	high = NOWHERE;
	if (f->reset) {
		if (cols != grid.cols || rows != grid.rows)
			setsize(&grid, cols, rows);
		else
			cleargrid(&grid);
		memset(&state, 0, sizeof(state));
		state.cursor = 1;
		for (i = 0; i < LEN(state.colour); i++)
			state.colour[i] = NOCOLOUR;
		cx = cy = waits = 0;
		top = 0;
		bottom = rows - 1;
	}
	if (cols != grid.cols || rows != grid.rows)
		return -1;
	pen = blank;
	for (; p < e; p += len) {
		if (*p == '\n') {
			if (linefeed())
				return -1;
			waits = 0;
			len = 1;
		} else if (*p == '\033') {
			if (escape((const char *)p, (const char *)e, &len))
				return -1;
		} else {
			if (!(len = utf8_rune(p, e - p, &u)) || u < ' ' || (u > '~' && u < 0xa0) || put(u))
				return -1;
		}
	}
	/* nothing stays open for the next one */
	if (top || bottom != rows - 1 || pen.link || pen.looks || pen.fg != NOCOLOUR || pen.bg != NOCOLOUR)
		return -1;
	if (!paints)
		return 0;
	anew = !state.alt;
	paint();
	asked = asks;
	finish();
	return 0;
}

/* ---- pictures ---- */

typedef struct Picture {
	uint32_t number;
	int there;               /* the terminal has it */
	size_t bytes;
	unsigned long used;
} Picture;

static Picture known[MOSTPICTURES];
static int nknown;
static size_t picturebytes;
static unsigned long uses;
static void (*ask)(uint32_t);

void
view_pictures(void (*want)(uint32_t number))
{
	ask = want;
	pictures = want != NULL;
}

static Picture *
findpicture(uint32_t number)
{
	static int last;
	int i;

	if (last < nknown && known[last].number == number)
		return &known[last];
	for (i = 0; i < nknown; i++) {
		if (known[i].number == number)
			return &known[last = i];
	}
	return NULL;
}

static void
droppicture(Picture *p)
{
	if (p->there)
		buf_printf(out, "\033_Ga=d,d=I,q=2,i=%u\033\\", p->number);
	picturebytes -= p->bytes;
	*p = known[--nknown];
}

/* Room for one more: those not seen for longest go. */
static void
picturesroom(size_t bytes)
{
	Picture *p, *old;

	while (nknown > 1 && (nknown == MOSTPICTURES || picturebytes + bytes > PICTUREBYTES)) {
		for (p = old = known; p < known + nknown; p++) {
			if (p->used < old->used)
				old = p;
		}
		droppicture(old);
	}
}

void
view_asknew(void)
{
	int i;

	for (i = nknown - 1; i >= 0; i--) {
		if (!known[i].there)
			droppicture(&known[i]);
	}
}

static void
need(uint32_t number)
{
	Picture *p = findpicture(number);

	if (!p) {
		picturesroom(0);
		p = &known[nknown++];
		*p = (Picture){ .number = number };
		ask(number);
	}
	p->used = ++uses;
}

int
view_picture(const unsigned char *p, size_t n, Buf *b)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	static const int formats[] = { 100, 24, 32 };
	Picture *k;
	unsigned char *o;
	uint32_t v;
	size_t at, i, piece, left;

	out = b;
	if (n < 4)
		return -1;
	if (!(k = findpicture(get32(p))) || k->there || n == 4)
		return 0; /* not asked for, or the keeper has it no more */
	if (n < 25 || p[20] > 2 || p[21] > 1)
		return -1;
	picturesroom(n);
	if (!(k = findpicture(get32(p))))
		return 0;
	/* its data, in pieces as kitty's text wants them */
	for (at = 24; at < n; at += piece) {
		piece = MIN(n - at, 3072);
		if (at == 24)
			buf_printf(out, "\033_Ga=t,q=2,i=%u,f=%d,s=%u,v=%u%s,m=%d;", get32(p), formats[p[20]],
			           get16(p + 16), get16(p + 18), p[21] ? ",o=z" : "", at + piece < n);
		else
			buf_printf(out, "\033_Gq=2,m=%d;", at + piece < n);
		o = buf_more(out, (piece + 2) / 3 * 4);
		for (i = 0; i < piece; i += 3, o += 4) {
			left = piece - i;
			v = p[at+i] << 16 | (left > 1 ? p[at+i+1] << 8 : 0) | (left > 2 ? p[at+i+2] : 0);
			o[0] = digits[v >> 18];
			o[1] = digits[v >> 12 & 63];
			o[2] = left > 1 ? digits[v >> 6 & 63] : '=';
			o[3] = left > 2 ? digits[v & 63] : '=';
		}
		say("\033\\");
	}
	buf_printf(out, "\033_Ga=p,U=1,q=2,i=%u,c=%u,r=%u,x=%u,y=%u,w=%u,h=%u\033\\", get32(p), get16(p + 4), get16(p + 6),
	           get16(p + 8), get16(p + 10), get16(p + 12), get16(p + 14));
	k->there = 1;
	k->bytes = n;
	picturebytes += n;
	return 0;
}

/* ---- the terminal ---- */

void
view_size(int cols, int rows)
{
	static int again;

	newcols = cols;
	newrows = rows;
	if (!fresh)
		hid = notey;
	notey = nowy = NOWHERE;
	fresh = 1;
	lost |= told.alt;
	if (!again++) {
		fresh = 0;
		sizeshown(cols, rows);
		/* as terminals are, and as the program that was here before should have left this one */
		memset(told.colour, 0xff, sizeof(told.colour)); /* NOCOLOUR */
		memset(state.colour, 0xff, sizeof(state.colour));
		told.cursor = 1;
	}
	inked = 0;
}

void
view_note(const char *text, Buf *b)
{
	const unsigned char *p = (const unsigned char *)text;
	size_t n = text ? strlen(text) : 0, len;
	uint32_t u;
	int x;

	if (!text && notey == NOWHERE)
		return;
	if (fresh)
		view_repaint(0, b);
	begin(b);
	if (text) {
		if (!(note = realloc(note, shown.cols * sizeof(Cell))))
			abort();
		/* where the cursor is not, and where it hides nothing if there is such a row */
		if (notey == NOWHERE)
			notey = cy - oy && (cy - oy == shown.rows - 1 || usedcells(shown.rows - 1)) ? 0 : shown.rows - 1;
		for (x = 0; x < shown.cols; x++) {
			note[x] = blank;
			note[x].looks = 1 << 7;
		}
		for (x = 1; x < shown.cols - 1 && n > 0; p += len, n -= len) {
			if (!(len = utf8_rune(p, n, &u)))
				len = 1;
			else if (u >= ' ' && u != 0x7f && !(u >= 0x80 && u < 0xa0) && (widthbits(u) & 15) == 1)
				note[x++].text = u;
		}
	} else {
		notey = NOWHERE;
	}
	paint();
	finish();
}

void
view_repaint(int foreign, Buf *b)
{
	int i;

	if (foreign) {
		told.alt = told.keypad = told.keyboard[0] = told.keyboard[1] = told.shape = NOWHERE;
		told.modes = ~state.modes & ((1u << LEN(passed)) - 1);
		for (i = 0; i < LEN(told.colour) && view_left->colours; i++)
			told.colour[i] = NOWHERE - 1;
		lost = 1;
	}
	told.cursor = 1;
	begin(b);
	inked = 0;
	fresh = 1;
	if (grid.rows)
		paint();
	empty();
	finish();
}

int
view_place(int *x, int *y)
{
	*x += ox;
	*y += oy;
	return *x >= 0 && *y >= 0 && *x < grid.cols && *y < grid.rows;
}

int
view_oldmouse(void)
{
	unsigned mouse = told.modes >> 1; /* passed[] from 9 on; the last of them is the new way */

	return mouse && mouse < 1u << (LEN(passed) - 2);
}

void
view_leave(Buf *b)
{
	int i, x, y, used;

	if (fresh)
		view_repaint(0, b);
	view_note(NULL, b);
	/* (after a frame that was refused the cursor may be out of sight) */
	used = told.alt ? NOWHERE : MAX(MIN(cy - oy, shown.rows - 1), NOWHERE);
	out = b;
	inked = 0;
	plain();
	memset(&state, 0, sizeof(state));
	for (i = 0; i < LEN(state.colour); i++)
		state.colour[i] = NOCOLOUR;
	while (nknown)
		droppicture(&known[0]);
	follow();
	empty();
	/* below what is there */
	for (y = shown.rows - 1; y > used; y--) {
		for (x = 0; x < shown.cols && same(&shown.row[y].c[x], &blank); x++)
			;
		if (x < shown.cols)
			used = y;
	}
	tellcolours();
	tellmodes();
	if (used >= shown.rows - 1)
		buf_printf(out, "\033[%d;1H\n", shown.rows);
	else
		buf_printf(out, "\033[%d;1H", used + 2);
	say("\033[?25h");
	view_left->colours = 0;
}
