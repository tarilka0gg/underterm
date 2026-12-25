/*
 * ut-attach: a session in the terminal this runs in.
 *
 *   ut-attach [options] [ID|NAME|PATH]
 *   ut-attach [options] --fd N        the connection is descriptor N already
 *
 * Ctrl-\ and then d leaves it, and it goes on; Ctrl-\ twice types one.
 *
 * What the terminal had on it goes into its scrollback, then its screen is
 * the session's (view.c), and rows that scroll off go into the scrollback
 * too. Only the keeper answers what a program asks a terminal: so whatever
 * this terminal answers (to our own questions at the start) stops here.
 *
 * It is two processes, so that the terminal gets its settings back whatever
 * happens: one works, the other waits for its end and puts right what a
 * crash left. If that one is killed, the worker gives up by itself.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "proto.h"
#include "view.h"
#include "where.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) < (b) ? (b) : (a))
#define LEN(a) (int)(sizeof(a) / sizeof(a)[0])

enum {
	LEAVEKEY = 034,          /* Ctrl-\ */
	READSIZE = 64 << 10,
	UNSUREFULL = 1 << 20,    /* so much typed that no frame has confirmed: no more is read */
	TTYFULL = 1 << 20,       /* so much not taken by the terminal: the same of the keeper */
	PASTEPIECE = 512 << 10,
	LOST = 255               /* the exit code when it was not the session that ended */
};
/* ms */
#define PROBETIME 1000          /* for the terminal's answers */
#define ESCTIME 25              /* after an ESC, for the rest of a key */
#define STRINGTIME 500          /* for the rest of an answer that came late */
#define LEAVETIME 2000          /* for the terminal to take the last bytes */

static struct {
	const char *path;        /* NULL: there is only the descriptor */
	int fd;
	int view, clipboard;
	int push;
	int pictures;            /* -1: find out */
	const char *name;
} opt = { .fd = -1, .push = 1000, .pictures = -1 };

static int tty = -1;
static struct termios saved;
static int cols, rows, cw, ch;

/* the way to the keeper */
static struct {
	int fd;
	int ready;               /* WELCOME came */
	Buf in, out;
	size_t off;
	int first;               /* the next frame is the first one in this connection */
	uint32_t ack;            /* a frame to be acknowledged when the terminal has taken it */
	int tries;
	double again;            /* when to try once more; 0: it is there */
} con = { .fd = -1 };
static char cid[33];
static Buf unsure;               /* INPUT and PASTE messages not known to have arrived */
static uint32_t serial;
static int writing = 1;          /* the session takes what is typed */
static struct {
	int known;
	uint32_t epoch, top;     /* the terminal's scrollback has the rows before this one (or says that they are missing) */
} have;
static char session[128];        /* its name or id */

/* the terminal */
static Buf ttyout;
static size_t ttyoff;
static Buf keys;                 /* read, and not understood yet */
static double keysat;
static Buf typed;                /* what of it is for the program */
static int pasting;
static Buf paste;
static int prefix;               /* Ctrl-\ was typed: what comes next decides */
static Buf held;

/* what the terminal says about itself */
static struct {
	int asking, done;
	double at;
	int row, col;            /* the cursor */
	int graphics, cells;     /* it knows pictures, and those of Unicode cells */
	int32_t colour[3];       /* 10, 11, 12; -1: not known */
} probe = { .colour = { -1, -1, -1 } };

static double
now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void
add(Buf *b, const void *p, size_t n)
{
	memcpy(buf_more(b, n), p, n);
}

static void
cut(Buf *b, size_t n)
{
	b->n -= n;
	memmove(b->p, b->p + n, b->n);
}

/* ---- the terminal's settings ---- */

static void
raw(void)
{
	struct termios t = saved;

	cfmakeraw(&t);
	t.c_cc[VMIN] = 1;
	t.c_cc[VTIME] = 0;
	tcsetattr(tty, TCSANOW, &t);
}

/* What the terminal has not taken for so long is lost. */
static void
flushtty(int wait)
{
	struct pollfd p = { tty, POLLOUT, 0 };
	double end = now() + wait;
	ssize_t r;

	while (ttyoff < ttyout.n) {
		r = write(tty, ttyout.p + ttyoff, ttyout.n - ttyoff);
		if (r > 0) {
			ttyoff += r;
		} else if (r < 0 && errno == EINTR) {
			continue;
		} else if (r < 0 && errno == EAGAIN) {
			if (now() >= end || !wait)
				return;
			poll(&p, 1, end - now() + 1);
		} else {
			break; /* the terminal is gone */
		}
	}
	ttyoff = ttyout.n = 0;
}

/* Text of others goes to a terminal only without what a terminal would obey. */
static void
saysafe(const char *s)
{
	const unsigned char *p = (const unsigned char *)s;
	size_t n = strlen(s), len;
	uint32_t u;

	for (; n > 0; p += len, n -= len) {
		if (!(len = utf8_rune(p, n, &u)))
			len = 1;
		else if (u >= ' ' && (u < 0x7f || u >= 0xa0))
			add(&ttyout, p, len);
	}
}

/* What the worker turned on besides what view.c knows of. */
#define ON "\033[>0u\033[22;2t\033[?1004h\033[?2004h"
#define OFF "\033[?2004l\033[?1004l\033[23;2t\033[<1u"

/* The end, in order. */
static void
leave(const char *what, const char *more, int code)
{
	/* the rest of a sequence that was cut off would be in the way */
	flushtty(LEAVETIME);
	ttyoff = ttyout.n = 0;
	view_leave(&ttyout);
	buf_printf(&ttyout, OFF);
	if (what) {
		buf_printf(&ttyout, "[");
		saysafe(what);
		buf_printf(&ttyout, "%s", more && *more ? " " : "");
		saysafe(more ? more : "");
		buf_printf(&ttyout, "]\r\n");
	}
	flushtty(LEAVETIME);
	/* (what the mouse reported in the meantime is not for the shell) */
	tcsetattr(tty, TCSAFLUSH, &saved);
	_exit(code);
}

/* ---- to the keeper ---- */

static void
tell(int kind, const void *p, size_t n)
{
	size_t at = msg_begin(&con.out, kind);

	if (n)
		add(&con.out, p, n);
	msg_end(&con.out, at);
}

/* Input: kept until a frame says that it arrived. */
static void
tellinput(int kind, const unsigned char *p, size_t n)
{
	unsigned char head[4];
	size_t at;

	if (!writing || !n)
		return;
	put32(head, ++serial);
	at = msg_begin(&unsure, kind);
	add(&unsure, head, 4);
	add(&unsure, p, n);
	msg_end(&unsure, at);
	if (con.ready)
		add(&con.out, unsure.p + at, unsure.n - at);
}

/* Everything up to this serial did. */
static void
arrived(uint32_t got)
{
	size_t done = 0;

	while (done < unsure.n && get32(unsure.p + done + 5) <= got)
		done += 4 + get32(unsure.p + done);
	if (done)
		cut(&unsure, done);
}

static void
sendtyped(void)
{
	tellinput(M_INPUT, typed.p, typed.n);
	typed.n = 0;
}

static void
sendpaste(void)
{
	size_t n = paste.n;

	/* not in the middle of a character */
	while (pasting && n > 0 && (paste.p[n-1] & 0xc0) == 0x80 && paste.n - n < 4)
		n--;
	if (pasting && n > 0 && paste.p[n-1] >= 0xc0)
		n--;
	tellinput(M_PASTE, paste.p, n);
	cut(&paste, n);
}

static void
say_hello(void)
{
	static const char *const names[] = { "fg", "bg", "cursor" };
	char host[64] = "", name[160];
	Buf b = { 0 };
	const char *comma = "";
	int i;

	gethostname(host, sizeof(host) - 1);
	snprintf(name, sizeof(name), "%s", opt.name ? opt.name : host);
	buf_printf(&b, "{\"v\":1,\"cid\":\"%s\",\"cols\":%d,\"rows\":%d,\"cw\":%d,\"ch\":%d,\"write\":%s,\"push\":%d,"
	           "\"pictures\":%s,\"name\":", cid, cols, rows, cw, ch, opt.view ? "false" : "true", opt.push,
	           opt.pictures ? "true" : "false");
	json_text(&b, name, strlen(name));
	if (have.known)
		buf_printf(&b, ",\"epoch\":%u,\"top\":%u", have.epoch, have.top);
	buf_printf(&b, ",\"theme\":{");
	for (i = 0; i < 3; i++) {
		if (probe.colour[i] < 0)
			continue;
		buf_printf(&b, "%s\"%s\":\"#%06x\"", comma, names[i], probe.colour[i]);
		comma = ",";
	}
	buf_printf(&b, "}}");
	tell(M_HELLO, b.p, b.n);
	free(b.p);
}

static void
sendout(void)
{
	ssize_t r;

	while (con.fd >= 0 && con.off < con.out.n) {
		r = send(con.fd, con.out.p + con.off, con.out.n - con.off, MSG_DONTWAIT | MSG_NOSIGNAL);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return; /* full, or gone: reading tells */
		con.off += r;
	}
	con.off = con.out.n = 0;
}

/* ---- from the keeper ---- */

typedef struct {
	int write, bell, status, signal;
	double got;
	char name[128], id[64], error[256], title[512];
	int titled;
	char *clip;
} News;

static void
newsmember(void *arg, const char *name, int kind, const char *text, double num)
{
	News *n = arg;

	if (kind == 'b' && !strcmp(name, "write")) {
		n->write = num;
	} else if (kind == 'n' && !strcmp(name, "got")) {
		n->got = num;
	} else if (kind == 'n' && !strcmp(name, "bell")) {
		n->bell = num > 0;
	} else if (kind == 'n' && !strcmp(name, "status") && num >= 0 && num < 256) {
		n->status = num;
	} else if (kind == 'n' && !strcmp(name, "signal") && num >= 0 && num < 128) {
		n->signal = num;
	} else if (kind == 's' && !strcmp(name, "name")) {
		snprintf(n->name, sizeof(n->name), "%s", text);
	} else if (kind == 's' && !strcmp(name, "id")) {
		snprintf(n->id, sizeof(n->id), "%s", text);
	} else if (kind == 's' && !strcmp(name, "error")) {
		snprintf(n->error, sizeof(n->error), "%s", text);
	} else if (kind == 's' && !strcmp(name, "title")) {
		snprintf(n->title, sizeof(n->title), "%s", text);
		n->titled = 1;
	} else if (kind == 's' && !strcmp(name, "clip")) {
		free(n->clip);
		n->clip = strdup(text);
	}
}

static void
welcome(const News *n)
{
	const char *here = getenv("UT_SESSION");
	unsigned char one = 1;

	if (here && n->id[0] && !strcmp(here, n->id))
		leave("this is the session itself", NULL, LOST);
	con.ready = con.first = 1;
	con.tries = 0;
	writing = n->write;
	snprintf(session, sizeof(session), "%s", n->name[0] ? n->name : n->id);
	if (n->got > 0 && n->got <= serial)
		arrived(n->got);
	if (writing) {
		tell(M_FOCUS, &one, 1);
		add(&con.out, unsure.p, unsure.n);
	} else {
		unsure.n = 0;
	}
}

static void
clipboard(const char *text)
{
	static const char digits[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	const unsigned char *p = (const unsigned char *)text;
	size_t n = strlen(text), i;
	uint32_t v;
	char o[4];

	buf_printf(&ttyout, "\033]52;c;");
	for (i = 0; i < n; i += 3) {
		v = p[i] << 16 | (i + 1 < n ? p[i+1] << 8 | p[i+2] : 0); /* (a 0 is at the end) */
		o[0] = digits[v >> 18];
		o[1] = digits[v >> 12 & 63];
		o[2] = i + 1 < n ? digits[v >> 6 & 63] : '=';
		o[3] = i + 2 < n ? digits[v & 63] : '=';
		add(&ttyout, o, 4);
	}
	buf_printf(&ttyout, "\033\\");
}

/* A frame: -1 when it is none. */
static int
frame(const unsigned char *p, size_t n)
{
	int w, h, reset, push;

	if (n < FRAMEHEAD)
		return -1;
	w = get16(p + 24);
	h = get16(p + 26);
	reset = !get32(p + 4);
	if (!w || !h || w > 4096 || h > 4096 || w * h > 1 << 20)
		return -1;
	/* the history comes with every frame made from nothing. Once is enough,
	 * but after a lost connection it is what the terminal has not got */
	push = !reset || !have.known || (con.first && have.epoch == get32(p + 16));
	if (view_frame(p + FRAMEHEAD, n - FRAMEHEAD, reset, w, h, opt.push && push, &ttyout))
		return -1;
	con.first = 0;
	if (!(p[28] & FRAME_ALT)) { /* (nothing goes into it meanwhile) */
		have.known = 1;
		have.epoch = get32(p + 16);
		have.top = get32(p + 20);
	}
	con.ack = get32(p);
	arrived(get32(p + 8));
	return 0;
}

static void
want(uint32_t number)
{
	unsigned char b[4];

	put32(b, number);
	tell(M_PICTURE, b, 4);
}

/* One message. -1: it is not as it should be. */
static int
message(int kind, const unsigned char *p, size_t n)
{
	News news = { .status = -1 };
	char why[64] = "ended";
	int r = 0;

	if (kind == K_FRAME)
		return frame(p, n);
	if (kind == K_PICTURE)
		return view_picture(p, n, &ttyout);
	if (kind == K_PONG || kind == K_ROWS || kind == K_FOUND)
		return 0;
	if (json_read(p, n, newsmember, &news)) {
		r = -1;
	} else if (kind == K_WELCOME) {
		welcome(&news);
	} else if (kind == K_EVENT) {
		if (news.titled) {
			buf_printf(&ttyout, "\033]2;");
			saysafe(news.title);
			buf_printf(&ttyout, "\033\\");
		}
		if (news.bell)
			buf_printf(&ttyout, "\a");
		if (news.clip && opt.clipboard)
			clipboard(news.clip);
	} else if (kind == K_END) {
		if (news.signal)
			snprintf(why, sizeof(why), "ended by signal %d", news.signal);
		else if (news.status > 0)
			snprintf(why, sizeof(why), "ended with status %d", news.status);
		leave(session[0] ? session : "the session", why, news.signal ? 128 + news.signal : MAX(news.status, 0));
	} else if (kind == K_ERROR) {
		leave(session[0] ? session : "the session", news.error, LOST);
	} else {
		r = -1;
	}
	free(news.clip);
	return r;
}

static void
disconnect(void)
{
	static const int waits[] = { 0, 250, 500, 1000, 2000 };

	close(con.fd);
	con.fd = -1;
	con.ready = con.ack = 0;
	con.in.n = con.out.n = con.off = 0;
	if (!opt.path || con.tries >= LEN(waits))
		leave("the connection is lost", session, LOST);
	con.again = now() + waits[con.tries++];
}

static void
connectagain(void)
{
	if ((con.fd = where_connect(opt.path)) < 0) {
		disconnect();
		return;
	}
	con.again = 0;
	say_hello();
}

static void
hearkeeper(void)
{
	static unsigned char buf[READSIZE];
	ssize_t r = recv(con.fd, buf, sizeof(buf), MSG_DONTWAIT);
	size_t done = 0;
	uint32_t len;

	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		disconnect();
		return;
	}
	add(&con.in, buf, r);
	while (con.in.n - done >= 4) {
		len = get32(con.in.p + done);
		if (len < 1 || len > KEEPERMSG)
			leave("the keeper said something strange", session, LOST);
		if (con.in.n - done - 4 < len)
			break;
		if (message(con.in.p[done + 4], con.in.p + done + 5, len - 1))
			leave("the keeper said something strange", session, LOST);
		done += 4 + len;
	}
	cut(&con.in, done);
	if (!con.in.n && con.in.cap > 1 << 20) {
		free(con.in.p);
		memset(&con.in, 0, sizeof(con.in));
	}
}

/* ---- keys ---- */

/* The length of the key, the sequence, the string or the text at p. 0: its end has not come yet. */
static size_t
token(const unsigned char *p, size_t n)
{
	size_t i = 0, len;
	uint32_t u;

	if (p[0] != '\033') {
		while (i < n && p[i] != '\033' && p[i] != LEAVEKEY)
			i++;
		return MAX(i, 1);
	}
	if (n < 2)
		return 0;
	switch (p[1]) {
	case '[':
		if (n > 2 && p[2] == 'M' && view_oldmouse()) /* else it is a key: Ctrl-Delete in underterm */
			return n < 6 ? 0 : 6;
		for (i = 2; i < n && p[i] >= ' ' && p[i] < '@'; i++)
			;
		return i < n ? i + 1 : n > 256 ? n : 0;
	case 'O':
		return n < 3 ? 0 : 3;
	case ']': case 'P': case '_': case '^': case 'X':
		for (i = 2; i < n; i++) {
			if (p[i] == '\a' || (p[i] == '\\' && p[i-1] == '\033'))
				return i + 1;
		}
		return n > READSIZE ? n : 0;
	case '\033':
		return 1;
	}
	return 1 + ((len = utf8_rune(p + 1, n - 1, &u)) ? len : 1);
}

enum { OTHERKEY, PREFIXKEY, DKEY, NOKEY };

/* The numbers of a sequence, "a:b;c": v[0][0], v[0][1], v[1][0]. */
static void
numbers(const unsigned char *p, const unsigned char *e, int v[3][3])
{
	int i = 0, k = 0;

	memset(v, 0, sizeof(int[3][3]));
	for (; p < e; p++) {
		if (*p == ';') {
			i++;
			k = 0;
		} else if (*p == ':') {
			k++;
		} else if (*p >= '0' && *p <= '9' && i < 3 && k < 3 && v[i][k] < 100000000) {
			v[i][k] = v[i][k] * 10 + *p - '0';
		}
	}
}

/* What a key is to us. Keyboards that say everything (kitty's) say it as CSI code:shifted:base ; mods:event u. */
static int
whatkey(const unsigned char *p, size_t n)
{
	int v[3][3], mods;

	if (p[0] == LEAVEKEY)
		return PREFIXKEY;
	if (p[0] == 'd' || p[0] == 'D' || p[0] == 4)
		return DKEY;
	/* the same key with Cyrillic letters on it */
	if (n >= 2 && (!memcmp(p, "\320\262", 2) || !memcmp(p, "\320\222", 2)))
		return DKEY;
	if (n < 4 || p[0] != '\033' || p[1] != '[' || p[n-1] != 'u')
		return OTHERKEY;
	numbers(p + 2, p + n - 1, v);
	mods = MAX(v[1][0] - 1, 0) & 63; /* without the locks */
	if (v[1][1] == 3 || (v[0][0] >= 57441 && v[0][0] <= 57454))
		return NOKEY; /* a key let go, or one like Shift alone */
	if ((v[0][0] == '\\' || v[0][2] == '\\') && mods == 4)
		return PREFIXKEY;
	if ((v[0][0] == 'd' || v[0][2] == 'd' || v[0][0] == 0x432) && !(mods & ~5))
		return DKEY;
	return OTHERKEY;
}

/* A key for the program, unless Ctrl-\ came before it. */
static void
type(const unsigned char *p, size_t n)
{
	int what = whatkey(p, n);

	if (!prefix) {
		if (what == PREFIXKEY)
			prefix = 1;
		add(prefix ? &held : &typed, p, n);
		return;
	}
	if (what == DKEY)
		leave(session[0] ? session : "the session", "goes on", 0);
	if (what == NOKEY) {
		add(&held, p, n);
		return;
	}
	add(&typed, held.p, held.n);
	if (what != PREFIXKEY)
		add(&typed, p, n);
	held.n = 0;
	prefix = 0;
}

static void
mouse(const unsigned char *p, size_t n)
{
	int v[3][3], x, y;

	if (p[2] == '<') {
		numbers(p + 3, p + n - 1, v);
		x = v[1][0] - 1;
		y = v[2][0] - 1;
		if (view_place(&x, &y))
			buf_printf(&typed, "\033[<%d;%d;%d%c", v[0][0], x + 1, y + 1, p[n-1]);
		return;
	}
	x = p[4] - 33;
	y = p[5] - 33;
	if (view_place(&x, &y) && x < 223 && y < 223)
		buf_printf(&typed, "\033[M%c%c%c", p[3], x + 33, y + 33);
}

/* "rgb:rrrr/gggg/bbbb", or with fewer digits; rgba: too */
static int32_t
colour(const char *s, const char *e)
{
	int32_t out = 0;
	int i, k, v;

	if (e - s < 9 || memcmp(s, "rgb", 3) || !(s = memchr(s, ':', 5)))
		return -1;
	for (i = 0; i < 3; i++) {
		for (s++, k = v = 0; s < e && *s != '/' && k < 4; s++, k++) {
			if (!strchr("0123456789abcdefABCDEF", *s))
				return -1;
			v = v << 4 | (*s <= '9' ? *s - '0' : (*s | 32) - 'a' + 10);
		}
		if (!k)
			return -1;
		out = out << 8 | (k == 1 ? v * 17 : v >> 4 * (k - 2));
	}
	return out;
}

/* What the terminal itself said: 1 if p is that. It never goes on to the program. */
static int
answer(const unsigned char *p, size_t n)
{
	static const char *const good[] = { "kitty", "ghostty", "underterm" };
	const char *s = (const char *)p, *e = s + n;
	int v[3][3], i;

	if (n < 3 || p[0] != '\033')
		return 0;
	if (p[1] == ']') {
		if (n > 6 && s[2] == '1' && s[3] >= '0' && s[3] <= '2' && s[4] == ';')
			probe.colour[s[3] - '0'] = colour(s + 5, e - (e[-1] == '\a' ? 1 : 2));
		return 1;
	}
	if (p[1] == '_') {
		if (memmem(p, n, ";OK", 3)) {
			probe.graphics = 1;
			probe.cells |= memmem(p, n, ",U=1", 4) != NULL;
		}
		return 1;
	}
	if (p[1] == 'P') {
		for (i = 0; i < LEN(good) && !memcmp(p + 2, ">|", 2); i++) {
			if (strncmp(s + 4, good[i], MIN(strlen(good[i]), n - 4)))
				continue;
			probe.cells = 1;
			view_joins = i < 2;
		}
		return 1;
	}
	if (p[1] != '[')
		return p[1] == '^' || p[1] == 'X';
	numbers(p + 2, p + n - 1, v);
	switch (p[n-1]) {
	case 'c':
		if (p[2] != '?' && p[2] != '>' && p[2] != '=')
			return 0;
		probe.done |= p[2] == '?';
		return 1;
	case 'R': /* also F3 with Shift and such: CSI 1 ; 2 R. The one answer may come late */
		if (probe.row || (!probe.asking && v[0][0] == 1 && v[1][0] > 1))
			return 0;
		probe.row = v[0][0];
		probe.col = v[1][0];
		return 1;
	case 't':
		if (v[0][0] == 6 && v[1][0] > 0 && v[2][0] > 0 && v[1][0] < 256 && v[2][0] < 256) {
			ch = v[1][0];
			cw = v[2][0];
		}
		return 1;
	case 'u':
		return p[2] == '?';
	case 'n':
	case 'y':
		return 1;
	}
	return 0;
}

/* What was read, as far as it can be understood. late: nothing more comes for what is there. */
static void
understand(int late)
{
	static const char end[] = "\033[201~";
	unsigned char *p, *q, one;
	size_t n, len;

	while (keys.n) {
		p = keys.p;
		n = keys.n;
		if (pasting) {
			q = memmem(p, n, end, 6);
			len = q ? (size_t)(q - p) : n > 5 ? n - 5 : 0;
			add(&paste, p, len);
			pasting = !q;
			if (q || paste.n >= PASTEPIECE)
				sendpaste();
			cut(&keys, len + (q ? 6 : 0));
			if (!q)
				return;
			continue;
		}
		if (!(len = token(p, n))) {
			if (!late)
				return;
			len = 1; /* it was the key ESC, and what comes after it something else */
		}
		if (answer(p, len)) {
			;
		} else if (len == 6 && !memcmp(p, "\033[200~", 6)) {
			sendtyped();
			pasting = 1;
		} else if (len == 3 && p[1] == '[' && (p[2] == 'I' || p[2] == 'O')) {
			one = p[2] == 'I';
			if (writing && con.ready)
				tell(M_FOCUS, &one, 1);
		} else if (len > 5 && p[1] == '[' && ((p[2] == '<' && (p[len-1] | 32) == 'm') || p[2] == 'M')) {
			mouse(p, len);
		} else {
			type(p, len);
		}
		cut(&keys, len);
	}
	sendtyped();
}

/* 0: the terminal is gone */
static int
readkeys(void)
{
	static unsigned char buf[READSIZE];
	ssize_t r = read(tty, buf, sizeof(buf));

	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return 1;
	if (r <= 0)
		return 0;
	add(&keys, buf, r);
	keysat = now();
	return 1;
}

/* ---- the beginning ---- */

static void
getsize(void)
{
	struct winsize w = { 0 };

	ioctl(tty, TIOCGWINSZ, &w);
	cols = w.ws_col ? w.ws_col : 80;
	rows = w.ws_row ? w.ws_row : 24;
	if (w.ws_xpixel / cols && w.ws_ypixel / rows) {
		cw = MIN(w.ws_xpixel / cols, 255);
		ch = MIN(w.ws_ypixel / rows, 255);
	}
}

/* Asks the terminal what the keeper cannot know, and waits for the last answer. */
static void
ask(void)
{
	const char *term = getenv("TERM");
	int simple = !term || !strcmp(term, "linux") || !strcmp(term, "dumb") || !strncmp(term, "vt", 2);
	struct pollfd p = { tty, POLLIN, 0 };
	double end = now() + PROBETIME;

	buf_printf(&ttyout, "\033[6n");
	/* twice about pictures: kitty repeats what it knows if asked for that (e=T), others take the question for an error then */
	if (!simple)
		buf_printf(&ttyout, "\033]10;?\033\\\033]11;?\033\\\033]12;?\033\\\033[>q\033[16t"
		           "\033_Gi=1953,a=q,s=1,v=1,t=d,f=24;AAAA\033\\"
		           "\033_Gi=1953,a=q,e=T,U=1,s=1,v=1,t=d,f=24;AAAA\033\\");
	buf_printf(&ttyout, "\033[c");
	flushtty(PROBETIME);
	probe.asking = 1;
	/* (what somebody types already waits in typed) */
	while (!probe.done && now() < end) {
		if (poll(&p, 1, end - now() + 1) > 0 && !readkeys())
			break;
		understand(0);
	}
	probe.asking = 0;
	probe.at = now();
	if (opt.pictures < 0)
		opt.pictures = probe.graphics && probe.cells;
}

/* What is on the screen moves into the scrollback. */
static void
takescreen(void)
{
	int n = probe.row ? probe.row - (probe.col <= 1) : rows;

	/* as terminals are by themselves: margins, origin, wrapping, characters */
	buf_printf(&ttyout, "\033[0m\033[r\033[?6l\033[4l\033[?7h\033(B\017\033[%d;1H", rows);
	for (; n > 0; n--)
		add(&ttyout, "\n", 1);
	buf_printf(&ttyout, "\033[H\033[J" ON);
}

static void
resized(void)
{
	unsigned char b[8];
	int hadcols = cols, hadrows = rows;

	getsize();
	put16(b, cols);
	put16(b + 2, rows);
	put16(b + 4, cw);
	put16(b + 6, ch);
	if (con.ready)
		tell(M_RESIZE, b, 8);
	if (cols != hadcols || rows != hadrows) {
		view_size(cols, rows);
		view_repaint(0, &ttyout);
	}
}

/* ---- the worker ---- */

static void
signalled(int fd)
{
	struct signalfd_siginfo si;

	while (read(fd, &si, sizeof(si)) == sizeof(si)) {
		if (si.ssi_signo == SIGWINCH) {
			resized();
		} else if (si.ssi_signo == SIGCONT) {
			/* it was stopped, and somebody else had the terminal */
			raw();
			buf_printf(&ttyout, ON);
			view_repaint(1, &ttyout);
		} else if (si.ssi_signo != SIGCHLD) {
			leave(session[0] ? session : "the session", "goes on", 128 + si.ssi_signo);
		}
	}
}

/* How long to wait for more of the key that has begun; -1: there is none. */
static double
keywait(double t)
{
	int string;

	if (!keys.n || pasting)
		return -1;
	string = keys.n > 1 && strchr("]P_", keys.p[1]) && keysat - probe.at < 3000;
	return MAX(keysat + (string ? STRINGTIME : ESCTIME) - t, 0);
}

static void
work(int signals)
{
	struct pollfd p[3];
	unsigned char b[4];
	double t, wait;

	raw();
	getsize();
	ask();
	view_size(cols, rows);
	if (opt.pictures)
		view_pictures(want);
	takescreen();
	con.fd = opt.fd;
	writing = !opt.view;
	say_hello();
	for (;;) {
		flushtty(0);
		if (con.ack && ttyoff == ttyout.n && con.ready) {
			put32(b, con.ack);
			tell(M_ACK, b, 4);
			con.ack = 0;
		}
		sendout();
		t = now();
		wait = keywait(t);
		if (con.fd < 0)
			wait = wait < 0 ? MAX(con.again - t, 0) : MIN(wait, MAX(con.again - t, 0));
		p[0] = (struct pollfd){ tty, (unsure.n < UNSUREFULL ? POLLIN : 0) | (ttyoff < ttyout.n ? POLLOUT : 0), 0 };
		p[1] = (struct pollfd){ con.fd, (ttyout.n - ttyoff < TTYFULL ? POLLIN : 0) |
			(con.off < con.out.n ? POLLOUT : 0), 0 };
		p[2] = (struct pollfd){ signals, POLLIN, 0 };
		if (poll(p, 3, wait < 0 ? -1 : (int)wait + 1) < 0 && errno != EINTR)
			leave("poll", strerror(errno), LOST);
		if (p[2].revents)
			signalled(signals);
		if (p[0].revents & ~POLLOUT) {
			if (!readkeys())
				_exit(128 + SIGHUP);
			understand(0);
		} else if (keywait(now()) == 0) {
			understand(1);
		}
		if (con.fd >= 0 && p[1].revents & ~POLLOUT)
			hearkeeper();
		else if (con.fd < 0 && now() >= con.again)
			connectagain();
	}
}

/* ---- who waits ---- */

/* The worker crashed or was killed: what it had turned on is turned off, as far as anybody can know. */
static void
putright(void)
{
	flushtty(0);
	buf_printf(&ttyout, "\030\033\\\033[?2026l\033[0m\033]8;;\033\\\033[r\033[=0;1u");
	if (view_left->alt)
		buf_printf(&ttyout, "\033[?1049l");
	buf_printf(&ttyout, "\033[?1l\033[?9l\033[?1000l\033[?1002l\033[?1003l\033[?1006l\033>\033[0 q\033[?25h" OFF);
	if (view_left->colours)
		buf_printf(&ttyout, "\033]104\033\\\033]110\033\\\033]111\033\\\033]112\033\\");
	buf_printf(&ttyout, "\033[%d;1H\r\n[ut-attach stopped; the session goes on]\r\n", rows);
	flushtty(LEAVETIME);
}

static int
watch(pid_t worker, int signals)
{
	struct signalfd_siginfo si;
	struct pollfd p = { signals, POLLIN, 0 };
	int st;

	for (;;) {
		if (waitpid(worker, &st, WNOHANG) == worker)
			break;
		poll(&p, 1, -1);
		while (read(signals, &si, sizeof(si)) == sizeof(si)) {
			/* (what comes from the keyboard or the terminal's end, the worker gets itself) */
			if (si.ssi_signo != SIGCHLD && si.ssi_signo != SIGWINCH && si.ssi_signo != SIGCONT)
				kill(worker, si.ssi_signo);
		}
	}
	if (WIFSIGNALED(st)) {
		getsize();
		putright();
	}
	tcsetattr(tty, TCSANOW, &saved);
	return WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st);
}

static void
usage(void)
{
	fprintf(stderr,
	        "usage: ut-attach [options] [ID|NAME|PATH]   show a session here; Ctrl-\\ and then d leaves it\n"
	        "         --view          only look\n"
	        "         --push N        rows of its history for this terminal's scrollback (1000)\n"
	        "         --pictures yes|no\n"
	        "         --clipboard     programs may set this terminal's clipboard, if the session allows it\n"
	        "         --name N        what the others see\n"
	        "         --fd N          a connection somebody else made\n");
	exit(2);
}

typedef struct {
	const char *want;        /* a name; NULL: any */
	int n;
	char id[64];
	char name[128];          /* of the one being read */
} Search;

static void
searchmember(void *arg, const char *name, int kind, const char *text, double num)
{
	Search *s = arg;

	(void)num;
	if (kind == 's' && !strcmp(name, "name"))
		snprintf(s->name, sizeof(s->name), "%s", text);
}

static void
searchone(void *arg, const char *id, const char *json)
{
	Search *s = arg;

	s->name[0] = '\0';
	json_read(json, strlen(json), searchmember, s);
	if (s->want && strcmp(s->want, s->name) && strcmp(s->want, id))
		return;
	s->n++;
	snprintf(s->id, sizeof(s->id), "%s", id);
}

/* The socket of a session: by its path, its id, its name; or the only one there is. */
static const char *
find(const char *what)
{
	static char path[600];
	Search s = { .want = what };

	if (what && strchr(what, '/'))
		return what;
	where_each(searchone, &s);
	if (s.n != 1) {
		fprintf(stderr, s.n ? "ut-attach: which one? (ut-keeper list)\n" : "ut-attach: there is no such session\n");
		exit(1);
	}
	snprintf(path, sizeof(path), "%s/%s.sock", where_dir(), s.id);
	return path;
}

static void
options(int argc, char **argv)
{
	int i;

	for (i = 1; i < argc && !strncmp(argv[i], "--", 2); i++) {
		const char *a = argv[i], *v = i + 1 < argc ? argv[i+1] : NULL;

		if (!strcmp(a, "--view")) {
			opt.view = 1;
			continue;
		} else if (!strcmp(a, "--clipboard")) {
			opt.clipboard = 1;
			continue;
		}
		if (!v)
			usage();
		if (!strcmp(a, "--fd"))
			opt.fd = atoi(v);
		else if (!strcmp(a, "--push"))
			opt.push = MAX(atoi(v), 0);
		else if (!strcmp(a, "--name"))
			opt.name = v;
		else if (!strcmp(a, "--pictures"))
			opt.pictures = !strcmp(v, "yes");
		else
			usage();
		i++;
	}
	if (argc - i > 1 || (argc - i && opt.fd >= 0))
		usage();
	if (opt.fd < 0)
		opt.path = find(argv[i]);
}

int
main(int argc, char **argv)
{
	unsigned char random[16];
	struct sigaction ignore = { .sa_handler = SIG_IGN };
	sigset_t set;
	int i, fd, before;
	pid_t p;

	options(argc, argv);
	if ((tty = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK)) < 0 || tcgetattr(tty, &saved)) {
		fprintf(stderr, "ut-attach: this is for a terminal\n");
		return 1;
	}
	if (opt.path && (opt.fd = where_connect(opt.path)) < 0) {
		fprintf(stderr, "ut-attach: %s: %s\n", opt.path, strerror(errno));
		return 1;
	}
	fcntl(opt.fd, F_SETFD, FD_CLOEXEC);
	if (getrandom(random, sizeof(random), 0) != sizeof(random))
		return 1;
	for (i = 0; i < 16; i++)
		snprintf(cid + 2 * i, 3, "%02x", random[i]);
	view_left = mmap(NULL, sizeof(*view_left), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (view_left == MAP_FAILED)
		return 1;

	sigemptyset(&set);
	for (i = 0; i < 7; i++)
		sigaddset(&set, (int[]){ SIGTERM, SIGHUP, SIGINT, SIGQUIT, SIGCHLD, SIGWINCH, SIGCONT }[i]);
	sigprocmask(SIG_BLOCK, &set, NULL);
	sigaction(SIGPIPE, &ignore, NULL);
	sigaction(SIGTSTP, &ignore, NULL);
	before = getpid();
	if ((p = fork()) < 0)
		return 1;
	/* (each its own: a signalfd shows the signals of who reads it) */
	fd = signalfd(-1, &set, SFD_CLOEXEC | SFD_NONBLOCK);
	if (p)
		return watch(p, fd);
	prctl(PR_SET_PDEATHSIG, SIGTERM);
	if (getppid() == before)
		work(fd);
	return LOST;
}
