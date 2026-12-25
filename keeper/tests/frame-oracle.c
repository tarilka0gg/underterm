/*
 * Whatever a program writes, a second terminal that is given only the frames
 * shows the same: cells (character, looks, link), rows that go on, cursor,
 * modes, colours, and with push its scrollback. Random streams of escape
 * sequences, frames at random points (so what was between them is never
 * seen), random sizes, both screens.
 *
 * frame-oracle [streams] [first seed] [dump|test|hostile] [recording ...]
 *
 * With recordings of real programs (bench/recordings) those are the streams;
 * "hostile" changes bytes in them here and there, and the size.
 * With "dump" it writes for each frame what a terminal has to show after it,
 * a line of JSON each, for the test with xterm.js (frame-xterm.mjs).
 */
#include <locale.h>
#include "../../term.c"
#include "../../rowcolumn_diacritics_helpers.c"
#include "frame-front.h"
#include "../frame.c"
#include "frame-client.h"

static unsigned long long rs;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)(rs >> 11); }
static unsigned pick(unsigned n) { return rnd() % n; }

static const char *pieces[] = {
	"\r\n", "\n", "\r", "\t", "\b", "\177", "\033[A", "\033[2B", "\033[5C", "\033[3D", "\033[H", "\033[10;70H",
	"\033[K", "\033[1K", "\033[2J", "\033[L", "\033[M", "\033[3P", "\033[2@", "\033[4X", "\033[1;31m", "\033[0m",
	"\033[7m", "\033[38;5;208m", "\033[4h", "\033[4l", "\033[?6h", "\033[?6l", "\033[5;15r", "\033[r", "\033[?7l",
	"\033[?7h", "\033(0", "\033(B", "\016", "\017", "\0337", "\0338", "\033]0;title\007", "\033[?1049h", "\033[?1049l",
	"\xc3\xa9", "\xe6\x97\xa5\xe6\x9c\xac", "\xcc\x81", "\033D", "\033M", "\033E", "\033[S", "\033[T", "\033[20G",
	"\033[1@", "\xe2\x94\x80",
};
static const char *others[] = {
	"\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd1\x96\xd1\x82", "\xe6\xbc\xa2\xe5\xad\x97" "a", "\xc4\x85\xc4\x99 x", "\xef\xbd\xb1",
	"\xe2\x9d\xa4\xef\xb8\x8f", "\xf0\x9f\x98\x80", "\xe2\x80\x8d", "\xe2\x80\x8b", "\xcc\x85", "\xcc\x8d", "\xf4\x8e\xbb\xae",
	"\xee\xba\xae", "\xc2\x85", "\xc2\x9b", "\xc2\xa0", "\xc0\x80", "\xc1\xbf", "\xe0\x80\x80", "\xe0\xa0\x80", "\xed\xa0\x80", "\xef\xbf\xbf",
	"\xd0", "\xe6\x97", "\x80", "\xff", "\xf8", "\xe6" "a", "\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88",
};
/* what only the frames have to do with: modes, colours, links, pictures */
static const char *more[] = {
	"\033[?1h", "\033[?1l", "\033[?9h", "\033[?1000h", "\033[?1000l", "\033[?1002h", "\033[?1003h", "\033[?1003l",
	"\033[?1006h", "\033[?1006l", "\033[?1004h", "\033[?1004l", "\033[?25l", "\033[?25h", "\033[?2004h", "\033[?2004l",
	"\033=", "\033>", "\033[>1u", "\033[<u", "\033[=5;1u", "\033[3 q", "\033[0 q", "\033[6 q", "\033[!p",
	"\033]4;3;#123456\007", "\033]4;200;#abcdef\007", "\033]104;3\007", "\033]104\007", "\033]10;#111111\007",
	"\033]11;#222222\007", "\033]12;#333333\007", "\033]110\007", "\033]111\007", "\033]112\007",
	"\033]8;;http://a.b/c\007", "\033]8;;http://a.b/d;e?f=g\007", "\033]8;;\007", "\033]8;;x\xc2\x9b" "31m y\001\007",
	"\033[1;3;4;5;9m", "\033[2;8m", "\033[4:3;58;5;9m", "\033[4:5;58:2::1:2:3m", "\033[24m", "\033[38;2;1;2;3;48;2;4;5;6m",
	"\033[48;5;17m", "\033[44m", "\033[49m", "\033[101;97m", "\033[39m", "\033[59m", "\033[27m",
	"\033[38;5;42m\xf4\x8e\xbb\xae\xcc\x85\xcc\x85\xf4\x8e\xbb\xae\xcc\x85\xcc\x8d\033[39m",
	"\033[38;2;1;2;3m\xf4\x8e\xbb\xae\xcc\x8d\xcc\x85\xcc\x8d\xf4\x8e\xbb\xae\033[m",
	"\033[J", "\033[1J", "\033[2K", "\033[3S", "\033[2T", "\033[2L", "\033[3M", "\033[1;8r", "\033[2;9r\033[9;1H\n\n\n",
	"\033[?47h", "\033[?47l", "\033[20X", "\033[30b",
};

static Buf out;              /* the frame */
static int dump, hostile;
static unsigned long long frames, bytes, fed, cut;

/* What the client's own scrollback has to hold: rows by number, and in
 * between how many were left out. */
static struct { uint32_t row, left; } *held;
static int nheld, capheld, nothingheld;
static uint32_t pushed;

/* A cell as it is seen, told apart from frame.c's own idea of it. */
typedef struct {
	char text[CELLTEXT + 8];
	uint mode;
	uint32_t fg, bg, decor;
	char link[256];
} Seen;

typedef int Text(Rune, char *);

static void
see(Seen *s, const Glyph *l, int x, int cols, const char *addr, Text *text)
{
	Glyph g = l[x];
	int blank, n, i;
	char *o = s->link;

	memset(s, 0, sizeof(*s));
	s->bg = g.bg;
	for (; addr && *addr && o < s->link + sizeof(s->link) - 4; addr++) {
		if ((uchar)*addr > ' ' && (uchar)*addr < 0x7f)
			*o++ = *addr;
		else
			o += sprintf(o, "%%%02X", (uchar)*addr);
	}
	if (g.mode & ATTR_IMAGE) {
		i = tgetimgrow(&g);
		n = i ? tgetimgcol(&g) : 0;
		sprintf(s->text, "picture %d %d %d", i, n, n ? tgetimgid4thbyteplus1(&g) : 0);
		s->mode = ATTR_IMAGE;
		s->fg = g.fg;
		return;
	}
	if (g.mode & ATTR_WDUMMY && x > 0 && l[x-1].mode & ATTR_WIDE) {
		memset(s, 0, sizeof(*s));
		return;
	}
	n = text(g.u, s->text);
	s->mode = g.mode & 0xff;
	if (g.mode & ATTR_WIDE && x + 1 < cols && l[x+1].mode & ATTR_WDUMMY) {
		s->mode |= ATTR_WIDE;
		/* that it is wide says as much as U+FE0F */
		for (i = 0; i + 3 <= n; ) {
			if (memcmp(s->text + i, "\xef\xb8\x8f", 3)) {
				i++;
				continue;
			}
			memmove(s->text + i, s->text + i + 3, n - i - 3);
			n -= 3;
			memset(s->text + n, 0, 3);
		}
	} else if (g.mode & (ATTR_WIDE | ATTR_WDUMMY) || g.u < ' ' || g.u == 0x2028 || g.u == 0x2029) {
		memset(s->text, 0, sizeof(s->text));
		s->text[0] = ' ';
	}
	blank = !strcmp(s->text, " ") && !(g.mode & (ATTR_UNDERLINE | ATTR_REVERSE | ATTR_STRUCK));
	if (blank)
		s->mode = 0;
	else
		s->fg = g.fg;
	if (g.mode & ATTR_UNDERLINE) {
		s->decor = g.decor;
		if (!tgetdecorstyle(&g))
			s->decor |= 1 << 25;
	}
}

static void
showcell(const char *who, const Seen *s)
{
	fprintf(stderr, "  %s: \"%s\" mode %x fg %x bg %x decor %x link \"%s\"\n", who,
	        s->text, s->mode, s->fg, s->bg, s->decor, s->link);
}

static void
fail(const char *fmt, ...)
{
	va_list ap;
	FILE *f;

	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fprintf(stderr, "\n");
	if (getenv("KEEP") && (f = fopen(getenv("KEEP"), "w"))) {
		fwrite(out.p, 1, out.n, f);
		fclose(f);
	}
	exit(1);
}

static void
showrow(const char *who, const Glyph *l, int cols)
{
	int x;

	fprintf(stderr, "  %s:", who);
	for (x = 0; x < cols; x++)
		fprintf(stderr, " %x/%x", l[x].u, l[x].mode);
	fprintf(stderr, "\n");
}

/* The first cols cells of row a of the session and b of the client look the same. */
static void
cellssame(const char *when, const char *what, int y, const Glyph *a, const Glyph *b, int cols)
{
	static Seen sa, sb;
	int x;

	for (x = 0; x < cols; x++) {
		if (a[x].u < 0x7f && a[x].u == b[x].u && !memcmp(&a[x], &b[x], sizeof(*a)) && !a[x].link)
			continue;
		see(&sa, a, x, cols, a[x].link ? linkurl[a[x].link] : NULL, celltext);
		see(&sb, b, x, cols, cl_link(b[x].link), cl_text);
		/* a cell left empty for a wide character is no part of the text,
		 * and the core's scrollback has no links on blanks that end a row */
		if (a[x].mode & b[x].mode & ATTR_WPAD || (*what == 's' && !strcmp(sa.text, " ")))
			memcpy(sb.link, sa.link, sizeof(sb.link));
		if (memcmp(&sa, &sb, sizeof(sa))) {
			showcell("session", &sa);
			showcell("client", &sb);
			showrow("session", a, cols);
			showrow("client", b, cols);
			fail("%s: %s %d, cell %d of %d differs", when, what, y, x, cols);
		}
	}
}

static void
rowsame(const char *when, const char *what, int y, const Glyph *a, const Glyph *b)
{
	cellssame(when, what, y, a, b, term.col);
}

/* Whether row a goes on in the row next, and whether its last cell is a part of the line then. */
static void
marksame(const char *when, const char *what, int y, const Glyph *a, const Glyph *b, const Glyph *next)
{
	int ma = a[term.col-1].mode & (ATTR_WRAP | ATTR_WPAD), mb = b[term.col-1].mode & (ATTR_WRAP | ATTR_WPAD);

	/* (that it is not can only be shown with a character that is wide for everybody, and it means nothing alone) */
	if (!(ma & ATTR_WRAP))
		ma = 0;
	if (!(mb & ATTR_WRAP))
		mb = 0;
	if (term.col < 2 || (ma & ATTR_WPAD && !(mb & ATTR_WPAD) &&
	    (!(next[0].mode & ATTR_WIDE) || (widthbits(cellbase(next[0].u)) & 3) != 2)))
		ma &= ~ATTR_WPAD, mb &= ~ATTR_WPAD;
	if (ma != mb) {
		showrow("session", a, term.col);
		showrow("client", b, term.col);
		showrow("the next", next, term.col);
		fail("%s: %s %d goes on: %x, client %x", when, what, y, ma, mb);
	}
}

/* What the frame just made has to have added to the client's scrollback: the
 * rows before fi->top. One that ended early has only some of them, or none. */
static void
hold(const FrameInfo *fi, int push)
{
	uint32_t since, n, r, was;

	if (fi->full)
		nheld = 0, nothingheld = 1;
	since = nothingheld ? term.gone : term.gone - pushed;
	n = MIN(since, MIN(push, term.histn));
	was = nothingheld ? 0 : pushed;
	if (!push || fi->alt || (fi->more && fi->top == was)) {
		if (fi->top != (push ? was : term.gone))
			fail("a frame says %u rows are above, not %u", fi->top, push ? was : term.gone);
		return;
	}
	if (fi->more ? fi->top - (term.gone - n) > MIN(n, 1000) : fi->top != term.gone)
		fail("a frame says %u rows are above: %u of %u wanted", fi->top, n, term.gone);
	if (nheld + n + 1 > capheld)
		held = xrealloc(held, (capheld = 2 * (nheld + n + 1)) * sizeof(*held));
	if (since > n)
		held[nheld].row = 0, held[nheld++].left = since - n;
	for (r = term.gone - n; r != fi->top; r++)
		held[nheld].row = r, held[nheld++].left = 0;
	pushed = fi->top;
	nothingheld = 0;
}

/*
 * Frames consist of what design.md, section 4, lists and of nothing else.
 */
static const uchar *
number(const uchar *p, int *n)
{
	*n = -1;
	if (*p == '0' && isdigit(p[1]))
		return p;
	for (; isdigit(*p) && *n < 100000; p++)
		*n = MAX(*n, 0) * 10 + *p - '0';
	return p;
}

static const uchar *
onecolour(const uchar *p, int *ok)
{
	int i, n;

	/* p is behind 38, 48, 58 */
	*ok = 0;
	if (!strncmp((char *)p, ";5;", 3)) {
		p = number(p + 3, &n);
		*ok = BETWEEN(n, 0, 255);
	} else if (!strncmp((char *)p, ";2", 2)) {
		for (p += 2, i = 0; i < 3; i++) {
			if (*p != ';')
				return p;
			p = number(p + 1, &n);
			if (!BETWEEN(n, 0, 255))
				return p;
		}
		*ok = 1;
	}
	return p;
}

/* p is behind CSI 0. In the order of the list, each at most once. */
static int
looksok(const uchar *p)
{
	int n, ok, last = 0, at;

	while (*p == ';') {
		p = number(p + 1, &n);
		if (n == 38 || n == 48 || n == 58) {
			p = onecolour(p, &ok);
			if (!ok)
				return 0;
			at = n;
		} else if (BETWEEN(n, 30, 37) || BETWEEN(n, 90, 97)) {
			at = 38;
		} else if (BETWEEN(n, 40, 47) || BETWEEN(n, 100, 107)) {
			at = 48;
		} else if (BETWEEN(n, 1, 9) && n != 6) {
			at = n;
			if (n == 4 && *p == ':') {
				if (!BETWEEN(p[1], '2', '5'))
					return 0;
				p += 2;
			}
		} else {
			return 0;
		}
		if (at <= last)
			return 0;
		last = at;
	}
	return *p == 'm';
}

/* Returns NULL or what is wrong at *at. (There is a 0 behind the last byte.) */
static const char *
notallowed(const uchar *p, size_t n, size_t *at)
{
	static const int modes[] = { 1, 9, 1000, 1002, 1003, 1006, 1004, 25, 1049, 2004 };
	const uchar *begin = p, *end = p + n, *q;
	int a, b, i, region = 0; /* 1: set, 2: and used */
	Rune u;

	for (; p < end; *at = p - begin) {
		*at = p - begin;
		if (*p != '\033') {
			if (region)
				return "something else while there is a scroll region";
			if (*p == '\n') {
				p++;
				continue;
			}
			i = utf8decode((char *)p, &u, end - p);
			if (!i || (u == UTF_INVALID && memcmp(p, "\xef\xbf\xbd", 3)))
				return "not UTF-8";
			if (u < ' ' || BETWEEN(u, 0x7f, 0x9f) || u == 0x2028 || u == 0x2029)
				return "a control character";
			p += i;
			continue;
		}
		p++;
		if (*p == '=' || *p == '>') {
			p++;
			continue;
		}
		if (*p == ']') {
			for (q = ++p; q < end && *q != '\033'; q++) {
				if (!BETWEEN(*q, 0x20, 0x7e))
					return "a string with something else in it";
			}
			if (q + 1 >= end || q[1] != '\\')
				return "a string without an end";
			if (!strncmp((char *)p, "8;;", 3)) {
				;
			} else if (*p == '4' && p[1] == ';') {
				p = number(p + 2, &a);
				if (!BETWEEN(a, 0, 255) || *p++ != ';')
					return "OSC 4";
				goto rgb;
			} else if (!strncmp((char *)p, "10;", 3) || !strncmp((char *)p, "11;", 3) ||
			           !strncmp((char *)p, "12;", 3)) {
				p += 3;
rgb:
				for (i = 1; i < 7 && isxdigit(p[i]); i++)
					;
				if (*p != '#' || p + 7 != q)
					return "a colour";
			} else {
				p = number(p, &a);
				if (p != q || (a != 104 && !BETWEEN(a, 110, 112)))
					return "an OSC";
			}
			p = q + 2;
			continue;
		}
		if (*p++ != '[')
			return "an escape sequence";
		if (*p == '?') {
			p = number(p + 1, &a);
			for (i = 0; i < (int)LEN(modes) && modes[i] != a; i++)
				;
			if (i == (int)LEN(modes) || (*p != 'h' && *p != 'l'))
				return "a mode";
			p++;
			continue;
		}
		if (*p == '=') {
			p = number(p + 1, &a);
			if (a < 0 || strncmp((char *)p, ";1u", 3))
				return "the keyboard's flags";
			p += 3;
			continue;
		}
		if (*p == '0' && (p[1] == ';' || p[1] == 'm')) {
			if (!looksok(p + 1))
				return "looks";
			while (*p++ != 'm')
				;
			continue;
		}
		if (*p == 'K') {
			p++;
			continue;
		}
		if (*p == 'r') {
			if (region != 2)
				return "a scroll region taken off that was not used";
			region = 0;
			p++;
			continue;
		}
		p = number(p, &a);
		if (*p == ';') {
			p = number(p + 1, &b);
			if (*p == 'H' && a > 0 && a <= term.row && b > 0 && b <= term.col && !region) {
				p++;
			} else if (*p == 'r' && a > 0 && a < b && b <= term.row && !region) {
				region = 1;
				p++;
			} else {
				return "a CSI with two numbers";
			}
		} else if (*p == 'X' && a > 0 && a <= term.col && !region) {
			p++;
		} else if ((*p == 'S' || *p == 'T') && a > 0 && a < term.row && region != 2) {
			region *= 2;
			p++;
		} else if (*p == ' ' && p[1] == 'q' && a >= 0) {
			p += 2;
		} else {
			return "a CSI";
		}
	}
	return region ? "a scroll region is left" : NULL;
}

static void
compare(int seed, int nframe, int push, const FrameInfo *fi, int all)
{
	int x, y, cx, cy, i, k, cols, rows;
	const struct front *f = cl_front();
	const char *bad;
	char when[64], s[64], text[CELLTEXT + 1];
	const Glyph *b;

	snprintf(when, sizeof(when), "seed %d frame %d (%dx%d, push %d)", seed, nframe, term.col, term.row, push);
	cl_size(&cols, &rows);
	if (cols != term.col || rows != term.row)
		fail("%s: size %dx%d", when, cols, rows);
	if ((bad = cl_unclean()))
		fail("%s: %s", when, bad);
	if (cl_alt() != (IS_SET(MODE_ALTSCREEN) != 0))
		fail("%s: alternate screen %d", when, cl_alt());
	/* (one that was cut has not come so far) */
	for (y = 0; y < term.row && !fi->more; y++)
		rowsame(when, "row", y, term.line[y], cl_row(y));
	for (y = 0; y + 1 < term.row && !fi->more; y++)
		marksame(when, "row", y, term.line[y], cl_row(y), term.line[y+1]);
	cl_cursor(&cx, &cy);
	if (cx != term.c.x || cy != term.c.y)
		fail("%s: cursor %d,%d, client %d,%d", when, term.c.x, term.c.y, cx, cy);
	if ((f->mode ^ front.mode) & (MODE_APPKEYPAD | MODE_MOUSE | MODE_HIDE | MODE_APPCURSOR |
	    MODE_MOUSESGR | MODE_FOCUS | MODE_BRCKTPASTE))
		fail("%s: modes %x, client %x", when, front.mode, f->mode);
	if (cl_kbd() != tkbdflags())
		fail("%s: keyboard flags %d, client %d", when, tkbdflags(), cl_kbd());
	if (f->cursorshape != front.cursorshape)
		fail("%s: cursor shape %d, client %d", when, front.cursorshape, f->cursorshape);
	for (i = 0; i < 260; i++) {
		int from = !(front.mode & MODE_REVERSE) ? i : i == 258 ? 259 : i == 259 ? 258 : i;

		if (i != 257 && f->palette[i] != front.palette[from])
			fail("%s: colour %d is %06x, client %06x", when, i, front.palette[from], f->palette[i]);
	}
	if (!push)
		return;
	if (cl_histn() != MIN(nheld, HISTSIZE))
		fail("%s: %d rows in the client's scrollback, not %d", when, cl_histn(), nheld);
	for (k = 1; k <= MIN(nheld, all ? HISTSIZE : 100); k++) {
		i = nheld - k;
		b = cl_row(-k);
		if (held[i].left) {
			snprintf(s, sizeof(s), "%u row%s not shown here", held[i].left, held[i].left == 1 ? "" : "s");
			for (x = 4; x < term.col && s[x-4]; x++) {
				text[cl_text(b[x].u, text)] = 0;
				if (text[0] != s[x-4] || text[1])
					fail("%s: rows left out: \"%s\" at %d, not \"%s\"", when, text, x, s);
			}
			continue;
		}
		if (term.gone - held[i].row > term.histn)
			continue; /* the session has it no more */
		y = -(int)(term.gone - held[i].row);
		if (IS_SET(MODE_ALTSCREEN) && k == 1)
			continue; /* (whether it goes on is on the other screen) */
		rowsame(when, "scrollback", y, HLINE(y), b);
		if (k > 1 ? !held[i+1].left : fi->alt == 0)
			marksame(when, "scrollback", y, HLINE(y), b, y + 1 < 0 ? HLINE(y + 1) : term.line[0]);
	}
}

/* ---- rows and searches ---- */

/* Row number y (a second way to say it: from the top of all there is). */
static const Glyph *
therow(uint32_t y)
{
	int i = (int)(y - (term.gone - term.histn));

	return i < term.histn ? HLINE(i - term.histn) :
		(IS_SET(MODE_ALTSCREEN) ? term.alt : term.line)[i - term.histn];
}

/* The rows as text, shown on another terminal, are the rows. */
static void
rowscheck(int seed)
{
	static Buf b;
	uint32_t oldest = term.gone - term.histn, end = term.gone + term.row, first, count, y, last;
	const uchar *p, *q;
	const char *bad;
	char when[64];
	size_t at;

	snprintf(when, sizeof(when), "seed %d, rows of %d columns", seed, term.col);
	b.n = 0;
	if (frame_rows(term.epoch + 1, oldest, 1, &b) != -1 || b.n)
		fail("%s: rows of another epoch", when);
	first = oldest + pick(term.histn + term.row);
	count = 1 + pick(300);
	if (!pick(4))
		first -= pick(20); /* some that are not there */
	if (frame_rows(term.epoch, first, count, &b))
		fail("%s: none", when);
	buf_add(&b, "", 1);
	cl_new(term.col, 2);
	last = MIN((int)(end - first), (int)count) + first;
	for (y = (int)(first - oldest) < 0 ? oldest : first, p = b.p; (int)(last - y) > 0; y++, p = q + 1) {
		const Glyph *l = therow(y);

		q = p + strcspn((char *)p, "\n\v");
		if (!*q)
			fail("%s: row %u is not there", when, y);
		if (*q != (l[term.col-1].mode & ATTR_WRAP ? '\v' : '\n'))
			fail("%s: row %u goes on: %d", when, y, *q);
		if ((bad = notallowed(p, q - p, &at)))
			fail("%s: row %u at %zu: %s", when, y, at, bad);
		cl_write("\033[H\033[2J", 7);
		cl_write((char *)p, q - p);
		if ((bad = cl_unclean()))
			fail("%s: row %u: %s", when, y, bad);
		/* (a last cell that a wide character did not fit in is not sent) */
		cellssame(when, "scrollback", y, l, cl_row(0), term.col -
		          ((l[term.col-1].mode & (ATTR_WRAP | ATTR_WPAD)) == (ATTR_WRAP | ATTR_WPAD)));
	}
	if (p != b.p + b.n - 1)
		fail("%s: %zu bytes too much", when, b.p + b.n - 1 - p);
}

/* A search done the simple way: every line as one text, from its end on. */
static void
findcheck(int seed)
{
	static struct { Rune u; uint32_t row; int col, wide; } *t;
	static Hit hits[500], want[500];
	static int cap;
	int n = 0, i, k, x, len, a, matchcase = pick(2), found, nwant = 0;
	uint32_t y, end = term.gone + term.row, total, all = 0;
	Rune w[16], u;
	char text[16 * 4 + 1], *o = text;
	const Glyph *l;

	/* all there is, 0 where a line ends */
	for (y = term.gone - term.histn; y != end; y++) {
		if (n + term.col + 1 > cap)
			t = xrealloc(t, (cap = 2 * (n + term.col + 1)) * sizeof(*t));
		l = therow(y);
		for (x = 0; x < term.col; x++) {
			if (l[x].mode & (ATTR_WDUMMY | ATTR_WPAD))
				continue;
			u = l[x].mode & ATTR_IMAGE ? ' ' : cellbase(l[x].u);
			t[n].u = u;
			t[n].row = y;
			t[n].col = x;
			t[n++].wide = (l[x].mode & ATTR_WIDE) != 0;
		}
		if (!(l[term.col-1].mode & ATTR_WRAP)) {
			while (n > 0 && t[n-1].u == ' ')
				n--;
			t[n++].u = 0;
		}
	}
	/* something of it, large or small */
	len = 1 + pick(pick(2) ? 3 : 15);
	for (a = pick(n), i = 0; i < len && a + i < n && t[a+i].u; i++) {
		w[i] = t[a+i].u;
		if (!matchcase && pick(2))
			w[i] = pick(2) ? towupper(w[i]) : towlower(w[i]);
		o += utf8encode(w[i], o);
	}
	if (!(len = i))
		return;
	for (a = n - len; a >= 0; a--) {
		for (i = 0; i < len && (matchcase ? t[a+i].u == w[i] : towlower(t[a+i].u) == towlower(w[i])) && t[a+i].u; i++)
			;
		if (i < len)
			continue;
		if (nwant < (int)LEN(want)) {
			k = a + len - 1;
			want[nwant++] = (Hit){ .row = t[a].row, .col = t[a].col,
				.cells = (t[k].row - t[a].row) * term.col + t[k].col + 1 + t[k].wide - t[a].col };
		}
		all++;
		a -= len - 1;
	}
	i = 1 + pick(LEN(hits));
	if (pick(2)) {
		found = frame_find(text, o - text, matchcase, hits, i, &total);
	} else {
		/* in pieces */
		const Hit *h;
		Find *f = find_new(text, o - text, matchcase, i);

		while (!find_go(f, 1 + pick(2000)))
			;
		found = find_hits(f, &h, &total);
		memcpy(hits, h, found * sizeof(*h));
		find_free(f);
	}
	if (total != all || found != MIN(nwant, i))
		fail("seed %d: \"%.*s\" found %d of %u times, not %u", seed, (int)(o - text), text, found, total, all);
	for (i = 0; i < found; i++) {
		if (hits[i].row != want[i].row || hits[i].col != want[i].col || hits[i].cells != want[i].cells)
			fail("seed %d: \"%.*s\" number %d: row %u col %d cells %d, not row %u col %d cells %d", seed,
			     (int)(o - text), text, i, hits[i].row, hits[i].col, hits[i].cells,
			     want[i].row, want[i].col, want[i].cells);
	}
}

/* ---- for frame-xterm.mjs ---- */

#define YES(flag) (front.mode & (flag) ? "true" : "false")

static void
putjson(const char *s)
{
	putchar('"');
	for (; *s; s++) {
		if (*s == '"' || *s == '\\' || (uchar)*s < ' ')
			printf("\\u%04x", *s);
		else
			putchar(*s);
	}
	putchar('"');
}

static void
dumprow(const Glyph *l)
{
	static Seen s;
	int x;

	/* 1: goes on in the next row; 2: with its last cell left empty */
	x = l[term.col-1].mode;
	printf("[%d,[", !(x & ATTR_WRAP) ? 0 : x & ATTR_WPAD ? 2 : 1);
	for (x = 0; x < term.col; x++) {
		see(&s, l, x, term.col, l[x].link ? linkurl[l[x].link] : NULL, celltext);
		if (x)
			putchar(',');
		if (l[x].mode & l[term.col-1].mode & ATTR_WPAD)
			s.link[0] = 0;
		printf("[");
		putjson(s.text);
		printf(",%u,%u,%u,%u,", s.mode, s.fg, s.bg, s.decor);
		putjson(s.link);
		putchar(']');
	}
	printf("]]");
}

static void
dumpframe(int seed, int nframe, int push, const FrameInfo *fi)
{
	size_t i;
	int y, k;

	printf("{\"seed\":%d,\"frame\":%d,\"push\":%d,\"full\":%d,\"more\":%d,\"alt\":%d,\"cols\":%d,\"rows\":%d,"
	       "\"x\":%d,\"y\":%d,\"kbd\":%d,\"shape\":%d,\"modes\":{\"appcursor\":%s,\"appkeypad\":%s,"
	       "\"paste\":%s,\"focus\":%s,\"mouse\":\"%s\",\"sgr\":%s,\"hidden\":%s},\"hex\":\"",
	       seed, nframe, push, fi->full, fi->more, fi->alt, fi->cols, fi->rows, term.c.x, term.c.y,
	       tkbdflags(), front.cursorshape, YES(MODE_APPCURSOR), YES(MODE_APPKEYPAD), YES(MODE_BRCKTPASTE),
	       YES(MODE_FOCUS), front.mode & MODE_MOUSEX10 ? "x10" : front.mode & MODE_MOUSEBTN ? "vt200" :
	       front.mode & MODE_MOUSEMOTION ? "drag" : front.mode & MODE_MOUSEMANY ? "any" : "none",
	       YES(MODE_MOUSESGR), YES(MODE_HIDE));
	for (i = 0; i < out.n; i++)
		printf("%02x", out.p[i]);
	printf("\",\"colours\":\"");
	for (y = 0; y < 260; y++) {
		if (front.mode & MODE_REVERSE && y >= 258)
			printf("%d=%06x ", y, front.palette[517 - y]);
		else if (front.changed[y] && y != 257)
			printf("%d=%06x ", y, front.palette[y]);
	}
	printf("\",\"screen\":[");
	for (y = 0; y < term.row; y++) {
		if (y)
			putchar(',');
		dumprow(term.line[y]);
	}
	printf("],\"held\":%d,\"scrollback\":[", push ? nheld : 0);
	/* the newest few, the newest first */
	for (k = 1; push && k <= MIN(nheld, 50); k++) {
		if (k > 1)
			putchar(',');
		if (held[nheld-k].left)
			printf("%u", held[nheld-k].left);
		else if (term.gone - held[nheld-k].row > term.histn)
			printf("0");
		else
			dumprow(HLINE(-(int)(term.gone - held[nheld-k].row)));
	}
	printf("]}\n");
}

static void
feed(const char *s, int n)
{
	int k, w;

	for (k = 0; k < n; k += w ? w : n)
		w = twrite(s + k, n - k, 0);
}

/* One frame, and all that is checked of it. nframe counts in this session. */
static void
oneframe(Shadow *s, int seed, int *nframe, int push, int ended)
{
	const char *bad;
	FrameInfo fi;
	size_t at;
	int k, n, cuts = 0;

again:
	out.n = 0;
	k = frame_make(s, push, &out, &fi);
	++*nframe;
	if (fi.cols != term.col || fi.rows != term.row || fi.alt != (IS_SET(MODE_ALTSCREEN) != 0))
		fail("seed %d frame %d: its header", seed, *nframe);
	if (fi.epoch != term.epoch)
		fail("seed %d frame %d: the epoch in its header", seed, *nframe);
	if (!k && out.n)
		fail("seed %d frame %d: text, but nothing differs", seed, *nframe);
	buf_add(&out, "", 1);
	out.n--;
	if ((bad = notallowed(out.p, out.n, &at)))
		fail("seed %d frame %d: at %zu of %zu: %s", seed, *nframe, at, out.n, bad);
	hold(&fi, push);
	frames++;
	cut += fi.more;
	bytes += out.n;
	if (dump) {
		dumpframe(seed, *nframe, push, &fi);
		goto shown;
	}
	if (k && fi.full)
		cl_new(fi.cols, fi.rows);
	if ((n = cl_write((char *)out.p, out.n)) != (int)out.n)
		fail("seed %d frame %d: ends in the middle of a character", seed, *nframe);
	if (getenv("SHOW"))
		fprintf(stderr, "frame %d: %dx%d gone %u histn %d epoch %u alt %d full %d, held %d, client %d\n",
		        *nframe, term.col, term.row, term.gone, term.histn, term.epoch, fi.alt, fi.full, nheld, cl_histn());
	compare(seed, *nframe, push, &fi, ended && !fi.more);
shown:
	/* the rest at once, or some time later */
	if (fi.more && (ended || pick(2))) {
		if (++cuts > 3 * term.row + term.histn + 10)
			fail("seed %d frame %d: it is never done", seed, *nframe);
		goto again;
	}
}

/* A new session. (tnew is not made to be called twice: hline would take rows
 * of the one before for its own, were it not for histgen.) */
static void
begin(int cols, int rows)
{
	unsigned gen = term.histgen;

	tnew(cols, rows);
	term.histgen = gen + 1;
	frontreset();
}

/* Output made up from pieces, and a size that changes. */
static void
random_(int seed)
{
	static char buf[1 << 16];
	int i, k, n, len, steps, push, nframe = 0, ended;
	const char *p;
	Shadow *s;

	rs = 88172645463325252ULL ^ (seed * 0x9e3779b97f4a7c15ULL);
	for (i = 0; i < 8; i++)
		rnd();
	begin(2 + pick(seed % 3 ? 120 : 12), 1 + pick(seed % 5 ? 40 : 6));
	if (seed % 16 / 2 == 3) /* (rows are counted anew once in four billion) */
		term.gone = UINT32_MAX - 1 - pick(300);
	framemost = seed % 4 > 1 ? 0 : 1 + pick(3000);
	push = seed % 2 ? 0 : 1 + pick(60);
	s = shadow_new();
	steps = 20 + pick(60);
	for (i = 0; i < steps; i++) {
		/* some output */
		for (len = 0, n = 1 + pick(pick(8) ? 6 : 200); n > 0 && len < 60000; n--) {
			k = pick(100);
			if (k < 25) {
				for (k = 1 + pick(pick(3) ? 12 : 120); k > 0; k--)
					buf[len++] = 0x20 + pick(pick(4) ? 95 : 1);
				continue;
			}
			p = k < 60 ? pieces[pick(LEN(pieces))] : k < 80 ? others[pick(LEN(others))] :
			    k < 95 ? more[pick(LEN(more))] : "\r\n";
			memcpy(buf + len, p, strlen(p));
			len += strlen(p);
		}
		feed(buf, len);
		fed += len;
		if (!pick(12))
			tresize(2 + pick(120), 1 + pick(40));
		ended = i + 1 == steps;
		if (!pick(3) || ended)
			oneframe(s, seed, &nframe, push, ended);
	}
	for (i = 0; i < 5 && !dump; i++) {
		rowscheck(seed);
		findcheck(seed);
	}
	shadow_free(s);
}

/* A recording of a real program (bench/recordings), cut anywhere. */
static void
recording(const char *name, int seed)
{
	static const char other[] = "0123456789;:?=>[]()\033\033\033 mHfABCDGdJKLMPX@STZbghlnrsuqEM78c\r\n\t\b\016\017";
	static char buf[1 << 20];
	int cols, rows, kind, i, k, nframe = 0, push;
	Shadow *s = shadow_new();
	FILE *f = fopen(name, "rb");
	unsigned long long before = bytes;
	uint64_t us, sofar = 0;
	uint32_t n;

	if (!f || fscanf(f, "utrec 1 %d %d", &cols, &rows) != 2 || fgetc(f) != '\n')
		fail("%s: no recording", name);
	rs = 88172645463325252ULL ^ (seed * 0x9e3779b97f4a7c15ULL);
	for (i = 0; i < 8; i++)
		rnd();
	push = seed % 2 ? 0 : 1 + pick(200);
	framemost = seed % 4 > 1 ? 0 : 1 + pick(60000);
	if (hostile)
		hostile = 1 << (2 + pick(12));
	begin(cols, rows);
	while ((kind = fgetc(f)) != EOF && fread(&us, 8, 1, f) && fread(&n, 4, 1, f)) {
		if (n > sizeof(buf) || fread(buf, 1, n, f) != n)
			fail("%s: ends too early", name);
		if (kind != 'o')
			continue;
		fed += n;
		sofar += n;
		for (i = 0; hostile && i < (int)n; i++) {
			if (!pick(hostile))
				buf[i] = pick(4) ? other[pick(sizeof(other) - 1)] : pick(256);
		}
		if (hostile && sofar > 400000)
			break;
		if (hostile && !pick(200))
			tresize(1 + pick(200), 1 + pick(60));
		/* (a long one gets fewer frames) */
		for (i = 0; i < (int)n; i += k) {
			k = pick(2) ? (int)n - i : 1 + pick(n - i);
			feed(buf + i, k);
			if (!pick(sofar > 1000000 ? 200 : 3))
				oneframe(s, seed, &nframe, push, 0);
		}
	}
	fclose(f);
	oneframe(s, seed, &nframe, push, !dump);
	for (i = 0; i < 5 && !dump; i++) {
		rowscheck(seed);
		findcheck(seed);
	}
	shadow_free(s);
	if (!dump)
		printf("%s: %d frames, %llu bytes, push %d: ok\n", name, nframe, bytes - before, push);
}

/*
 * A history that is too large for one frame: rows for a client's own
 * scrollback are left out, the oldest first, and it is said how many.
 * kind 0: each cell in a colour of its own; 1: long links; 2: clusters
 */
static void
toolarge(int kind)
{
	char s[8192], link[3000];
	int x, y, n, shown;
	unsigned left;
	FrameInfo fi;
	Shadow *sh = shadow_new();

	begin(172, 43);
	memset(link, 'a', sizeof(link));
	for (y = 0; y < HISTSIZE + 43; y++) {
		for (x = n = 0; x < 160; x++) {
			if (!kind)
				n += sprintf(s + n, "\033[38;2;%d;%d;200m\342\226\200", x + 90, y % 156 + 100);
			else if (kind == 1 && x % 40 == 0)
				n += sprintf(s + n, "\033]8;;http://%.*s/%d/%d\033\\x\033]8;;\033\\", 1500, link, x, y);
			else if (kind == 2)
				n += sprintf(s + n, "e\314\201\314\202\314\203\314\204\314\205\314\206\314\207\314\210");
		}
		n += sprintf(s + n, "\r\n");
		feed(s, n);
	}
	out.n = 0;
	frame_make(sh, INT_MAX, &out, &fi);
	if (out.n > (4 << 20) + 43 * 30000 || out.n < 3 << 20)
		fail("a large history (%d): a frame of %zu bytes", kind, out.n);
	cl_new(172, 43);
	if (cl_write((char *)out.p, out.n) != (int)out.n)
		fail("a large history (%d): not taken", kind);
	shown = cl_histn();
	for (x = 0; x < 40; x++) /* the first row: ··· n rows not shown here ··· */
		s[x] = cl_row(-shown)[x].u;
	s[x] = 0;
	if (sscanf(s + 4, "%u rows not shown here", &left) != 1 || left + shown - 1 != term.gone)
		fail("a large history (%d): %d rows, \"%s\", of %u", kind, shown, s + 4, term.gone);
	for (y = 1; y < shown; y++)
		rowsame("a large history", "scrollback", -y, HLINE(-y), cl_row(-y));
	printf("a large history (%s): %d of %u rows in %zu bytes\n", kind ? kind == 1 ? "links" : "clusters" : "colours",
	       shown - 1, term.gone, out.n);
	shadow_free(sh);
}

/* A client comes back that has the rows before top in its scrollback (as core_resume does it). */
static void
resume(Shadow *sh, uint32_t epoch, uint32_t top)
{
	if (epoch != term.epoch || term.gone - top > (uint32_t)term.histn) {
		shadow_forget(sh);
		return;
	}
	workspace();
	newscreen(sh);
	sh->known = 1;
	sh->first = 0;
	sh->pushed = (Place){ sh->top = top, 0 };
	sh->epoch = epoch;
}

/*
 * A long history comes in slices, so that nobody else waits: 1000 rows at
 * most and about so many bytes in each. One line without an end is a part of
 * it, there is no good place to cut that. comesback: every third frame is the
 * last one of a connection, and the next one says how far the client is.
 */
static void
slices(size_t most, int comesback)
{
	char when[40];
	int i, y, n, frames = 0, rows = 0, was;
	Shadow *sh = shadow_new();
	FrameInfo fi;

	begin(172, 43);
	for (i = 0; i < 3000; i++) {
		char s[200];

		n = sprintf(s, "%d %.*s\r\n", i, i % 150, "a row of a long history, and it is not always as long as the one before it, "
			"but sometimes it is quite long and then it takes many bytes to write it, so what");
		feed(s, n);
	}
	for (i = 0; i < 3000 * 172; i++)
		feed(&"0123456789 without an end "[i % 26], 1);
	feed("\r\nthe last\r\n", 12);
	framemost = most;
	do {
		out.n = 0;
		frame_make(sh, INT_MAX, &out, &fi);
		if (fi.full)
			cl_new(fi.cols, fi.rows), cl_write("", 0);
		if (cl_write((char *)out.p, out.n) != (int)out.n)
			fail("slices: not taken");
		was = rows;
		rows = cl_histn();
		snprintf(when, sizeof(when), "slices of %zu, frame %d", most, ++frames);
		/* (one that has no row for the scrollback wrote one of the screen) */
		if (rows - was > 1000 || (fi.more && rows <= was && out.n <= most) || out.n > most + 172 + 2000 ||
		    frames > (int)term.gone + term.row + 2)
			fail("%s: %d rows, %zu bytes", when, rows - was, out.n);
		if (fi.top != (uint32_t)rows || (!fi.more && rows != (int)term.gone))
			fail("%s: %u rows above the screen, %d in the scrollback, more %d", when, fi.top, rows, fi.more);
		if (comesback && frames % 3 == 0) {
			cl_write("\033[2J\033[H", 7);
			resume(sh, fi.epoch, fi.top);
		}
	} while (fi.more);
	for (y = -rows; y < term.row; y++) {
		const Glyph *l = HLINE(y);

		rowsame(when, "row", y, l, cl_row(y));
		if (y + 1 < term.row)
			marksame(when, "row", y, l, cl_row(y), HLINE(y + 1));
	}
	printf("a history of %d rows in %d slices of %zu bytes%s\n", rows, frames, most, comesback ? ", with new connections" : "");
	framemost = 0;
	shadow_free(sh);
}

/*
 * The connection breaks before anything is in the client's scrollback: it came
 * while a program had the whole screen (alt), or its first frame ended early.
 * When it has come back it hears all the same how many rows it does not get.
 */
static void
cameback(int alt, int lines)
{
	char when[64], s[64];
	Shadow *sh = shadow_new();
	int i, x, y, n;
	FrameInfo fi;

	begin(80, 24);
	for (i = 0; i < lines; i++)
		feed(s, sprintf(s, "row %d\r\n", i));
	if (alt)
		feed("\033[?1049h", 8);
	framemost = 1;
	for (i = 0; i < 2 || fi.more; i++) {
		out.n = 0;
		frame_make(sh, 500, &out, &fi);
		if (fi.full)
			cl_new(fi.cols, fi.rows);
		cl_write((char *)out.p, out.n);
		if (i)
			continue;
		cl_write("\033[?1049l\033[2J\033[H", 15);
		resume(sh, fi.epoch, fi.top);
		if (alt)
			feed("\033[?1049l", 8);
	}
	snprintf(when, sizeof(when), "came back, alt %d, %d lines", alt, lines);
	if (cl_histn() != 501)
		fail("%s: %d rows in the scrollback", when, cl_histn());
	n = sprintf(s, "... %u rows not shown here ...", term.gone - 500);
	for (x = 0; x < n; x++) {
		if (cl_row(-501)[x].u != (s[x] == '.' ? 0xb7 : (Rune)s[x]))
			fail("%s: it does not say \"%s\"", when, s);
	}
	for (y = -500; y < term.row; y++)
		rowsame(when, "row", y, HLINE(y), cl_row(y));
	framemost = 0;
	shadow_free(sh);
}

/* While everything changes all the time and frames end early, each row has its turn. */
static void
film(size_t most)
{
	Shadow *sh = shadow_new();
	int t, x, y, n, oldest = 0;
	FrameInfo fi;
	char s[64];

	begin(100, 40);
	framemost = most;
	for (t = 0; t < 1000; t++) {
		feed("\033[H", 3);
		for (y = 0; y < 40; y++) {
			n = sprintf(s, "\033[%dH", y + 1);
			feed(s, n);
			for (x = 0; x < 50; x++)
				feed(s, sprintf(s, "\033[38;5;%dm%02d", (x + y + t) % 256, t / (x < 5 ? 100 : 1) % 100));
		}
		out.n = 0;
		frame_make(sh, 0, &out, &fi);
		if (fi.full)
			cl_new(fi.cols, fi.rows);
		cl_write((char *)out.p, out.n);
		for (y = 0; y < 40 && t >= 100; y++) {
			const Glyph *l = cl_row(y);

			oldest = MAX(oldest, t - ((l[0].u - '0') * 1000 + (l[1].u - '0') * 100 + (l[98].u - '0') * 10 + l[99].u - '0'));
		}
	}
	printf("a film with frames of %zu bytes: no row is older than %d pictures\n", most, oldest);
	if (oldest > (int)(40 * 700 / most) + 2)
		fail("some rows of a film do not have their turn");
	framemost = 0;
	shadow_free(sh);
}

int
main(int argc, char **argv)
{
	int n = argc > 1 ? atoi(argv[1]) : 1000, first = argc > 2 ? atoi(argv[2]) : 1, i;

	if (!setlocale(LC_CTYPE, "C.UTF-8")) {
		fprintf(stderr, "no UTF-8 locale\n");
		return 1;
	}
	if ((cmdfd = open("/dev/null", O_RDWR)) < 0)
		return 1;
	iofd = -1; /* what is for a printer goes nowhere */
	selinit();
	dump = argc > 3 && !strcmp(argv[3], "dump");
	hostile = argc > 3 && !strcmp(argv[3], "hostile");
	for (i = 0; i < 3 && argc <= 3; i++)
		toolarge(i);
	if (argc <= 3) {
		slices(1, 0);
		slices(30000, 0);
		slices(10000000, 0);
		slices(20000, 1);
		for (i = 0; i < 4; i++)
			cameback(i & 1, i & 2 ? HISTSIZE + 2000 : 3000);
		film(5000);
		film(1);
	}
	for (i = 0; i < n; i++) {
		if (argc > 4)
			recording(argv[4 + i % (argc - 4)], first + i);
		else
			random_(first + i);
	}
	buf_free(&out);
	if (!dump)
		printf("frame-oracle: %d streams, %llu frames (%llu cut), %llu bytes of output, %llu of frames\n",
		       n, frames, cut, fed, bytes);
	return 0;
}
