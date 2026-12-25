/*
 * The keeper's own picture store, in place of underterm's graphics.c: kitty's
 * graphics protocol (https://sw.kovidgoyal.net/kitty/graphics-protocol/) for
 * programs whose pictures are shown somewhere else.
 *
 * Nothing is drawn and nothing decoded here: a picture's data is kept as it
 * came, only its size is read (from a PNG's header, or the s and v keys), and
 * a client gets it when it asks. Data has to be in the commands themselves
 * (t=d). All that names a file or shared memory is refused with one and the
 * same answer, before anybody looks whether there is such a thing.
 *
 * What a client knows a picture by is a number of the keeper's own: one for
 * the same data, in the same rows and columns, of the same part. The cells of
 * a placement made at the cursor hold that number (as their image id) and the
 * placement's (inner). The cells a program writes itself (U+10EEEE) hold the
 * program's ids: gr_clientcell finds the number each time.
 *
 * Not here: animations (a=f, a, c), placements relative to others (P, Q),
 * colours of the palette (f=8, 16), compressed PNG, offsets inside a cell
 * (X, Y). A picture for under the text (z < 0) leaves the cells free that
 * have text already, and goes where text is written later.
 */
#define WAYLAND /* graphics.h: only the names of its types, from shim/pixman.h */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLUSTERS 1 /* as in core.c */
#include "../term.h"
#include "../graphics.h"
#include "core.h"
#include "proto.h"

enum {
	MOSTIMAGES = 4096,
	MOSTPLACEMENTS = 4096,
	MOSTPIXELS = 10000,      /* a picture's width and height, as in kitty */
	MOSTCELLS = 297,         /* a placement's rows and columns: there are so many marks */
	MOSTDATA = KEEPERMSG - 64, /* it has to fit in a message */
	SPAREVIEWS = 64,         /* of an image, that nothing shows now */
	BUCKETS = 1024           /* a power of 2 */
};

#define UNREADABLE "EBADF:Failed to read image file" /* kitty's words */

typedef struct Image Image;

/* How a picture fits its cells, as a PICTURE message says it: as large as fits,
 * in the middle; stretched; its own size, from the upper left. */
enum { FITS, STRETCHED, OWNSIZE };

/* A part of a picture in so many cells: what a number stands for. */
typedef struct View {
	struct View *next;       /* the image's */
	struct View *chain;      /* those of the same bucket */
	Image *image;
	uint32_t number;
	int used;                /* by so many placements */
	uint16_t cols, rows, x, y, w, h;
	uint8_t fit;
} View;

typedef struct Placement {
	struct Placement *next;  /* the image's */
	struct Placement *chain; /* those of the same bucket */
	Image *image;
	View *view;
	uint32_t id;             /* p: the program's name for it; 0: none */
	uint32_t inner;          /* ours, in its cells */
	int32_t z;
	int virtual;             /* U=1: a program writes the cells */
	int doomed;              /* to be deleted */
	Glyph *under;            /* what was in its cells; NULL: nothing */
} Placement;

struct Image {
	Image *next;             /* the one before it: the list begins with the newest */
	Image *chain;
	uint32_t id, number;     /* i and I; 0: none */
	int w, h;
	int format;              /* f: 24, 32, 100 */
	int zlib;
	int shown;               /* some of it is on a screen (makeroom) */
	int doomed;              /* to be deleted */
	unsigned char *data;
	size_t len;
	View *views;
	int nviews;
	Placement *placements;
	Placement *virtual;      /* the newest of them with U=1 */
};

/* a command: its keys by their letter */
typedef struct {
	uint32_t n[128];         /* numbers; z, H and V are signed */
	unsigned char l[128];    /* letters: a, t, o, d, e */
	unsigned char given[128];
	const char *payload;
	size_t len;
} Command;

GraphicsCommandResult graphics_command_result;

static Image *images;
static int nimages, nplacements;
static Image *ids[BUCKETS];      /* by their id */
static View *views[BUCKETS];     /* by their number */
static Placement *placed_[BUCKETS]; /* at the cursor, by their inner number */
static Placement *virtuals[BUCKETS]; /* the others, by their image's id and their own */
static size_t bytes, most = 64 << 20;
static uint32_t lastnumber, lastinner, lastid = 1 << 20;
static uint32_t mix = 0x9e3779b1;

/* a picture whose data comes in several commands (m=1) */
static struct {
	int on;
	Command first;           /* its payload is not kept */
	Buf data;
	unsigned bits;           /* of base64 left over from the chunk before */
	int nbits;
} up;

void
gr_limit(size_t limit)
{
	most = limit;
}

void
gr_seed(uint32_t from)
{
	lastnumber = from;
	mix += from << 1; /* so that a program cannot put all of its ids into one bucket */
}

size_t
gr_bytes(void)
{
	return bytes + up.data.cap;
}

int
gr_image_count(void)
{
	return nimages;
}

/* ---- finding ---- */

static uint32_t
bucket(uint32_t id, uint32_t placement)
{
	uint32_t h = (id * mix ^ placement) * mix;

	return (h ^ h >> 16) % BUCKETS;
}

static View *
findview(uint32_t number)
{
	View *v;

	for (v = views[number % BUCKETS]; v && v->number != number; v = v->chain)
		;
	return v;
}

static Placement *
findplacement(uint32_t inner)
{
	Placement *p;

	for (p = placed_[inner % BUCKETS]; p && p->inner != inner; p = p->chain)
		;
	return p;
}

static Image *
findid(uint32_t id)
{
	Image *im;

	for (im = id ? ids[bucket(id, 0)] : NULL; im && im->id != id; im = im->chain)
		;
	return im;
}

/* The image a command is about: by its id, or the newest with its number. */
static Image *
findimage(uint32_t id, uint32_t number)
{
	Image *im;

	if (id || !number)
		return findid(id);
	for (im = images; im && im->number != number; im = im->next)
		;
	return im;
}

/* The placement that is a prototype for the cells a program writes. */
static Placement *
findvirtual(uint32_t id, uint32_t placement)
{
	Placement *p;
	Image *im;

	if (!placement)
		return (im = findid(id)) ? im->virtual : NULL;
	for (p = virtuals[bucket(id, placement)]; p && (p->id != placement || p->image->id != id); p = p->chain)
		;
	return p;
}

/* ---- the cells ---- */

Glyph *
gr_get_glyph_underneath_image(uint32_t number, uint32_t inner, int col, int row)
{
	Placement *p = findplacement(inner);

	(void)number;
	if (!p || !p->under || col < 1 || row < 1 || col > p->view->cols || row > p->view->rows)
		return NULL;
	return &p->under[(row - 1) * p->view->cols + col - 1];
}

/* A cell of a placement at the cursor: which one. NULL: another cell, or a
 * placement that is no more. */
static Placement *
placed(Glyph *g)
{
	return tgetisclassicplaceholder(g) ? findplacement(tgetimgplacementid(g)) : NULL;
}

/* A cell a program wrote: which placement it means. */
static Placement *
written(Glyph *g, uint32_t high)
{
	if (!IS_TRUECOL(g->fg) && g->fg > 255)
		return NULL;
	return findvirtual((high ? high - 1 : 0) << 24 | (g->fg & 0xffffff), tgetimgplacementid(g));
}

/* The cells of placements that go: what was there before. (With one picture on
 * another, term.c has stored the text under both; or a cell of the lower one,
 * if there was no text: when that is gone too, clients see a blank.) */
static int
uncover(void *arg, int x, int y, Glyph *g)
{
	Placement *p = placed(g);
	Glyph *old;

	(void)arg, (void)x, (void)y;
	if (!p || !p->doomed)
		return 0;
	if ((old = gr_get_glyph_underneath_image(0, p->inner, tgetimgcol(g), tgetimgrow(g)))) {
		*g = *old;
	} else {
		g->u = ' ';
		g->mode = 0;
		g->fg = defaultfg;
		g->bg = defaultbg;
		g->decor = DECOR_DEFAULT_COLOR;
		g->link = 0;
	}
	return 1;
}

/* Text stays over a picture that is for under it. */
static int
keeptext(void *arg, int x, int y, Glyph *g)
{
	Placement *p = arg;
	Glyph *old;

	(void)x, (void)y;
	if (placed(g) != p)
		return 0;
	old = gr_get_glyph_underneath_image(0, p->inner, tgetimgcol(g), tgetimgrow(g));
	if (!old || old->mode & ATTR_IMAGE || (old->u <= ' ' && !(old->mode & ATTR_WDUMMY)))
		return 0;
	*g = *old;
	return 1;
}

/*
 * The place in the picture of a cell a program wrote, and the picture's
 * highest byte: what the cell leaves out follows from the one before it
 * (kitty's text says how). The one before was mostly asked for just now.
 */
typedef struct {
	uint32_t row, col, high; /* from 1; high too, 0: not given */
} Marks;

static unsigned looks;           /* counts the times the screen may have changed */

void
gr_newlook(void)
{
	looks++;
}

static Marks
marks(const Glyph *l, int x)
{
	static const Glyph *line;
	static Glyph cell;
	static int at = -1;
	static unsigned look;
	static Marks last;
	Marks m = { 0, 0, 0 };
	Glyph g, before;
	int i = x;

	if (x > 0 && line == l && at == x - 1 && look == looks && !memcmp(&cell, &l[at], sizeof(cell))) {
		m = last;
	} else {
		while (i > 0 && l[i-1].mode & ATTR_IMAGE)
			i--;
	}
	for (; i <= x; i++) {
		Marks prev = m;
		int same = 0;

		g = l[i];
		if (i > 0) {
			before = l[i-1];
			same = before.mode & ATTR_IMAGE && !tgetisclassicplaceholder(&before) && before.fg == g.fg &&
				tgetdecorcolor(&before) == tgetdecorcolor(&g) && prev.row && prev.col;
		}
		m = (Marks){ tgetimgrow(&g), tgetimgcol(&g), tgetimgid4thbyteplus1(&g) };
		if (same && !m.row) {
			m = (Marks){ prev.row, prev.col + 1, prev.high };
		} else if (same && !m.col && m.row == prev.row) {
			m.col = prev.col + 1;
			m.high = prev.high;
		} else if (same && !m.high && m.row == prev.row && m.col == prev.col + 1) {
			m.high = prev.high;
		}
		/* nothing to go by: the first row and column */
		m.row += !m.row;
		m.col += !m.col;
	}
	line = l;
	cell = l[x];
	at = x;
	look = looks;
	last = m;
	return m;
}

void
gr_clientcell(const Glyph *l, int x, Glyph *g)
{
	Glyph c = l[x];
	View *v = NULL;
	Placement *p;
	Marks m;

	if (tgetisclassicplaceholder(&c)) {
		m = (Marks){ tgetimgrow(&c), tgetimgcol(&c), 0 };
		if ((p = placed(&c)))
			v = p->view;
	} else {
		m = marks(l, x);
		if ((p = written(&c, m.high)))
			v = p->view;
	}
	*g = (Glyph){ .u = ' ', .fg = defaultfg, .bg = c.bg, .decor = DECOR_DEFAULT_COLOR };
	if (!v || m.row < 1 || m.col < 1 || m.row > v->rows || m.col > v->cols)
		return;
	g->mode = ATTR_IMAGE;
	g->u = 0;
	tsetimgrow(g, m.row);
	tsetimgcol(g, m.col);
	tsetimgid(g, v->number);
	tsetimgdiacriticcount(g, 3);
}

/* ---- the store ---- */

static Placement **
chainof(const Placement *p)
{
	return p->virtual ? &virtuals[bucket(p->image->id, p->id)] : &placed_[p->inner % BUCKETS];
}

static size_t
undersize(const View *v)
{
	return (size_t)v->cols * v->rows * sizeof(Glyph);
}

static void
freeplacement(Placement *p)
{
	Placement **i;

	for (i = chainof(p); *i != p; i = &(*i)->chain)
		;
	*i = p->chain;
	p->view->used--;
	bytes -= sizeof(*p) + (p->under ? undersize(p->view) : 0);
	nplacements--;
	free(p->under);
	free(p);
}

/* The doomed placements go, their cells on both screens too. */
static void
deletedoomed(void)
{
	Image *im;
	Placement **i, *p;

	core_eachpicture(1, uncover, NULL);
	for (im = images; im; im = im->next) {
		im->virtual = NULL;
		for (i = &im->placements; (p = *i);) {
			if (p->doomed) {
				*i = p->next;
				freeplacement(p);
				continue;
			}
			if (p->virtual && !im->virtual)
				im->virtual = p;
			i = &p->next;
		}
	}
}

static void
freeview(View **i)
{
	View *v = *i, **c;

	*i = v->next;
	for (c = &views[v->number % BUCKETS]; *c != v; c = &(*c)->chain)
		;
	*c = v->chain;
	v->image->nviews--;
	bytes -= sizeof(*v);
	free(v);
}

/* (it has no placements any more) */
static void
freeimage(Image **i)
{
	Image *im = *i, **c;

	*i = im->next;
	for (c = &ids[bucket(im->id, 0)]; *c && *c != im; c = &(*c)->chain)
		;
	if (*c)
		*c = im->chain;
	while (im->views)
		freeview(&im->views);
	bytes -= sizeof(*im) + im->len;
	nimages--;
	free(im->data);
	free(im);
}

/* The doomed images go with all their placements: the screens and the lists
 * are gone through once, however many they are. */
static void
deleteimages(void)
{
	Image **i, *im;
	Placement *p;
	int placements = 0;

	for (im = images; im; im = im->next) {
		for (p = im->doomed ? im->placements : NULL; p; p = p->next)
			placements = p->doomed = 1;
	}
	if (placements)
		deletedoomed();
	for (i = &images; (im = *i);) {
		if (im->doomed)
			freeimage(i);
		else
			i = &im->next;
	}
}

static int
markshown(void *arg, int x, int y, Glyph *g)
{
	Placement *p = tgetisclassicplaceholder(g) ? placed(g) : written(g, tgetimgid4thbyteplus1(g));

	(void)arg, (void)x, (void)y;
	if (p)
		p->image->shown = 1;
	return 0;
}

/* Whether there is room for one more when there are so many. */
static int
fits(size_t size, int ni, int np)
{
	return size <= most && ni < MOSTIMAGES && np < MOSTPLACEMENTS;
}

/*
 * Room for so much more: the oldest pictures go, first those of which nothing
 * is on a screen now. Not the one given. 0: there is no room.
 */
static int
makeroom(size_t need, const Image *not)
{
	static Image *all[MOSTIMAGES]; /* the newest first */
	size_t left = bytes;
	int n = 0, i, shown, ni = nimages, np = nplacements;
	Image *im;
	Placement *p;

	if (need > most)
		return 0;
	if (fits(bytes + need, nimages, nplacements))
		return 1;
	for (im = images; im; im = im->next) {
		im->shown = 0;
		all[n++] = im;
	}
	core_eachpicture(1, markshown, NULL);
	for (shown = 0; shown < 2; shown++) {
		for (i = n - 1; i >= 0 && !fits(left + need, ni, np); i--) {
			im = all[i];
			if (im == not || im->shown != shown)
				continue;
			im->doomed = 1;
			ni--;
			left -= sizeof(*im) + im->len + im->nviews * sizeof(View);
			for (p = im->placements; p; p = p->next) {
				np--;
				left -= sizeof(*p) + (p->under ? undersize(p->view) : 0);
			}
		}
	}
	if (!fits(left + need, ni, np)) { /* then nobody has to go */
		for (i = 0; i < n; i++)
			all[i]->doomed = 0;
		return 0;
	}
	deleteimages();
	return 1;
}

/* The number of a part of an image in so many cells. One that nothing shows
 * any more is kept for a while: programs put the same thing again and again. */
static View *
getview(Image *im, int cols, int rows, int x, int y, int w, int h, int fit)
{
	View *v, **i, **spare = NULL;
	int n = 0;

	for (i = &im->views; (v = *i); i = &v->next) {
		if (v->cols == cols && v->rows == rows && v->x == x && v->y == y && v->w == w && v->h == h && v->fit == fit)
			return v;
		if (!v->used) {
			n++;
			spare = i;
		}
	}
	if (n >= SPAREVIEWS)
		freeview(spare);
	if (!++lastnumber)
		lastnumber = 1;
	v = xmalloc(sizeof(*v));
	*v = (View){ .next = im->views, .chain = views[lastnumber % BUCKETS], .image = im, .number = lastnumber,
		.cols = cols, .rows = rows, .x = x, .y = y, .w = w, .h = h, .fit = fit };
	im->views = views[lastnumber % BUCKETS] = v;
	im->nviews++;
	bytes += sizeof(*v);
	return v;
}

int
gr_picture(uint32_t number, Buf *out)
{
	View *v = findview(number);
	unsigned char *p;
	Image *im;

	if (!v)
		return 0;
	im = v->image;
	p = buf_more(out, 20 + im->len);
	put16(p, v->cols);
	put16(p + 2, v->rows);
	put16(p + 4, v->x);
	put16(p + 6, v->y);
	put16(p + 8, v->w);
	put16(p + 10, v->h);
	put16(p + 12, im->w);
	put16(p + 14, im->h);
	p[16] = im->format == 100 ? 0 : im->format == 24 ? 1 : 2;
	p[17] = im->zlib;
	put16(p + 18, v->fit);
	memcpy(p + 20, im->data, im->len);
	return 1;
}

/* ---- answers ---- */

/* text begins with OK or the error's name; not sent when the program does not
 * want it (q), or gave nothing it could know the picture by */
static void
answer(const Command *c, const char *text)
{
	GraphicsCommandResult *r = &graphics_command_result;
	int ok = !strncmp(text, "OK", 2), n;

	r->error = !ok;
	r->response[0] = '\0';
	if ((!c->n['i'] && !c->n['I']) || c->n['q'] >= (ok ? 1u : 2u))
		return;
	n = snprintf(r->response, sizeof(r->response), "\033_G");
	if (c->n['i'])
		n += snprintf(r->response + n, sizeof(r->response) - n, "i=%u,", c->n['i']);
	if (c->n['I'])
		n += snprintf(r->response + n, sizeof(r->response) - n, "I=%u,", c->n['I']);
	if (c->n['p'])
		n += snprintf(r->response + n, sizeof(r->response) - n, "p=%u,", c->n['p']);
	snprintf(r->response + n - 1, sizeof(r->response) - n + 1, ";%s\033\\", text);
}

/* a=q with e: which of the keys given mean something here for that action. */
static void
answerfeatures(const Command *c)
{
	static const struct { const char *actions, *keys; } known[] = {
		{ "tT", "fsvo" }, { "Tp", "cprxywhCUz" }, { "d", "dxypz" },
	};
	char text[MAX_GRAPHICS_RESPONSE_LEN - 8], one[24];
	const char *k;
	size_t i;
	int n, action = c->l['e'], ok;

	if (!c->n['i'] || c->n['q'])
		return;
	n = snprintf(text, sizeof(text), "\033_Gi=%u", c->n['i']);
	if (strchr("tTpdq", action))
		n += snprintf(text + n, sizeof(text) - n, ",e=%c", action);
	for (i = 0; i < LEN(known); i++) {
		if (!strchr(known[i].actions, action))
			continue;
		for (k = known[i].keys; *k; k++) {
			ok = c->given[(uchar)*k];
			if (*k == 'f')
				ok = c->n['f'] == 24 || c->n['f'] == 100;
			else if (*k == 'o')
				ok = c->l['o'] == 'z' && c->n['f'] != 100;
			else if (*k == 'C' || *k == 'U')
				ok = c->n[(uchar)*k] == 1;
			else if (*k == 'd')
				ok = c->l['d'] && strchr("aicnpqrxyz", tolower(c->l['d']));
			else
				ok = ok && c->n[(uchar)*k];
			if (!ok)
				continue;
			if (*k == 'o' || *k == 'd')
				snprintf(one, sizeof(one), ",%c=%c", *k, c->l[(uchar)*k]);
			else if (*k == 'z')
				snprintf(one, sizeof(one), ",z=%d", (int32_t)c->n['z']);
			else
				snprintf(one, sizeof(one), ",%c=%u", *k, c->n[(uchar)*k]);
			if (n + strlen(one) < sizeof(text))
				n += snprintf(text + n, sizeof(text) - n, "%s", one);
		}
	}
	snprintf(graphics_command_result.response, sizeof(graphics_command_result.response), "%s;OK\033\\", text);
}

/* ---- placing ---- */

static int
cells(double n)
{
	return n < 1 ? 1 : n > MOSTCELLS ? MOSTCELLS : (int)n;
}

/* a / b, the next whole number */
static double
ceildiv(double a, double b)
{
	double q = (double)(int64_t)(a / b);

	return q * b < a ? q + 1 : q;
}

/* The part of the picture (x y w h) and the cells it covers (c r): what is
 * not given follows from the picture's size and the cell's. (Stretched only
 * by those who say both; in cells a program writes it is never, says kitty.) */
static View *
layout(Image *im, const Command *c)
{
	int x = MIN(c->n['x'], (uint32_t)im->w), y = MIN(c->n['y'], (uint32_t)im->h);
	int w = im->w - x, h = im->h - y, cw, ch, cols, rows, fit = FITS;

	if (c->n['w'])
		w = MIN(c->n['w'], (uint32_t)w);
	if (c->n['h'])
		h = MIN(c->n['h'], (uint32_t)h);
	if (w < 1 || h < 1)
		return NULL;
	core_cell(&cw, &ch);
	cols = MIN(c->n['c'], MOSTCELLS);
	rows = MIN(c->n['r'], MOSTCELLS);
	if (!c->n['U'] && !cols == !rows)
		fit = cols ? STRETCHED : OWNSIZE;
	if (!cols && !rows) {
		cols = cells(ceildiv(w, cw));
		rows = cells(ceildiv(h, ch));
	} else if (!cols) {
		cols = cells(ceildiv((double)w * rows * ch, (double)h * cw));
	} else if (!rows) {
		rows = cells(ceildiv((double)h * cols * cw, (double)w * ch));
	}
	return getview(im, cols, rows, x, y, w, h, fit);
}

/* Shows an image at the cursor, or makes it known for the cells a program
 * writes (U=1). NULL, or what went wrong. */
static const char *
place(Image *im, const Command *c)
{
	Placement *p, **chain;
	size_t i, n;
	View *v;

	if (c->n['P'] || c->n['Q'])
		return "EINVAL:Relative placements are not supported";
	if (!(v = layout(im, c)))
		return "EINVAL:That part of the image is empty";
	/* the same one again: it moves */
	for (p = c->n['p'] ? im->placements : NULL; p && p->id != c->n['p']; p = p->next)
		;
	v->used++; /* (stays) */
	if (p) {
		p->doomed = 1;
		deletedoomed();
	}
	n = c->n['U'] ? 0 : (size_t)v->cols * v->rows;
	if (!makeroom(sizeof(*p) + n * sizeof(Glyph), im)) {
		v->used--;
		return "ENOSPC:No room for another placement";
	}
	p = xmalloc(sizeof(*p));
	lastinner = (lastinner + 1) & 0xffffff;
	lastinner += !lastinner;
	*p = (Placement){ .next = im->placements, .image = im, .view = v, .id = c->n['p'], .inner = lastinner,
		.z = c->n['z'], .virtual = c->n['U'] != 0 };
	im->placements = p;
	chain = chainof(p);
	p->chain = *chain;
	*chain = p;
	nplacements++;
	bytes += sizeof(*p);
	if (p->virtual) {
		im->virtual = p;
		return NULL;
	}

	p->under = xmalloc(undersize(v));
	memset(p->under, 0, undersize(v));
	bytes += undersize(v);
	core_place(v->number, p->inner, v->cols, v->rows, c->n['C'] == 1, p->under);
	if (p->z < 0)
		core_eachpicture(0, keeptext, p);
	/* mostly there was nothing under it */
	for (i = 0; i < n && (!p->under[i].u || (p->under[i].u == ' ' && !p->under[i].mode &&
	     p->under[i].bg == defaultbg)); i++)
		;
	if (i == n) {
		bytes -= undersize(v);
		free(p->under);
		p->under = NULL;
	}
	return NULL;
}

/* ---- data ---- */

/* Base64, on from the chunk before. -1: it is none. */
static int
decode(const char *s, size_t n, Buf *out)
{
	static signed char value[256];
	unsigned char *o;
	unsigned bits = up.bits;
	int nbits = up.nbits, v;
	size_t i, had = out->n;

	if (!value['A']) {
		static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

		memset(value, -1, sizeof(value));
		for (i = 0; i < 64; i++)
			value[(uchar)digits[i]] = i;
		value['-'] = 62; /* the alphabet for addresses */
		value['_'] = 63;
	}
	o = buf_more(out, n / 4 * 3 + 6);
	for (i = 0; i < n; i++) {
		if (nbits == 0 && n - i >= 4) {
			/* four at a time while they are plain */
			int a = value[(uchar)s[i]], b = value[(uchar)s[i+1]], c = value[(uchar)s[i+2]],
			    d = value[(uchar)s[i+3]];

			if ((a | b | c | d) >= 0) {
				*o++ = a << 2 | b >> 4;
				*o++ = b << 4 | c >> 2;
				*o++ = c << 6 | d;
				i += 3;
				continue;
			}
		}
		if ((v = value[(uchar)s[i]]) < 0) {
			if (s[i] == '=') {
				bits = nbits = 0;
				continue;
			}
			if (s[i] == '\r' || s[i] == '\n' || s[i] == ' ')
				continue;
			out->n = had;
			return -1;
		}
		bits = bits << 6 | v;
		nbits += 6;
		if (nbits >= 8) {
			nbits -= 8;
			*o++ = bits >> nbits;
			bits &= (1 << nbits) - 1;
		}
	}
	out->n = o - out->p;
	up.bits = bits;
	up.nbits = nbits;
	return 0;
}

static uint32_t
big32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/* Whether the data is what the keys say, and how large the picture is. NULL,
 * or what is wrong. */
static const char *
inspect(const Command *c, Buf *data, uint32_t *w, uint32_t *h)
{
	static const unsigned char png[] = "\211PNG\r\n\032\n\0\0\0\rIHDR";
	static char text[80];
	uint32_t f = c->given['f'] ? c->n['f'] : 32;
	size_t want;

	*w = c->n['s'];
	*h = c->n['v'];
	if (c->l['o'] && c->l['o'] != 'z')
		return "EINVAL:Unknown compression";
	if (f == 100) {
		if (c->l['o'])
			return "EINVAL:Compressed PNG data is not supported";
		if (data->n < 33 || memcmp(data->p, png, 16))
			return "EBADPNG:Not a PNG image";
		*w = big32(data->p + 16);
		*h = big32(data->p + 20);
	} else if (f != 24 && f != 32) {
		return "EINVAL:Unsupported format";
	}
	if (!*w || !*h)
		return "EINVAL:Zero width or height";
	if (*w > MOSTPIXELS || *h > MOSTPIXELS)
		return "EINVAL:Image too large";
	want = (size_t)*w * *h * (f == 24 ? 3 : 4);
	if (f != 100 && !c->l['o']) {
		if (data->n < want) {
			snprintf(text, sizeof(text), "ENODATA:Insufficient image data: %zu < %zu", data->n, want);
			return text;
		}
		data->n = want;
	}
	return data->n ? NULL : "ENODATA:No image data";
}

static void
endupload(void)
{
	free(up.data.p);
	memset(&up, 0, sizeof(up));
}

/* All of the data is there. */
static void
finish(void)
{
	Command *c = &up.first;
	const char *wrong;
	uint32_t w, h;
	Image *im;

	if ((wrong = inspect(c, &up.data, &w, &h))) {
		answer(c, wrong);
		return;
	}
	if (c->l['a'] == 'q') {
		answer(c, "OK");
		return;
	}
	/* the same id again: the old picture goes with all its placements */
	if (c->n['i'] && (im = findid(c->n['i']))) {
		im->doomed = 1;
		deleteimages();
	}
	if (!makeroom(sizeof(*im) + sizeof(View) + sizeof(Placement) + up.data.n, NULL)) {
		answer(c, "ENOSPC:No room for this image");
		return;
	}
	im = xmalloc(sizeof(*im));
	*im = (Image){ .next = images, .id = c->n['i'], .number = c->n['I'], .w = w, .h = h,
		.format = c->given['f'] ? c->n['f'] : 32, .zlib = c->l['o'] == 'z', .len = up.data.n };
	im->data = xrealloc(up.data.p, up.data.n);
	memset(&up.data, 0, sizeof(up.data));
	images = im;
	nimages++;
	bytes += sizeof(*im) + im->len;
	/* one that was given a number only gets an id to be told */
	while (c->n['I'] && !im->id) {
		if (++lastid && !findid(lastid))
			im->id = lastid;
	}
	if (im->number)
		c->n['i'] = im->id;
	if (im->id) {
		im->chain = ids[bucket(im->id, 0)];
		ids[bucket(im->id, 0)] = im;
	}
	wrong = c->l['a'] == 'T' ? place(im, c) : NULL;
	answer(c, wrong ? wrong : "OK");
}

/* Whether this command goes on with the upload that is on its way: it says
 * nothing the first one did not say. */
static int
goeson(const Command *c)
{
	int k;

	if (!up.on || !strchr("tTq", c->l['a']))
		return 0;
	for (k = 0; k < 128; k++) {
		if (c->given[k] && k != 'm' && k != 'q' && (c->n[k] != up.first.n[k] || c->l[k] != up.first.l[k]))
			return 0;
	}
	/* somebody else begins: what was before was broken off */
	if (c->given['f'] && c->n['f'] == 100 && c->len >= 11 && !memcmp(c->payload, "iVBORw0KGgo", 11))
		return 0;
	return 1;
}

static void
transmit(const Command *c)
{
	if (goeson(c)) {
		if (c->given['q'])
			up.first.n['q'] = c->n['q'];
	} else {
		endupload();
		if (c->l['t'] && c->l['t'] != 'd') {
			/* a file, a temporary file, shared memory: whatever is
			 * the matter with it, one answer */
			answer(c, strchr("fts", c->l['t']) ? UNREADABLE : "EINVAL:Unknown transmission medium");
			return;
		}
		up.on = 1;
		up.first = *c;
		up.first.payload = NULL;
	}
	if (up.data.n + c->len / 4 * 3 > MIN(most, MOSTDATA)) {
		answer(&up.first, "EFBIG:Too much data");
	} else if (decode(c->payload, c->len, &up.data)) {
		answer(&up.first, "EINVAL:The data is not base64");
	} else if (c->n['m'] == 1) {
		return;
	} else {
		finish();
	}
	endupload();
}

/* ---- deleting ---- */

typedef struct {
	const Command *c;
	int how, x, y;
} Which;

/* Placements with a cell where the command says. */
static int
doom(void *arg, int x, int y, Glyph *g)
{
	Which *w = arg;
	Placement *p = placed(g);
	int cx, cy;

	if (!p)
		return 0;
	core_cursor(&cx, &cy);
	switch (w->how) {
	case 'a': break;
	case 'c': if (x != cx || y != cy) return 0; break;
	case 'q': if (p->z != (int32_t)w->c->n['z']) return 0; /* FALLTHROUGH */
	case 'p': if (x != w->x || y != w->y) return 0; break;
	case 'x': if (x != w->x) return 0; break;
	case 'y': if (y != w->y) return 0; break;
	}
	p->doomed = 1;
	return 0;
}

static void
delete(const Command *c)
{
	int how = c->l['d'] ? tolower(c->l['d']) : 'a', free = isupper(c->l['d']) != 0, byid;
	Which w = { c, how, (int)c->n['x'] - 1, (int)c->n['y'] - 1 };
	Image *im, *one = NULL;
	Placement *p;

	if (!strchr("aicnpqrxyz", how))
		return; /* f: there are no animations */
	byid = how == 'i' || how == 'n';
	if (byid && !(one = findimage(how == 'i' ? c->n['i'] : 0, how == 'n' ? c->n['I'] : 0)))
		return;
	for (im = images; im; im = im->next) {
		im->shown = 0;
		for (p = im->placements; p; p = p->next) {
			if (byid)
				p->doomed = im == one && (!c->n['p'] || p->id == c->n['p']);
			else if (how == 'r')
				p->doomed = im->id && im->id >= c->n['x'] && im->id <= c->n['y'];
			else if (how == 'z')
				p->doomed = !p->virtual && p->z == (int32_t)c->n['z'];
		}
	}
	if (strchr("acpqxy", how))
		core_eachpicture(0, doom, &w);
	/* the image itself, when the letter is a capital and nothing is left of it */
	for (im = images; im && free; im = im->next) {
		im->shown = (one == im && !c->n['p']) ||
			(how == 'r' && im->id && im->id >= c->n['x'] && im->id <= c->n['y']);
		for (p = im->placements; p && !im->shown; p = p->next)
			im->shown = p->doomed;
	}
	deletedoomed();
	for (im = images; im && free; im = im->next)
		im->doomed = im->shown && !im->placements;
	deleteimages();
}

/* ---- commands ---- */

/* key=value, key=value; the data. -1: it is no such thing. */
static int
parse(Command *c, const char *s, size_t n)
{
	size_t at = 0;
	int key, neg;
	int64_t v;

	memset(c, 0, sizeof(*c));
	/* (term.c put an end of a string for every ; it found) */
	while (at < n && s[at] != ';' && s[at]) {
		if (s[at] == ',') {
			at++;
			continue;
		}
		key = (uchar)s[at++];
		/* (in some locales there are letters above 127) */
		if (key > 127 || !isalpha(key) || at >= n || s[at++] != '=')
			return -1;
		if (strchr("atode", key)) {
			if (at >= n || !isalpha((uchar)s[at]))
				return -1;
			c->l[key] = s[at++];
		} else {
			neg = at < n && s[at] == '-';
			at += neg;
			if (at >= n || !isdigit((uchar)s[at]))
				return -1;
			for (v = 0; at < n && isdigit((uchar)s[at]); at++)
				v = MIN(v * 10 + s[at] - '0', UINT32_MAX);
			if (neg && !strchr("zHV", key))
				return -1;
			c->n[key] = neg ? (uint32_t)-MIN(v, INT32_MAX) : (uint32_t)v;
		}
		c->given[key] = 1;
		if (at < n && s[at] && s[at] != ',' && s[at] != ';')
			return -1;
	}
	at += at < n;
	c->payload = s + at;
	c->len = n - at;
	return 0;
}

int
gr_parse_command(char *s, size_t n)
{
	const char *wrong = NULL;
	Command c;
	Image *im;

	memset(&graphics_command_result, 0, sizeof(graphics_command_result));
	if (!n || s[0] != 'G')
		return 0;
	if (parse(&c, s + 1, n - 1))
		return 1;
	if (!c.l['a'])
		c.l['a'] = up.on ? up.first.l['a'] : 't';
	if (c.n['i'] && c.n['I']) {
		answer(&c, "EINVAL:Both an image id and an image number");
		return 1;
	}
	switch (c.l['a']) {
	case 'q':
		if (c.l['e']) {
			answerfeatures(&c);
			break;
		}
		/* FALLTHROUGH */
	case 't':
	case 'T':
		transmit(&c);
		break;
	case 'p':
		if ((im = findimage(c.n['i'], c.n['I']))) {
			if (im->id)
				c.n['i'] = im->id;
			wrong = place(im, &c);
		}
		answer(&c, !im ? "ENOENT:There is no such image" : wrong ? wrong : "OK");
		break;
	case 'd':
		endupload();
		delete(&c);
		break;
	case 'f':
	case 'a':
	case 'c':
		/* (the pieces of a frame come with a=f each: one answer) */
		if (c.n['m'] != 1)
			answer(&c, "EINVAL:Animations are not supported");
		break;
	default:
		answer(&c, "EINVAL:Unknown action");
	}
	return 1;
}
