/*
 * The keeper's loop (keeper.h says what a keeper is; the messages are in
 * notes/design.md, section 3). One process, one thread, one poll: it never
 * waits for anything else. What it cannot write now stays where it is until
 * poll says it can, and of every such place it is known how much it holds:
 *
 *   what a client sent       one message (1 MiB) and what came with it (64 KiB);
 *                            2 MiB of input that waits for the program
 *   what is for a client     256 KiB of answers and one message (16 MiB); of
 *                            the screen never more than the next frame. 64 MiB
 *                            for all of them together
 *   what is for the program  1 MiB, then only a little more is taken of every
 *                            client until the program reads; and 1 MiB of answers
 *
 * So a client that does not read, or never stops sending, costs that and
 * holds up nobody else. Nor does one that asks for a lot of work: answers from
 * the scrollback have COSTTIME in each turn of the loop, for all together, and
 * a search looks at FINDCELLS cells, then the others have their turn.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <termios.h>
#include <unistd.h>

#include "core.h"
#include "keeper.h"
#include "proto.h"
#include "sandbox.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) < (b) ? (b) : (a))
#define LEN(a) (int)(sizeof(a) / sizeof(a)[0])

enum {
	MOSTCLIENTS = 32,
	MOSTPEERS = 2 * MOSTCLIENTS,
	MOSTMARKS = 256,
	MOSTAHEAD = 16,
	LIGHT = 4096,            /* bytes on the way: so few hold up nothing, */
	HEAVY = 16384,           /* ... so many all that comes after them, on a slow line, */
	LIGHTTIME = 6,           /* ... and on any line, the bytes that need so many ms */
	HEAVYTIME = 25,
	READSIZE = 64 << 10,     /* of a client at a time */
	OUTFULL = 256 << 10,     /* so much not sent yet: nothing more is answered */
	ALLFULL = 64 << 20,      /* ... to all clients together: somebody has to go */
	INPUTFULL = 1 << 20,     /* so much not read by the program: no more is taken */
	INPUTLITTLE = 64 << 10,  /* ... but this, of those who did not fill it */
	INFULL = 2 * CLIENTMSG,  /* ... and so much is kept here, to get at the ACKs behind it */
	ROWSFULL = 4 << 20,      /* a ROWS message ends here, */
	MOSTFRAME = 8 << 20,     /* ... and a frame, after the row that goes beyond it. (A row can be 6 MB, see sendframe) */
	MOSTROWS = 2000,
	ROWSCELLS = 400000,      /* ... and as many as these fill: some ms for one answer */
	MOSTHITS = 1000,
	MOSTFIND = 1000,         /* bytes of a text that is looked for */
	FINDCELLS = 200000,      /* looked at in one turn: about 1 ms */
	/* a session's size. (A page that is folded to nothing must not break
	 * the whole scrollback into rows of one cell) */
	LEASTCOLS = 20,
	LEASTLINES = 4,
	MOSTCOLS = 1000,
	MOSTLINES = 500,
	MOSTCELLS = 250000,
	BURST = 3                /* frames that may go at once, before the pace holds them */
};
/* ms */
#define HELLOTIME 5000          /* for a client to say HELLO */
#define LEAVETIME 5000          /* for one that is sent away to read why */
#define READTIME 4              /* for the program's output, before the clients' turn */
#define DRAINTIME 500           /* for what an ended program left in the terminal */
#define COSTTIME 4              /* for ROWS and PICTURE in one turn, the clients of a turn together */
#define EVENTTIME 50            /* between two events for a client */
#define SIZETIME 5000           /* the size of one that left stays: it may be back at once */
#define AFTERTIME 5000          /* after the end, for a client that asks for rows still */
#define MODETIME 30             /* after output, to look if the terminal shows what is typed */
#define NOBODYTIME 2000         /* at most, between looks if somebody opened the terminal again */
/* After a keeper that died (opt.again) the terminal has a row more */
#define REDRAWLEAST 100         /* ... for so long at least, */
#define REDRAWREST 50           /* until the program has drawn and paused so long, */
#define REDRAWMOST 1000         /* or for so long, if it draws nothing */

/* What the scrollback of a client had with a frame, that the client says when it comes back. */
typedef struct {
	int client;                      /* its number */
	uint32_t frame, epoch, top;      /* as the frame said */
	Place at, screen;                /* where top is now, and the first row of its screen */
	Change change;                   /* ... of which this is another one by now */
} Had;

/* Who types: kept when the connection is lost, so that it can go on. */
typedef struct {
	unsigned char cid[16];
	int known;               /* the place is taken */
	unsigned long used;      /* when; the one not used for longest goes first */
	unsigned long acted;     /* as Client.acted */
	uint32_t got;            /* the last input serial taken from it, */
	uint32_t given;          /* given to the program, */
	double givenat;          /* (when the last of it was) */
	uint32_t read;           /* ... before the last look for output, */
	uint32_t settled;        /* ... and since long enough for an answer */
	uint64_t end;            /* core_given() when the program has all of it */
	size_t waiting;          /* the bytes of it, until then */
	Had had[2 * MOSTAHEAD + 2];      /* (as many as may be on their way when one connection ends, and in the next one) */
	unsigned nhad;
} Peer;

typedef struct {
	int fd;                  /* -1: the place is free */
	int number;              /* the parent's for it */
	int write;               /* it may type: the parent says so and it wants to */
	int ready;               /* it said HELLO */
	int leaving;             /* nothing more is read from it, it goes when all is sent */
	int toldend;             /* it had END: it may still ask, but that is all */
	Find *find;              /* a search that is going on, */
	uint32_t findnumber;     /* ... as the client calls it */
	int stuck;               /* its next message has to wait until its answer has room: the kind */
	int held;                /* input that waits for the program: the kind of the first message, */
	size_t heldsize;         /* ... and how long that is; */
	size_t kept;             /* all of it is at the beginning of in */
	int eof;
	double since;            /* when it came, or began to leave */
	char name[128];
	int push;
	int keeps;               /* it goes on with its own scrollback when the rows get other numbers, see shadow_keep */
	unsigned char resizes;   /* so many times it said that its window has another size */
	int has;                 /* it was here before: its own scrollback has the rows */
	uint32_t epoch, top;     /* ... of this epoch before this one */
	Peer *peer;              /* NULL: it does not type */
	int cols, rows, cw, ch;  /* its window; cols 0: it takes the size there is */
	unsigned long acted;     /* when it typed, resized or got the focus last (a count) */
	int focused;
	Buf in, out;
	size_t off;              /* out.p[0..off) went out */
	double clear;            /* when all of it had gone out last */
	/* what it shows */
	Shadow *shadow;
	int dirty;               /* there may be something new since its last frame */
	uint32_t sent, acked;    /* frames */
	double sentat[MOSTAHEAD];
	uint32_t sentsize[MOSTAHEAD]; /* their bytes; 0: it changed nothing */
	uint32_t sentwith[MOSTAHEAD]; /* all the bytes on the way then, its own among them */
	double quickest, perbyte; /* the shortest round trip, and what a byte on the way adds to it (ms) */
	double last;             /* when the last one went */
	double credit, creditat; /* how many may go at once, and since when that is so */
	double roundtrip;        /* smoothed; 0: not known yet */
	uint32_t written, settled; /* as told in the last frame */
	uint32_t answered;       /* input that had a frame after the program had time to answer */
	int secret;
	/* what it knows besides */
	int telltitle, tellclients;
	unsigned bells;
	double lastevent;
} Client;

/* An input message on its way through the terminal's queue, then waiting for
 * the program to answer it. */
typedef struct {
	Peer *peer;
	uint32_t serial;
	uint64_t end;            /* given when core_given() is there */
	double at;               /* when it was given; 0: not yet */
} Mark;

static struct keeper_options opt;
static Client clients[MOSTCLIENTS];
static Peer peers[MOSTPEERS];
static Mark marks[MOSTMARKS];
static int nmarks;
static unsigned long actions;    /* counts what clients do, to know who was last */

/* the size's owner left: it stays until then, unless somebody else acts */
static double sizeuntil;
static unsigned long sizeacted;
/* there was a keeper before this one: since then the terminal has a row more */
static double redraw;
static double wrote;             /* when the program printed something last */

static struct {
	Buf in, out;
	size_t off;
	int fds[8], nfds;        /* handed over, their message not read yet */
	int gone;
	double last;             /* when it was told something */
	char told[4 * sizeof(front.title)]; /* what: all of it, or it would look new each time */
} parent;

static char title[sizeof(front.title)];
static int over;                 /* the program ended (or the session is ended) */
static char status[64];          /* ... END's JSON */
static double overuntil;
static int hurry;                /* ... and nobody is waited for */
static double cost;              /* ms that answers took in this turn */
static int anew;                 /* a frame for one client changed what all the others show */
static int turn;                 /* the client whose turn is first: the one after the last that had a costly answer */
static int seen;                 /* a client was there to see the end */

static int secret;               /* the terminal takes a line and does not show it: a password */
static double secretat;          /* when to look at that again; 0: not before something happens */

static double
least(double a, double b)
{
	return a < b ? a : b;
}

static void
limit(int *v, int low, int high)
{
	*v = MIN(MAX(*v, low), high);
}

/* ---- sending ---- */

static void
sendaway(Client *c, double t)
{
	if (c->leaving)
		return;
	c->leaving = 1;
	c->since = t;
}

/* The client did something it may not, or cannot stay. */
static void
complain(Client *c, const char *why, const char *code, double t)
{
	size_t at = msg_begin(&c->out, K_ERROR);

	buf_printf(&c->out, "{\"error\":\"%s\"%s%s%s}", why, code ? ",\"code\":\"" : "",
	           code ? code : "", code ? "\"" : "");
	msg_end(&c->out, at);
	sendaway(c, t);
}

static size_t
pending(const Client *c)
{
	return c->out.n - c->off;
}

/* As much as the socket takes. */
static void
sendout(int fd, Buf *b, size_t *off, int *broken)
{
	struct iovec v;
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
	ssize_t r;

	while (*off < b->n) {
		v.iov_base = b->p + *off;
		v.iov_len = b->n - *off;
		r = sendmsg(fd, &m, MSG_DONTWAIT | MSG_NOSIGNAL);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 && (errno == EAGAIN || errno == ENOBUFS))
			return;
		if (r <= 0) {
			*broken = 1;
			break;
		}
		*off += r;
	}
	*off = b->n = 0;
	if (b->cap > READSIZE) {
		free(b->p);
		memset(b, 0, sizeof(*b));
	}
}

/* ---- who is there ---- */

static int
present(const Client *c)
{
	return c->fd >= 0 && c->ready && !c->leaving;
}

static void
everybody(int events)
{
	int i;

	for (i = 0; i < LEN(clients); i++) {
		clients[i].dirty = 1;
		clients[i].tellclients |= events;
	}
}

static Peer *
findpeer(const unsigned char *cid, int *back)
{
	Peer *p, *old = NULL;
	int i, k;

	for (i = 0; i < LEN(peers); i++) {
		p = &peers[i];
		if (p->known && !memcmp(p->cid, cid, sizeof(p->cid))) {
			*back = 1;
			return p;
		}
		for (k = 0; k < LEN(clients) && !(clients[k].fd >= 0 && clients[k].peer == p); k++)
			;
		if (k == LEN(clients) && (!old || (old->known && (!p->known || p->used < old->used))))
			old = p;
	}
	*back = 0;
	for (i = k = 0; i < nmarks; i++) {
		if (marks[i].peer != old)
			marks[k++] = marks[i];
	}
	nmarks = k;
	memset(old, 0, sizeof(*old));
	memcpy(old->cid, cid, sizeof(old->cid));
	old->known = 1;
	return old;
}

/* This client is the one whose size counts now. */
static void
act(Client *c)
{
	c->acted = ++actions;
	if (c->peer)
		c->peer->acted = c->acted;
}

static void
setfocus(Client *c, int in)
{
	int i, before = 0, now = 0;

	for (i = 0; i < LEN(clients); i++)
		before |= clients[i].fd >= 0 && clients[i].focused;
	c->focused = in;
	for (i = 0; i < LEN(clients); i++)
		now |= clients[i].fd >= 0 && clients[i].focused;
	if (now != before)
		core_focus(now);
}

/* The client whose window the session fits: the last that did something. */
static Client *
sizeowner(void)
{
	Client *c, *o = NULL;

	for (c = clients; c < clients + LEN(clients); c++) {
		if (present(c) && c->write && c->cols && (!o || c->acted > o->acted))
			o = c;
	}
	return o;
}

static void
newclient(int fd, int write, int number, double t)
{
	Client *c;
	int broken = 0;

	for (c = clients; c < clients + MIN(opt.clients, LEN(clients)) && c->fd >= 0; c++)
		;
	if (c == clients + MIN(opt.clients, LEN(clients))) {
		Client none = { .fd = fd };

		complain(&none, "this session has as many clients as it can have", "limit", t);
		sendout(fd, &none.out, &none.off, &broken);
		free(none.out.p);
		close(fd);
		return;
	}
	memset(c, 0, sizeof(*c));
	c->fd = fd;
	c->write = write;
	c->number = number;
	c->since = t;
}

static void
dropclient(Client *c, double t)
{
	int was = c->ready;

	if (c == sizeowner()) {
		sizeuntil = t + SIZETIME;
		sizeacted = c->acted;
	}
	if (c->focused)
		setfocus(c, 0);
	close(c->fd);
	shadow_free(c->shadow);
	find_free(c->find);
	free(c->in.p);
	free(c->out.p);
	memset(c, 0, sizeof(*c));
	c->fd = -1;
	if (was) {
		for (c = clients; c < clients + LEN(clients); c++)
			c->tellclients = 1;
	}
}

/* ---- what clients say ---- */

typedef struct {
	int v, cols, rows, cw, ch, write, push, keeps, focus, up, cells, back, again, cid, theme, has;
	uint32_t epoch, top, frame;
	unsigned char id[16];
	char name[128];
	uint32_t colour[3];      /* fg, bg, cursor */
} Hello;

static int
hexbyte(const char *s)
{
	static const char digits[] = "0123456789abcdef";
	const char *a = memchr(digits, s[0] | 32, 16), *b = memchr(digits, s[1] | 32, 16);

	return a && b ? (a - digits) << 4 | (b - digits) : -1;
}

static void
hellomember(void *arg, const char *name, int kind, const char *text, double num)
{
	static const char *const colours[] = { "theme.fg", "theme.bg", "theme.cursor" };
	Hello *h = arg;
	int n = num >= 0 && num < 1e9 ? num : 0, i, b;

	if (kind == 'n' && !strcmp(name, "v")) {
		h->v = n;
	} else if (kind == 'n' && !strcmp(name, "cols")) {
		h->cols = n;
	} else if (kind == 'n' && !strcmp(name, "rows")) {
		h->rows = n;
	} else if (kind == 'n' && !strcmp(name, "cw")) {
		h->cw = n;
	} else if (kind == 'n' && !strcmp(name, "ch")) {
		h->ch = n;
	} else if (kind == 'n' && !strcmp(name, "push")) {
		h->push = n;
	} else if (kind == 'n' && num >= 0 && num <= UINT32_MAX && !strcmp(name, "epoch")) {
		h->epoch = num;
		h->has |= 1;
	} else if (kind == 'n' && num >= 0 && num <= UINT32_MAX && !strcmp(name, "top")) {
		h->top = num;
		h->has |= 2;
	} else if (kind == 'n' && num >= 0 && num <= UINT32_MAX && !strcmp(name, "frame")) {
		h->frame = num;
	} else if (kind == 'b' && !strcmp(name, "write")) {
		h->write = n;
	} else if (kind == 'b' && !strcmp(name, "keeps")) {
		h->keeps = n;
	} else if (kind == 'b' && !strcmp(name, "focus")) {
		h->focus = n;
	} else if (kind == 'n' && num >= 0 && num < 1e5 && !strcmp(name, "up")) {
		h->up = num;
	} else if (kind == 'n' && num >= 0 && num < 1e9 && !strcmp(name, "cells")) {
		h->cells = num;
	} else if (kind == 'n' && num >= 0 && num < 1e5 && !strcmp(name, "back")) {
		h->back = num;
	} else if (kind == 'n' && num >= 0 && num < 1e5 && !strcmp(name, "again")) {
		h->again = num;
	} else if (kind == 's' && !strcmp(name, "name")) {
		snprintf(h->name, sizeof(h->name), "%s", text);
	} else if (kind == 's' && !strcmp(name, "cid") && strlen(text) == 32) {
		h->cid = 1;
		for (i = 0; i < 16; i++) {
			if ((b = hexbyte(text + 2 * i)) < 0)
				h->cid = 0;
			h->id[i] = b;
		}
	} else if (kind == 's') {
		for (i = 0; i < 3; i++) {
			if (!strcmp(name, colours[i]) && !core_colour(text, &h->colour[i]))
				h->theme |= 1 << i;
		}
	}
}

/* A window's size as it may be. */
static void
setwindow(Client *c, int cols, int rows, int cw, int ch)
{
	c->cols = cols;
	c->rows = rows;
	if (cols && rows) {
		limit(&c->cols, LEASTCOLS, MOSTCOLS);
		limit(&c->rows, LEASTLINES, MIN(MOSTLINES, MOSTCELLS / c->cols));
	} else {
		c->cols = c->rows = 0;
	}
	c->cw = MIN(cw, 255);
	c->ch = MIN(ch, 255);
}

/* What it has with this frame, should it be the last one that it got. */
static void
remember(Client *c, uint32_t frame, uint32_t epoch, uint32_t top, Place at, Place screen, Change change)
{
	Had *l = &c->peer->had[c->peer->nhad++ % LEN(c->peer->had)];

	*l = (Had){ c->number, frame, epoch, top, at, screen, change };
	core_follow(&l->at);
	core_follow(&l->screen);
	change_watch(&l->change, 1);
}

/* A client that keeps its scrollback is here again: it gets what is new since the frame that it says. */
static int
resume(Client *c, const Hello *h)
{
	Had *had = NULL, *l;
	int i;

	if (h->has != 3)
		return 0;
	change_look();
	for (i = 0; c->peer && i < LEN(c->peer->had); i++) {
		l = &c->peer->had[i];
		if (l->client && l->epoch == h->epoch && l->top == h->top && (!had || l->frame == h->frame))
			had = l;
	}
	if (!core_resume(c->shadow, had ? core_epoch() : h->epoch, had ? had->at : (Place){ h->top, 0 }))
		return 0;
	if (had) {
		shadow_back(c->shadow, had->at, &had->change);
		shadow_moved(c->shadow, had->screen, (Moved){ h->up, h->cells, h->back, h->again, c->cols });
		remember(c, 0, h->epoch, h->top, had->at, had->screen, had->change);
	}
	return 1;
}

static const char *
hello(Client *c, const unsigned char *p, size_t n, double t)
{
	Hello h = { .write = 1, .colour = { 0xe5e5e5, 0x000000, 0xcccccc } };
	int i, back = 0, again = 0;
	size_t at;

	if (json_read(p, n, hellomember, &h))
		return "HELLO is no JSON";
	if (h.v != 1)
		return "HELLO of another version";
	c->write = c->write && h.write;
	if (c->write && !h.cid)
		return "HELLO without a cid";
	snprintf(c->name, sizeof(c->name), "%s", h.name);
	c->push = h.push;
	c->keeps = h.push > 0 && h.keeps;
	c->has = h.has == 3 && !c->keeps;
	c->epoch = h.epoch;
	c->top = h.top;
	setwindow(c, h.cols, h.rows, h.cw, h.ch);
	if (c->write) {
		c->peer = findpeer(h.id, &back);
		c->peer->used = ++actions;
		/* the same one again: what it had before is lost */
		for (i = 0; i < LEN(clients); i++) {
			if (&clients[i] != c && clients[i].fd >= 0 && clients[i].peer == c->peer) {
				clients[i].peer = NULL;
				clients[i].write = 0;
				complain(&clients[i], "this client connected again", "again", t);
			}
		}
		if (back)
			c->acted = c->peer->acted;
		else
			act(c);
		if (h.theme)
			core_theme(h.colour[0], h.colour[1], h.colour[2]);
	}
	if (c->write && h.focus)
		setfocus(c, 1);
	c->ready = c->dirty = c->telltitle = 1;
	c->bells = front.bells;
	c->shadow = shadow_new();
	c->perbyte = (double)HEAVYTIME / HEAVY;
	if (c->keeps) {
		shadow_keep(c->shadow);
		again = resume(c, &h);
	}
	c->credit = BURST;
	c->creditat = c->last = t;
	everybody(1);

	at = msg_begin(&c->out, K_WELCOME);
	buf_printf(&c->out, "{\"v\":1,\"id\":");
	json_text(&c->out, opt.id, strlen(opt.id));
	buf_printf(&c->out, ",\"name\":");
	json_text(&c->out, opt.name, strlen(opt.name));
	buf_printf(&c->out, ",\"write\":%s,\"client\":%d,\"got\":%u,\"unicode\":\"17.0\"",
	           c->write ? "true" : "false", c->number, c->peer ? c->peer->got : 0);
	if (opt.term) {
		buf_printf(&c->out, ",\"term\":");
		json_text(&c->out, opt.term, strlen(opt.term));
	}
	if (c->keeps)
		buf_printf(&c->out, ",\"resumed\":%s", again ? "true" : "false");
	buf_printf(&c->out, "}");
	msg_end(&c->out, at);
	return NULL;
}

/* Its window has another size. */
static void
resized(Client *c, const unsigned char *p, size_t n)
{
	Had *had = NULL, *l;
	uint32_t frame = c->acked;
	Moved m = { 0 };
	int i;

	setwindow(c, get16(p), get16(p + 2), get16(p + 4), get16(p + 6));
	act(c);
	if (!c->keeps)
		return;
	if (n > 8) {
		frame = get32(p + 8);
		m = (Moved){ get16(p + 12), get32(p + 16), get16(p + 14), get16(p + 20), c->cols };
	}
	/* The frames that are still on their way do not know of this one: it takes nothing from them, neither for its
	 * screen nor for its scrollback. */
	c->resizes++;
	change_look();
	for (i = 0; i < LEN(c->peer->had); i++) {
		l = &c->peer->had[i];
		if (l->client == c->number && l->frame > frame)
			l->client = 0;
		else if (l->client == c->number && (!had || l->frame > had->frame))
			had = l;
	}
	if (had) {
		shadow_back(c->shadow, had->at, &had->change);
		shadow_moved(c->shadow, had->screen, m);
	} else {
		shadow_anew(c->shadow);
	}
	/* it waits for one that knows of this, whatever is in it */
	shadow_forget(c->shadow);
	c->dirty = 1;
}

/* Input was put into the terminal's queue. When there are too many to
 * remember one by one, the last one stands for those before it. */
static void
mark(Peer *p, uint32_t serial, uint64_t end)
{
	if (nmarks == MOSTMARKS && marks[nmarks-1].peer != p) {
		if (marks[0].serial > marks[0].peer->settled)
			marks[0].peer->settled = marks[0].serial;
		memmove(marks, marks + 1, --nmarks * sizeof(*marks));
	}
	if (nmarks < MOSTMARKS)
		nmarks++;
	marks[nmarks-1] = (Mark){ p, serial, end, 0 };
}

/* What of it the program has, and has had long enough. */
static void
settle(double t, double *wait)
{
	uint64_t given = core_given();
	int i, k;

	for (i = k = 0; i < nmarks; i++) {
		Mark *m = &marks[i];

		if (!m->at && given >= m->end) {
			m->at = t;
			m->peer->given = m->serial;
			m->peer->givenat = t;
		}
		if (m->at && t - m->at >= opt.settle) {
			m->peer->settled = m->serial;
			continue;
		}
		if (m->at)
			*wait = least(*wait, m->at + opt.settle - t);
		marks[k++] = *m;
	}
	nmarks = k;
}

/*
 * Whether a password is being asked: the terminal itself takes a line and does
 * not show it. Nobody tells us when a program changes that, but it does so
 * around its output or before it reads: so that is when we look, and a moment
 * after.
 */
static void
looksecret(void)
{
	struct termios s;

	if (!over && !ioctl(opt.master, TCGETS, &s))
		secret = (s.c_lflag & (ICANON | ECHO)) == ICANON;
}

static const char *
input(Client *c, int kind, unsigned char *p, size_t n)
{
	Peer *of = c->peer;
	uint32_t serial;

	if (n < 4 || !(serial = get32(p)))
		return "input without a serial";
	/* from one that may only watch: as if it had not come */
	if (!of || over)
		return NULL;
	if (of->got && serial <= of->got)
		return NULL; /* it did not know that this one had arrived */
	if (of->got && serial != of->got + 1)
		return "input is missing";
	of->got = serial;
	looksecret();
	of->waiting = n - 4 + (core_given() < of->end ? of->waiting : 0);
	if (kind == M_PASTE)
		of->end = core_paste((char *)p + 4, n - 4);
	else
		of->end = core_type((char *)p + 4, n - 4);
	mark(of, serial, of->end);
	act(c);
	return NULL;
}

static void
answerrows(Client *c, uint32_t epoch, uint32_t first, uint32_t count)
{
	uint32_t now, oldest, end, n, done = 0;
	size_t at = msg_begin(&c->out, K_ROWS), head = c->out.n;
	int cols, rows;

	buf_more(&c->out, 12);
	core_rows(&now, &oldest, &end);
	core_size(&cols, &rows);
	if (epoch == now) {
		count = MIN(count, (uint32_t)MIN(MOSTROWS, ROWSCELLS / cols));
		if (first - oldest > end - oldest) { /* (it may have counted past 2^32) */
			n = MIN(oldest - first, count);
			first = oldest;
			count -= n;
		}
		count = MIN(count, end - first);
		while (done < count && c->out.n - head < ROWSFULL && !frame_rows(epoch, first + done, 1, &c->out))
			done++;
	}
	put32(c->out.p + head, now);
	put32(c->out.p + head + 4, first);
	put32(c->out.p + head + 8, done);
	msg_end(&c->out, at);
}

/* What the search has found: all, or so far when the client looks for something else now. */
static void
answerfind(Client *c)
{
	const Hit *hits;
	uint32_t total;
	int i, found = find_hits(c->find, &hits, &total);
	size_t at = msg_begin(&c->out, K_FOUND);
	unsigned char *p = buf_more(&c->out, 8 + 8 * (size_t)found);

	put32(p, c->findnumber);
	put32(p + 4, total);
	for (i = 0, p += 8; i < found; i++, p += 8) {
		put32(p, hits[i].row);
		put16(p + 4, hits[i].col);
		put16(p + 6, hits[i].cells);
	}
	msg_end(&c->out, at);
	find_free(c->find);
	c->find = NULL;
}

/* One of the searches goes on a little, the clients take turns. Whether there is still one. */
static int
search(void)
{
	static int next;
	int i, k, it = 0, going = 0;

	for (i = LEN(clients) - 1; i >= 0; i--) {
		k = (next + i) % LEN(clients);
		if (clients[k].fd >= 0 && clients[k].find)
			it = k, going++;
	}
	if (!going)
		return 0;
	next = it + 1;
	if (find_go(clients[it].find, FINDCELLS)) {
		answerfind(&clients[it]);
		going--;
	}
	return going > 0;
}

/*
 * What a byte costs on this line: a frame that had so many bytes on the way
 * with it was answered so much later than the quickest one. The lowest prices
 * count. A frame that was lost and sent again says nothing about the line, and
 * on a line that is taken for a slow one only one goes at a time: then nothing
 * follows it that tells TCP at once that something of it was lost.
 */
static void
learn(Client *c, double took, uint32_t bytes)
{
	double price;

	if (!c->quickest)
		c->quickest = took;
	c->quickest = MIN(took, c->quickest + (took - c->quickest) / 256);
	if (bytes > LIGHT) {
		price = (took - c->quickest) / bytes;
		c->perbyte = MIN(price, c->perbyte + (price - c->perbyte) / 32);
	}
}

static const char *
ack(Client *c, uint32_t number, double t)
{
	double took;

	if (number > c->sent)
		return "ACK of a frame that was not sent";
	if (number <= c->acked)
		return NULL;
	/* a page that was hidden answers late: that says nothing about the way */
	took = t - c->sentat[number % MOSTAHEAD];
	if (took < 2000) {
		c->roundtrip = c->roundtrip ? c->roundtrip * 7 / 8 + took / 8 : took;
		learn(c, took, c->sentwith[number % MOSTAHEAD]);
	}
	c->acked = number;
	seen |= c->toldend && c->acked == c->sent;
	return NULL;
}

/* This client had an answer that takes its time (t: when the turn began). */
static void
costly(const Client *c, double t)
{
	cost = ms() - t;
	turn = (c - clients + 1) % LEN(clients);
}

/* One message. What is wrong with it, or NULL. */
static const char *
message(Client *c, int kind, unsigned char *p, size_t n, double t)
{
	size_t at;

	if (!c->ready)
		return kind == M_HELLO ? hello(c, p, n, t) : "HELLO comes first";
	if (kind == M_ROWS || kind == M_FIND || kind == M_PICTURE)
		c->since = t; /* (only counts after the end) */
	switch (kind) {
	case M_INPUT:
	case M_PASTE:
		return input(c, kind, p, n);
	case M_RESIZE:
		if (n != 8 && n != 22)
			break;
		if (c->write)
			resized(c, p, n);
		return NULL;
	case M_ACK:
		if (n != 4)
			break;
		return ack(c, get32(p), t);
	case M_ROWS:
		if (n != 12)
			break;
		answerrows(c, get32(p), get32(p + 4), get32(p + 8));
		costly(c, t);
		return NULL;
	case M_PING:
		if (n != 4)
			break;
		at = msg_begin(&c->out, K_PONG);
		memcpy(buf_more(&c->out, 4), p, 4);
		msg_end(&c->out, at);
		return NULL;
	case M_FOCUS:
		if (n != 1 || p[0] > 1)
			break;
		if (c->write && !over) {
			setfocus(c, p[0]);
			if (p[0])
				act(c);
		}
		return NULL;
	case M_PICTURE:
		if (n != 4)
			break;
		at = msg_begin(&c->out, K_PICTURE);
		memcpy(buf_more(&c->out, 4), p, 4);
		gr_picture(get32(p), &c->out);
		msg_end(&c->out, at);
		costly(c, t);
		return NULL;
	case M_FIND:
		if (n < 5 || n > 5 + MOSTFIND)
			break;
		if (c->find)
			answerfind(c);
		c->findnumber = get32(p);
		c->find = find_new((char *)p + 5, n - 5, p[4] & 1, MOSTHITS);
		return NULL;
	default:
		return "a message of no known kind";
	}
	return "a message that is too long or too short";
}

static int
isinput(int kind)
{
	return kind == M_INPUT || kind == M_PASTE;
}

/* Whether a message of n bytes has to wait until there is room for what it
 * brings. (Somebody who types does not wait for one who pasted a book.) */
static int
mustwait(const Client *c, int kind, size_t n)
{
	const Peer *of = c->peer;

	switch (kind) {
	case M_INPUT:
	case M_PASTE:
		return of && !over && core_waiting() > INPUTFULL &&
			n + (core_given() < of->end ? of->waiting : 0) > INPUTLITTLE;
	case M_ROWS:
	case M_PICTURE:
		if (cost > COSTTIME)
			return 1;
		/* fallthrough */
	case M_FIND:
	case M_PING:
		return pending(c) > OUTFULL;
	}
	return 0; /* it has no answer */
}

/* Whether this client has something that could go on now. */
static int
cango(const Client *c)
{
	return (c->held && !mustwait(c, c->held, c->heldsize)) || (c->stuck && !mustwait(c, c->stuck, 0));
}

/* Whether more is to be read of it. */
static int
listens(const Client *c)
{
	return !c->leaving && !c->eof && !c->stuck && (!c->held || c->in.n < INFULL);
}

/*
 * The whole messages in p, in their order. What cannot be done yet is moved
 * to the front: how many bytes that is. Input may have to wait for the
 * program, but what comes behind it does not: a client whose ACKs and PINGs
 * waited too would see nothing more, and take the connection for lost.
 */
static size_t
messages(Client *c, unsigned char *p, size_t n, double t)
{
	const char *wrong;
	size_t at, kept;
	uint32_t len;
	int kind;

	if (!c->held || cango(c))
		c->held = c->kept = 0;
	c->stuck = 0;
	for (at = kept = c->kept; !c->leaving && n - at >= 4; at += 4 + len) {
		len = get32(p + at);
		if (len < 1 || len > CLIENTMSG) {
			complain(c, "a message that is too long or too short", NULL, t);
			break;
		}
		if (n - at - 4 < len)
			break;
		kind = p[at + 4];
		if (isinput(kind) && (c->held || mustwait(c, kind, len))) {
			if (!c->held) {
				c->held = kind;
				c->heldsize = len;
			}
			memmove(p + kept, p + at, 4 + len);
			kept += 4 + len;
		} else if (mustwait(c, kind, len)) {
			c->stuck = kind;
			break;
		} else if ((wrong = message(c, kind, p + at + 5, len - 1, t))) {
			complain(c, wrong, NULL, t);
		}
	}
	c->kept = kept;
	memmove(p + kept, p + at, n - at);
	return kept + n - at;
}

static void
listen_(Client *c, double t)
{
	static unsigned char buf[READSIZE];
	struct iovec v = { buf, sizeof(buf) };
	/* (descriptors a client sends along are never taken) */
	struct msghdr m = { .msg_iov = &v, .msg_iovlen = 1 };
	ssize_t r = recvmsg(c->fd, &m, MSG_DONTWAIT);
	size_t left;

	if (r < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (r <= 0) {
		c->eof = 1;
		return;
	}
	if (!c->in.n) {
		left = messages(c, buf, r, t);
		if (left && !c->leaving)
			memcpy(buf_more(&c->in, left), buf, left);
		return;
	}
	memcpy(buf_more(&c->in, r), buf, r);
}

/* What is there already of a client's messages, when more came or there is
 * room again for what waited. */
static void
goon(Client *c, double t)
{
	if (!c->in.n || c->leaving)
		return;
	c->in.n = messages(c, c->in.p, c->in.n, t);
	if (!c->in.n) {
		free(c->in.p);
		memset(&c->in, 0, sizeof(c->in));
	}
}

/* ---- what clients are told ---- */

/* An event's JSON is put together by who calls: from here to msg_end. */
static size_t
event(Client *c, double t)
{
	c->lastevent = t;
	return msg_begin(&c->out, K_EVENT);
}

static void
tellclients(Client *c, double t)
{
	size_t at = event(c, t);
	const char *comma = "";
	int i;

	buf_printf(&c->out, "{\"clients\":[");
	for (i = 0; i < LEN(clients); i++) {
		if (!present(&clients[i]))
			continue;
		buf_printf(&c->out, "%s{\"n\":%d,\"name\":", comma, clients[i].number);
		json_text(&c->out, clients[i].name, strlen(clients[i].name));
		buf_printf(&c->out, ",\"write\":%s}", clients[i].write ? "true" : "false");
		comma = ",";
	}
	buf_printf(&c->out, "]}");
	msg_end(&c->out, at);
}

/* Title, bell and who is there: what they are now, not every one that was. */
static void
events(Client *c, double t, double *wait)
{
	size_t at;

	if (!c->telltitle && !c->tellclients && c->bells == front.bells)
		return;
	if (t - c->lastevent < EVENTTIME) {
		*wait = least(*wait, c->lastevent + EVENTTIME - t);
		return;
	}
	if (c->telltitle && (title[0] || c->telltitle > 1)) {
		at = event(c, t);
		buf_printf(&c->out, "{\"title\":");
		json_text(&c->out, title, strlen(title));
		buf_printf(&c->out, "}");
		msg_end(&c->out, at);
	}
	if (c->tellclients)
		tellclients(c, t);
	if (c->bells != front.bells) {
		at = event(c, t);
		buf_printf(&c->out, "{\"bell\":1}");
		msg_end(&c->out, at);
	}
	c->telltitle = c->tellclients = 0;
	c->bells = front.bells;
}

/* A program set the clipboard: for the client that did something last, as it
 * is what somebody did there that made it. */
static void
tellclip(double t)
{
	char *text = core_clip();
	Client *c, *to = NULL;
	size_t at;

	for (c = clients; text && c < clients + LEN(clients); c++) {
		if (present(c) && c->write && (!to || c->acted > to->acted))
			to = c;
	}
	if (to && pending(to) <= OUTFULL) {
		at = event(to, t);
		buf_printf(&to->out, "{\"clip\":");
		json_text(&to->out, text, strlen(text));
		buf_printf(&to->out, "}");
		msg_end(&to->out, at);
	}
	free(text);
}

/* ms between two frames while output keeps coming */
static double
interval(const Client *c)
{
	return MAX(MAX(opt.interval, 0), c->roundtrip * MAX(opt.roundtrip, 0) / 100);
}

/* Of the frames on the way to this client: how many change something, and
 * their bytes. */
static uint32_t
onway(const Client *c, uint32_t *bytes)
{
	uint32_t i, size, some = 0;

	*bytes = 0;
	for (i = 0; i < MIN(c->sent - c->acked, MOSTAHEAD); i++) {
		size = c->sentsize[(c->sent - i) % MOSTAHEAD];
		some += size > 0;
		*bytes += size;
	}
	return some;
}

/* Whether a frame may bring an answer to this client's input: there is some
 * that the program has had time for since, and that had no frame yet. (In a
 * flood there is always something new, but not at once that.) If only later,
 * *wait says when. */
static int
answers(const Client *c, double t, double *wait)
{
	double left;

	if (!c->peer || c->peer->given == c->answered)
		return 0;
	left = c->peer->givenat + MAX(opt.interval, 0) - t;
	if (left > 0)
		*wait = least(*wait, left);
	return left <= 0;
}

/*
 * Whether one more frame may be on its way to this client; else an ACK, or
 * room in its socket, wakes us. changes: it does not only say that input has
 * settled.
 *
 * On a long way those that may be there (opt.ahead) mostly are when a key is
 * typed, and its answer would wait for one of them to be acknowledged. So one
 * more may go for an answer, and any number while all of them together are few
 * bytes. But large frames fill a slow line, and what comes after them waits
 * behind them: while so much is on the way that the line is busy with it for
 * long, nothing else goes.
 */
static int
hasroom(const Client *c, int changes, int answer)
{
	uint32_t bytes, n = onway(c, &bytes), ahead = opt.ahead;
	double busy = bytes * c->perbyte;

	if (pending(c) || c->sent - c->acked >= MOSTAHEAD || (bytes > HEAVY && busy > HEAVYTIME))
		return 0;
	return !changes || n < ahead || (answer && (n == ahead || bytes <= LIGHT || busy <= LIGHTTIME));
}

/* Whether somebody would get a frame now if there was something new. */
static int
wanted(double t)
{
	const Client *c;
	double later = HUGE_VAL;
	int answer;

	for (c = clients; c < clients + LEN(clients); c++) {
		if (!present(c))
			continue;
		answer = answers(c, t, &later);
		if (hasroom(c, 1, answer) && (answer || t - c->last >= interval(c)))
			return 1;
	}
	return 0;
}

/*
 * Whether a frame may go to this client now; if only later, *wait is brought
 * down to when.
 *
 * When the program has nothing more to say, a frame goes at once, so that a
 * key's answer has no delay. But programs that print a lot do it in pieces,
 * and are often not done when all is read: only a few frames may go at once,
 * then one every interval.
 */
static int
mayframe(Client *c, double t, int more, double *wait)
{
	double every = interval(c), left, later = HUGE_VAL;
	int answer;

	if (!c->dirty && !(c->peer && c->peer->settled != c->settled) && c->secret == secret)
		return 0;
	answer = answers(c, t, &later);
	if (!hasroom(c, c->dirty, answer)) {
		if (hasroom(c, c->dirty, 1))
			*wait = least(*wait, later);
		return 0;
	}
	if (core_sync(&left)) {
		*wait = least(*wait, left);
		return 0;
	}
	if (every <= 0 || answer)
		return 1;
	c->credit = MIN(BURST, c->credit + (t - c->creditat) / every);
	c->creditat = t;
	left = more ? c->last + every - t : (1 - c->credit) * every;
	if (left <= 0)
		return 1;
	*wait = least(*wait, least(left, later));
	return 0;
}

/*
 * cut: after the row with which it has so many bytes the frame ends, and the
 * next one goes on there. 0: all of it in one.
 *
 * No program does it for people, but a screen can take hundreds of megabytes:
 * a link has an address of 2 KB, which is 6 KB when all of it has to be
 * escaped, and it is said again wherever the link goes on behind something
 * else. When a frame gets so large the links go; the text stays.
 */
static void
sendframe(Client *c, double t, int more, size_t cut)
{
	uint32_t written = c->peer ? c->peer->read : 0, settled = c->peer ? c->peer->settled : 0;
	size_t at = msg_begin(&c->out, K_FRAME), head = c->out.n;
	double later = HUGE_VAL;
	unsigned char *p, news[64];
	FrameInfo fi;
	int differs, same, n;

	if (!c->sent && c->push && c->has)
		core_resume(c->shadow, c->epoch, (Place){ c->top, 0 });
	framemost = cut;
	for (;;) {
		c->out.n = head;
		buf_more(&c->out, FRAMEHEAD);
		differs = frame_make(c->shadow, c->push, &c->out, &fi);
		if (c->out.n - head < MOSTFRAME || !core_droplinks())
			break;
		shadow_forget(c->shadow);
		everybody(0);
		anew = 1;
	}
	if (c->out.n - at - 4 > KEEPERMSG) { /* (only without cut) */
		c->out.n = at;
		complain(c, "the screen is too large to be sent", NULL, t);
		return;
	}
	if ((c->dirty = fi.more)) {
		/* a key's echo may be in the rows that are not told yet */
		written = c->written;
		settled = c->settled;
	}
	if (!differs && settled == c->settled && secret == c->secret && c->sent) {
		c->out.n = at;
		return;
	}
	p = c->out.p + head;
	put32(p, c->sent + 1);
	put32(p + 4, differs && fi.full ? 0 : c->sent);
	put32(p + 8, written);
	put32(p + 12, settled);
	put32(p + 16, fi.epoch);
	put32(p + 20, fi.top);
	put16(p + 24, fi.cols);
	put16(p + 26, fi.rows);
	p[28] = (fi.alt ? FRAME_ALT : 0) | (more || fi.more ? FRAME_MORE : 0) | (secret ? FRAME_SECRET : 0) |
		(fi.more ? FRAME_CUT : 0);
	p[29] = c->resizes;
	put16(p + 30, fi.alt ? 0 : shadow_lift(c->shadow));
	msg_end(&c->out, at);
	if ((same = shadow_same(c->shadow)) >= 0) {
		/* this one is for the frame, and goes before it */
		head = c->out.n;
		n = msg_begin(&c->out, K_EVENT);
		buf_printf(&c->out, "{\"same\":%d}", same);
		msg_end(&c->out, n);
		n = c->out.n - head;
		memcpy(news, c->out.p + head, n);
		memmove(c->out.p + at + n, c->out.p + at, head - at);
		memcpy(c->out.p + at, news, n);
	}
	c->sent++;
	if (c->keeps && c->peer && !fi.alt)
		remember(c, c->sent, fi.epoch, fi.top, shadow_place(c->shadow), shadow_screen(c->shadow), (Change){ 0 });
	c->sentat[c->sent % MOSTAHEAD] = t;
	c->sentsize[c->sent % MOSTAHEAD] = differs ? c->out.n - at : 0;
	onway(c, &c->sentwith[c->sent % MOSTAHEAD]);
	c->last = t;
	c->credit = MAX(c->credit - 1, 0);
	c->written = written;
	c->settled = settled;
	if (answers(c, t, &later))
		c->answered = written;
	c->secret = secret;
}

/* The end: the last screen, and why. The client may ask for rows of the
 * scrollback after it: a program that printed a lot and ended at once would
 * otherwise have said it to nobody. */
static void
tellend(Client *c, double t)
{
	size_t at;

	/* the last frame has all that is left; but not at once, see sendframe.
	 * (What a client wants for its own scrollback comes 1000 rows at a
	 * time, and some of that may be left out in the end.) */
	do
		sendframe(c, t, 0, MOSTFRAME);
	while (c->dirty && !c->leaving && pending(c) < ROWSFULL);
	if (c->dirty && !c->leaving)
		sendframe(c, t, 0, 0);
	if (c->leaving)
		return;
	at = msg_begin(&c->out, K_END);
	buf_printf(&c->out, "%s", status);
	msg_end(&c->out, at);
	c->toldend = 1;
	c->since = t;
	seen |= c->acked == c->sent; /* the last screen was there before the end */
	if (hurry)
		sendaway(c, t);
}

/* ---- the parent ---- */

typedef struct {
	int write, client, code, signal;
} Order;

static void
ordermember(void *arg, const char *name, int kind, const char *text, double num)
{
	Order *o = arg;

	(void)text;
	if (kind == 'b' && !strcmp(name, "write"))
		o->write = num;
	else if (kind == 'n' && !strcmp(name, "client"))
		o->client = num;
	else if (kind == 'n' && !strcmp(name, "status"))
		o->code = num;
	else if (kind == 'n' && !strcmp(name, "signal"))
		o->signal = num;
}

/* The session is over; what the program printed last is still read. */
static void
end(const char *why, double t, int linger)
{
	int more = 1;

	if (over)
		return;
	over = 1;
	overuntil = t + linger * 1000.0;
	snprintf(status, sizeof(status), "%s", why);
	while (more && ms() - t < DRAINTIME && core_read(READTIME, 0, &more) > 0)
		;
	everybody(0);
}

/* A message of the parent; bytes used, 0 when it is not all there yet. */
static size_t
order(const unsigned char *p, size_t n, double t)
{
	Order o = { .code = -1 };
	uint32_t len;
	char why[64];
	int fd = -1;

	if (p[0] == 'Q') {
		hurry = 1;
		end("{\"signal\":1}", t, 0);
		return 1;
	}
	if (n < 5)
		return 0;
	len = get32(p + 1);
	if (len > 4096 || (p[0] != 'C' && p[0] != 'X')) {
		fprintf(stderr, "keeper: the parent said something strange\n");
		parent.gone = 1;
		return n;
	}
	if (n - 5 < len)
		return 0;
	if (p[0] == 'C' && parent.nfds) {
		fd = parent.fds[0];
		memmove(parent.fds, parent.fds + 1, --parent.nfds * sizeof(int));
	}
	if (json_read(p + 5, len, ordermember, &o)) {
		fprintf(stderr, "keeper: the parent sent no JSON\n");
		if (fd >= 0)
			close(fd);
	} else if (p[0] == 'C' && fd >= 0) {
		newclient(fd, o.write, o.client, t);
	} else if (p[0] == 'X') {
		if (o.signal > 0)
			snprintf(why, sizeof(why), "{\"signal\":%d}", o.signal);
		else if (o.code >= 0)
			snprintf(why, sizeof(why), "{\"status\":%d}", o.code);
		else
			snprintf(why, sizeof(why), "{}");
		end(why, t, opt.linger);
	}
	return 5 + len;
}

static void
hearparent(double t)
{
	unsigned char buf[4096];
	union { char b[CMSG_SPACE(sizeof(int) * LEN(parent.fds))]; struct cmsghdr align; } control;
	struct iovec v = { buf, sizeof(buf) };
	struct msghdr m;
	struct cmsghdr *h;
	size_t n, done;
	ssize_t r;
	int i, fd;

	while (!parent.gone) {
		m = (struct msghdr){ .msg_iov = &v, .msg_iovlen = 1, .msg_control = control.b,
			.msg_controllen = sizeof(control.b) };
		r = recvmsg(opt.parent, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 && errno == EAGAIN)
			return;
		if (r <= 0) {
			parent.gone = 1;
			return;
		}
		for (h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
			if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS)
				continue;
			n = (h->cmsg_len - CMSG_LEN(0)) / sizeof(int);
			for (i = 0; i < (int)n; i++) {
				memcpy(&fd, CMSG_DATA(h) + i * sizeof(int), sizeof(int));
				if (parent.nfds < LEN(parent.fds))
					parent.fds[parent.nfds++] = fd;
				else
					close(fd);
			}
		}
		memcpy(buf_more(&parent.in, r), buf, r);
		for (done = 0; done < parent.in.n && !parent.gone; done += n) {
			if (!(n = order(parent.in.p + done, parent.in.n - done, t)))
				break;
		}
		parent.in.n -= done;
		memmove(parent.in.p, parent.in.p + done, parent.in.n);
	}
}

/* How the session is, when that changed. */
static void
tellparent(double t, double *wait)
{
	Buf b = { 0 };
	int i, n = 0, cols, rows;

	if (parent.gone || parent.off < parent.out.n)
		return;
	for (i = 0; i < LEN(clients); i++)
		n += present(&clients[i]);
	core_size(&cols, &rows);
	buf_printf(&b, "{\"clients\":%d,\"cols\":%d,\"rows\":%d,\"title\":", n, cols, rows);
	json_text(&b, title, strlen(title));
	buf_printf(&b, ",\"walls\":\"%s\"}", sandbox_walls());
	*buf_more(&b, 1) = '\0';
	if (!strcmp((char *)b.p, parent.told)) {
		free(b.p);
		return;
	}
	if (parent.last && t - parent.last < EVENTTIME) {
		*wait = least(*wait, parent.last + EVENTTIME - t);
		free(b.p);
		return;
	}
	parent.last = t;
	snprintf(parent.told, sizeof(parent.told), "%s", (char *)b.p);
	*buf_more(&parent.out, 1) = 'U';
	put32(buf_more(&parent.out, 4), b.n - 1);
	memcpy(buf_more(&parent.out, b.n - 1), b.p, b.n - 1);
	free(b.p);
}

/* ---- the loop ---- */

/* The session gets the size of the window somebody works at. */
static void
fit(double t, double *wait)
{
	static int cw, ch;
	Client *o = sizeowner();
	int cols, rows;

	if (redraw) {
		double until = redraw + REDRAWMOST;

		if (wrote > redraw)
			until = MAX(redraw + REDRAWLEAST, MIN(until, wrote + REDRAWREST));
		if (t < until) {
			*wait = least(*wait, until - t);
			return;
		}
		redraw = 0;
		if (!o) {
			core_resize(opt.cols, opt.rows, 9, 18);
			everybody(0);
		}
	}
	if (!o)
		return;
	if (sizeuntil && o->acted < sizeacted) {
		if (t < sizeuntil) {
			*wait = least(*wait, sizeuntil - t);
			return;
		}
	}
	sizeuntil = 0;
	core_size(&cols, &rows);
	if (cols == o->cols && rows == o->rows && (!o->cw || !o->ch || (cw == o->cw && ch == o->ch)))
		return;
	if (o->cw && o->ch) {
		cw = o->cw;
		ch = o->ch;
	}
	core_resize(o->cols, o->rows, cw ? cw : 9, ch ? ch : 18);
	everybody(0);
}

/* What the program's output changed besides the screen. */
static void
look(double t, double *wait)
{
	int i;

	if (secretat && t >= secretat) {
		looksecret();
		secretat = 0;
	}
	if (secretat)
		*wait = least(*wait, secretat - t);
	if (strcmp(title, front.title)) {
		memcpy(title, front.title, sizeof(title));
		for (i = 0; i < LEN(clients); i++)
			clients[i].telltitle = 2; /* also when it is empty now */
	}
	tellclip(t);
}

static void
talk(Client *c, double t, int more, double *wait)
{
	int broken = 0;

	/* answers and what is left of a frame go first. What does not go now
	 * goes when poll says so, and we are here again */
	sendout(c->fd, &c->out, &c->off, &broken);
	if (over && present(c) && !c->toldend) {
		tellend(c, t);
	} else if (!broken && !over && present(c) && !pending(c)) {
		events(c, t, wait);
		sendout(c->fd, &c->out, &c->off, &broken);
		if (!broken && mayframe(c, t, more, wait))
			sendframe(c, t, more, opt.cut);
	}
	if (!broken)
		sendout(c->fd, &c->out, &c->off, &broken);
	if (broken) {
		c->eof = c->leaving = 1;
		c->out.n = c->off = 0;
	} else if (cango(c)) {
		*wait = 0; /* there is room now, and poll does not say so */
	} else if (c->dirty && !over && present(c) && !pending(c) && mayframe(c, t, more, wait)) {
		*wait = 0; /* the frame ended early (cut), the rest goes behind it */
	}
}

/* Those that are done, or did not do in time what they had to. */
static void
clean(Client *c, double t, double *wait)
{
	double most = c->leaving ? LEAVETIME : c->toldend ? AFTERTIME : HELLOTIME;
	int timed = c->leaving || c->toldend || !c->ready;

	if ((c->leaving ? !pending(c) : c->eof) || (timed && t - c->since >= most)) {
		dropclient(c, t);
		*wait = 0; /* one more round: the size and the others depend on it */
	} else if (timed) {
		*wait = least(*wait, c->since + most - t);
	}
}

/* What waits for all clients together has a limit too: 32 of them that ask for
 * large pictures and read nothing would take half a gigabyte. Of those with a
 * lot the one loses its connection that has not read all for the longest time,
 * but first those that only watch. (Not the one with the most: then whoever
 * reads nothing could keep pictures from those who do.) It is not told, as it
 * would not read it; it may be back at once. */
static void
relieve(double t, double *wait)
{
	Client *c, *o;
	size_t all;

	for (;;) {
		for (c = clients, o = NULL, all = 0; c < clients + LEN(clients); c++) {
			all += pending(c);
			if (pending(c) > OUTFULL && (!o || c->write < o->write || (c->write == o->write && c->clear < o->clear)))
				o = c;
		}
		if (all <= ALLFULL || !o)
			return;
		dropclient(o, t);
		*wait = 0;
	}
}

/* 1 when there is nothing left to stay for */
static int
done(double t, double *wait)
{
	int i;

	if (!over)
		return 0;
	for (i = 0; i < LEN(clients); i++) {
		if (clients[i].fd >= 0)
			return 0;
	}
	if (seen || hurry || t >= overuntil)
		return 1;
	*wait = least(*wait, overuntil - t);
	return 0;
}

static void
loop(void)
{
	struct pollfd p[2 + MOSTCLIENTS];
	struct timespec ts;
	double t, wait = 0, nobody = 0, nobodyat = 0;
	int i, k, first, more = 0;
	Client *c;

	for (;;) {
		/* the program's terminal: not while nobody has the other side
		 * open, poll would come back at once */
		p[0] = (struct pollfd){ over || nobody ? -1 : opt.master,
			POLLIN | (core_waiting() ? POLLOUT : 0), 0 };
		p[1] = (struct pollfd){ parent.gone ? -1 : opt.parent,
			POLLIN | (parent.off < parent.out.n ? POLLOUT : 0), 0 };
		for (i = 0; i < LEN(clients); i++) {
			c = &clients[i];
			p[2+i] = (struct pollfd){ c->fd, (listens(c) ? POLLIN : 0) |
				(c->fd >= 0 && pending(c) ? POLLOUT : 0), 0 };
		}
		if (more)
			wait = 0;
		if (wait < HUGE_VAL) {
			wait = MAX(wait, 0);
			ts.tv_sec = wait / 1000;
			ts.tv_nsec = (wait - ts.tv_sec * 1000.0) * 1e6;
		}
		if (ppoll(p, LEN(p), wait < HUGE_VAL ? &ts : NULL, NULL) < 0) {
			if (errno != EINTR)
				return;
			for (i = 0; i < LEN(p); i++)
				p[i].revents = 0;
		}
		t = ms();
		wait = HUGE_VAL;

		if (p[1].revents)
			hearparent(t);
		if (parent.gone && !hurry) {
			hurry = 1;
			end("{\"signal\":1}", t, 0);
		}

		/* what was given to the program before now can have been
		 * answered in what is read now */
		for (i = 0; i < LEN(peers); i++)
			peers[i].read = peers[i].given;
		if (core_waiting())
			core_flush();
		for (i = 0, first = turn; i < LEN(clients); i++) {
			k = (first + i) % LEN(clients);
			c = &clients[k];
			/* (POLLHUP and POLLERR come unasked. One that is gone
			 * while its input waits sends that again if it comes back) */
			if (c->fd >= 0 && listens(c) && p[2+k].revents & ~POLLOUT)
				listen_(c, t);
			else if (c->fd >= 0 && p[2+k].revents & (POLLHUP | POLLERR))
				c->eof = 1;
			if (!pending(c))
				c->clear = t;
			if (c->fd >= 0)
				goon(c, t);
		}
		cost = 0; /* what waited for it can go on in the next turn */
		if (search())
			wait = 0;
		if (!over && (more || p[0].revents & ~POLLOUT || (nobody && t >= nobodyat))) {
			ssize_t r = core_read(READTIME, wanted(t), &more);

			if (r > 0) {
				everybody(0);
				looksecret();
				wrote = ms();
				secretat = wrote + MODETIME;
			}
			/* nobody there: the parent will say that the program
			 * ended, but it may also open its terminal again */
			nobody = r >= 0 ? 0 : nobody ? MIN(2 * nobody, NOBODYTIME) : 10;
			nobodyat = t + nobody;
			t = ms();
		}
		if (nobody && !over)
			wait = least(wait, nobodyat - t);
		if (over)
			more = 0;

		settle(t, &wait);
		fit(t, &wait);
		look(t, &wait);
		core_look();
		for (i = 0; i < LEN(clients); i++) {
			c = &clients[i];
			if (c->fd >= 0)
				talk(c, t, more, &wait);
			if (c->fd >= 0)
				clean(c, t, &wait);
		}
		relieve(t, &wait);
		if (anew)
			wait = 0;
		anew = 0;
		tellparent(t, &wait);
		sendout(opt.parent, &parent.out, &parent.off, &parent.gone);
		if (done(t, &wait))
			return;
	}
}

/* ---- the beginning ---- */

/* Descriptors 0 to 2 are not for these. */
static int
highfd(int fd)
{
	return fd > 2 ? fd : fcntl(fd, F_DUPFD_CLOEXEC, 3);
}

static void
defaults(const struct keeper_options *o)
{
	struct winsize w = { 0 };

	opt = *o;
	opt.master = highfd(o->master);
	opt.parent = highfd(o->parent);
	opt.id = o->id ? o->id : "";
	opt.name = o->name ? o->name : "";
	if (opt.cols <= 0 || opt.rows <= 0) {
		ioctl(opt.master, TIOCGWINSZ, &w);
		opt.cols = w.ws_col ? w.ws_col : 80;
		opt.rows = w.ws_row ? w.ws_row : 24;
	}
	limit(&opt.cols, LEASTCOLS, MOSTCOLS);
	limit(&opt.rows, LEASTLINES, MIN(MOSTLINES, MOSTCELLS / opt.cols));
	opt.linger = MAX(opt.linger, 0);
	if (!opt.histbytes)
		opt.histbytes = 32 << 20;
	if (!opt.picturebytes)
		opt.picturebytes = 64 << 20;
	if (opt.clients <= 0 || opt.clients > MOSTCLIENTS)
		opt.clients = MOSTCLIENTS;
	if (opt.ahead <= 0)
		opt.ahead = 2;
	opt.ahead = MIN(opt.ahead, MOSTAHEAD);
	if (!opt.cut || opt.cut > MOSTFRAME)
		opt.cut = MOSTFRAME;
	if (!opt.interval)
		opt.interval = 8;
	if (!opt.roundtrip)
		opt.roundtrip = 50;
	if (opt.settle <= 0)
		opt.settle = 50;
}

int
keeper_run(const struct keeper_options *o)
{
	int i, r;

	defaults(o);
	if (opt.master < 0 || opt.parent < 0) {
		fprintf(stderr, "keeper: no terminal, or no parent\n");
		return 1;
	}
	signal(SIGPIPE, SIG_IGN);
	signal(SIGHUP, SIG_IGN);
	for (i = 0; i < LEN(clients); i++)
		clients[i].fd = -1;
	core_prepare();
	core_start(&opt);
	if (opt.again) {
		/* another size for a moment: a program that fills the screen
		 * draws it anew when told so (SIGWINCH). Many look first, and
		 * do nothing if the size is what it was, or miss the second
		 * change while they draw for the first: fit() waits for that */
		core_resize(opt.cols, opt.rows + 1, 9, 18);
		redraw = ms();
	}
	r = sandbox_enter(opt.master, opt.parent, opt.sandbox, opt.selftest);
	if (opt.selftest || r < 0)
		return r != 0;
	loop();
	return 0;
}
