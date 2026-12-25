/*
 * Frames and pictures from a keeper that lies, for the part of ut-attach that
 * reads them (view.c): built with the sanitizers. Whatever comes, the terminal
 * must get nothing but what view.c writes itself, so everything it wrote is
 * read again here. And a frame that is good must not be refused, and for one
 * that changes nothing nothing is written.
 *
 *   fuzz-view [SECONDS [SEED]]
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../proto.h"
#include "../view.h"

#define LEN(a) (sizeof(a) / sizeof(a)[0])
#define PICK(a) (a)[pick(LEN(a))]

static uint64_t rnd;
static unsigned long frames, refused, asked;
static unsigned long seed;
static uint32_t wants[600];
static int nwants;

static unsigned
pick(unsigned n)
{
	rnd ^= rnd << 13;
	rnd ^= rnd >> 7;
	rnd ^= rnd << 17;
	return (rnd * 0x2545F4914F6CDD1Dull >> 33) % n;
}

static void
wrong(const char *what, const Buf *b, size_t at)
{
	size_t i;

	fprintf(stderr, "fuzz-view: seed %lu, frame %lu: %s at %zu of %zu:", seed, frames, what, at, b->n);
	for (i = at > 40 ? at - 40 : 0; i < b->n && i < at + 40; i++)
		fprintf(stderr, b->p[i] > ' ' && b->p[i] < 0x7f ? "%c" : "\\x%02x", b->p[i]);
	fprintf(stderr, "\n");
	abort();
}

/* ---- what view.c wrote ---- */

static size_t
digits(const Buf *b, size_t at, const char *others)
{
	while (at < b->n && b->p[at] && strchr(others, b->p[at]))
		at++;
	return at;
}

static void
check(const Buf *b)
{
	static const char number[] = "0123456789";
	size_t at = 0, from, len;
	uint32_t u;
	int final;

	while (at < b->n) {
		from = at;
		if (b->p[at] == '\n' || b->p[at] == '\r') {
			at++;
			continue;
		}
		if (b->p[at] != '\033') {
			if (!(len = utf8_rune(b->p + at, b->n - at, &u)) || u < ' ' || (u >= 0x7f && u < 0xa0))
				wrong("a control character, or no UTF-8", b, at);
			at += len;
			continue;
		}
		if (++at >= b->n)
			wrong("a lonely ESC", b, from);
		switch (b->p[at++]) {
		case '=':
		case '>':
		case '7':
		case '8':
			break;
		case '[':
			at = digits(b, at, "0123456789;:?= ");
			final = at < b->n ? b->p[at++] : 0;
			if (!final || !strchr("ABGHJKSThlmnqrtu", final))
				wrong("an unknown sequence", b, from);
			/* it asks nothing else */
			len = at - from;
			if (final == 'n' && !(len == 4 && !memcmp(b->p + from, "\033[6n", 4)) &&
			    !(len == 5 && !memcmp(b->p + from, "\033[?6n", 5)))
				wrong("an unknown question", b, from);
			if (final == 't' && !(len == 5 && !memcmp(b->p + from, "\033[18t", 5)))
				wrong("an unknown question", b, from);
			break;
		case ']':
			if (b->n - at > 3 && !memcmp(b->p + at, "8;;", 3)) {
				for (at += 3; at < b->n && b->p[at] != '\033'; at++) {
					if (b->p[at] < ' ' || b->p[at] == 0x7f)
						wrong("a control character in an address", b, at);
				}
			} else {
				if ((at = digits(b, at, number)) == from + 2 || !memcmp(b->p + from, "\033]0;", 4))
					wrong("an unknown OSC", b, from);
				at = digits(b, at, ";#0123456789abcdef");
			}
			goto end;
		case '_':
			if (at >= b->n || b->p[at] != 'G')
				wrong("an unknown APC", b, from);
			at = digits(b, at, "GabcdefghijklmnopqrstuvwxyzABCDEFHIJKLMNOPQRSTUVWXYZ0123456789+/=,;");
		end:
			if (b->n - at < 2 || memcmp(b->p + at, "\033\\", 2))
				wrong("a string without its end", b, from);
			at += 2;
			break;
		default:
			wrong("an unknown escape", b, from);
		}
	}
}

/* ---- frames ---- */

static void
runes(Buf *b, int n)
{
	static const uint32_t some[] = { 'a', ' ', '~', 0xe9, 0x301, 0x4e2d, 0x1f468, 0x200d, 0xfe0f, 0x1f1fa, 0x10eeee, 0x305, 0x30d, 0x0600, 0x10fffd };
	unsigned char *p;

	while (n-- > 0) {
		p = buf_more(b, 4);
		b->n -= 4 - utf8_put(pick(3) ? PICK(some) : ' ' + pick(95), p);
	}
}

/* what a cell has that shows a piece of a picture */
static void
piece(Buf *b, uint32_t number, int row, int col)
{
	static const uint32_t marks[] = { 0x305, 0x30d, 0x30e, 0x310, 0x312, 0x33d, 0x33e, 0x33f };
	uint32_t text[] = { 0x10eeee, marks[row % LEN(marks)], marks[col % LEN(marks)], marks[0] };
	size_t i;

	buf_printf(b, "\033[0;38;2;%d;%d;%dm", number >> 16 & 255, number >> 8 & 255, number & 255);
	for (i = 0; i < LEN(text); i++)
		b->n -= 4 - utf8_put(text[i], buf_more(b, 4));
	buf_printf(b, "\033[0m");
}

/* Something that is on the list, so that only its numbers can be wrong. */
static void
sequence(Buf *b, int cols, int rows)
{
	static const int modes[] = { 1, 9, 1000, 1002, 1003, 1006, 1004, 25, 1049, 2004 };
	static const char *const looks[] = { "1", "2", "3", "4", "4:2", "4:3", "7", "9", "31", "97", "44", "38;5;200", "48;5;0", "38;2;1;2;3", "48;2;255;255;255",
		"58;5;9", "58;2;1;2;3", "8" };
	int i, a = 1 + pick(rows), n = 1 + pick(5);

	switch (pick(17)) {
	case 0: case 1: case 2: case 3:
		runes(b, 1 + pick(12));
		break;
	case 4: case 5: case 6:
		buf_printf(b, "\033[%d;%dH", a, 1 + pick(cols));
		break;
	case 7:
		buf_printf(b, "\033[%d;1H\n", rows);
		break;
	case 8:
		buf_printf(b, "\033[0");
		for (i = pick(5); i > 0; i--)
			buf_printf(b, ";%s", PICK(looks));
		buf_printf(b, "m");
		break;
	case 9:
		buf_printf(b, "\033[%dX", 1 + pick(cols));
		break;
	case 10:
		buf_printf(b, "\033[K");
		break;
	case 11:
		if (a < rows)
			buf_printf(b, "\033[%d;%dr\033[%d%c\033[r", a, a + 1 + pick(rows - a), n, pick(2) ? 'S' : 'T');
		else
			buf_printf(b, "\033[%d%c", n, pick(2) ? 'S' : 'T');
		break;
	case 12:
		buf_printf(b, "\033[?%d%c", PICK(modes), pick(2) ? 'h' : 'l');
		break;
	case 13:
		if (pick(2))
			buf_printf(b, pick(2) ? "\033=" : "\033>");
		else
			buf_printf(b, pick(2) ? "\033[=%u;1u" : "\033[%u q", pick(8));
		break;
	case 14:
		buf_printf(b, "\033]8;;http://a/%u\033\\", pick(3000));
		runes(b, 1 + pick(4));
		buf_printf(b, "\033]8;;\033\\");
		break;
	case 15:
		if (pick(2))
			buf_printf(b, "\033]%s;#%06x\033\\", (const char *const[]){ "10", "11", "12", "4;7", "4;255" }[pick(5)], pick(1 << 24));
		else
			buf_printf(b, "\033]%s\033\\", (const char *const[]){ "104", "110", "111", "112" }[pick(4)]);
		break;
	default:
		piece(b, 1 + pick(pick(4) ? 5 : 2000), pick(8), pick(8));
	}
}

static void
spoil(Buf *b)
{
	static const char *const bad[] = { "\033]52;c;aGk=\033\\", "\033]0;t\033\\", "\033]8;;a\033b\033\\", "\033[31m", "\033[5n", "\033c", "\r", "\t", "\x07", "\xc2\x9b""5n",
		"\033P$q\033\\", "\033_Ga=T;\033\\", "\033[?47h", "\033[99999;99999H", "\033[0;38;2;1m", "\033]", "\033[", "\xff", "\033[2;1r", "\033[0;99999999999m" };
	size_t at = pick(b->n + 1);
	const char *s = PICK(bad);

	if (pick(2) && b->n) {
		b->p[pick(b->n)] = pick(256);
	} else if (pick(2)) {
		b->n = at; /* cut */
	} else {
		buf_more(b, strlen(s));
		memmove(b->p + at + strlen(s), b->p + at, b->n - strlen(s) - at);
		memcpy(b->p + at, s, strlen(s));
	}
}

static void
want(uint32_t number)
{
	asked++;
	if (nwants < (int)LEN(wants))
		wants[nwants++] = number;
}

/* A good PICTURE, or one that lies. */
static void
picture(Buf *b, uint32_t number)
{
	size_t n = pick(3) ? pick(300) : pick(20000), i;
	unsigned char *p = buf_more(b, 24 + n);

	put32(p, number);
	for (i = 4; i < 24 + n; i++)
		p[i] = pick(256);
	p[20] = pick(20) ? pick(3) : pick(256);
	p[21] = pick(20) ? pick(2) : pick(256);
	if (!pick(10))
		b->n = pick(b->n);
}

/* What can be said against a frame that nobody spoiled: only what the
 * sequences do together. Those that are simply good are made here. */
static void
goodframe(Buf *b, int cols, int rows)
{
	int i, x, n;

	for (i = pick(8); i > 0; i--) {
		x = pick(cols);
		buf_printf(b, "\033[%d;%dH\033[0;1;38;5;%um", 1 + pick(rows), x + 1, pick(256));
		if (!pick(20)) { /* an address of 4096 bytes at most, each may be %XX */
			buf_printf(b, "\033]8;;");
			for (n = pick(4097); n > 0; n--)
				buf_printf(b, "%%%02X", 0x80 + pick(128));
			buf_printf(b, "\033\\a link\033]8;;\033\\");
			x = x + 6 < cols ? x + 6 : cols - 1;
		}
		for (; x < cols - 1 && pick(8); x++)
			buf_printf(b, "%c", ' ' + pick(95));
		buf_printf(b, "\033[0m");
		if (!pick(4))
			buf_printf(b, "\033[K");
	}
	buf_printf(b, "\033[%d;%dH", 1 + pick(rows), 1 + pick(cols));
}

/* What ut-attach does with the window and the scrollback, in any order and with any numbers: a terminal may answer whatever
 * it likes, and so may a keeper. */
static void
window(Buf *out, int cols)
{
	static const char *const notes[] = { "", "no answer for 3 s, trying again", "\033]52;c;aGk=\033\\ \x07", "\xc3\xa9\xe4\xb8\xad\xe4\xb8\xad", "\xff\xfe" };
	Up up = { pick(60), pick(3) ? 0 : pick(3000) };

	switch (pick(12)) {
	case 0:
		view_note(pick(3) ? PICK(notes) : NULL, out);
		break;
	case 1:
		view_moved(1 + pick(50), (int)pick(3) - 1, &up);
		break;
	case 2:
		view_lift(pick(50), out);
		break;
	case 3:
		view_skip(up);
		break;
	case 4:
		view_back(out);
		break;
	case 5:
		view_skip(up);
		view_unskip(pick(60));
		break;
	case 6:
		view_strays(1 + pick(cols));
		break;
	case 7:
		view_ask(pick(3));
		break;
	case 8:
		view_restores(pick(2));
		break;
	case 9:
		view_folds(1 + pick(150));
		view_climbed();
		view_edges();
		view_unknown();
		view_has();
		view_asked();
		break;
	default:
		/* as it goes when a window gets another size */
		view_size(1 + pick(150), 1 + pick(50));
		view_moved(1 + pick(50), (int)pick(3) - 1, &up);
		if (pick(2)) {
			view_skip(up);
			view_lift(view_unskip(pick(20)), out);
			view_repaint(0, out);
		}
	}
}

int
main(int argc, char **argv)
{
	double seconds = argc > 1 ? atof(argv[1]) : 10;
	static Buf in, out;
	struct timespec a, b;
	int cols = 80, rows = 24, i, r, good, whole, reset = 1;
	Frame f;

	clock_gettime(CLOCK_MONOTONIC, &a);
	seed = argc > 2 ? strtoul(argv[2], NULL, 10) : (unsigned long)a.tv_nsec;
	rnd = seed * 0x9E3779B97F4A7C15ull | 1;
	view_pictures(want);
	view_size(80, 24);
	for (;; frames++) {
		if (frames % 64 == 0) {
			clock_gettime(CLOCK_MONOTONIC, &b);
			if (b.tv_sec - a.tv_sec + (b.tv_nsec - a.tv_nsec) / 1e9 > seconds)
				break;
		}
		in.n = out.n = 0;
		/* a smaller or larger terminal, one that another program was at */
		if (!pick(200)) {
			view_size(1 + pick(150), 1 + pick(50));
			view_repaint(0, &out);
		} else if (!pick(200)) {
			view_repaint(1, &out);
		} else if (!pick(2000)) {
			view_leave(&out);
			reset = 1;
		} else if (!pick(20)) {
			window(&out, cols);
		}
		if (!pick(100)) {
			cols = 1 + pick(pick(10) ? 120 : 1000);
			rows = 1 + pick(pick(10) ? 40 : 250);
			reset = 1;
		}
		if ((good = !pick(4))) {
			goodframe(&in, cols, rows);
		} else {
			for (i = pick(60); i > 0; i--)
				sequence(&in, cols, rows);
			if (pick(2))
				buf_printf(&in, "\033[r\033[0m");
			if (!pick(3))
				spoil(&in);
		}
		if (!pick(50)) {
			reset = 1;
			view_joins = pick(2);
		}
		f = (Frame){ .cols = cols, .rows = rows, .reset = reset, .cut = !pick(20), .show = pick(20) != 0, .push = pick(4) != 0,
			.told = !pick(10), .early = pick(10) ? 0 : pick(rows + 9), .same = pick(10) ? -1 : (int)pick(rows + 9) };
		r = view_frame(in.p, in.n, &f, &out);
		refused += r < 0;
		if (r < 0 && good && reset)
			wrong("a good frame was refused", &in, 0);
		/* (what is refused ends the connection, the next one begins anew) */
		reset = r < 0;
		while (nwants > 0) {
			in.n = 0;
			picture(&in, wants[--nwants]);
			view_picture(in.p, in.n, &out);
			nwants = nwants > 20 && !pick(3) ? 0 : nwants; /* some never come */
		}
		check(&out);
		out.n = 0;
		whole = f.show && !f.cut;
		f = (Frame){ .cols = cols, .rows = rows, .show = 1, .push = 1, .same = -1 };
		if (!r && whole && (view_frame(in.p, 0, &f, &out) || out.n))
			wrong("nothing had changed", &out, 0);
	}
	printf("fuzz-view: seed %lu: %lu frames, %lu of them refused, %lu pictures asked for\n", seed, frames, refused, asked);
	return 0;
}
