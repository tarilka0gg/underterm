/*
 * The frame maker (see frame.h). Part of core.c's translation unit, after
 * term.c: it reads the screens and the scrollback as term.c has them.
 *
 * This first version makes a full frame every time.
 */
#include "frame.h"

struct Shadow {
	Buf last;         /* the last frame */
	int known;        /* ... is what the client shows */
};

void
buf_add(Buf *b, const void *p, size_t n)
{
	if (b->n + n > b->cap) {
		b->cap = MAX(2 * b->cap, b->n + n + 256);
		b->p = xrealloc(b->p, b->cap);
	}
	memcpy(b->p + b->n, p, n);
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

__attribute__((format(printf, 2, 3))) static void
putfmt(Buf *b, const char *fmt, ...)
{
	char s[128];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(s, sizeof(s), fmt, ap);
	va_end(ap);
	buf_add(b, s, MIN(n, (int)sizeof(s) - 1));
}

Shadow *
shadow_new(void)
{
	Shadow *s = xmalloc(sizeof(*s));

	memset(s, 0, sizeof(*s));
	return s;
}

void
shadow_free(Shadow *s)
{
	if (s)
		buf_free(&s->last);
	free(s);
}

void
shadow_forget(Shadow *s)
{
	s->known = 0;
}

/* the marks that say which row and column of a picture a cell shows */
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

#define LOOKS (ATTR_BOLD | ATTR_FAINT | ATTR_ITALIC | ATTR_UNDERLINE | \
		ATTR_BLINK | ATTR_REVERSE | ATTR_INVISIBLE | ATTR_STRUCK)

/* A cell as a client can show it: no half of a wide character alone, nothing
 * in it that is not to be seen. */
static Glyph
plaincell(const Glyph *l, int x, int cols)
{
	Glyph g = l[x];

	if (g.mode & ATTR_IMAGE) {
		g.mode = ATTR_IMAGE;
		g.decor = DECOR_DEFAULT_COLOR;
		return g;
	}
	if ((g.mode & ATTR_WIDE) && x + 1 < cols && (l[x+1].mode & ATTR_WDUMMY)) {
		g.mode &= LOOKS | ATTR_WIDE;
	} else if ((g.mode & ATTR_WDUMMY) && x > 0 && (l[x-1].mode & ATTR_WIDE)) {
		g.mode = ATTR_WDUMMY;
		g.u = 0;
	} else {
		if (g.mode & (ATTR_WIDE | ATTR_WDUMMY) || g.u < ' ' || BETWEEN(g.u, 0x7f, 0x9f))
			g.u = ' ';
		g.mode &= LOOKS;
	}
	if (!(g.mode & ATTR_UNDERLINE))
		g.decor = DECOR_DEFAULT_COLOR;
	return g;
}

static int
isblank_(const Glyph *g)
{
	return g->u == ' ' && !g->link && g->bg == defaultbg &&
		!(g->mode & (ATTR_UNDERLINE | ATTR_REVERSE | ATTR_STRUCK));
}

static void
putcolour(Buf *b, uint32_t c, int base)
{
	if (IS_TRUECOL(c))
		putfmt(b, ";%d;2;%d;%d;%d", base + 8, c >> 16 & 0xff, c >> 8 & 0xff, c & 0xff);
	else if (c < 8 && base < 50)
		putfmt(b, ";%d", base + c);
	else if (c < 16 && base < 50)
		putfmt(b, ";%d", base + 60 + c - 8);
	else if (c < 256)
		putfmt(b, ";%d;5;%d", base + 8, c);
}

static void
putlooks(Buf *b, const Glyph *g)
{
	static const int sgr[] = { 1, 2, 3, 4, 5, 7, 8, 9 }; /* by the bit */
	int i, style = tgetdecorstyle((Glyph *)g);

	putstr(b, "\033[0");
	for (i = 0; i < (int)LEN(sgr); i++) {
		if (!(g->mode >> i & 1))
			continue;
		if (sgr[i] == 4 && style > 1)
			putfmt(b, ";4:%d", style);
		else
			putfmt(b, ";%d", sgr[i]);
	}
	putcolour(b, g->fg, 30);
	putcolour(b, g->bg, 40);
	if (tgetdecorcolor((Glyph *)g) != DECOR_DEFAULT_COLOR)
		putcolour(b, tgetdecorcolor((Glyph *)g), 50);
	putstr(b, "m");
}

/* a link's address, or its end: nothing but printable ASCII in it */
static void
putlink(Buf *b, int id)
{
	const uchar *p = id ? (uchar *)linkurl[id] : NULL;

	putstr(b, "\033]8;;");
	for (; p && *p; p++)
		if (BETWEEN(*p, 0x21, 0x7e))
			buf_add(b, p, 1);
		else
			putfmt(b, "%%%02X", *p);
	putstr(b, "\033\\");
}

static void
putrune(Buf *b, Rune u)
{
	char s[UTF_SIZ];

	buf_add(b, s, utf8encode(u, s));
}

typedef struct {
	Buf *b;
	Glyph look;   /* how the next characters look */
	int link;     /* the link they belong to */
} Pen;

static void
putcell(Pen *p, const Glyph *g)
{
	if (g->mode & ATTR_WDUMMY)
		return;
	if (((g->mode ^ p->look.mode) & LOOKS) || g->fg != p->look.fg ||
	    g->bg != p->look.bg || g->decor != p->look.decor) {
		p->look = *g;
		p->look.mode &= LOOKS;
		putlooks(p->b, g);
	}
	if (g->link != p->link)
		putlink(p->b, p->link = g->link);
	if (g->mode & ATTR_IMAGE) {
		Glyph c = *g;

		putrune(p->b, IMAGE_PLACEHOLDER_CHAR);
		if (tgetimgrow(&c))
			putrune(p->b, diacritic(tgetimgrow(&c)));
		if (tgetimgrow(&c) && tgetimgcol(&c))
			putrune(p->b, diacritic(tgetimgcol(&c)));
		if (tgetimgrow(&c) && tgetimgcol(&c) && tgetimgid4thbyteplus1(&c))
			putrune(p->b, diacritic(tgetimgid4thbyteplus1(&c)));
		return;
	}
	putrune(p->b, g->u);
	/* two cells wide because it was asked for as an emoji */
	if ((g->mode & ATTR_WIDE) && wcwidth(g->u) != 2)
		putrune(p->b, 0xfe0f);
}

static void
penoff(Pen *p)
{
	const Glyph none = { .fg = defaultfg, .bg = defaultbg, .decor = DECOR_DEFAULT_COLOR };

	if (p->link)
		putlink(p->b, p->link = 0);
	if (p->look.mode || p->look.fg != none.fg || p->look.bg != none.bg ||
	    p->look.decor != none.decor)
		putstr(p->b, "\033[0m");
	p->look = none;
}

/*
 * Whether row y goes on in the next one: 1, its last cell and the next one's
 * first are written with nothing between; 2, the last cell stays empty, as the
 * wide character that begins the next row did not fit there.
 */
static int
goeson(Line *l, int y, int rows, int cols)
{
	const Glyph *e = &l[y][cols-1], *n;

	if (y + 1 >= rows || !(e->mode & ATTR_WRAP))
		return 0;
	n = l[y+1];
	return (e->mode & ATTR_WPAD) && e->u == ' ' && cols > 1 &&
		!(e->mode & (ATTR_UNDERLINE | ATTR_REVERSE | ATTR_STRUCK)) &&
		(n[0].mode & ATTR_WIDE) && (n[1].mode & ATTR_WDUMMY) &&
		wcwidth(n[0].u) == 2 ? 2 : 1;
}

/* How many of a row's cells are to be written, when it does not go on. */
static int
rowends(const Glyph *l, int cols)
{
	int x;

	for (x = cols; x > 0; x--) {
		Glyph g = plaincell(l, x - 1, cols);

		if (!isblank_(&g))
			break;
	}
	return x;
}

static void
makeall(Buf *b)
{
	static const struct { uint flag; int n; } modes[] = {
		{ MODE_APPCURSOR, 1 }, { MODE_MOUSEX10, 9 }, { MODE_MOUSEBTN, 1000 },
		{ MODE_MOUSEMOTION, 1002 }, { MODE_MOUSEMANY, 1003 },
		{ MODE_MOUSESGR, 1006 }, { MODE_FOCUS, 1004 }, { MODE_BRCKTPASTE, 2004 },
	};
	static const struct { int n, osc; } three[] = { { 258, 10 }, { 259, 11 }, { 256, 12 } };
	Pen pen = { .b = b };
	int x, y, w, i, end, next, kbd, on = 0;
	Glyph g;

	pen.look = (Glyph){ .fg = defaultfg, .bg = defaultbg, .decor = DECOR_DEFAULT_COLOR };
	if (IS_SET(MODE_ALTSCREEN))
		putstr(b, "\033[?1049h");
	for (i = 0; i < 256; i++) {
		if (front.changed[i])
			putfmt(b, "\033]4;%d;#%06x\033\\", i, front.palette[i] & 0xffffff);
	}
	for (i = 0; i < (int)LEN(three); i++) {
		if (front.changed[three[i].n])
			putfmt(b, "\033]%d;#%06x\033\\", three[i].osc,
			       front.palette[three[i].n] & 0xffffff);
	}
	for (y = 0; y < term.row; y++) {
		next = goeson(term.line, y, term.row, term.col);
		end = next ? term.col - (next == 2) : MAX(rowends(term.line[y], term.col), on);
		/* on: the cursor waits at the end of the row before, and the
		 * first character here brings it to this one */
		if (end && !on)
			putfmt(b, "\033[%d;1H", y + 1);
		for (x = 0; x < end; x += w) {
			g = plaincell(term.line[y], x, term.col);
			w = g.mode & ATTR_WIDE ? 2 : 1;
			putcell(&pen, &g);
			/* a character terminals may take for wider or narrower */
			if (g.u > 0x7e && x + w < end)
				putfmt(b, "\033[%d;%dH", y + 1, x + w + 1);
		}
		on = next != 0;
		if (next == 2) {
			/* the cell left empty has a background too */
			g = plaincell(term.line[y], term.col - 1, term.col);
			putlooks(b, &g);
			pen.look = g;
			putfmt(b, "\033[%d;%dH\033[K", y + 1, term.col);
		}
	}
	penoff(&pen);
	for (i = 0; i < (int)LEN(modes); i++) {
		if (front.mode & modes[i].flag)
			putfmt(b, "\033[?%dh", modes[i].n);
	}
	if (front.mode & MODE_APPKEYPAD)
		putstr(b, "\033=");
	if ((kbd = tkbdflags()))
		putfmt(b, "\033[=%d;1u", kbd);
	putfmt(b, "\033[%d q", front.cursorshape);
	putfmt(b, "\033[%d;%dH", term.c.y + 1, term.c.x + 1);
	if (front.mode & MODE_HIDE)
		putstr(b, "\033[?25l");
}

int
frame_make(Shadow *s, int push, Buf *out, FrameInfo *fi)
{
	Buf b = { 0 };
	int same;

	(void)push;
	fi->epoch = term.epoch;
	fi->top = term.gone;
	fi->cols = term.col;
	fi->rows = term.row;
	fi->alt = IS_SET(MODE_ALTSCREEN) != 0;
	fi->full = 1;
	makeall(&b);
	same = s->known && b.n == s->last.n && !memcmp(b.p, s->last.p, b.n);
	buf_free(&s->last);
	s->last = b;
	s->known = 1;
	if (same)
		return 0;
	buf_add(out, b.p, b.n);
	return 1;
}

int
frame_rows(uint32_t epoch, uint32_t first, uint32_t count, Buf *out)
{
	Pen pen = { .b = out };
	uint32_t n, y;
	Line *scr = IS_SET(MODE_ALTSCREEN) ? term.alt : term.line, l;
	Glyph g;
	int x, end, slot;

	if (epoch != term.epoch)
		return -1;
	for (n = 0; n < count; n++) {
		y = first + n;
		if (y < term.gone - term.histn || y >= term.gone + term.row)
			continue;
		if (y < term.gone) {
			slot = (int)(((int64_t)term.histi + 1 - (term.gone - y) + 2 * (int64_t)HISTSIZE) % HISTSIZE);
			l = hline(slot);
		} else {
			l = scr[y - term.gone];
		}
		pen.look = (Glyph){ .fg = defaultfg, .bg = defaultbg, .decor = DECOR_DEFAULT_COLOR };
		end = l[term.col-1].mode & ATTR_WRAP ?
			term.col - ((l[term.col-1].mode & ATTR_WPAD) != 0) : rowends(l, term.col);
		for (x = 0; x < end; x++) {
			g = plaincell(l, x, term.col);
			putcell(&pen, &g);
		}
		penoff(&pen);
		buf_add(out, l[term.col-1].mode & ATTR_WRAP ? "\v" : "\n", 1);
	}
	return 0;
}

int
frame_find(const char *text, size_t n, int matchcase, Hit *hits, int max, uint32_t *total)
{
	(void)text, (void)n, (void)matchcase, (void)hits, (void)max;
	*total = 0;
	return 0;
}
