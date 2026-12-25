/*
 * The frame maker (see frame.h). Part of core.c's translation unit, after
 * term.c: it reads the screens and the scrollback as term.c has them.
 *
 * A Shadow is the screen as a client shows it. frame_make writes what turns
 * it into the session's screen, and does to the shadow whatever it writes, so
 * that in the end both are the same. A full frame is the same work from an
 * empty shadow. In this order:
 *
 *   1. rows that scrolled off go through the client's screen into its own
 *      scrollback, if it has one (`push`): the client's screen first becomes
 *      the oldest of them, then row after row is added at the bottom;
 *   2. rows that are still there, but higher or lower, are moved (moverows);
 *   3. what still differs is written, cell by cell (putrow).
 *
 * Clients are not all alike, so frames keep to what terminals share:
 *
 *   - they do not agree on the width of every character. After one in doubt
 *     (widthbits 4) the place of the cursor counts as unknown;
 *   - that a line goes on in the next row is remembered by some on the upper
 *     row (underterm, kitty, foot), by others on the lower one (xterm.js,
 *     Ghostty). Row has both marks. They are set by writing the last cell and
 *     then the next row's first; the upper one is cleared by writing the last
 *     cell again, the lower one only by erasing its whole row;
 *   - what is on the screen after CSI ? 1049 l is not the same everywhere, so
 *     it counts as unknown: every row is erased or written then.
 */
#include "frame.h"

/* gstore.c: image cell x of a row as a client gets it, or a blank cell */
void gr_clientcell(const Glyph *line, int x, Glyph *g);

/* Rows for a client's own scrollback in one frame: so many if frames end early
 * (it takes some ms to make them), else those that go into so many bytes. */
#define PUSHROWS  1000
#define PUSHBYTES (4 << 20)

/* what can be seen of a cell's mode; what can be seen of a blank cell */
#define LOOKS (ATTR_BOLD | ATTR_FAINT | ATTR_ITALIC | ATTR_UNDERLINE | \
		ATTR_BLINK | ATTR_REVERSE | ATTR_INVISIBLE | ATTR_STRUCK)
#define LINES (ATTR_UNDERLINE | ATTR_REVERSE | ATTR_STRUCK)

/* u of a flag, two letters in two cells: written together, as many terminals
 * make one picture of them */
#define FLAG 0x200000
#define ISFLAGLETTER(u) BETWEEN(u, 0x1f1e6, 0x1f1ff)

/* A cell as it is shown: the same for two that nobody can tell apart. */
typedef struct {
	uint32_t u;       /* a character, a cluster, a flag; of a picture its row, column, high byte */
	ushort look;      /* LOOKS, ATTR_WIDE, ATTR_WDUMMY, ATTR_IMAGE */
	ushort id;        /* the link in linkurl; good for this frame only, not compared */
	uint32_t fg, bg, decor;
	uint32_t link;    /* made from the link's address; 0: none */
} Cell;

typedef struct {
	Cell *c;
	Glyph *raw;       /* the row of the core it was made from */
	uint64_t hash;    /* of the cells; 0: unknown what is there */
	int cost;         /* the bytes it takes to write it, about */
	uchar rawok;      /* as long as raw is the same, so are the cells */
	uchar on;         /* 1: the line goes on in the next row; 2: and the last cell
	                   * was left empty, as a wide character did not fit there */
	uchar up, low;    /* the client's marks: this row goes on (as on says); the one above goes on here */
} Row;

struct Shadow {
	int known;                /* 0: the next frame is a full one */
	int cols, rows, alt;
	Row *row;
	uint32_t epoch, top;      /* as the last frame said */
	Place pushed;             /* the first row that is not in the client's scrollback (all of it, if x is not 0) */
	int first;                /* ... which is empty so far */
	int from;                 /* the row the next frame begins with, if the last one ended early */
	int cx, cy;               /* its cursor */
	uint mode;
	int kbd[2], shape;
	uint32_t palette[260];    /* 1 << 24 | rgb; 0: not changed */
	/* a client that keeps its scrollback, whatever happens to the rows' numbers: the places go with their rows */
	int keeps;
	Place at;                 /* the first row on its (main) screen */
	Moved moved;              /* what its terminal did with its rows since, by itself */
	int same;                 /* with this frame it cannot see itself which rows are others now: so many at the top are not */
	int lift;                 /* rows that are to go there again from its screen, and are not on the session's. Or, below
	                           * 0, so many that are on the session's screen again and are there */
	int wide;                 /* ... of a window so wide */
	Change change;            /* what its scrollback has of the screen is no more than that since */
	Shadow *next;
};

#define MOVED(s) ((s)->moved.lines || (s)->moved.cells || (s)->moved.back || (s)->moved.again)

static Shadow *keeping;           /* those that do */

/* Where the client's cursor is and how the next characters look. */
typedef struct {
	Buf *b;
	int x, y;                 /* x is cols behind the last cell, -1 when it is not known */
	int cols;
	uint look;
	uint32_t fg, bg, decor, link;
} Pen;

size_t framemost;

/* What the client is to get: rows of the scrollback it has not got, before
 * them one that says how many it will not get, and then the screen. */
typedef struct {
	uint32_t left;            /* so many are left out */
	int history;              /* rows before the screen, with the one that says so */
	int done;                 /* so many of them are in the client's scrollback now */
} Way;

/* Rows being made, for all shadows. want[y] is what row y becomes; NULL: it stays. */
static struct {
	int cols, rows;
	Row *row, **want, spare[2];
	int *gain, *loss;         /* moverows */
	uint64_t *now, *then;
} work;

/* ---- bytes ---- */

static char *
room(Buf *b, size_t n)
{
	if (b->n + n > b->cap) {
		b->cap = MAX(2 * b->cap, b->n + n + 256);
		b->p = xrealloc(b->p, b->cap);
	}
	return (char *)b->p + b->n;
}

void
buf_add(Buf *b, const void *p, size_t n)
{
	memcpy(room(b, n), p, n);
	b->n += n;
}

void
buf_free(Buf *b)
{
	free(b->p);
	memset(b, 0, sizeof(*b));
}

static void
putstr(Buf *b, const char *s)
{
	buf_add(b, s, strlen(s));
}

static char *
digits(char *s, uint n)
{
	char d[12];
	int i = 0;

	do
		d[i++] = '0' + n % 10;
	while (n /= 10);
	while (i)
		*s++ = d[--i];
	return s;
}

/* CSI, lead, one number or two (b < 0: one), end */
static void
putcsi(Buf *out, const char *lead, int a, int b, const char *end)
{
	char *s = room(out, 48), *o = s;

	*o++ = '\033', *o++ = '[';
	while (*lead)
		*o++ = *lead++;
	o = digits(o, a);
	if (b >= 0) {
		*o++ = ';';
		o = digits(o, b);
	}
	while (*end)
		*o++ = *end++;
	out->n += o - s;
}

/* ---- cells and rows ---- */

/* A number for a link's address, 0 for none. The core uses the ids of links
 * again and the keeper forgets old addresses, so an id says nothing about the
 * frame before. */
static uint32_t
linknumber(int id)
{
	const uchar *s = id ? (uchar *)linkurl[id] : NULL;
	uint32_t h = 2166136261u;
	int n;

	if (!s || !*s)
		return 0;
	for (n = 0; s[n]; n++) {
		if (n == 4096)
			return 0;
		h = (h ^ s[n]) * 16777619u;
	}
	return h ? h : 1;
}

static inline int
same(const Cell *a, const Cell *b)
{
	return !((a->u ^ b->u) | (a->look ^ b->look) | (a->fg ^ b->fg) | (a->bg ^ b->bg) |
		(a->decor ^ b->decor) | (a->link ^ b->link));
}

/* Nothing to be seen but its background. */
static inline int
blank(const Cell *c)
{
	return c->u == ' ' && !c->look;
}

/* ... and no link either: as if it had been erased. */
static inline int
empty(const Cell *c)
{
	return c->u == ' ' && !c->look && !c->link;
}

static inline void
setempty(Cell *c, uint32_t bg)
{
	*c = (Cell){ .u = ' ', .fg = defaultfg, .bg = bg, .decor = DECOR_DEFAULT_COLOR };
}

/*
 * Cell x of a row of the core as a client can show it: no half of a wide
 * character alone, no control characters, and what cannot be seen is the same
 * everywhere (the letters' colour of an empty cell). The cells before it are
 * there already. Returns whether it can change while the core's row stays the
 * same (links, pictures).
 */
static int
cellof(Cell *c, const Glyph *l, int x, int cols)
{
	Glyph g = l[x];
	int varies = (g.mode & ATTR_IMAGE) != 0, w = 1;

	if (varies)
		gr_clientcell(l, x, &g);
	if (g.mode & ATTR_IMAGE) {
		g.u &= (1 << 27) - 1;
		g.mode = ATTR_IMAGE;
	} else if (x > 0 && (c[-1].look & ATTR_WIDE)) {
		/* (the second letter of a flag too) */
		memset(c, 0, sizeof(*c));
		c->look = ATTR_WDUMMY;
		return 0;
	} else {
		if (g.u > 0x7e)
			w = widthbits(cellbase(g.u)) & 3;
		if ((g.mode & ATTR_WIDE) && x + 1 < cols && (l[x+1].mode & ATTR_WDUMMY) &&
		    (w == 2 || isemojibase(cellbase(g.u)))) {
			g.mode &= LOOKS | ATTR_WIDE;
		} else {
			/* (U+2028 and 2029 end a line in a browser) */
			if (g.mode & (ATTR_WIDE | ATTR_WDUMMY) || g.u < ' ' || w != 1 || BETWEEN(g.u, 0x2028, 0x2029))
				g.u = ' ';
			g.mode &= LOOKS;
		}
	}
	if (!(g.mode & ATTR_UNDERLINE))
		g.decor = DECOR_DEFAULT_COLOR;
	else if (!tgetdecorstyle(&g))
		tsetdecorstyle(&g, UNDERLINE_STRAIGHT);
	if (g.u == ' ' && !(g.mode & (LINES | ATTR_IMAGE))) {
		g.mode = 0;
		g.fg = defaultfg;
	}
	*c = (Cell){ .u = g.u, .look = g.mode, .id = g.link, .fg = g.fg, .bg = g.bg, .decor = g.decor };
	if (g.link)
		c->link = x > 0 && c[-1].id == g.link ? c[-1].link : linknumber(g.link);
	if (ISFLAGLETTER(g.u) && x + 1 < cols && ISFLAGLETTER(l[x+1].u) &&
	    !((l[x].mode ^ l[x+1].mode) & LOOKS) && g.fg == l[x+1].fg && g.bg == l[x+1].bg &&
	    l[x].decor == l[x+1].decor && g.link == l[x+1].link) {
		c->u = FLAG + (g.u - 0x1f1e6) * 26 + (l[x+1].u - 0x1f1e6);
		c->look |= ATTR_WIDE;
	}
	return varies || g.link;
}

static inline uint64_t
mix(uint64_t h, uint64_t v)
{
	h = (h ^ v) * 0x9e3779b97f4a7c15ULL;
	return h ^ h >> 32;
}

/* Hash and cost of a row whose cells are there. */
static void
sumrow(Row *r, int cols)
{
	const Cell *c = r->c;
	uint64_t h = 1;
	uint32_t fg = defaultfg, bg = defaultbg;
	uint look = 0;
	int x, cost = 0, blanks = 0;

	for (x = 0; x < cols; x++) {
		h = mix(h, c[x].u | (uint64_t)c[x].look << 32);
		h = mix(h, c[x].fg | (uint64_t)c[x].bg << 32);
		h = mix(h, c[x].decor | (uint64_t)c[x].link << 32);
		if (empty(&c[x]) && c[x].bg == bg) {
			blanks++;
			continue;
		}
		if (c[x].fg != fg || c[x].bg != bg || (c[x].look & LOOKS) != look) {
			fg = c[x].fg, bg = c[x].bg, look = c[x].look & LOOKS;
			cost += 10;
		}
		cost += MIN(blanks, 12) + (c[x].u < 0x80 ? 1 : 3);
		blanks = 0;
	}
	r->hash = h ? h : 1;
	r->cost = cost;
}

/* w becomes what the core has in l. */
static void
makerow(Row *w, const Glyph *l, int cols)
{
	const Glyph *g = l;
	int x, varies = 0;

	for (x = 0; x < cols; x++, g++) {
		Cell *c = &w->c[x];

		/* most of all cells: a letter, or nothing */
		if (g->link || g->mode & (ATTR_IMAGE | ATTR_WIDE | ATTR_WDUMMY | LINES) || !BETWEEN(g->u, ' ', 0x7e)) {
			varies |= cellof(c, l, x, cols);
		} else {
			*c = (Cell){ .u = g->u, .look = g->mode & LOOKS, .fg = g->fg, .bg = g->bg,
				.decor = DECOR_DEFAULT_COLOR };
			if (g->u == ' ')
				c->look = 0, c->fg = defaultfg;
		}
	}
	sumrow(w, cols);
	memcpy(w->raw, l, cols * sizeof(Glyph));
	w->rawok = !varies;
	g = &l[cols-1];
	w->on = !(g->mode & ATTR_WRAP) ? 0 : (g->mode & ATTR_WPAD) && cols > 1 && w->c[cols-1].u == ' ' &&
		!(w->c[cols-1].look & ATTR_IMAGE) ? 2 : 1;
}

static void
blankrow(Row *r, int cols)
{
	int x;

	for (x = 0; x < cols; x++)
		setempty(&r->c[x], defaultbg);
	sumrow(r, cols);
	r->rawok = r->on = r->up = r->low = 0;
}

static void
newrows(Row *r, int n, int cols)
{
	for (; n > 0; n--, r++) {
		memset(r, 0, sizeof(*r));
		r->c = xmalloc(cols * sizeof(Cell));
		r->raw = xmalloc(cols * sizeof(Glyph));
	}
}

static void
freerows(Row *r, int n)
{
	for (; n > 0; n--, r++) {
		free(r->c);
		free(r->raw);
	}
}

static int
samerow(const Row *a, const Row *b, int cols)
{
	int x;

	if (a->hash != b->hash)
		return 0;
	for (x = 0; x < cols; x++) {
		if (!same(&a->c[x], &b->c[x]))
			return 0;
	}
	return 1;
}

/* Where the last character of a row begins. */
static int
lastof(const Cell *c, int cols)
{
	return cols - 1 - ((c[cols-1].look & ATTR_WDUMMY) != 0);
}

/* ---- writing ---- */

/* The mark that says which row or column of a picture a cell shows. */
static Rune
diacritic(int num)
{
	static Rune of[512];
	Rune u;
	int n;

	if (!of[1]) {
		for (u = 0x300; u < 0x1d250; u++) {
			if ((n = diacritic_to_num(u)) > 0 && n < (int)LEN(of) && !of[n])
				of[n] = u;
		}
	}
	return num > 0 && num < (int)LEN(of) ? of[num] : 0;
}

static char *
colour(char *s, uint32_t c, int base)
{
	*s++ = ';';
	if (c < 16 && base < 50)
		return digits(s, base + (c < 8 ? c : c + 52));
	s = digits(s, base + 8);
	if (!IS_TRUECOL(c)) {
		*s++ = ';', *s++ = '5', *s++ = ';';
		return digits(s, c);
	}
	*s++ = ';', *s++ = '2', *s++ = ';';
	s = digits(s, c >> 16 & 0xff), *s++ = ';';
	s = digits(s, c >> 8 & 0xff), *s++ = ';';
	return digits(s, c & 0xff);
}

static void
setlooks(Pen *p, uint look, uint32_t fg, uint32_t bg, uint32_t decor)
{
	static const char sgr[] = "12345789"; /* by the bit */
	uint32_t line = decor & 0x1ffffff;
	int i, style = decor >> 25 & 7;
	char *s, *o;

	look &= LOOKS;
	if (look == p->look && fg == p->fg && bg == p->bg && decor == p->decor)
		return;
	p->look = look, p->fg = fg, p->bg = bg, p->decor = decor;
	s = o = room(p->b, 128);
	*o++ = '\033', *o++ = '[', *o++ = '0';
	for (i = 0; i < 8; i++) {
		if (!(look >> i & 1))
			continue;
		*o++ = ';', *o++ = sgr[i];
		if (sgr[i] == '4' && style > 1)
			*o++ = ':', *o++ = '0' + MIN(style, 5);
	}
	if (fg < 256 || IS_TRUECOL(fg))
		o = colour(o, fg, 30);
	if (bg < 256 || IS_TRUECOL(bg))
		o = colour(o, bg, 40);
	if (look & ATTR_UNDERLINE && (line < 256 || IS_TRUECOL(line)))
		o = colour(o, line, 50);
	*o++ = 'm';
	p->b->n += o - s;
}

/* A link begins (c is its first cell) or ends (NULL). Nothing but printable
 * ASCII is in its address: the rest is written %XX. */
static void
setlink(Pen *p, const Cell *c)
{
	const uchar *a = c && c->link ? (uchar *)linkurl[c->id] : NULL;
	uint32_t link = c ? c->link : 0;
	char *s, *o;

	if (link == p->link)
		return;
	p->link = link;
	s = o = room(p->b, 8 + (a ? 3 * strlen((char *)a) : 0));
	memcpy(o, "\033]8;;", 5);
	for (o += 5; a && *a; a++) {
		if (BETWEEN(*a, 0x21, 0x7e)) {
			*o++ = *a;
		} else {
			*o++ = '%';
			*o++ = "0123456789ABCDEF"[*a >> 4];
			*o++ = "0123456789ABCDEF"[*a & 15];
		}
	}
	*o++ = '\033', *o++ = '\\';
	p->b->n += o - s;
}

/* As a frame begins and ends, and as rows have to be when others are added. */
static void
plain(Pen *p)
{
	setlink(p, NULL);
	setlooks(p, 0, defaultfg, defaultbg, DECOR_DEFAULT_COLOR);
}

/* Erased cells get the background, and nothing else must be on. */
static void
eraser(Pen *p, uint32_t bg)
{
	setlink(p, NULL);
	if (p->bg != bg || p->look & LINES)
		setlooks(p, 0, defaultfg, bg, DECOR_DEFAULT_COLOR);
}

static void
moveto(Pen *p, int y, int x)
{
	if (p->y != y || p->x != x)
		putcsi(p->b, "", y + 1, x + 1, "H");
	p->y = y;
	p->x = x;
}

/* The characters of a cell. Returns whether terminals may disagree on how many
 * cells they take. */
static int
puttext(Buf *b, const Cell *c)
{
	char *s = room(b, CELLTEXT + 4 * UTF_SIZ);
	int n, i, doubt = 0;
	Rune u;

	if (c->u < 0x80 && !(c->look & ATTR_IMAGE)) {
		*s = c->u;
		b->n++;
		return 0;
	}
	if (c->look & ATTR_IMAGE) {
		Glyph g = { .u = c->u };

		n = utf8encode(IMAGE_PLACEHOLDER_CHAR, s);
		if ((i = tgetimgrow(&g))) {
			n += utf8encode(diacritic(i), s + n);
			if ((i = tgetimgcol(&g))) {
				n += utf8encode(diacritic(i), s + n);
				if ((i = tgetimgid4thbyteplus1(&g)))
					n += utf8encode(diacritic(i), s + n);
			}
		}
	} else if (c->u >= FLAG) {
		n = utf8encode(0x1f1e6 + (c->u - FLAG) / 26, s);
		n += utf8encode(0x1f1e6 + (c->u - FLAG) % 26, s + n);
		doubt = 1;
	} else {
		n = celltext(c->u, s);
		/* (one letter of a flag alone: two cells wide in kitty) */
		doubt = ISFLAGLETTER(c->u);
		if ((c->look & ATTR_WIDE) && (widthbits(cellbase(c->u)) & 3) != 2) {
			/* wide because it was asked for as an emoji: U+FE0F says so */
			doubt = 1;
			for (i = 0; i + 3 <= n && memcmp(s + i, "\357\270\217", 3); i++)
				;
			if (i + 3 > n) {
				for (i = 1; i < n && (s[i] & 0xc0) == 0x80; i++)
					;
				memmove(s + i + 3, s + i, n - i);
				memcpy(s + i, "\357\270\217", 3);
				n += 3;
			}
		}
	}
	b->n += n;
	for (; !doubt && n > 0; s += i, n -= i) {
		if (!(i = utf8decode(s, &u, n)))
			break;
		doubt = widthbits(u) >> 2 & 1;
	}
	return doubt;
}

/* Whether a blank cell can be written with the pen as it is. */
static inline int
blankfits(const Pen *p, const Cell *c)
{
	return p->bg == c->bg && !(p->look & LINES) && p->link == c->link;
}

/* A cell is written where the cursor is. Returns whether its width is in
 * doubt, and with it the place of the cursor. */
static int
putcell(Pen *p, const Cell *c)
{
	int doubt;

	setlink(p, c);
	if (!blank(c))
		setlooks(p, c->look, c->fg, c->bg, c->decor);
	else if (!blankfits(p, c))
		setlooks(p, 0, defaultfg, c->bg, DECOR_DEFAULT_COLOR);
	doubt = puttext(p->b, c);
	p->x += c->look & ATTR_WIDE ? 2 : 1;
	if (doubt)
		p->x = -1;
	return doubt;
}

/* Whether some terminals may take a wide character for a narrow one. */
static inline int
maybenarrow(const Cell *c)
{
	return (c->look & ATTR_WIDE) && (c->u >= CLUSTER || widthbits(c->u) != 2);
}

/* The bytes to write a cell with the pen as it is; many if it is not made for it. */
static int
textcost(const Pen *p, const Cell *c)
{
	if (blank(c))
		return blankfits(p, c) ? 1 : 99;
	if (c->look != p->look || c->fg != p->fg || c->bg != p->bg || c->decor != p->decor ||
	    c->link != p->link || c->u >= 0x10000 || widthbits(c->u) != 1)
		return 99;
	return c->u < 0x80 ? 1 : c->u < 0x800 ? 2 : 3;
}

/* The cursor goes to cell x of row y: by a move, or by writing what is there
 * already if that is shorter. */
static void
reach(Pen *p, const Cell *n, int y, int x)
{
	int i, cost = 0, move = 6 + (y > 8) + (y > 98) + (x > 8) + (x > 98);

	if (p->y == y && p->x >= 0 && p->x < x) {
		for (i = p->x; i < x && cost < move; i++)
			cost += textcost(p, &n[i]);
		if (cost < move) {
			while (p->x < x)
				putcell(p, &n[p->x]);
		}
	}
	moveto(p, y, x);
}

/*
 * Row y of the client, r, becomes w.
 *
 * carry: the row above goes on here, and the cursor waits at its end: the
 * first character is written there and brings it here. 2: the width of the
 * last one was in doubt, there may be a cell left; 3: there is one, too small
 * for a wide character. If then the first one is not sure to come here, a
 * wide blank goes before it: it does not fit there for anybody.
 * on: it goes on in the next row (goeson). That one is reached so if the way
 * is new, or the last cell is written here and the mark on it gone.
 * lowok: the row above does go on here, if the client has a mark that says so.
 * Returns the carry for the next row.
 */
static int
putrow(Pen *p, Row *r, Row *w, int y, int carry, int on, int new, int lowok)
{
	const Cell *n = w->c;
	Cell *o = r->c;
	int cols = p->cols, last = lastof(n, cols), end, x = 0, known = 0, i, k;
	int doubt = 0, waits = 0; /* the last thing written is the last cell */
	Row t;

	if (carry) {
		p->x = 0;
		p->y = y;
		r->low = known = 1;
		if (carry == 2 || (carry == 3 && maybenarrow(&n[0]))) {
			eraser(p, p->bg);
			putstr(p->b, cols > 1 ? "\343\200\200" : " "); /* U+3000 */
			p->x = -1;
			known = MIN(cols, 2);
			for (i = 0; i < known; i++)
				o[i].u = ~0;
		} else {
			doubt = putcell(p, &n[0]);
			x = known = n[0].look & ATTR_WIDE ? 2 : 1;
			waits = last == 0;
		}
	}
	if ((!r->hash || (r->low && !carry && !lowok)) && known < cols) {
		/* unknown what is there, or a mark that only this clears */
		moveto(p, y, known);
		eraser(p, empty(&n[cols-1]) ? n[cols-1].bg : defaultbg);
		putstr(p->b, "\033[K");
		for (i = known; i < cols; i++)
			setempty(&o[i], p->bg);
		r->low = carry != 0;
		r->up = 0;
	} else if (r->up && !w->on) {
		/* a mark that goes when the last cell is written */
		o[last].u = o[cols-1].u = ~0;
	}
	/* from end on it is empty, and can be erased in one go (but from the
	 * second cell on, if the mark that it goes on from above is to stay) */
	for (end = cols; end > MAX(x, r->low) && empty(&n[end-1]) && n[end-1].bg == n[cols-1].bg; end--)
		;
	while (x < end) {
		if (same(&o[x], &n[x])) {
			x++;
			continue;
		}
		reach(p, n, y, x);
		if (blank(&n[x])) {
			for (i = k = x + 1; i < end && same(&n[i], &n[x]); i++) {
				if (!same(&o[i], &n[i]))
					k = i + 1;
			}
			if (k - x > 12 && !n[x].link) {
				eraser(p, n[x].bg);
				putcsi(p->b, "", k - x, -1, "X");
				x = k;
				continue;
			}
			/* with the looks of what follows, if one can: one change less */
			if ((p->bg != n[x].bg || p->look & LINES) && i < end && n[i].bg == n[x].bg &&
			    !(n[i].look & (LINES | ATTR_IMAGE)))
				setlooks(p, n[i].look, n[i].fg, n[i].bg, n[i].decor);
		} else if (maybenarrow(&n[x]) && !(empty(&o[x+1]) && o[x+1].bg == n[x].bg)) {
			/* then the second cell would stay as it was (and half of
			 * another one after it, which in some terminals spoils
			 * the cell before it when it is written over) */
			k = x + 2 < cols && (o[x+2].look & ATTR_WDUMMY);
			setlooks(p, n[x].look, n[x].fg, n[x].bg, n[x].decor);
			putcsi(p->b, "", 2 + k, -1, "X");
			if (k)
				setempty(&o[x+2], p->bg);
			if (x + 2 + k == cols)
				r->up = 0;
		}
		doubt = putcell(p, &n[x]);
		waits = x == last;
		x += n[x].look & ATTR_WIDE ? 2 : 1;
	}
	if (waits)
		r->up = 0;
	for (; x < cols && same(&o[x], &n[x]); x++)
		;
	if (x < cols) {
		/* anywhere between end and x will do */
		if (p->y != y || !BETWEEN(p->x, end, x))
			moveto(p, y, x);
		eraser(p, n[cols-1].bg);
		putstr(p->b, "\033[K");
		r->up = waits = 0;
	}
	carry = on && (new || !r->up);
	if (carry && on == 2) {
		moveto(p, y, cols - 1);
		carry = 3;
	} else if (carry) {
		if (!waits) {
			moveto(p, y, last);
			doubt = putcell(p, &n[last]);
		}
		carry += doubt;
	}
	/* w is what the client has now */
	w->up = carry ? on : r->up;
	w->low = r->low;
	t = *r;
	*r = *w;
	*w = t;
	return carry;
}

/* ---- moving rows ---- */

/* Rows top to bot go up by n (down if n < 0), and empty ones come after them. */
static void
shiftrows(Pen *p, Shadow *s, int top, int bot, int n)
{
	int i, k, part = top > 0 || bot < s->rows - 1;
	Row t, *r = s->row;

	plain(p);
	if (part)
		putcsi(p->b, "", top + 1, bot + 1, "r");
	putcsi(p->b, "", abs(n), -1, n > 0 ? "S" : "T");
	if (part) {
		putstr(p->b, "\033[r");
		p->x = -1; /* (in most terminals it is in the first cell now) */
	}
	for (k = abs(n); k > 0; k--) {
		if (n > 0) {
			t = r[top];
			memmove(&r[top], &r[top+1], (bot - top) * sizeof(*r));
			r[i = bot] = t;
		} else {
			t = r[bot];
			memmove(&r[top+1], &r[top], (bot - top) * sizeof(*r));
			r[i = top] = t;
		}
		blankrow(&r[i], s->cols);
	}
}

/*
 * What is still on the screen, but higher or lower, is moved there. Every
 * distance is tried: rows that are right after the move save what writing
 * them takes, rows that are right now and not after it cost that. The best
 * stretch of rows for a distance is found in one pass over them. Again for
 * what is left, as when two parts of the screen scrolled.
 *
 * notop: the first row does not go up, as it could go to a scrollback.
 */
static void
moverows(Pen *p, Shadow *s, int notop)
{
	uint64_t *now = work.now, *then = work.then;
	int *gain = work.gain, *loss = work.loss, rows = s->rows, cols = s->cols;
	int turn, y, x, k, n, sum, from, lost, worth, best, top, bot, by;
	Row *w;

	for (turn = 0; turn < (rows > 200 ? 1 : 6); turn++) {
		for (y = n = 0; y < rows; y++) {
			w = work.want[y];
			then[y] = s->row[y].hash;
			now[y] = w ? w->hash : then[y];
			gain[y] = loss[y] = 0;
			if (now[y] == then[y]) {
				loss[y] = s->row[y].cost + 8;
				continue;
			}
			/* what it takes to write it over what is there now */
			for (x = k = 0; then[y] && x < cols; x++)
				k += !same(&w->c[x], &s->row[y].c[x]);
			gain[y] = 8 + (then[y] ? MIN(k * 3 / 2, w->cost) : w->cost);
			n++;
		}
		if (n < 2)
			return;
		best = 12;
		by = top = bot = 0;
		for (k = 1; k < rows; k++) {
			/* up: row y is what row y + k was. Rows from .. y + k take
			 * part, the last k of them are empty afterwards: lost */
			for (y = lost = 0; y < k; y++)
				lost += loss[y];
			for (y = sum = from = 0; y + k < rows; y++) {
				lost += loss[y+k] - loss[y];
				if (sum <= 0)
					sum = 0, from = y;
				sum += now[y] == then[y+k] ? gain[y] : -loss[y];
				worth = sum - lost - (from > 0 || y + k < rows - 1 ? 10 : 0);
				if (worth > best && (from || !notop))
					best = worth, top = from, bot = y + k, by = k;
			}
			/* down: row y is what row y - k was. Rows from - k .. y take
			 * part, the first k of them are empty afterwards */
			for (y = lost = 0; y < k; y++)
				lost += loss[y];
			for (y = from = k, sum = -lost; y < rows; y++) {
				if (sum <= -lost)
					sum = -lost, from = y;
				sum += now[y] == then[y-k] ? gain[y] : -loss[y];
				lost += loss[y] - loss[y-k];
				worth = sum - (from > k || y < rows - 1 ? 10 : 0);
				if (worth > best)
					best = worth, top = from - k, bot = y, by = -k;
			}
		}
		if (!by)
			return;
		/* rows that were to stay as they are: noted before they are gone */
		for (y = top; y <= bot; y++) {
			if (!work.want[y])
				makerow(work.want[y] = &work.row[y], term.line[y], cols);
		}
		shiftrows(p, s, top, bot, by);
	}
}

/* ---- a frame ---- */

/* The shadow of an empty terminal of the session's size. */
static void
newscreen(Shadow *s)
{
	int y;

	if (s->rows != term.row || s->cols != term.col) {
		freerows(s->row, s->rows);
		s->row = xrealloc(s->row, term.row * sizeof(Row));
		newrows(s->row, term.row, term.col);
		s->rows = term.row;
		s->cols = term.col;
	}
	for (y = 0; y < s->rows; y++)
		blankrow(&s->row[y], s->cols);
	s->alt = s->cx = s->cy = s->from = 0;
	s->first |= !s->keeps;
	s->mode = 0;
	s->kbd[0] = s->kbd[1] = 0;
	s->shape = -1;
	memset(s->palette, 0, sizeof(s->palette));
}

static void
workspace(void)
{
	int rows = term.row, cols = term.col;

	if (work.rows == rows && work.cols == cols)
		return;
	freerows(work.row, work.rows);
	freerows(work.spare, work.rows ? 2 : 0);
	work.row = xrealloc(work.row, rows * sizeof(Row));
	newrows(work.row, rows, cols);
	newrows(work.spare, 2, cols);
	work.want = xrealloc(work.want, rows * sizeof(Row *));
	work.gain = xrealloc(work.gain, rows * sizeof(int));
	work.loss = xrealloc(work.loss, rows * sizeof(int));
	work.now = xrealloc(work.now, rows * sizeof(uint64_t));
	work.then = xrealloc(work.then, rows * sizeof(uint64_t));
	work.rows = rows;
	work.cols = cols;
}

/* OSC code ; #rrggbb ST */
static void
putosc(Buf *b, const char *code, uint32_t rgb)
{
	char s[40];

	buf_add(b, s, snprintf(s, sizeof(s), "\033]%s;#%06x\033\\", code, rgb & 0xffffff));
}

/* Colours a program changed. In reverse video (which has no sequence of its
 * own in a frame) the two defaults change places. */
static void
putcolours(Shadow *s, Buf *b)
{
	static const struct { int i; const char *set, *unset; } own[] = {
		{ 258, "10", "\033]110\033\\" }, { 259, "11", "\033]111\033\\" }, { 256, "12", "\033]112\033\\" },
	};
	uint32_t want[260];
	char code[16];
	int i, k, reset = 0;

	for (i = 0; i < 260; i++)
		want[i] = front.changed[i] ? 1 << 24 | front.palette[i] : 0;
	want[257] = 0; /* (the character under the cursor: no terminal can be told) */
	if (front.mode & MODE_REVERSE) {
		want[258] = 1 << 24 | front.palette[259];
		want[259] = 1 << 24 | front.palette[258];
	}
	if (!memcmp(want, s->palette, sizeof(want)))
		return;
	for (i = 0; i < 256; i++)
		reset |= s->palette[i] && !want[i];
	if (reset) {
		putstr(b, "\033]104\033\\");
		memset(s->palette, 0, 256 * sizeof(*want));
	}
	for (i = 0; i < 256; i++) {
		if (want[i] != s->palette[i]) {
			snprintf(code, sizeof(code), "4;%d", i);
			putosc(b, code, want[i]);
		}
	}
	for (k = 0; k < (int)LEN(own); k++) {
		i = own[k].i;
		/* (OSC 104 is for these too in some terminals) */
		if (want[i] && (reset || want[i] != s->palette[i]))
			putosc(b, own[k].set, want[i]);
		else if (!want[i] && s->palette[i])
			putstr(b, own[k].unset);
	}
	memcpy(s->palette, want, sizeof(want));
}

/* What keys and the mouse send, and the cursor's shape. */
static void
putmodes(Shadow *s, Buf *b)
{
	static const struct { uint flag; int n; } modes[] = {
		{ MODE_APPCURSOR, 1 }, { MODE_FOCUS, 1004 }, { MODE_MOUSESGR, 1006 }, { MODE_BRCKTPASTE, 2004 },
		/* at most one of these is on */
		{ MODE_MOUSEX10, 9 }, { MODE_MOUSEBTN, 1000 }, { MODE_MOUSEMOTION, 1002 }, { MODE_MOUSEMANY, 1003 },
	};
	uint diff = s->mode ^ front.mode;
	int i, on, kbd = term.kbd[s->alt];

	/* off first: in some terminals any of the mouse's turns all of them off */
	for (on = 0; on < 2; on++) {
		for (i = 0; i < (int)LEN(modes); i++) {
			if ((diff & modes[i].flag) && !(front.mode & modes[i].flag) == !on)
				putcsi(b, "?", modes[i].n, -1, on ? "h" : "l");
		}
	}
	if (diff & MODE_APPKEYPAD)
		putstr(b, front.mode & MODE_APPKEYPAD ? "\033=" : "\033>");
	if (kbd != s->kbd[s->alt])
		putcsi(b, "=", kbd, 1, "u");
	if (front.cursorshape != s->shape)
		putcsi(b, "", front.cursorshape, -1, " q");
	s->kbd[s->alt] = kbd;
	s->shape = front.cursorshape;
}

/* ··· 123456 rows not shown here ··· */
static const Glyph *
leftout(uint32_t n)
{
	static Glyph *l;
	static int cols;
	Glyph g = { .mode = ATTR_FAINT, .fg = defaultfg, .bg = defaultbg, .decor = DECOR_DEFAULT_COLOR };
	char s[64];
	int i = 0, x;

	if (cols != term.col)
		l = xrealloc(l, (cols = term.col) * sizeof(Glyph));
	snprintf(s, sizeof(s), "... %u row%s not shown here ...", n, n == 1 ? "" : "s");
	for (x = 0; x < cols; x++) {
		g.u = !s[i] ? ' ' : s[i] == '.' ? 0xb7 : s[i];
		i += s[i] != 0;
		l[x] = g;
	}
	return l;
}

/* Row i of what the client is to get. */
static const Glyph *
wayrow(const Way *q, int i)
{
	if (q->left && !i)
		return leftout(q->left);
	return i < q->history ? HLINE(i - q->history) : term.line[i - q->history];
}

/* Whether w goes on in the row that begins with c: only a character that is
 * wide by itself leaves the last cell empty. */
static int
goeson(const Row *w, const Cell *c)
{
	return w->on == 2 && (!(c->look & ATTR_WIDE) || c->u >= FLAG || (widthbits(cellbase(c->u)) & 3) != 2) ?
		1 : w->on;
}

/*
 * Row y of the client becomes row y of the way, if it is not that yet, and the
 * way to the next row is made if there has to be one and the client's marks do
 * not say so already. next: what follows the last row; NULL: nobody asks.
 * carry as in putrow.
 */
static int
putone(Pen *p, Shadow *s, const Way *q, int y, int carry, const Row *next, int notop)
{
	Row *r = &s->row[y], **want = work.want, *w = want[y] ? want[y] : r;
	int cols = s->cols, on, new, before, clear;

	if (y + 1 < s->rows)
		next = want[y+1] ? want[y+1] : &r[1];
	on = next ? goeson(w, next->c) : 0;
	/* does the row above go on in this one? (of the one above the screen nobody asks without a scrollback) */
	if (y > 0)
		before = goeson(want[y-1] ? want[y-1] : &r[-1], w->c);
	else
		before = !notop || (!q->left && q->history < term.histn && HLINE(-q->history - 1)[cols-1].mode & ATTR_WRAP);
	/* a mark that must go */
	clear = (r->low && !before && !carry) || (r->up && !w->on);
	/* the way to the next row has to be made: a mark is not there, or
	 * says the wrong thing of the last cell */
	new = on && (y + 1 == s->rows || (r->up != on && r->up != w->on) || !r[1].low || !r[1].hash);
	if (w == r) {
		if (!carry && !new && !clear)
			return 0;
		makerow(w = &work.row[y], wayrow(q, y), cols);
	}
	want[y] = NULL;
	return putrow(p, r, w, y, carry, on, new, before);
}

/*
 * The first rows of the way take the place of those the client shows. Then
 * its screen is full, and each row more moves it up.
 *
 * most: with so many bytes, or PUSHROWS rows for the client's scrollback, it
 * is enough for one frame. Returns whether it ended so, before all was done.
 * The next one begins with the row where this one ended, or those further
 * down would never have their turn while everything changes all the time.
 */
static int
putrows(Pen *p, Shadow *s, Way *q, int notop, size_t most)
{
	int cols = s->cols, rows = s->rows, y, i, carry = 0, joined = 0;
	size_t begin;
	Row *r, *w, *next = NULL, t;
	const Glyph *l;

	for (y = 0; y < rows; y++) {
		r = &s->row[y];
		w = &work.row[y];
		l = wayrow(q, y);
		work.want[y] = NULL;
		if (r->hash && r->rawok && !memcmp(r->raw, l, cols * sizeof(Glyph)))
			continue;
		makerow(w, l, cols);
		if (r->on == w->on && samerow(r, w, cols)) {
			/* it differs in nothing that can be seen */
			memcpy(r->raw, l, cols * sizeof(Glyph));
			r->rawok = w->rawok;
			continue;
		}
		work.want[y] = w;
	}
	if (q->history)
		makerow(next = &work.spare[0], wayrow(q, rows), cols);
	else
		moverows(p, s, notop);
	begin = p->b->n;
	for (i = 0, y = s->from; i < rows; i++, y = y + 1 < rows ? y + 1 : 0) {
		/* (within a long line too, but not before two of its rows
		 * are joined, or it would never be done) */
		if (p->b->n > MAX(most, begin) && (!carry || joined)) {
			if (carry) /* it went not on after all */
				s->row[y-1].up = 0;
			s->from = y;
			return 1;
		}
		joined |= carry;
		carry = putone(p, s, q, y, carry, i + 1 < rows ? NULL : next, notop);
	}
	if (s->from) {
		/* the last one can go on in the first one; and what follows the screen comes after its last row */
		for (y = s->from; carry && y < rows; y++)
			carry = putone(p, s, q, y, carry, next, notop);
		if (next && !carry)
			carry = putone(p, s, q, rows - 1, 0, next, notop);
		s->from = 0;
	}
	r = &s->row[rows-1];
	for (i = 0; i < q->history; i++) {
		/* (the row that says how many are left out is not the last one) */
		if (most != SIZE_MAX && i > (q->left != 0) && (i >= PUSHROWS || p->b->n > most)) {
			if (carry)
				r->up = 0;
			q->done = i;
			return 1;
		}
		w = next;
		next = NULL;
		if (i + 1 < q->history)
			makerow(next = &work.spare[w == &work.spare[0]], wayrow(q, rows + i + 1), cols);
		if (!carry) {
			plain(p);
			if (p->y != rows - 1)
				moveto(p, rows - 1, 0);
			putstr(p->b, "\n");
			if (p->x == cols)
				p->x = -1;
		}
		t = s->row[0];
		memmove(&s->row[0], &s->row[1], (rows - 1) * sizeof(*r));
		*r = t;
		blankrow(r, cols);
		/* (what colour the new row has when a character moved the screen up is not the same everywhere) */
		if (carry && (w->c[0].bg != defaultbg || p->bg != defaultbg))
			r->hash = 0;
		carry = putrow(p, r, w, rows - 1, carry, next ? goeson(w, next->c) : 0, 1, 1);
	}
	q->done = i;
	return 0;
}

/*
 * A row for somebody who has nothing yet: n cells of it, the others are blank.
 * Returns whether the line goes on in the next row.
 */
static int
wholerow(Pen *p, const Glyph *l, int n)
{
	Cell *c = work.spare[0].c;
	const Glyph *g;
	int x, on = n == p->cols && l[n-1].mode & ATTR_WRAP;

	if (on && l[n-1].mode & ATTR_WPAD && n > 1)
		n--; /* no part of the text */
	while (!on && n > 0 && l[n-1].u == ' ' && !(l[n-1].mode & (LOOKS | ATTR_IMAGE)) && !l[n-1].link &&
	       l[n-1].bg == defaultbg)
		n--;
	for (x = 0; x < n; x++) {
		g = &l[x];
		/* most of all: a letter that looks like the one before it, or a blank */
		if (BETWEEN(g->u, ' ', 0x7e) && g->bg == p->bg && !g->link && !p->link &&
		    !((g->mode | p->look) & (ATTR_IMAGE | ATTR_WIDE | ATTR_WDUMMY | LINES)) &&
		    (g->u == ' ' || (g->fg == p->fg && (g->mode & LOOKS) == p->look && p->decor == DECOR_DEFAULT_COLOR))) {
			c[x].look = c[x].id = 0;
			*room(p->b, 1) = g->u;
			p->b->n++;
			continue;
		}
		cellof(&c[x], l, x, n);
		if (!(c[x].look & ATTR_WDUMMY))
			putcell(p, &c[x]);
	}
	plain(p);
	return on;
}

/* Row number y, in the scrollback or on the main screen, and how many cells
 * of it there are: the rest is blank, and not filled in (most rows are short).
 * NULL in l: there is no such row. */
static int
cellsof(uint32_t y, const Glyph **l)
{
	static Glyph *line;
	static int cols;
	int back = term.gone - y;
	PRow *h;

	if (back < 1 || back > term.histn) {
		back = -back;
		*l = back < 0 || back >= term.row ? NULL : (IS_SET(MODE_ALTSCREEN) ? term.alt : term.line)[back];
		return term.col;
	}
	if (cols != term.col)
		line = xrealloc(line, (cols = term.col) * sizeof(Glyph));
	*l = line;
	h = term.hist[(term.histi + 1 - back + HISTSIZE) % HISTSIZE];
	return h ? hunpack(h, line, MIN(h->len, cols)) : 0;
}

/* How many of the newest n rows of the scrollback go into PUSHBYTES. */
static int
mostrows(int n)
{
	static Buf b;
	Pen p = { .b = &b, .fg = defaultfg, .bg = defaultbg, .decor = DECOR_DEFAULT_COLOR, .cols = term.col };
	int i, cells, numbers = lastlink != 0;
	const Glyph *l;
	size_t sum = 0;
	PRow *h;

#if CLUSTERS
	numbers |= clusters.n > 0;
#endif
	/* A byte of a packed row is 16 here at most; not so for links and
	 * clusters, which are only numbers there. */
	for (i = 1; i <= n; i++) {
		h = term.hist[(term.histi + 1 - i + HISTSIZE) % HISTSIZE];
		sum += 16 * (1 + (h ? h->nbytes : 0));
	}
	if (sum < PUSHBYTES && !numbers)
		return n;
	for (i = 1, sum = 0; i <= n; i++) {
		b.n = 0;
		cells = cellsof(term.gone - i, &l);
		wholerow(&p, l, cells);
		if ((sum += b.n + 16) > PUSHBYTES)
			return i - 1;
	}
	return n;
}

Shadow *
shadow_new(void)
{
	Shadow *s = xmalloc(sizeof(*s));

	memset(s, 0, sizeof(*s));
	return s;
}

void
shadow_keep(Shadow *s)
{
	s->keeps = s->first = 1;
	s->next = keeping;
	keeping = s;
	tfollow(&s->pushed, 1);
	tfollow(&s->at, 1);
	change_watch(&s->change, 1);
}

void
shadow_free(Shadow *s)
{
	Shadow **p;

	if (!s)
		return;
	for (p = &keeping; *p && *p != s; p = &(*p)->next)
		;
	if (*p) {
		*p = s->next;
		tfollow(&s->pushed, 0);
		tfollow(&s->at, 0);
		change_watch(&s->change, 0);
	}
	freerows(s->row, s->rows);
	free(s->row);
	free(s);
}

void
shadow_forget(Shadow *s)
{
	s->known = 0;
}

/* What there is to see in row y; 0: it is no longer there. */
static uint64_t
looksof(uint32_t y)
{
	const Glyph *l;
	int n = cellsof(y, &l), x;
	uint64_t h = 1;

	if (!l || (int32_t)(term.gone - term.histn - y) > 0)
		return 0;
	/* (as the scrollback keeps it: without the blanks at its end) */
	while (n > 0 && l[n-1].u == ' ' && !l[n-1].mode && l[n-1].bg == defaultbg)
		n--;
	for (x = 0; x < n; x++) {
		h = mix(h, l[x].u | (uint64_t)l[x].mode << 32);
		h = mix(h, l[x].fg | (uint64_t)l[x].bg << 32);
	}
	return h ? h : 1;
}

/* The main screen as it was at the last look. */
static struct {
	Place top;
	int rows, room;
	uint64_t *hash;
} seen;

static Change **watching;
static int nwatching, watchroom;

void
change_watch(Change *c, int on)
{
	int i;

	for (i = 0; i < nwatching && watching[i] != c; i++)
		;
	if (on == (i < nwatching))
		return;
	if (on && !nwatching) {
		seen.rows = 0;
		tfollow(&seen.top, 1);
	}
	if (on && nwatching == watchroom)
		watching = xrealloc(watching, (watchroom = 2 * watchroom + 16) * sizeof(*watching));
	if (on)
		watching[nwatching++] = c;
	else
		watching[i] = watching[--nwatching];
	tfollow(&c->at, on);
}

/* So it is now; the first so many rows are known to be the same. */
static void
takelook(int same)
{
	int i;

	if (seen.room < term.row)
		seen.hash = xrealloc(seen.hash, (seen.room = term.row) * sizeof(*seen.hash));
	for (i = same; i < term.row; i++)
		seen.hash[i] = looksof(term.gone + i);
	seen.top = (Place){ term.gone, 0 };
	seen.rows = term.row;
}

void
change_look(void)
{
	uint32_t top = seen.top.row, up = term.gone - top;
	uint64_t h;
	Change *c;
	int i, k;

	for (i = 0; i < seen.rows && (!(h = looksof(top + i)) || h == seen.hash[i]); i++)
		;
	for (k = 0; i < seen.rows && k < nwatching; k++) {
		c = watching[k];
		if (!c->is || (int32_t)(c->at.row - (top + i)) > 0)
			*c = (Change){ { top + i, 0 }, 1 };
	}
	/* (those before it only moved up) */
	k = up < (uint32_t)i ? MIN(i - (int)up, term.row) : 0;
	if (k && up)
		memmove(seen.hash, seen.hash + up, k * sizeof(*seen.hash));
	takelook(k);
}

/* What a program has written anew goes into the client's scrollback again. */
static void
notothers(Shadow *s)
{
	if (s->change.is && (int32_t)(s->pushed.row - s->change.at.row) > 0)
		s->pushed = (Place){ s->change.at.row, 0 };
}

Place
shadow_place(Shadow *s)
{
	return s->first ? (Place){ 0, 0 } : s->pushed;
}

void
shadow_anew(Shadow *s)
{
	s->first = 1;
	s->lift = s->change.is = 0;
	s->moved = (Moved){ 0 };
}

void
shadow_back(Shadow *s, Place p, const Change *c)
{
	s->pushed = !c && term.gone - p.row > INT32_MAX ? (Place){ term.gone, 0 } : p;
	s->change = c ? *c : (Change){ 0 };
	s->first = s->lift = 0;
	s->moved = (Moved){ 0 };
}

Place
shadow_screen(Shadow *s)
{
	return s->at;
}

void
shadow_moved(Shadow *s, Place screen, Moved m)
{
	s->at = screen;
	s->moved = m;
}

/* So many cells a row has, when its line goes on in the next one; 0: the line ends there. */
static int
runson(uint32_t y)
{
	const Glyph *l;
	int n = cellsof(y, &l);

	if (!l || n < term.col || !(l[n-1].mode & ATTR_WRAP))
		return 0;
	return n - ((l[n-1].mode & ATTR_WPAD) && n > 1 && l[n-1].u == ' ');
}

/* (once the session has its new size) */
static void
moved(Shadow *s)
{
	uint32_t y = s->at.row, end = term.gone + term.row, old = term.gone, first;
	Moved m = s->moved;
	int n;

	s->moved = (Moved){ 0 };
	/* what went up: rows are others when they are wrapped anew, but lines and cells are not */
	if (!m.lines)
		m.cells += s->at.x;
	for (; (int32_t)(end - y) > 0; y++) {
		n = runson(y);
		if (m.lines)
			m.lines -= !n;
		else if (!n || n > m.cells)
			break;
		else
			m.cells -= n;
	}
	/* (some of it may have been there already) */
	if ((int32_t)(y - s->pushed.row) > 0)
		s->pushed = (Place){ y, 0 };
	/* what came back and is not there any more: rows of the session as wide as those have more than one of them, or one */
	if (m.again) {
		m.again *= m.cols > term.col ? (m.cols + term.col - 1) / term.col : 1;
		s->pushed = (Place){ s->pushed.row - MIN(m.again, s->pushed.row), 0 };
	}
	/* what came back goes up again. But when the terminal's rows are the session's, those that are on its screen are only
	 * shown there: it may have taken some back too. (Also rows from before the session, whose numbers would be below 0.)
	 * Those that are others by now come as new ones */
	if (s->change.is && (int32_t)(old - s->change.at.row) > 0)
		old = s->change.at.row;
	s->wide = m.cols;
	if (m.back && m.cols != term.col) {
		s->lift = m.back;
		if ((int32_t)(s->pushed.row - old) > 0)
			s->pushed = (Place){ old, 0 };
	} else if (m.back) {
		first = s->pushed.row - m.back;
		if ((int32_t)(s->pushed.row - old) > 0)
			s->pushed = (Place){ old, 0 };
		if ((int32_t)(first - s->pushed.row) < 0)
			s->lift = s->pushed.row - first;
		else
			s->pushed = (Place){ first, 0 };
	}
}

int
shadow_same(const Shadow *s)
{
	return s->same;
}

int
shadow_lift(Shadow *s)
{
	int n = MAX(MIN(s->lift, INT16_MAX), INT16_MIN);

	s->lift = 0;
	return n;
}

void
frame_resizing(void)
{
	if (nwatching)
		change_look();
}

void
frame_resized(void)
{
	Shadow *s;

	if (nwatching)
		takelook(0);
	for (s = keeping; s; s = s->next) {
		if (!s->first && MOVED(s))
			moved(s);
	}
}

int
frame_make(Shadow *s, int push, Buf *out, FrameInfo *fi)
{
	Pen p = { .b = out, .fg = defaultfg, .bg = defaultbg, .decor = DECOR_DEFAULT_COLOR, .cols = term.col };
	int y, alt = IS_SET(MODE_ALTSCREEN) != 0, differs, new, n;
	size_t begin = out->n;
	uint32_t since = 0;
	Way q = { 0 };

	fi->epoch = term.epoch;
	fi->top = term.gone;
	fi->cols = term.col;
	fi->rows = term.row;
	fi->alt = alt;
	/* (a scrollback of the client's own cannot be changed, only begun anew) */
	fi->full = !s->known || s->cols != term.col || s->rows != term.row ||
		(push > 0 && !s->keeps && s->epoch != term.epoch);
	new = !alt && (fi->full || s->alt);
	s->same = -1;
	workspace();
	if (fi->full)
		newscreen(s);
	p.x = s->cx;
	p.y = s->cy;
	if ((front.mode & MODE_HIDE) && !(s->mode & MODE_HIDE))
		putstr(out, "\033[?25l");
	putcolours(s, out);
	if (alt != s->alt) {
		putstr(out, alt ? "\033[?1049h" : "\033[?1049l");
		for (y = 0; y < s->rows; y++) {
			blankrow(&s->row[y], s->cols);
			if (!alt)
				s->row[y].hash = 0;
		}
		p.x = -1;
		s->alt = alt;
		if (s->kbd[alt] || term.kbd[alt])
			s->kbd[alt] = -1;
	}
	if (s->keeps && !alt)
		change_look();
	if (push > 0 && !alt) {
		if (MOVED(s))
			moved(s);
		notothers(s);
		/* what its scrollback has of this screen the client knows by itself, when it was told once */
		if (s->keeps && !s->first && (int32_t)(s->pushed.row - term.gone) > 0) {
			/* (some of it came back to its own screen before the session's got larger. A row of a wider window can be
			 * more than one here) */
			n = term.gone - s->pushed.row + s->lift * (s->wide > term.col ? (s->wide + term.col - 1) / term.col : 1);
			s->lift = MIN(n, s->lift);
			s->pushed = (Place){ term.gone, 0 };
		}
		if (s->first || term.gone - s->pushed.row <= INT32_MAX || !s->keeps)
			since = s->first ? term.gone : term.gone - s->pushed.row;
		q.history = MIN(since, (uint32_t)MIN(push, term.histn));
		if (!framemost)
			q.history = mostrows(q.history);
		q.left = since - q.history;
		q.history += q.left != 0;
		if (s->keeps && !s->first && new && (q.left || s->change.is))
			s->same = q.left ? 0 : MIN(s->change.at.row - s->pushed.row, INT16_MAX);
	}
	fi->more = putrows(&p, s, &q, push > 0 && !alt, framemost ? begin + framemost : SIZE_MAX);
	if (!alt) {
		s->at = (Place){ term.gone, 0 };
		s->change.is = 0;
	}
	if (push > 0 && !alt && (q.done || !fi->more)) {
		if (since || s->first)
			s->pushed = (Place){ term.gone - (q.history - q.done), 0 };
		s->first = 0;
	}
	/* the first row that is not in the client's own scrollback (yet). If
	 * that has none, it is the first of all: should the client come back
	 * with it, it still has to hear how many it does not get. */
	if (push > 0)
		fi->top = s->first ? 0 : s->pushed.row;
	differs = fi->full || s->epoch != fi->epoch || s->top != fi->top;
	plain(&p);
	putmodes(s, out);
	moveto(&p, term.c.y, term.c.x);
	if (!(front.mode & MODE_HIDE) && (s->mode & MODE_HIDE))
		putstr(out, "\033[?25h");
	s->mode = front.mode;
	s->cx = p.x;
	s->cy = p.y;
	s->epoch = fi->epoch;
	s->top = fi->top;
	s->known = 1;
	return differs || out->n != begin;
}

/* ---- the scrollback for clients that ask ---- */

int
frame_rows(uint32_t epoch, uint32_t first, uint32_t count, Buf *out)
{
	const Glyph *l;
	uint32_t n;
	int cells;

	if (epoch != term.epoch)
		return -1;
	workspace();
	for (n = 0; n < count; n++) {
		Pen p = { .b = out, .fg = defaultfg, .bg = defaultbg, .decor = DECOR_DEFAULT_COLOR, .cols = term.col };

		cells = cellsof(first + n, &l);
		if (l)
			putstr(out, wholerow(&p, l, cells) ? "\v" : "\n");
	}
	return 0;
}

/* What is compared of a character: without its marks, and small if the case
 * does not count. */
static inline Rune
bare(Rune u, int matchcase)
{
	if (u < 0x80)
		return !matchcase && BETWEEN(u, 'A', 'Z') ? u + 'a' - 'A' : u;
	u = cellbase(u);
	return matchcase ? u : towlower(u);
}

/*
 * Newest first: backwards through all rows, looking for the text from its
 * end on. As Knuth, Morris and Pratt did it: no cell is looked at twice, and
 * a line that goes on in many rows needs no copy. It can be done in pieces,
 * as a long scrollback takes longer than anybody else should have to wait.
 */
struct Find {
	Rune *want;              /* the text, its end first */
	int *back;               /* so much of it still fits when the next does not */
	struct { uint32_t row; int end; } *seen; /* the last cells, a ring */
	int len, matchcase, max;
	/* how far it is: row y and all after it are done */
	uint32_t epoch, y, total;
	int have, at, blanks, found;
	Hit hits[];
};

static void
findbegin(Find *f)
{
	f->epoch = term.epoch;
	f->y = term.gone + term.row;
	f->have = f->at = f->blanks = f->found = 0;
	f->total = 0;
}

Find *
find_new(const char *text, size_t n, int matchcase, int max)
{
	Find *f = xmalloc(sizeof(*f) + max * sizeof(*f->hits));
	int i, k;
	Rune u;

	memset(f, 0, sizeof(*f));
	f->want = xmalloc((n + 1) * sizeof(*f->want));
	f->back = xmalloc((n + 1) * sizeof(*f->back));
	f->seen = xmalloc((n + 1) * sizeof(*f->seen));
	f->matchcase = matchcase;
	f->max = max;
	for (; n > 0 && (i = utf8decode(text, &u, n)); text += i, n -= i) {
		if (widthbits(u) & 3)
			f->want[f->len++] = bare(u, matchcase);
	}
	for (i = 0, k = f->len - 1; i < k; i++, k--)
		u = f->want[i], f->want[i] = f->want[k], f->want[k] = u;
	for (f->back[0] = 0, i = 1, k = 0; i < f->len; i++) {
		while (k > 0 && f->want[i] != f->want[k])
			k = f->back[k-1];
		k += f->want[i] == f->want[k];
		f->back[i] = k;
	}
	findbegin(f);
	return f;
}

void
find_free(Find *f)
{
	if (!f)
		return;
	free(f->want);
	free(f->back);
	free(f->seen);
	free(f);
}

int
find_go(Find *f, int cells)
{
	const Glyph *l;
	int i, x, cols = term.col;
	Rune u;

	if (f->epoch != term.epoch) /* the rows have other numbers now */
		findbegin(f);
	/* (every row costs something, an empty one too) */
	for (; f->len > 0 && (int32_t)(f->y - (term.gone - term.histn)) > 0; cells -= 16) {
		if (cells <= 0)
			return 0;
		x = cellsof(--f->y, &l);
		if (!l) /* the screen has become smaller */
			continue;
		cells -= x;
		/* (a row that goes on has all its cells; at the end of a line there are no blanks) */
		if (x < cols || !(l[cols-1].mode & ATTR_WRAP))
			f->have = 0, f->blanks = 1;
		while (--x >= 0) {
			if (l[x].mode & (ATTR_WDUMMY | ATTR_WPAD))
				continue;
			u = l[x].mode & ATTR_IMAGE ? ' ' : bare(l[x].u, f->matchcase);
			if (f->blanks && u == ' ')
				continue;
			f->blanks = 0;
			while (f->have > 0 && u != f->want[f->have])
				f->have = f->back[f->have-1];
			if (u != f->want[f->have])
				continue;
			f->at = f->at + 1 < f->len ? f->at + 1 : 0;
			f->seen[f->at].row = f->y;
			f->seen[f->at].end = x + 1 + ((l[x].mode & ATTR_WIDE) != 0);
			if (++f->have < f->len)
				continue;
			/* all of it: the cell seen first is the one after this in the ring */
			i = f->at + 1 < f->len ? f->at + 1 : 0;
			if (f->found < f->max) {
				f->hits[f->found].row = f->y;
				f->hits[f->found].col = x;
				f->hits[f->found++].cells = MIN((uint64_t)(f->seen[i].row - f->y) * cols + f->seen[i].end - x, 65535);
			}
			f->total++;
			f->have = 0;
		}
	}
	return 1;
}

int
find_hits(const Find *f, const Hit **hits, uint32_t *total)
{
	*hits = f->hits;
	*total = f->total;
	return f->found;
}

int
frame_find(const char *text, size_t n, int matchcase, Hit *hits, int max, uint32_t *total)
{
	Find *f = find_new(text, n, matchcase, max);
	const Hit *all;
	int found;

	while (!find_go(f, INT_MAX))
		;
	found = find_hits(f, &all, total);
	memcpy(hits, all, found * sizeof(*hits));
	find_free(f);
	return found;
}
