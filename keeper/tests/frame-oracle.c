/*
 * Whatever a program writes, a second terminal that is given only the frames
 * shows the same: cells (character, looks, link), rows that go on, cursor,
 * modes, colours, and with push its scrollback. Random streams of escape
 * sequences, frames at random points (so what was between them is never
 * seen), random sizes, both screens.
 *
 * frame-oracle [streams] [first seed] [dump]
 *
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
static int dump;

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
		for (i = 0; i + 3 <= n; i++) {
			if (!memcmp(s->text + i, "\xef\xb8\x8f", 3)) {
				memmove(s->text + i, s->text + i + 3, n - i - 3);
				n -= 3;
				memset(s->text + n, 0, 3);
			}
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

/* Row a of the session and b of the client look the same. */
static void
rowsame(const char *when, const char *what, int y, const Glyph *a, const Glyph *b)
{
	static Seen sa, sb;
	int x, cols = term.col;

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
marksame(const char *when, const char *what, int y, const Glyph *a, const Glyph *b)
{
	if (!(a[term.col-1].mode & ATTR_WRAP) != !(b[term.col-1].mode & ATTR_WRAP)) {
		showrow("session", a, term.col);
		showrow("client", b, term.col);
		fail("%s: %s %d goes on: %d, client %d", when, what, y,
		     a[term.col-1].mode & ATTR_WRAP, b[term.col-1].mode & ATTR_WRAP);
	}
}

/* What the frame just made has to have added to the client's scrollback. */
static void
hold(const FrameInfo *fi, int push)
{
	uint32_t since, n, r;

	if (fi->full)
		nheld = 0, nothingheld = 1;
	if (!push || fi->alt)
		return;
	since = nothingheld ? term.gone : term.gone - pushed;
	n = MIN(since, MIN(push, term.histn));
	if (nheld + n + 1 > capheld)
		held = xrealloc(held, (capheld = 2 * (nheld + n + 1)) * sizeof(*held));
	if (since > n)
		held[nheld].row = 0, held[nheld++].left = since - n;
	for (r = term.gone - n; r != term.gone; r++)
		held[nheld].row = r, held[nheld++].left = 0;
	pushed = term.gone;
	nothingheld = 0;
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
	for (y = 0; y < term.row; y++)
		rowsame(when, "row", y, term.line[y], cl_row(y));
	for (y = 0; y + 1 < term.row; y++)
		marksame(when, "row", y, term.line[y], cl_row(y));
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
			marksame(when, "scrollback", y, HLINE(y), b);
	}
}

/* ---- for frame-xterm.mjs ---- */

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

	printf("[%d,[", (l[term.col-1].mode & ATTR_WRAP) != 0);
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

	printf("{\"seed\":%d,\"frame\":%d,\"push\":%d,\"full\":%d,\"alt\":%d,\"cols\":%d,\"rows\":%d,"
	       "\"x\":%d,\"y\":%d,\"mode\":%u,\"kbd\":%d,\"shape\":%d,\"hex\":\"",
	       seed, nframe, push, fi->full, fi->alt, fi->cols, fi->rows, term.c.x, term.c.y,
	       front.mode, tkbdflags(), front.cursorshape);
	for (i = 0; i < out.n; i++)
		printf("%02x", out.p[i]);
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

int
main(int argc, char **argv)
{
	int streams = argc > 1 ? atoi(argv[1]) : 1000, first = argc > 2 ? atoi(argv[2]) : 1;
	int seed, i, k, n, len, steps, push, nframe, ended;
	unsigned long long frames = 0, bytes = 0, fed = 0;
	static char buf[1 << 16];
	const char *p;
	Shadow *s;
	FrameInfo fi;

	if (!setlocale(LC_CTYPE, "C.UTF-8")) {
		fprintf(stderr, "no UTF-8 locale\n");
		return 1;
	}
	if ((cmdfd = open("/dev/null", O_RDWR)) < 0)
		return 1;
	selinit();
	dump = argc > 3 && !strcmp(argv[3], "dump");
	for (seed = first; seed < first + streams; seed++) {
		rs = 88172645463325252ULL ^ (seed * 0x9e3779b97f4a7c15ULL);
		for (i = 0; i < 8; i++)
			rnd();
		tnew(2 + pick(seed % 3 ? 120 : 12), 1 + pick(seed % 5 ? 40 : 6));
		term.histgen = (seed - first) << 12; /* (hline knows rows of the terminal before by it) */
		frontreset();
		push = seed % 2 ? 0 : 1 + pick(60);
		s = shadow_new();
		nframe = 0;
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
			if (pick(3) && !ended)
				continue;
			out.n = 0;
			k = frame_make(s, push, &out, &fi);
			nframe++;
			if (fi.cols != term.col || fi.rows != term.row || fi.alt != (IS_SET(MODE_ALTSCREEN) != 0))
				fail("seed %d frame %d: its header", seed, nframe);
			if (!k && out.n)
				fail("seed %d frame %d: text, but nothing differs", seed, nframe);
			if (fi.epoch != term.epoch || fi.top != term.gone)
				fail("seed %d frame %d: numbers in its header", seed, nframe);
			hold(&fi, push);
			frames++;
			bytes += out.n;
			if (dump) {
				dumpframe(seed, nframe, push, &fi);
				continue;
			}
			if (k && fi.full)
				cl_new(fi.cols, fi.rows);
			if ((n = cl_write((char *)out.p, out.n)) != (int)out.n)
				fail("seed %d frame %d: ends in the middle of a character", seed, nframe);
			if (getenv("SHOW"))
				fprintf(stderr, "frame %d: %dx%d gone %u histn %d epoch %u alt %d full %d, held %d, client %d\n", nframe,
				        term.col, term.row, term.gone, term.histn, term.epoch, fi.alt, fi.full, nheld, cl_histn());
			compare(seed, nframe, push, &fi, ended);
		}
		shadow_free(s);
	}
	buf_free(&out);
	if (!dump) printf("frame-oracle: %d streams, %llu frames, %llu bytes of output, %llu of frames\n",
	       streams, frames, fed, bytes);
	return 0;
}
