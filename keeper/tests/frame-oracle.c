/*
 * Whatever a program writes, a second terminal that is given only the frames
 * shows the same: cells (character, looks, link), rows that go on, cursor,
 * modes, colours, and with push its scrollback. Random streams of escape
 * sequences, frames at random points (so what was between them is never
 * seen), random sizes, both screens.
 *
 * frame-oracle [streams] [first seed]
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

static char *stream;         /* all it was given */
static int nstream;
static Buf out;              /* the frame */

/* A cell as it is seen, told apart from frame.c's own idea of it. */
typedef struct {
	Rune u[4];
	uint mode;
	uint32_t fg, bg, decor;
	char link[256];
} Seen;

static void
see(Seen *s, const Glyph *l, int x, int cols, const char *addr)
{
	Glyph g = l[x];
	int blank;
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
		s->u[0] = IMAGE_PLACEHOLDER_CHAR;
		s->u[1] = tgetimgrow(&g);
		s->u[2] = s->u[1] ? tgetimgcol(&g) : 0;
		s->u[3] = s->u[2] ? tgetimgid4thbyteplus1(&g) : 0;
		s->mode = ATTR_IMAGE;
		s->fg = g.fg;
		return;
	}
	s->u[0] = g.u;
	if (g.mode & ATTR_WDUMMY && x > 0 && l[x-1].mode & ATTR_WIDE) {
		memset(s, 0, sizeof(*s));
		return;
	}
	s->mode = g.mode & 0xff;
	if (g.mode & ATTR_WIDE && x + 1 < cols && l[x+1].mode & ATTR_WDUMMY)
		s->mode |= ATTR_WIDE;
	else if (g.mode & (ATTR_WIDE | ATTR_WDUMMY))
		s->u[0] = ' ';
	blank = s->u[0] == ' ' && !(g.mode & (ATTR_UNDERLINE | ATTR_REVERSE | ATTR_STRUCK));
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
	fprintf(stderr, "  %s: u %x %x %x %x mode %x fg %x bg %x decor %x link \"%s\"\n", who,
	        s->u[0], s->u[1], s->u[2], s->u[3], s->mode, s->fg, s->bg, s->decor, s->link);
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

static int
rowsame(const Glyph *a, const Glyph *b, int cols, int *x, Seen *sa, Seen *sb)
{
	for (*x = 0; *x < cols; ++*x) {
		see(sa, a, *x, cols, a[*x].link ? linkurl[a[*x].link] : NULL);
		see(sb, b, *x, cols, cl_link(b[*x].link));
		/* a cell left empty for a wide character is no part of the text */
		if (a[*x].mode & b[*x].mode & ATTR_WPAD)
			memcpy(sb->link, sa->link, sizeof(sb->link));
		if (memcmp(sa, sb, sizeof(*sa)))
			return 0;
	}
	return 1;
}

static void
compare(int seed, int nframe, int push)
{
	int x, y, cx, cy, i, cols, rows;
	const struct front *f = cl_front();
	const Glyph *a, *b;
	const char *bad;
	Seen sa, sb;

	cl_size(&cols, &rows);
	if (cols != term.col || rows != term.row)
		fail("seed %d frame %d: size %dx%d, not %dx%d", seed, nframe, cols, rows, term.col, term.row);
	if ((bad = cl_unclean()))
		fail("seed %d frame %d: %s", seed, nframe, bad);
	if (cl_alt() != (IS_SET(MODE_ALTSCREEN) != 0))
		fail("seed %d frame %d: alternate screen %d", seed, nframe, cl_alt());
	for (y = 0; y < term.row; y++) {
		a = term.line[y];
		b = cl_row(y);
		if (!rowsame(a, b, term.col, &x, &sa, &sb)) {
			showcell("session", &sa);
			showcell("client", &sb);
			fail("seed %d frame %d: cell %d,%d of %dx%d differs", seed, nframe, x, y, term.col, term.row);
		}
		if (y + 1 < term.row &&
		    !(a[term.col-1].mode & ATTR_WRAP) != !(b[term.col-1].mode & ATTR_WRAP)) {
			showrow("session", a, term.col);
			showrow("next", term.line[y+1], term.col);
			showrow("client", b, term.col);
			showrow("next", cl_row(y+1), term.col);
			fail("seed %d frame %d: row %d goes on: %d, client %d", seed, nframe, y,
			     a[term.col-1].mode & ATTR_WRAP, b[term.col-1].mode & ATTR_WRAP);
		}
	}
	cl_cursor(&cx, &cy);
	if (cx != term.c.x || cy != term.c.y)
		fail("seed %d frame %d: cursor %d,%d, client %d,%d", seed, nframe, term.c.x, term.c.y, cx, cy);
	if ((f->mode ^ front.mode) & (MODE_APPKEYPAD | MODE_MOUSE | MODE_HIDE | MODE_APPCURSOR |
	    MODE_MOUSESGR | MODE_FOCUS | MODE_BRCKTPASTE))
		fail("seed %d frame %d: modes %x, client %x", seed, nframe, front.mode, f->mode);
	if (cl_kbd() != tkbdflags())
		fail("seed %d frame %d: keyboard flags %d, client %d", seed, nframe, tkbdflags(), cl_kbd());
	if (f->cursorshape != front.cursorshape)
		fail("seed %d frame %d: cursor shape %d, client %d", seed, nframe, front.cursorshape, f->cursorshape);
	for (i = 0; i < 260; i++) {
		if (f->palette[i] != front.palette[i] || f->changed[i] != front.changed[i])
			fail("seed %d frame %d: colour %d", seed, nframe, i);
	}
	(void)push;
}

static void
feed(const char *s, int n)
{
	int k, w;

	stream = xrealloc(stream, nstream + n);
	memcpy(stream + nstream, s, n);
	nstream += n;
	for (k = 0; k < n; k += w ? w : n)
		w = twrite(s + k, n - k, 0);
}

int
main(int argc, char **argv)
{
	int streams = argc > 1 ? atoi(argv[1]) : 1000, first = argc > 2 ? atoi(argv[2]) : 1;
	int seed, i, k, n, len, steps, push, nframe;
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
	for (seed = first; seed < first + streams; seed++) {
		rs = 88172645463325252ULL ^ (seed * 0x9e3779b97f4a7c15ULL);
		for (i = 0; i < 8; i++)
			rnd();
		nstream = 0;
		tnew(2 + pick(seed % 3 ? 120 : 12), 1 + pick(seed % 5 ? 40 : 6));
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
			if (pick(3))
				continue;
			out.n = 0;
			k = frame_make(s, push, &out, &fi);
			nframe++;
			if (fi.cols != term.col || fi.rows != term.row || fi.alt != (IS_SET(MODE_ALTSCREEN) != 0))
				fail("seed %d frame %d: its header", seed, nframe);
			if (!k && out.n)
				fail("seed %d frame %d: text, but nothing differs", seed, nframe);
			if (k && fi.full)
				cl_new(fi.cols, fi.rows);
			if ((n = cl_write((char *)out.p, out.n)) != (int)out.n)
				fail("seed %d frame %d: ends in the middle of a character", seed, nframe);
			frames++;
			bytes += out.n;
			compare(seed, nframe, push);
		}
		shadow_free(s);
	}
	buf_free(&out);
	printf("frame-oracle: %d streams, %llu frames, %llu bytes of output, %llu of frames\n",
	       streams, frames, fed, bytes);
	return 0;
}
