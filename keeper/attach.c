/*
 * ut-attach: a session in the terminal this runs in.
 *
 *   ut-attach [options] [ID|NAME|PATH]
 *   ut-attach [options] --fd N        the connection is descriptor N already
 *   ut-attach [options] --via COMMAND the session is on another machine, and the command leads there:
 *                                       ssh host ut-attach --stdio ID
 *                                       ssh host rig session attach NAME SESSION --stdio
 *                                       rig session attach NAME SESSION --fd 0
 *   ut-attach [options] --from N      for a program that makes the connections itself (an app on a phone)
 *   ut-attach --stdio [ID|NAME|PATH]  the other end of such a line: no terminal, the session goes to stdout and
 *                                     comes from stdin
 *
 * A line to another machine breaks, and often nobody says so. With --via and --from this is looked after: another
 * connection is made for as long as it takes, what is typed meanwhile arrives then, once, and the screen says what is
 * going on.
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
/* on a line to another machine */
#define QUIET 5000              /* nothing was heard for so long: ask whether anybody is there, */
#define QUIETEST 60000          /* ... and less and less often while nobody types and nothing comes */
#define SILENT 2000             /* an answer is due for so long, or for 6 times the way there and back: the line is dead */
#define ANSWER 10000            /* ... for so long in any case */
#define MEASURE 10000           /* how old the time there and back may be, when something is typed */
#define SETTLE 1000             /* for the terminal to say how far it is, when its window has another size */
#define STUCK 10000             /* ... at any other time: it never will */
#define DOUBTED 100             /* ... and for as long it is not certain what the frame did there that came before it */
#define EDGY 150                /* terminals may tell so much later that their window has another size */
#define SIZED 300               /* for the word that the window has another size, when the cursor is elsewhere already */
#define TELL 700                /* a break that is over sooner is not worth a word */
#define TELLDUE 3000            /* nor is an answer that comes sooner */
#define NOISE (64 << 10)        /* what a command may say before the session does */

static struct {
	const char *path;        /* NULL: there is only the descriptor */
	const char *via;         /* a command that leads there: its input and output, or a descriptor that it passes on */
	int from;                /* a socket on which each connection comes as a descriptor; -1: none */
	int stdio;               /* no terminal: only carry the session's bytes */
	int fd;
	int view, clipboard;
	int push;
	int pictures;            /* -1: find out */
	const char *name;
} opt = { .from = -1, .fd = -1, .push = 1000, .pictures = -1 };

static int tty = -1;
static struct termios saved;
static int cols, rows, cw, ch;

/* the way to the keeper */
static struct {
	int fd;
	int ready;               /* WELCOME came */
	Buf in, out;
	size_t off;
	int first;               /* the next frame is the first one in this connection, */
	int resumed;             /* ... and brings only what the terminal's scrollback has not got */
	int cols, rows;          /* the window as HELLO said it */
	unsigned char resizes;   /* so many times it said that that has another size */
	uint32_t ack;            /* a frame to be acknowledged when the terminal has taken it */
	int tries;
	double again;            /* when to try once more; 0: it is there */
	/* for a line to another machine */
	pid_t pid;               /* the command that carries it; 0: none */
	int err;                 /* what the command says besides */
	int alone;               /* it is a session of its own, without this terminal */
	double began;            /* when this attempt began */
	double took;             /* how long one took that worked */
	double heard;            /* when anything came last */
	double due;              /* since when an answer is; 0: none */
	double pinged;           /* when the PING was sent that waits for its answer; 0: none does */
	double measured, rtt;    /* the way there and back, and when that was found out */
	int hasty;               /* how often it was taken for dead since the last answer to a PING */
	int idle;                /* PINGs since anything else happened */
	double lost;             /* since when there is none; 0: there is one */
	char why[160];           /* the last that the command said */
} con = { .fd = -1, .err = -1 };
static int begun;                /* the terminal is ours, and shows the session */
static char cid[33];
static Buf unsure;               /* INPUT and PASTE messages not known to have arrived */
static uint32_t serial;
static int writing = 1;          /* the session takes what is typed */
typedef struct {
	int known;
	uint32_t epoch, top;     /* the terminal's scrollback has the rows before this one (or says that they are missing) */
	uint32_t frame;          /* ... as this one said */
	Up up;                   /* ... and what of the screen went there then: when the window gets another size, */
	int back;                /* terminals move rows there or take some back, each in its way */
	int again;               /* rows that came back and were written over: only the keeper has them */
} Have;
static Have have;
static Have later;               /* ... if that frame came to a window as it should be. When that is not certain: */
static double doubt;             /* since when; UNPAINTED: all is known, but nothing was painted since */
#define UNPAINTED (-1)
/* Questions where the cursor is that the terminal has not answered yet, most of them at the end of a frame. Only with
 * the answer a frame is acknowledged: between here and the terminal there can be a slow line too. */
typedef struct {
	uint32_t frame;          /* 0: none, or of a connection that is over */
	int row;                 /* where the cursor was left, from 1; 0: that is the question */
	int climbed, edges;      /* so many rows the frame went up; it went to the window's edges, */
	int cols, rows;          /* ... which were these */
	Have have;               /* what the scrollback has with it; not known: as before */
	double at;
} Asked;
static Asked asked[16];
static int nasked;
static struct { int cols, rows; } says; /* how large the window was with such a frame */
/* A terminal that does not say that: what was certain lately. Some tell the size of their window later than they change
 * it, and what a frame that went to its edges did in the meantime nobody can say. */
static struct {
	Have had;                /* before it */
	double at;
} edgy[16];
static unsigned nedgy;
static int broken;               /* doubt is about such a frame: rows that came back may have been written over */
static int answers;              /* it answers CSI 6 n, 2: also CSI ? 6 n, which cannot be taken for a key */
static int counted;              /* the keeper was told what the scrollback has, and the next frame that it knows with goes on from there */
static int same = -1;            /* what an event said about the next frame, see News */
static int strays;               /* rows that came back, and that the session has no more */
static int ours;                 /* what it shows was painted since the window got another size */
static int turned;               /* the window got another size while the main screen was out of sight */
static double odd;               /* since when the cursor is where nobody put it */
static int told;                 /* the keeper knows of a new size already for which the signal is still to come */
static int cursorat;             /* where it is since the window got another size; 0: not known */
static int focus = 1;            /* somebody has just started this */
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
	int wraps;               /* it wraps lines anew when it gets another width; -1: it did not say who it is */
	int stuck;               /* it answered once, and then not any more */
	int simple;              /* it is better not asked much */
	int32_t colour[3];       /* 10, 11, 12; -1: not known */
} probe = { .wraps = -1, .colour = { -1, -1, -1 } };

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

/* Whether there is a connection, and nothing says that it may be dead. */
static int
well(void)
{
	return con.ready && (!con.due || now() - con.due < SILENT / 2);
}

/* What the worker turned on besides what view.c knows of. */
#define ON "\033[>0u\033[22;2t\033[?1004h\033[?2004h"
#define OFF "\033[?2004l\033[?1004l\033[23;2t\033[<1u"

/* What the terminal still has to answer is not for the shell. */
static void
lastanswers(int n)
{
	struct pollfd p = { tty, POLLIN, 0 };
	double end = now() + SETTLE;
	unsigned char c;
	size_t i = 0;
	int state = 0;

	while (n > 0) {
		if (i < keys.n)
			c = keys.p[i++]; /* (the beginning of one) */
		else if (now() >= end || poll(&p, 1, end - now() + 1) <= 0 || read(tty, &c, 1) != 1)
			break;
		if (c == '\033')
			state = 1;
		else if (state == 1 && c == '[')
			state = 2;
		else if (state == 2 && ((c >= '0' && c <= '9') || c == ';'))
			;
		else
			n -= state == 2 && c == 'R', state = 0;
	}
}

/* The end, in order. */
static void
leave(const char *what, const char *more, int code)
{
	/* the rest of a sequence that was cut off would be in the way */
	flushtty(LEAVETIME);
	ttyoff = ttyout.n = 0;
	/* (a command whose line is well ends by itself, after what was typed last is through) */
	if (con.pid > 0 && !well())
		kill(con.alone ? -con.pid : con.pid, SIGTERM);
	if (begun) {
		view_leave(&ttyout);
		buf_printf(&ttyout, OFF);
		flushtty(LEAVETIME);
		lastanswers(nasked);
	}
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

/* Whether the session is on another machine, for all we know. */
static int
far(void)
{
	return opt.via || opt.from >= 0;
}

static void
ping(void)
{
	static uint32_t n;
	unsigned char b[4];

	put32(b, ++n);
	tell(M_PING, b, 4);
	con.pinged = now();
	if (!con.due)
		con.due = con.pinged;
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
	if (!con.ready)
		return;
	add(&con.out, unsure.p + at, unsure.n - at);
	if (!far())
		return;
	con.idle = 0;
	if (!con.due)
		con.due = now();
	if (!con.pinged && now() - con.measured > MEASURE)
		ping();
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

static void sendout(void);

/* The person leaves: what they typed before that is still for the program. */
static void
goaway(void)
{
	struct pollfd p = { con.fd, POLLOUT, 0 };
	double end = now() + LEAVETIME;
	char why[80] = "goes on";

	sendtyped();
	for (sendout(); con.ready && con.off < con.out.n && now() < end; sendout())
		poll(&p, 1, end - now() + 1);
	if (unsure.n && (!well() || con.off < con.out.n))
		strcat(why, ", but what was typed last did not arrive");
	leave(session[0] ? session : "the session", why, 0);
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

static void settle(void);
static void tellsize(void);
static void painthere(void);

static void
say_hello(void)
{
	static const char *const names[] = { "fg", "bg", "cursor" };
	char host[64] = "", name[160];
	Buf b = { 0 };
	const char *comma = "";
	double t = now();
	int i;

	settle();
	con.began += now() - t; /* (a terminal that does not answer takes its time. That is not the line's) */
	gethostname(host, sizeof(host) - 1);
	snprintf(name, sizeof(name), "%s", opt.name ? opt.name : host);
	con.cols = cols;
	con.rows = rows;
	buf_printf(&b, "{\"v\":1,\"cid\":\"%s\",\"cols\":%d,\"rows\":%d,\"cw\":%d,\"ch\":%d,\"write\":%s,\"push\":%d,"
	           "\"pictures\":%s,\"name\":", cid, cols, rows, cw, ch, opt.view ? "false" : "true", opt.push,
	           opt.pictures ? "true" : "false");
	json_text(&b, name, strlen(name));
	con.resizes = 0;
	/* (one that is here again does not take the session's size from another one with it) */
	buf_printf(&b, ",\"focus\":%s", focus ? "true" : "false");
	/* the terminal's scrollback stays, whoever gives the session another size */
	buf_printf(&b, ",\"keeps\":true");
	if (have.known)
		buf_printf(&b, ",\"epoch\":%u,\"top\":%u,\"frame\":%u,\"up\":%d,"
		           "\"cells\":%u,\"back\":%d,\"again\":%d", have.epoch, have.top, have.frame, have.up.lines,
		           have.up.cells, have.back, have.again);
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
	int resumed;             /* the first frame goes on where the terminal's scrollback ends */
	int same;                /* of the rows of the next frame no more than so many at the top are what they were */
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
	} else if (kind == 'b' && !strcmp(name, "resumed")) {
		n->resumed = num != 0;
	} else if (kind == 'n' && !strcmp(name, "bell")) {
		n->bell = num > 0;
	} else if (kind == 'n' && !strcmp(name, "same") && num >= 0 && num <= INT16_MAX) {
		n->same = num;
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

	if (here && n->id[0] && !strcmp(here, n->id))
		leave("this is the session itself", NULL, LOST);
	con.ready = con.first = 1;
	con.resumed = n->resumed;
	have.frame = 0; /* (this connection has its own numbers) */
	con.tries = 0;
	con.took = now() - con.began;
	con.lost = 0;
	con.why[0] = '\0';
	view_asknew();
	writing = n->write;
	counted = writing || !con.resumed;
	if (writing && (con.cols != cols || con.rows != rows))
		tellsize();
	snprintf(session, sizeof(session), "%s", n->name[0] ? n->name : n->id);
	if (n->got > 0 && n->got <= serial)
		arrived(n->got);
	if (writing)
		add(&con.out, unsure.p, unsure.n);
	else
		unsure.n = 0;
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

/* The terminal's scrollback has what this frame brought. */
static void
has(Have h, int edges)
{
	if (edges && !doubt) {
		edgy[nedgy % LEN(edgy)].had = have;
		edgy[nedgy++ % LEN(edgy)].at = now();
	}
	if (doubt)
		later = h;
	else
		have = h;
}

/* The terminal gets a frame: it is acknowledged when that has it. */
static void
written(uint32_t number, Have h)
{
	int row = view_asked();
	Asked *l;

	if (row && nasked < LEN(asked)) {
		view_left->asked = ++nasked;
		asked[nasked-1] = (Asked){ number, row, view_climbed(), view_edges(), cols, rows, h, now() };
	} else if (nasked) {
		/* (it changed nothing: it is there with the one before) */
		l = &asked[nasked-1];
		l->frame = number;
		if (h.known)
			l->have = h;
	} else {
		con.ack = number;
		if (h.known)
			has(h, 0);
	}
}

/* A frame: -1 when it is none. */
static int
frame(const unsigned char *p, size_t n)
{
	Frame f = { 0 };
	int w, h, knows, main, rowsback, lift;
	struct winsize s = { 0 };

	if (n < FRAMEHEAD)
		return -1;
	/* (the signal may still come) */
	if (!ioctl(tty, TIOCGWINSZ, &s) && s.ws_col && s.ws_row && (s.ws_col != cols || s.ws_row != rows)) {
		tellsize();
		told = 1;
	}
	w = get16(p + 24);
	h = get16(p + 26);
	rowsback = (int16_t)get16(p + 30);
	if (!w || !h || w > 4096 || h > 4096 || w * h > 1 << 20)
		return -1;
	main = !(p[28] & FRAME_ALT);
	/* What the terminal did with the main screen while that was out of sight it says only when that is back. */
	if (main && turned && p[29] == con.resizes) {
		view_back(&ttyout);
		turned = 0;
		tellsize();
	}
	/* One that was on its way when the window got another size is not shown: the next one comes with it, and brings
	 * the same for the scrollback, as the keeper knows then what the terminal did with its rows. */
	knows = p[29] == con.resizes;
	/* rows that came back from the scrollback, and are not on the session's screen: also those from before it, and those
	 * that the program has cleared since, if none of the others are in the way */
	if (knows && main) {
		lift = MAX(rowsback, 0);
		lift += lift == have.back ? strays : 0;
		strays = 0;
		if (lift && !ours) {
			view_back(&ttyout);
			view_lift(lift, &ttyout);
		}
	}
	if (knows && doubt < 0)
		doubt = broken = 0;
	f.cols = w;
	f.rows = h;
	f.reset = !get32(p + 4);
	f.cut = p[28] & FRAME_CUT;
	f.show = knows;
	/* What a frame has for the scrollback is new: the keeper knows what is there already. If it does not, as this is
	 * another one (or there were too many others meanwhile), all comes once more: then rather nothing than twice. */
	f.push = opt.push && (!con.first || !have.known || con.resumed);
	f.told = counted;
	f.early = rowsback < 0 ? -rowsback : 0;
	f.same = same;
	same = -1;
	if (view_frame(p + FRAMEHEAD, n - FRAMEHEAD, &f, &ttyout))
		return -1;
	con.first &= !knows;
	counted &= !knows;
	ours &= !knows;
	written(get32(p), !knows || !main ? (Have){ 0 } :
	        (Have){ .known = 1, .epoch = get32(p + 16), .top = get32(p + 20), .frame = get32(p), .up = view_has() });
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
	News news = { .status = -1, .same = -1 };
	char why[64] = "ended";
	int r = 0;

	if (kind == K_FRAME)
		return frame(p, n);
	if (kind == K_PICTURE)
		return view_picture(p, n, &ttyout);
	if (kind == K_PONG && con.pinged) {
		con.measured = now();
		con.rtt = con.rtt ? con.rtt * 0.8 + (con.measured - con.pinged) * 0.2 : con.measured - con.pinged;
		con.pinged = con.due = con.hasty = 0;
	} else {
		con.idle = 0;
	}
	if (kind == K_PONG || kind == K_ROWS || kind == K_FOUND)
		return 0;
	if (json_read(p, n, newsmember, &news)) {
		r = -1;
	} else if (kind == K_WELCOME) {
		welcome(&news);
	} else if (kind == K_EVENT) {
		same = news.same;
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

/* ---- the way there ---- */

/* The command that leads there, begun: it has a socket to us as its input and output. first: it may ask the person
 * something (ssh does), so it has the terminal as well. Later the terminal is ours, and it has to do without. */
static void
carry(int first)
{
	int s[2], e[2] = { -1, -1 };
	sigset_t none;

	if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, s) || (!first && pipe2(e, O_CLOEXEC | O_NONBLOCK)) ||
	    (con.pid = fork()) < 0)
		leave(opt.via, strerror(errno), LOST);
	if (!con.pid) {
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		signal(SIGPIPE, SIG_DFL);
		signal(SIGTSTP, SIG_DFL);
		if (!first) {
			setsid();
			setenv("SSH_ASKPASS_REQUIRE", "never", 1);
			dup2(e[1], 2);
		}
		dup2(s[1], 0);
		dup2(s[1], 1);
		execl("/bin/sh", "sh", "-c", opt.via, (char *)NULL);
		_exit(127);
	}
	close(s[1]);
	if (e[1] >= 0)
		close(e[1]);
	con.fd = s[0];
	con.err = e[0];
	con.alone = !first;
}

/* What the command says besides: its last line is kept, it may be the reason. */
static void
complaint(void)
{
	char b[512], *line, *e;
	ssize_t r;

	while (con.err >= 0 && (r = read(con.err, b, sizeof(b) - 1)) != 0) {
		if (r < 0) {
			if (errno == EINTR)
				continue;
			return;
		}
		for (b[r] = '\0', line = b; *line; line = e + strspn(e, "\r\n")) {
			e = line + strcspn(line, "\r\n");
			if (e > line)
				snprintf(con.why, sizeof(con.why), "%.*s", (int)(e - line), line);
		}
	}
	if (con.err >= 0)
		close(con.err);
	con.err = -1;
}

/* The connection is over: nobody waits for an acknowledgement. (What the terminal has, it has.) */
static void
forgetframes(void)
{
	int i;

	con.ready = con.ack = 0;
	for (i = 0; i < nasked; i++)
		asked[i].frame = 0;
}

static void
disconnect(void)
{
	static const int waits[] = { 0, 250, 500, 1000, 2000, 4000 };
	double t = now();
	char why[80];
	int st, i;

	close(con.fd);
	con.fd = -1;
	complaint();
	if (con.pid > 0 && !begun) {
		/* there never was a connection. What the command has to say about it is on the terminal */
		for (i = 0; i < 100 && waitpid(con.pid, &st, WNOHANG) == 0; i++)
			poll(NULL, 0, 10);
		if (i < 100) {
			con.pid = 0;
			snprintf(why, sizeof(why), "ended with %s %d", WIFSIGNALED(st) ? "signal" : "status",
			         WIFSIGNALED(st) ? WTERMSIG(st) : WEXITSTATUS(st));
			leave(opt.via, why, LOST);
		}
	}
	if (con.pid > 0)
		kill(con.alone ? -con.pid : con.pid, SIGTERM);
	con.pid = 0;
	forgetframes();
	con.in.n = con.out.n = con.off = 0;
	con.due = con.pinged = 0;
	if (!con.lost)
		con.lost = t;
	if (!far() && (!opt.path || con.tries >= LEN(waits) - 1))
		leave("the connection is lost", session, LOST);
	/* (an attempt that took its time has waited already) */
	con.again = MAX(t + waits[MIN(con.tries, LEN(waits) - 1)] - (far() ? t - con.began : 0), t);
	con.tries++;
}

/* Another connection. With --from somebody else makes it. */
static void
connectagain(void)
{
	con.began = con.heard = now();
	if (opt.via)
		carry(!begun);
	else if ((con.fd = where_connect(opt.path)) < 0) {
		disconnect();
		return;
	}
	con.again = 0;
	say_hello();
}

/* A connection that came as a descriptor is the one from now on. */
static void
connected(int fd)
{
	if (con.fd >= 0)
		close(con.fd);
	con.fd = fd;
	forgetframes();
	con.in.n = con.out.n = con.off = 0;
	con.due = con.pinged = 0;
	con.again = 0;
	if (opt.from >= 0)
		con.began = con.heard = now();
	say_hello();
}

/* recv(), and the descriptor that came along, or -1. */
static ssize_t
receive(int from, void *buf, size_t size, int *fd)
{
	char control[CMSG_SPACE(sizeof(int))];
	struct iovec v = { buf, size };
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1, .msg_control = control, .msg_controllen = sizeof(control) };
	struct cmsghdr *h;
	ssize_t r = recvmsg(from, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);

	*fd = -1;
	if (r > 0 && (h = CMSG_FIRSTHDR(&m)) && h->cmsg_level == SOL_SOCKET && h->cmsg_type == SCM_RIGHTS &&
	    h->cmsg_len == CMSG_LEN(sizeof(int)))
		memcpy(fd, CMSG_DATA(h), sizeof(int));
	return r;
}

/* With --from: the one who makes the connections has another one, or will have none any more. */
static void
another(void)
{
	char b;
	int fd;
	ssize_t r = receive(opt.from, &b, 1, &fd);

	if (fd >= 0) {
		connected(fd);
	} else if (!r || (r < 0 && errno != EAGAIN && errno != EINTR)) {
		if (con.fd < 0)
			leave("the connection is lost", session, LOST);
		close(opt.from);
		opt.from = -1; /* the one there is was the last one */
	}
}

/* A shell on the way may greet before it starts the command. All before the session's first message is no part of it. */
static void
skipnoise(void)
{
	static const char *const begins[] = { "\201{\"v\":", "\217{\"error\":" };
	unsigned char *at;
	int i;

	for (i = 0; i < LEN(begins); i++) {
		if (con.in.n > 4 && (at = memmem(con.in.p + 4, con.in.n - 4, begins[i], strlen(begins[i])))) {
			cut(&con.in, at - 4 - con.in.p);
			return;
		}
	}
	if (con.in.n > NOISE)
		leave(opt.via, "says something, but it is no session", LOST);
}

/* The messages that came. */
static void
understandkeeper(void)
{
	size_t done = 0;
	uint32_t len;
	int hadready = con.ready;

	if (opt.via && !con.ready)
		skipnoise();
	while (con.in.n - done >= 4) {
		len = get32(con.in.p + done);
		if (opt.via && !con.ready && (con.in.n - done < 5 || (con.in.p[done+4] != K_WELCOME && con.in.p[done+4] != K_ERROR)))
			break; /* noise still */
		if (len < 1 || len > KEEPERMSG)
			leave("the keeper said something strange", session, LOST);
		if (con.in.n - done - 4 < len)
			break;
		if (message(con.in.p[done + 4], con.in.p + done + 5, len - 1))
			leave("the keeper said something strange", session, LOST);
		done += 4 + len;
		if (!begun && con.ready && !hadready)
			break; /* the terminal has to be made ready first */
	}
	cut(&con.in, done);
	if (!con.in.n && con.in.cap > 1 << 20) {
		free(con.in.p);
		memset(&con.in, 0, sizeof(con.in));
	}
}

static void
hearkeeper(void)
{
	static unsigned char buf[READSIZE];
	int fd;
	ssize_t r = receive(con.fd, buf, sizeof(buf), &fd);

	if (fd >= 0 && opt.via && !con.ready) {
		connected(fd); /* the command only made it */
		return;
	}
	if (fd >= 0)
		close(fd);
	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		disconnect();
		return;
	}
	con.heard = now();
	con.due = con.pinged ? con.heard : 0;
	add(&con.in, buf, r);
	understandkeeper();
}

/* Nobody says that a line is dead. This looks, and returns how long there is nothing to do; -1: until something comes. */
static double
watchline(double t)
{
	static const int opening[] = { 1000, 1000, 2000, 4000, 4000, 8000, 8000, 15000 };
	double silent, until;

	if (!far() || con.fd < 0)
		return -1;
	if (!con.ready) {
		if (!begun)
			return -1; /* (somebody may be typing a password) */
		until = con.began + MAX(opening[MIN(con.tries, LEN(opening) - 1)], 3 * con.took);
	} else {
		silent = MIN(MAX(SILENT, 6 * con.rtt) * (1 << MIN(con.hasty, 4)), ANSWER);
		if (!con.due)
			until = con.heard + MIN(QUIET << MIN(con.idle, 4), QUIETEST);
		else if (!con.pinged)
			until = con.due + silent / 4; /* the program may not answer. The keeper always does */
		else
			until = con.due + silent;
	}
	if (t < until)
		return until - t;
	if (con.ready && !con.pinged) {
		con.idle++;
		ping();
	} else {
		con.hasty += con.ready;
		disconnect();
	}
	return 0;
}

/* Why nothing happens. Returns how long what it says stays true; -1: until something else happens. */
static double
notice(double t)
{
	static char had[400];
	char text[400] = "";
	double since = con.lost ? con.lost + TELL : con.ready && con.due ? con.due + TELLDUE : 0;
	int s = (t - con.heard) / 1000;

	if (!far() || !begun)
		return -1;
	if (since && t >= since) {
		/* (a program that makes the connections has its own way to leave) */
		snprintf(text, sizeof(text), "[ no answer for %d s%s%s%s%s%s ]", s, con.lost ? ", trying again" : "",
		         con.why[0] ? " (" : "", con.why, con.why[0] ? ")" : "",
		         opt.via ? "   ctrl-\\ d leaves, the session goes on" : "");
	}
	if (strcmp(text, had)) {
		if (view_unknown())
			painthere();
		view_note(text[0] ? text : NULL, &ttyout);
		strcpy(had, text);
	}
	return text[0] ? con.heard + 1000 * (s + 1) - t : since ? since - t : -1;
}

/* ---- without a terminal ---- */

/* The other end of --via: what comes goes on, both ways, until one of the two ends. */
static int
stdio(void)
{
	static unsigned char b[2][READSIZE];
	size_t n[2] = { 0, 0 }, off[2] = { 0, 0 };
	int from[2] = { 0, opt.fd }, to[2] = { opt.fd, 1 }, i;
	struct pollfd p[4];
	ssize_t r;

	signal(SIGPIPE, SIG_IGN);
	for (;;) {
		for (i = 0; i < 2; i++) {
			p[2*i] = (struct pollfd){ n[i] ? -1 : from[i], POLLIN, 0 };
			p[2*i+1] = (struct pollfd){ n[i] ? to[i] : -1, POLLOUT, 0 };
		}
		if (poll(p, 4, -1) < 0 && errno != EINTR)
			return LOST;
		for (i = 0; i < 2; i++) {
			if (n[i] && p[2*i+1].revents) {
				if ((r = write(to[i], b[i] + off[i], n[i] - off[i])) < 0 && errno != EINTR && errno != EAGAIN)
					return 0;
				if (r > 0 && (off[i] += r) == n[i])
					off[i] = n[i] = 0;
			} else if (!n[i] && p[2*i].revents) {
				if ((r = read(from[i], b[i], sizeof(b[i]))) == 0 || (r < 0 && errno != EINTR && errno != EAGAIN))
					return 0;
				n[i] = MAX(r, 0);
			}
		}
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
		goaway();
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

/* The terminal has got as far as the first of those questions, and its cursor is in this row. */
static void
gotsofar(int row)
{
	Asked a = asked[0];
	struct winsize w = { 0 };

	view_left->asked = --nasked;
	memmove(asked, asked + 1, nasked * sizeof(*asked));
	/* The window had another size when that frame came, and it went up further than there are rows now: it wrote to
	 * wrong ones, and they may be in the scrollback. Then rather twice than not at all. */
	ioctl(tty, TIOCGWINSZ, &w);
	if (a.row && row && !doubt && (row < a.row ? a.climbed >= row : row > a.row && a.climbed && view_folds(w.ws_col))) {
		doubt = now();
		later.known = 0;
	}
	if (a.edges && says.rows && (says.cols != a.cols || says.rows != a.rows) && !doubt) {
		doubt = now();
		broken = 1;
		later.known = 0;
	}
	if (a.have.known)
		has(a.have, a.edges && !says.rows);
	if (a.edges)
		says.rows = 0;
	if (a.frame)
		con.ack = a.frame;
	if (!a.row)
		cursorat = row;
	if (!a.row || !row || row == a.row)
		odd = 0;
	else if (!odd)
		odd = now();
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
		if (!memcmp(p + 2, ">|", 2))
			probe.wraps = n < 10 || memcmp(p + 4, "XTerm(", 6) != 0;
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
	case 'R':
		i = p[2] == '?';
		numbers(p + 2 + i, p + n - 1, v);
		/* also F3 with Shift and such: CSI 1 ; 2 R */
		if (!i && v[0][0] == 1 && v[1][0] > 1 && v[1][0] <= 16 && !probe.asking &&
		    (answers > 1 || !nasked || asked[0].row > 1))
			return 0;
		if (!answers && !probe.stuck) {
			/* the first one; it may come late */
			probe.row = v[0][0];
			probe.col = v[1][0];
			view_ask(answers = 1 + i);
		} else if (i && answers == 1) {
			view_ask(answers = 2);
		} else if (nasked) {
			gotsofar(v[0][0]);
		}
		return 1;
	case 't':
		if (v[0][0] == 6 && v[1][0] > 0 && v[2][0] > 0 && v[1][0] < 256 && v[2][0] < 256) {
			ch = v[1][0];
			cw = v[2][0];
		} else if (v[0][0] == 8) {
			says.rows = v[1][0];
			says.cols = v[2][0];
		}
		return 1;
	case 'u':
		return p[2] == '?';
	case 'y':
		if (v[0][0] == 1049)
			view_restores(v[1][0] == 1 || v[1][0] == 2);
		return 1;
	case 'n':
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
			one = focus = p[2] == 'I';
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

/* Waits until the terminal has got all that was written, so that what it has is known. */
static void
settle(void)
{
	struct pollfd p = { tty, POLLIN, 0 };
	double end = now() + SETTLE;

	flushtty(SETTLE);
	while (nasked && now() < end) {
		if (poll(&p, 1, end - now() + 1) > 0 && !readkeys())
			break;
		understand(0);
	}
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
	int simple = probe.simple = !term || !strcmp(term, "linux") || !strcmp(term, "dumb") || !strncmp(term, "vt", 2);
	struct pollfd p = { tty, POLLIN, 0 };
	double end = now() + PROBETIME;

	buf_printf(&ttyout, "\033[6n\033[?6n");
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
	/* (a terminal that does not know this question may write a letter) */
	buf_printf(&ttyout, "\033[H%s\033[H\033[J" ON, probe.simple ? "" : "\033[?1049$p");
	begun = 1;
}

static void
acknowledge(void)
{
	unsigned char b[4];

	if (!con.ack || ttyoff < ttyout.n || !con.ready)
		return;
	put32(b, con.ack);
	tell(M_ACK, b, 4);
	con.ack = 0;
}

/* The window did not get another size, but the cursor is not where it was put: somebody else wrote something there. All is
 * painted once more, but not again and again, if that does not help. */
static double
heal(double t)
{
	static double healed, rest = 1000;
	double until = MAX(odd + SIZED, healed + rest);
	int hadcols = cols, hadrows = rows;

	if (doubt > 0 && t < doubt + DOUBTED)
		return doubt + DOUBTED - t;
	if (doubt > 0) {
		/* (the window has the size it had) */
		doubt = broken = 0;
		if (later.known)
			have = later;
	}
	if (!odd || !begun)
		return -1;
	if (t < until)
		return until - t;
	odd = 0;
	getsize();
	if (cols != hadcols || rows != hadrows) {
		cols = hadcols;
		rows = hadrows;
		return -1;
	}
	rest = healed && t - healed < 4 * rest ? MIN(2 * rest, 600000) : 1000;
	healed = t;
	view_repaint(0, &ttyout);
	return -1;
}

/* When no answer comes, this is a terminal that cannot be asked. */
static double
overdue(double t)
{
	if (!nasked)
		return -1;
	if (t < asked[0].at + STUCK)
		return asked[0].at + STUCK - t;
	while (nasked)
		gotsofar(0);
	probe.stuck = 1;
	view_ask(answers = 0);
	return -1;
}

/* Nobody else paints it now. Rows that came back go up again, and what went up is not shown any more. */
static void
painthere(void)
{
	int lift;

	if (!view_left->alt) {
		view_skip(have.up);
		lift = view_unskip(have.back);
		view_lift(lift + (lift == have.back ? strays : 0), &ttyout);
	}
	view_repaint(0, &ttyout);
	if (!view_left->alt)
		have.up = view_has();
	have.back = strays = doubt = broken = 0;
	ours |= !view_left->alt;
}

/* The window has another size. What the terminal had before that the keeper has to know first, and what the terminal
 * did with it then. */
static void
tellsize(void)
{
	unsigned char b[22];
	int hadcols, hadrows, wascols = cols, wasrows = rows, tries = 0;
	unsigned i;
	Up none;

	cursorat = 0;

	do {
		getsize();
		hadcols = cols;
		hadrows = rows;
		if (answers && begun && !view_left->alt && nasked < LEN(asked)) {
			buf_printf(&ttyout, answers > 1 ? "\033[?6n" : "\033[6n");
			view_left->asked = ++nasked;
			asked[nasked-1] = (Asked){ .at = now() };
		}
		settle();
		getsize();
	} while ((cols != hadcols || rows != hadrows) && ++tries < 4);
	acknowledge();
	if (begun && (cols != wascols || rows != wasrows)) {
		turned |= view_left->alt;
		view_size(cols, rows);
		for (i = MAX((int)nedgy - LEN(edgy), 0); i < nedgy && edgy[i % LEN(edgy)].at < now() - EDGY; i++)
			;
		if (i < nedgy) {
			have = edgy[i % LEN(edgy)].had;
			doubt = broken = 1;
		}
		nedgy = 0;
	}
	if (cursorat && view_unknown() && !view_left->alt) {
		have.back = view_moved(cursorat, probe.wraps, doubt ? &none : &have.up);
		if (doubt) {
			/* (or it had other sizes in between, and the session has not heard of the rows that came back then. Some
			 * terminals also take rows back when the window gets smaller and the cursor is far up in it) */
			have.again = MAX(have.again, broken ? rows - 1 : have.back);
			have.back = !broken && cols > wascols ? cursorat - 1 : 0;
		} else {
			strays = MIN(view_strays(cols), have.back);
			have.back -= strays;
		}
	}
	doubt = doubt ? UNPAINTED : 0;
	ours = 0; /* (this says what came back since) */
	if (begun && view_unknown() && (!con.ready || !writing))
		painthere();
	if (!con.ready)
		return;
	put16(b, cols);
	put16(b + 2, rows);
	put16(b + 4, cw);
	put16(b + 6, ch);
	put32(b + 8, have.frame);
	put16(b + 12, have.up.lines);
	put16(b + 14, have.back);
	put32(b + 16, have.up.cells);
	put16(b + 20, have.again);
	tell(M_RESIZE, b, 22);
	con.resizes += writing;
	counted |= writing;
}

static void
resized(void)
{
	int hadcols = cols, hadrows = rows;

	getsize();
	if (told && cols == hadcols && rows == hadrows) {
		told = 0;
		return;
	}
	cols = hadcols;
	rows = hadrows;
	told = 0;
	tellsize();
	odd = 0;
}

/* ---- the worker ---- */

static void
signalled(int fd)
{
	struct signalfd_siginfo si;
	pid_t pid;

	while (read(fd, &si, sizeof(si)) == sizeof(si)) {
		if (si.ssi_signo == SIGWINCH) {
			resized();
		} else if (si.ssi_signo == SIGCONT) {
			/* it was stopped, and somebody else had the terminal */
			raw();
			buf_printf(&ttyout, ON);
			view_repaint(1, &ttyout);
		} else if (si.ssi_signo == SIGCHLD) {
			/* (that the connection is over, the connection says; at the beginning it also looks at the status) */
			while (begun && (pid = waitpid(-1, NULL, WNOHANG)) > 0)
				con.pid = pid == con.pid ? 0 : con.pid;
		} else {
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
sooner(double *wait, double ms)
{
	if (ms >= 0 && (*wait < 0 || ms < *wait))
		*wait = ms;
}

/* The first connection of --via: until somebody answers the terminal is as it was, for ssh's questions and complaints. */
static void
firstanswer(int signals)
{
	struct pollfd p[2];

	tcsetattr(tty, TCSANOW, &saved);
	connectagain();
	while (!con.ready) {
		sendout();
		p[0] = (struct pollfd){ con.fd, POLLIN | (con.off < con.out.n ? POLLOUT : 0), 0 };
		p[1] = (struct pollfd){ signals, POLLIN, 0 };
		if (poll(p, 2, -1) < 0 && errno != EINTR)
			leave("poll", strerror(errno), LOST);
		if (p[1].revents)
			signalled(signals);
		if (p[0].revents & ~POLLOUT)
			hearkeeper();
	}
	if (con.pid > 0 && waitpid(con.pid, NULL, WNOHANG) == con.pid)
		con.pid = 0; /* it had only to make the connection */
	raw();
}

static void
work(int signals)
{
	struct pollfd p[5];
	double t, wait;

	raw();
	getsize();
	ask();
	writing = !opt.view;
	if (opt.via)
		firstanswer(signals);
	view_size(cols, rows);
	if (opt.pictures)
		view_pictures(want);
	takescreen();
	if (opt.via) {
		understandkeeper(); /* what came with its first word */
	} else if (opt.from >= 0) {
		con.lost = con.heard = now();
		con.again = 0;
	} else {
		con.fd = opt.fd;
		say_hello();
	}
	for (;;) {
		t = now();
		wait = notice(t);
		flushtty(0);
		sooner(&wait, overdue(t));
		sooner(&wait, heal(t));
		acknowledge();
		sooner(&wait, watchline(t));
		sendout();
		sooner(&wait, keywait(t));
		if (con.fd < 0 && opt.from < 0)
			sooner(&wait, MAX(con.again - t, 0));
		p[0] = (struct pollfd){ tty, (unsure.n < UNSUREFULL ? POLLIN : 0) | (ttyoff < ttyout.n ? POLLOUT : 0), 0 };
		p[1] = (struct pollfd){ con.fd, (ttyout.n - ttyoff < TTYFULL ? POLLIN : 0) |
			(con.off < con.out.n ? POLLOUT : 0), 0 };
		p[2] = (struct pollfd){ signals, POLLIN, 0 };
		p[3] = (struct pollfd){ opt.from, POLLIN, 0 };
		p[4] = (struct pollfd){ con.err, POLLIN, 0 };
		if (poll(p, 5, wait < 0 ? -1 : (int)wait + 1) < 0 && errno != EINTR)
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
		if (p[4].revents)
			complaint();
		if (con.fd >= 0 && p[1].fd == con.fd && p[1].revents & ~POLLOUT)
			hearkeeper();
		else if (con.fd < 0 && opt.from < 0 && now() >= con.again)
			connectagain();
		if (p[3].revents)
			another();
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
	lastanswers(view_left->asked);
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
	        "         --fd N          a connection somebody else made\n"
	        "         --via COMMAND   a session on another machine: the command's input and output lead there\n"
	        "                         (ssh host ut-attach --stdio NAME). When the line breaks it is started again\n"
	        "         --from N        ... with the connections that come over the socket N\n"
	        "         --stdio         no terminal: only carry the session, for --via\n");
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
		} else if (!strcmp(a, "--stdio")) {
			opt.stdio = 1;
			continue;
		}
		if (!v)
			usage();
		if (!strcmp(a, "--fd"))
			opt.fd = atoi(v);
		else if (!strcmp(a, "--from"))
			opt.from = atoi(v);
		else if (!strcmp(a, "--via"))
			opt.via = v;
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
	if (argc - i > 1 || (argc - i > 0) + (opt.fd >= 0) + (opt.from >= 0) + (opt.via != NULL) > 1 || (opt.stdio && far()))
		usage();
	if (opt.fd < 0 && !far())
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
	if (opt.stdio) {
		if (opt.path && (opt.fd = where_connect(opt.path)) < 0) {
			fprintf(stderr, "ut-attach: %s: %s\n", opt.path, strerror(errno));
			return 1;
		}
		return stdio();
	}
	if ((tty = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK)) < 0 || tcgetattr(tty, &saved)) {
		fprintf(stderr, "ut-attach: this is for a terminal\n");
		return 1;
	}
	if (opt.path && (opt.fd = where_connect(opt.path)) < 0) {
		fprintf(stderr, "ut-attach: %s: %s\n", opt.path, strerror(errno));
		return 1;
	}
	if (opt.fd >= 0)
		fcntl(opt.fd, F_SETFD, FD_CLOEXEC);
	if (opt.from >= 0)
		fcntl(opt.from, F_SETFD, FD_CLOEXEC);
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
