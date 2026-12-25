/*
 * underterm's core without a window: term.c, the functions of win.h, which
 * here remember instead of drawing (struct front), and the frame maker. All
 * in one translation unit, as the frame maker reads what term.c keeps to
 * itself. core.h says what the rest of the keeper may ask.
 */
#define WAYLAND /* graphics.h: only the names of its types, from shim/pixman.h */
#define CLUSTERS 1 /* term.h: a letter keeps its marks */
#include "../term.c"

#include <locale.h>
#include <sys/random.h>

#include "core.h"
#include "proto.h"

/* The longest string sequences: a picture's data in one piece, a clipboard
 * text in base64, anything else. What is longer is thrown away whole. */
#define LONGEST_PICTURE (4 << 20)
#define LONGEST_CLIP (3 << 19)
#define LONGEST (64 << 10)
/* a link's address, and all of them together */
#define LONGEST_LINK 2083
#define LINKBYTES (4 << 20)

struct front front;
static uint32_t theme[3] = { 0xcccccc, 0xe5e5e5, 0x000000 }; /* cursor (256), text (258), background (259) */
static char *clip;               /* text a program set the clipboard to */
static int histrowsmax;
static uint64_t given;           /* bytes that waited (ttyq) and went to the program */

/* config.h of the window's build */
char *utmp = NULL, *scroll = NULL, *stty_args = "";
char *vtiden = "\033[?62c", *termname = "underterm-256color";
wchar_t *worddelimiters = L" ";
int allowaltscreen = 1, allowwindowops = 0;
unsigned int tabspaces = 8, defaultfg = 258, defaultbg = 259, defaultcs = 256;

/* ---- win.h: colours ---- */

/* A colour nobody has changed: xterm's for 0-255, the client's for the rest. */
static uint32_t
standard(int i)
{
	static const uint32_t first[] = {
		0x000000, 0xcd0000, 0x00cd00, 0xcdcd00, 0x0000ee, 0xcd00cd, 0x00cdcd, 0xe5e5e5,
		0x7f7f7f, 0xff0000, 0x00ff00, 0xffff00, 0x5c5cff, 0xff00ff, 0x00ffff, 0xffffff
	};
	int r, g, b;

	if (i < 16)
		return first[i];
	if (i < 232) {
		i -= 16;
		r = i / 36, g = i / 6 % 6, b = i % 6;
		return (r ? 0x37 + 0x28 * r : 0) << 16 | (g ? 0x37 + 0x28 * g : 0) << 8 | (b ? 0x37 + 0x28 * b : 0);
	}
	if (i < 256)
		return (0x08 + 0x0a * (i - 232)) * 0x010101;
	return i == 256 ? theme[0] : i == 257 ? 0x555555 : i == 258 ? theme[1] : theme[2];
}

/* "#rgb", "#rrggbb", "#rrrgggbbb", "#rrrrggggbbbb", "rgb:r/g/b" with one to
 * four digits each, or one of a few names. */
int
core_colour(const char *s, uint32_t *rgb)
{
	static const struct { const char *name; uint32_t rgb; } named[] = {
		{ "black", 0x000000 }, { "white", 0xffffff }, { "red", 0xff0000 }, { "green", 0x00ff00 },
		{ "blue", 0x0000ff }, { "yellow", 0xffff00 }, { "cyan", 0x00ffff }, { "magenta", 0xff00ff },
		{ "gray", 0xbebebe }, { "grey", 0xbebebe },
	};
	uint32_t v, out = 0;
	int i, k, digits = 0, slashes = !strncmp(s, "rgb:", 4);

	if (*s != '#' && !slashes) {
		for (i = 0; i < (int)LEN(named) && strcasecmp(s, named[i].name); i++)
			;
		if (i == (int)LEN(named))
			return -1;
		*rgb = named[i].rgb;
		return 0;
	}
	s += slashes ? 4 : 1;
	if (!slashes) {
		digits = strlen(s);
		if (digits != 3 && digits != 6 && digits != 9 && digits != 12)
			return -1;
		digits /= 3;
	}
	for (i = 0; i < 3; i++) {
		for (k = v = 0; k < (slashes ? 4 : digits) && isxdigit((uchar)*s); k++, s++)
			v = v << 4 | (isdigit((uchar)*s) ? *s - '0' : (*s | 32) - 'a' + 10);
		if (!k || (!slashes && k != digits) || (slashes && *s != (i < 2 ? '/' : '\0')))
			return -1;
		if (slashes && i < 2)
			s++;
		/* so many digits stand for a part of the full range */
		out = out << 8 | (v * 255 + ((1u << 4 * k) - 1) / 2) / ((1u << 4 * k) - 1);
	}
	*rgb = out;
	return 0;
}

void
xloadcols(void)
{
	int i;

	for (i = 0; i < (int)LEN(front.palette); i++) {
		front.palette[i] = standard(i);
		front.changed[i] = 0;
	}
}

int
xsetcolorname(int i, const char *name)
{
	if (!BETWEEN(i, 0, (int)LEN(front.palette) - 1))
		return 1;
	if (name && core_colour(name, &front.palette[i]))
		return 1;
	if (!name)
		front.palette[i] = standard(i);
	front.changed[i] = name != NULL;
	return 0;
}

int
xgetcolor(int i, unsigned char *r, unsigned char *g, unsigned char *b)
{
	if (!BETWEEN(i, 0, (int)LEN(front.palette) - 1))
		return 1;
	*r = front.palette[i] >> 16;
	*g = front.palette[i] >> 8;
	*b = front.palette[i];
	return 0;
}

void
core_theme(uint32_t fg, uint32_t bg, uint32_t cursor)
{
	int i;

	theme[0] = cursor;
	theme[1] = fg;
	theme[2] = bg;
	for (i = 256; i < (int)LEN(front.palette); i++) {
		if (!front.changed[i])
			front.palette[i] = standard(i);
	}
}

/* ---- win.h: the rest ---- */

void xsetmode(int set, unsigned int flags) { MODBIT(front.mode, set, flags); }
int xmodeset(unsigned int flags) { return (front.mode & flags) != 0; }
void xbell(void) { front.bells++; }
void xseticontitle(char *s) { (void)s; }

int
xsetcursor(int shape)
{
	if (!BETWEEN(shape, 0, 7))
		return 1;
	front.cursorshape = shape;
	return 0;
}

void
xsettitle(char *s)
{
	size_t n = s ? strlen(s) : 0;

	if (n >= sizeof(front.title)) {
		/* not in the middle of a character */
		for (n = sizeof(front.title) - 1; n > 0 && (s[n] & 0xc0) == 0x80; n--)
			;
	}
	if (n)
		memmove(front.title, s, n);
	front.title[n] = '\0';
}

/* OSC 52, when it is allowed. A question comes as an empty text: it is not
 * answered, and does not empty the clipboard either. */
void
xsetsel(char *s)
{
	if (!s || !*s) {
		free(s);
		return;
	}
	free(clip);
	clip = s;
}

char *
core_clip(void)
{
	char *s = clip;

	clip = NULL;
	return s;
}

/* What only a window does. */
void xclipcopy(void) {}
void xdrawcursor(int a, int b, Glyph c, int d, int e, Glyph f) { (void)a, (void)b, (void)c, (void)d, (void)e, (void)f; }
void xdrawline_back(Line a, int b, int c, int d) { (void)a, (void)b, (void)c, (void)d; }
void xdrawline_front(Line a, int b, int c, int d) { (void)a, (void)b, (void)c, (void)d; }
void xflushunder(void) {}
void xfinishdraw(void) {}
void xdrawtoast(void) {}
int xtoasted(void) { return 0; }
int xoverlaid(void) { return 0; }
int xlayer(uint32_t a, uint32_t b, int c, int d, int e, int f, int g)
{
	(void)a, (void)b, (void)c, (void)d, (void)e, (void)f, (void)g;
	return 0;
}
void xscroll(int a, int b, int c) { (void)a, (void)b, (void)c; }
void xsetpointermotion(int a) { (void)a; }
int xstartdraw(void) { return 0; }
void xximspot(int a, int b) { (void)a, (void)b; }
void xstartimagedraw(int *a, int b) { (void)a, (void)b; }
void xfinishimagedraw() {}

/* ---- the pty ---- */

static int gone;                 /* nobody had the other side open at the last read */

void
ttygone(void)
{
	gone = 1;
}

/* A string sequence may be as long as the program likes: what is too long
 * for its kind is not kept, up to its end. */
static void
boundstring(void)
{
	size_t most = LONGEST;

	if (!(term.esc & ESC_STR) || strescseq.len <= LONGEST)
		return;
	if (strescseq.type == '_' && strescseq.buf[0] == 'G')
		most = LONGEST_PICTURE;
	else if (strescseq.type == ']' && allowwindowops && !strncmp(strescseq.buf, "52;", 3))
		most = LONGEST_CLIP;
	if (strescseq.len <= most)
		return;
	strreset();
	strescseq.type = 'X'; /* one that nobody looks at */
}

/* The addresses of links, too: one that is too long is no link, and when all
 * together are too many bytes the oldest are forgotten (their text stays). */
static void
boundlinks(void)
{
	static ushort seen, oldest = 1;
	static ushort len[LEN(linkurl)];
	static size_t bytes;
	size_t n;

	while (seen != lastlink) {
		if (++seen == 0)
			seen = 1;
		bytes -= len[seen];
		n = strlen(linkurl[seen]);
		if (n > LONGEST_LINK) {
			linkurl[seen][0] = '\0';
			n = 0;
			linkurl[seen] = xrealloc(linkurl[seen], 1);
		}
		len[seen] = n;
		bytes += n;
		/* what malloc needs besides is a part of it */
		while (bytes + 32 * (size_t)(ushort)(seen - oldest) > LINKBYTES && oldest != seen) {
			bytes -= len[oldest];
			len[oldest] = 0;
			free(linkurl[oldest]);
			linkurl[oldest] = NULL;
			if (++oldest == 0)
				oldest = 1;
		}
	}
}

int
core_droplinks(void)
{
	int i, any = 0;

	for (i = 1; i < (int)LEN(linkurl); i++) {
		if (linkurl[i] && linkurl[i][0]) {
			linkurl[i][0] = '\0';
			any = 1;
		}
	}
	return any;
}

/* Where the first update (mode 2026) in what was read ends; 0: none does. */
static int
updateend(const char *s, int n)
{
	static const char begins[] = "\033[?2026h", ends[] = "\033[?2026l";
	const char *p = memmem(s, n, ends, sizeof(ends) - 1);

	/* (one that says so without an update costs nothing) */
	if (!p || (!term.sync && !memmem(s, p - s, begins, sizeof(begins) - 1)))
		return 0;
	return p + sizeof(ends) - 1 - s;
}

ssize_t
core_read(double most, int stop, int *more)
{
	static char buf[BUFSIZ];
	static int len, piece = BUFSIZ, rest;
	double start = ms(), before = start, now;
	ssize_t r, got = 0;
	int used, end;

	gone = 0;
	for (*more = 1;;) {
		/* (rest: what came after the end of an update is still to be done) */
		r = rest ? 0 : read(cmdfd, buf + len, MAX(piece - len, 8));
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0 && !rest) {
			gone = !r || errno != EAGAIN;
			*more = 0;
			break;
		}
		len += r;
		end = stop ? updateend(buf, len) : 0;
		rest = end && end < len;
		used = twrite(buf, end ? end : len, 0);
		got += MAX(used, 1);
		len -= used;
		/* the beginning of a character waits for its end */
		if (len > 0)
			memmove(buf, buf + used, len);
		boundstring();
		boundlinks();
		if (histrowsmax && term.histn > histrowsmax)
			thistdrop(term.histn - histrowsmax);
		if (end)
			break; /* a whole picture: time to show it */
		/* a few bytes can ask for a lot of work (CSI 65535 b): then
		 * less is taken at a time, so that this never takes long */
		now = ms();
		if (now - before > 4)
			piece = MAX(piece / 4, 64);
		else if (now - before < 1)
			piece = MIN(piece * 2, BUFSIZ);
		before = now;
		if (now - start > most)
			break;
	}
	/* the program the terminal was made for: when it is in the foreground
	 * again, others are gone (tgone). The keeper did not start it */
	if (got && pid <= 0)
		pid = tcgetsid(cmdfd);
	return got ? got : gone ? -1 : 0;
}

uint64_t
core_type(const char *s, size_t n)
{
	ttywrite(s, n, 1);
	return given + ttyq.len;
}

/*
 * Pasted text: what marks its end is taken out, as often as it appears, then
 * every control character but tabs and line ends, which become the return of
 * the Enter key. So it cannot go on as if it had been typed. What is no UTF-8
 * goes too: whole characters only, one after the other, never make a control
 * character that was not there. The marks are not put in as answers are: those
 * may be dropped when too many wait.
 */
uint64_t
core_paste(char *s, size_t n)
{
	static const char *const ends[] = { "\033[201~", "\302\233201~" };
	size_t i, o, k, len;
	int marked = xmodeset(MODE_BRCKTPASTE);
	uint32_t u;

	for (i = o = 0; i < n; i++) {
		s[o++] = s[i];
		for (k = 0; s[i] == '~' && k < LEN(ends); k++) {
			len = strlen(ends[k]);
			if (o >= len && !memcmp(s + o - len, ends[k], len))
				o -= len;
		}
	}
	for (n = o, i = o = 0; i < n; i += MAX(len, 1)) {
		if (!(len = utf8_rune((uchar *)s + i, n - i, &u)))
			continue;
		if (u == '\r' || u == '\n') {
			len += u == '\r' && i + 1 < n && s[i+1] == '\n';
			s[o++] = '\r';
		} else if (u == '\t' || (u >= ' ' && !BETWEEN(u, 0x7f, 0x9f))) {
			memmove(s + o, s + i, len);
			o += len;
		}
	}
	if (marked)
		ttywriteraw("\033[200~", 6);
	ttywrite(s, o, 1);
	if (marked)
		ttywriteraw("\033[201~", 6);
	return given + ttyq.len;
}

uint64_t
core_given(void)
{
	return given;
}

size_t
core_waiting(void)
{
	return ttyq.len;
}

void
core_flush(void)
{
	size_t len = ttyq.len;

	ttyflush();
	given += len - ttyq.len;
}

void
core_focus(int in)
{
	if (!xmodeset(MODE_FOCUS))
		return;
	tleftmodes();
	if (xmodeset(MODE_FOCUS))
		ttywrite(in ? "\033[I" : "\033[O", 3, 0);
}

/* ---- pictures ---- */

void
core_eachpicture(int hidden, int (*fn)(void *arg, int x, int y, Glyph *g), void *arg)
{
	int s, x, y;
	Line *scr;

	for (s = 0; s <= hidden; s++) {
		scr = s ? term.alt : term.line;
		for (y = 0; y < term.row; y++) {
			for (x = 0; x < term.col; x++) {
				if (scr[y][x].mode & ATTR_IMAGE && fn(arg, x, y, &scr[y][x]) && !s)
					term.dirty[y] |= 1;
			}
		}
	}
}

void
core_place(uint32_t number, uint32_t inner, int cols, int rows, int stay, Glyph *under)
{
	tcreateimgplaceholder(number, inner, cols, rows, stay, under);
}

void
core_cell(int *cw, int *ch)
{
	*cw = MAX(term.pixw / term.col, 1);
	*ch = MAX(term.pixh / term.row, 1);
}

void
core_cursor(int *x, int *y)
{
	*x = term.c.x;
	*y = term.c.y;
}

/* ---- the terminal ---- */

void
core_resize(int cols, int rows, int cw, int ch)
{
	if (cols != term.col || rows != term.row) {
		frame_resizing();
		tresize(cols, rows);
		frame_resized();
	}
	ttyresize(cols * cw, rows * ch);
}

void
core_size(int *cols, int *rows)
{
	*cols = term.col;
	*rows = term.row;
}

void
core_look(void)
{
	tleftmodes();
	gr_newlook();
}

int
core_sync(double *wait)
{
	struct timespec now;

	if (!term.sync)
		return 0;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return tsyncwait(&now, wait);
}

void
core_rows(uint32_t *epoch, uint32_t *oldest, uint32_t *end)
{
	gr_newlook();
	*epoch = term.epoch;
	*oldest = term.gone - term.histn;
	*end = term.gone + term.row;
}

void
core_prepare(void)
{
	/* a search needs to know lower case, and the numbers in messages have
	 * points, whatever the parent's locale is */
	if (!setlocale(LC_CTYPE, "C.UTF-8") && !setlocale(LC_CTYPE, "en_US.UTF-8"))
		setlocale(LC_CTYPE, "");
	setlocale(LC_NUMERIC, "C");
}

void
core_start(const struct keeper_options *o)
{
	uint32_t seed[2];

	ttyuse(o->master);
	iofd = -1; /* what a program sends to a printer goes nowhere */
	allowwindowops = o->clipboard;
	histbytesmax = o->histbytes;
	histrowsmax = o->histrows;
	gr_limit(o->picturebytes);
	xloadcols();
	tnew(o->cols, o->rows);
	selinit();
	term.pixw = o->cols * 9;
	term.pixh = o->rows * 18;
	/* what clients may keep from a keeper that died must not be taken for
	 * something of this one: its numbers begin somewhere else */
	if (getrandom(seed, sizeof(seed), GRND_NONBLOCK) == sizeof(seed)) {
		term.epoch = seed[0] % INT32_MAX + 1;
		gr_seed(seed[1]);
	}
}

#include "frame.c"

int
core_resume(Shadow *s, uint32_t epoch, Place top)
{
	if (epoch != term.epoch || (!s->keeps && term.gone - top.row > (uint32_t)term.histn))
		return 0;
	workspace();
	newscreen(s); /* what frame_make begins with when it knows nothing */
	s->known = 1;
	shadow_back(s, top, NULL);
	s->epoch = epoch;
	s->top = s->pushed.row;
	return 1;
}

void
core_follow(Place *p)
{
	tfollow(p, 1);
}

uint32_t
core_epoch(void)
{
	return term.epoch;
}
