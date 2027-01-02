/* See LICENSE for license details. */
#include <ctype.h>
#include <errno.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif
#include <fcntl.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#ifdef __linux__
#include <sys/epoll.h>
#endif
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>
#include <zlib.h>

#include "term.h"
#include "hot.h"
#include "win.h"
#include "graphics.h"
#ifdef WAYLAND
#include "server.h"
#endif

#ifdef WAYLAND
static int
inserver(void)
{
	return server_active;
}

static void
term_end(int code)
{
	if (server_active)
		server_term_exit(code);
	exit(code);
}
#else
#define inserver() 0
static void
term_end(int code)
{
	exit(code);
}
#endif

#if   defined(__linux)
 #include <pty.h>
#elif defined(__OpenBSD__) || defined(__NetBSD__) || defined(__APPLE__)
 #include <util.h>
#elif defined(__FreeBSD__) || defined(__DragonFly__)
 #include <libutil.h>
#endif

/* Arbitrary sizes */
#define UTF_INVALID   0xFFFD
#define UTF_SIZ       4
#define ESC_BUF_SIZ   (128*UTF_SIZ)
#define ESC_ARG_SIZ   32
#define STR_BUF_SIZ   ESC_BUF_SIZ
#define STR_ARG_SIZ   16

/* PUA character used as an image placeholder */
#define IMAGE_PLACEHOLDER_CHAR 0x10EEEE
#define IMAGE_PLACEHOLDER_CHAR_OLD 0xEEEE

/* rows of scrollback kept (their memory is taken as they fill), unless the
 * settings say how many (thistsize) */
#ifndef HISTSIZE
#define HISTSIZE 10000
#endif
/* the ring they are in: blocks of so many slots, one more than the rows kept
 * can fill, since the rows of a block go together when it is filled anew */
#define HROWS			1024
#define HBLOCKS			(histsize / HROWS + 2)
#define HSLOTS			(HBLOCKS * HROWS)
/* rows of the scrollback a resize wraps at once (HPart) */
#ifndef HNEAR
#define HNEAR 1500
#endif
/* a synchronized update left open is drawn anyway after this many ms */
#define SYNC_TIMEOUT 200

/* macros */
/* row y of the view: scrollback above, the screen below */
#define TLINE(y)		((y) < term.scr ? hline(hslot((y) + \
				term.histi - term.scr + 1)) : \
				term.line[(y) - term.scr])
/*
 * row y counted from the screen's top: the scrollback is above it, at
 * -1 (the newest) down to HTOP. The selection is kept in these rows.
 */
#define HLINE(y)		((y) < 0 ? hline(hslot((y) + term.histi + 1)) \
				: term.line[(y)])
#define HTOP			(IS_SET(MODE_ALTSCREEN) ? 0 : -term.histn)
#define USED(y, n)		(term.used[y] = MAX(term.used[y], (n)))
#define IS_SET(flag)		((term.mode & (flag)) != 0)
#define ISCONTROLC0(c)		(BETWEEN(c, 0, 0x1f) || (c) == 0x7f)
#define ISCONTROLC1(c)		(BETWEEN(c, 0x80, 0x9f))
#define ISCONTROL(c)		(ISCONTROLC0(c) || ISCONTROLC1(c))
#define ISDELIM(u)		(u && wcschr(worddelimiters, u))

enum term_mode {
	MODE_WRAP        = 1 << 0,
	MODE_INSERT      = 1 << 1,
	MODE_ALTSCREEN   = 1 << 2,
	MODE_CRLF        = 1 << 3,
	MODE_ECHO        = 1 << 4,
	MODE_PRINT       = 1 << 5,
	MODE_UTF8        = 1 << 6,
};

/* what a program that is killed leaves on */
enum mode_owner {
	OWN_KBD,         /* the keyboard protocol of the main screen */
	OWN_ALTKBD,      /* ... and of the alternate one */
	OWN_MOUSE,
	OWN_FOCUS,
	OWN_KEYS,        /* application cursor keys and keypad */
	OWN_HIDE,        /* the hidden cursor */
	OWN_ALTSCREEN,
	OWN_COUNT
};

/* what the shell was at, as its marks (OSC 133) tell, and with that who
 * turned a mode on */
enum shell_state {
	SH_UNKNOWN,
	SH_PROMPT,       /* it prompts: the shell itself */
	SH_RUNS          /* it runs a command: that */
};

enum cursor_movement {
	CURSOR_SAVE,
	CURSOR_LOAD
};

enum cursor_state {
	CURSOR_DEFAULT  = 0,
	CURSOR_WRAPNEXT = 1,
	CURSOR_ORIGIN   = 2
};

enum charset {
	CS_GRAPHIC0,
	CS_GRAPHIC1,
	CS_UK,
	CS_USA,
	CS_MULTI,
	CS_GER,
	CS_FIN
};

enum escape_state {
	ESC_START      = 1,
	ESC_CSI        = 2,
	ESC_STR        = 4,  /* DCS, OSC, PM, APC */
	ESC_ALTCHARSET = 8,
	ESC_STR_END    = 16, /* a final string was encountered */
	ESC_TEST       = 32, /* Enter in test mode */
	ESC_UTF8       = 64,
	ESC_SKIP       = 128, /* ESC and an intermediate byte: up to its last byte */
};

typedef struct {
	Glyph attr; /* current char attributes */
	int x;
	int y;
	char state;
} TCursor;

typedef struct {
	int mode;
	int type;
	int snap;
	/*
	 * Selection variables:
	 * nb – normalized coordinates of the beginning of the selection
	 * ne – normalized coordinates of the end of the selection
	 * ob – original coordinates of the beginning of the selection
	 * oe – original coordinates of the end of the selection
	 */
	struct {
		int x, y;
	} nb, ne, ob, oe;

	int alt;
} Selection;

/* A row of cells of its own length: what treflow works on. */
typedef struct {
	int len;      /* cells kept */
	int cap;      /* cells there is room for */
	Glyph g[];
} HRow;

/*
 * A row of the scrollback as it is kept: only its cells in use, as runs of
 * cells that look the same. A run begins with a byte saying which of its
 * looks differ from the run before (the first from the default ones: no
 * flags, default colours, no link), then its count and those looks, each a
 * number seven bits to a byte, the high bit saying another byte follows;
 * then its characters the same way (ASCII one byte, Cyrillic or Greek two,
 * CJK three). A wide letter and its second half (a cell of character 0,
 * flags ATTR_WDUMMY, the letter's colours) are one: a 0 byte, then the
 * letter + 1; a lone character 0 is the 0 byte and another 0. A line of
 * plain text is two bytes and its characters. (Runs were once 18 bytes
 * each, and characters over 0xff four bytes and a new run: a line of
 * Ukrainian paid 18 bytes for every space, Japanese 44 a letter.)
 */
typedef struct {
	int len;       /* cells */
	unsigned nbytes : 31; /* of d */
	unsigned odd : 1; /* cells wrapping changes: ATTR_WRAP, pictures ... */
	ushort mode0;  /* the flags of its first cell */
	uchar d[];
} PRow;

/* the bytes a row takes in its block, and at most: a cell can be a run of its
 * own, 25 bytes and six for the character */
#define PSIZE(nbytes) ((offsetof(PRow, d) + (nbytes) + 3) & ~(size_t)3)
#define PROOM(len) (sizeof(PRow) + (size_t)(len) * 31 + 32)
/* bytes that can be read after a block's last row: sixteen are read at once */
#define HPAST 16

/*
 * HROWS rows of the scrollback, one after another in d. When nothing happens
 * a block is deflated (tpack), to about a tenth, until its rows are needed.
 * (Each row once was a piece of memory of its own: with what malloc and a
 * table of all of them added, a short line took forty bytes more.)
 */
typedef struct {
	uchar *d;
	uint32_t *at;  /* where each row begins; NULL: deflated */
	int n;         /* rows */
	uint32_t used; /* bytes of d */
	uint32_t cap;  /* there is room for; of a deflated one: used before */
	unsigned id;   /* of a deflated one: no other has had it */
	int solid;     /* it does not get smaller */
} HBlock;

/*
 * The part of the scrollback that is not wrapped to the window's width yet:
 * it is older than what term.hist has, and at the width the window had. A
 * resize wraps the last HNEAR rows or so and puts the others here, for
 * twall() to do when they are needed, or twrapsome() when nothing happens.
 * (With 100000 rows each step of a window's edge took up to 50 ms.)
 */
typedef struct {
	HBlock *hist;
	int blocks;   /* the ring's */
	int histi;    /* the newest row's slot */
	int histn;    /* rows */
	int col;      /* their width */
	Glyph blank;  /* what fills a row a wide letter did not fit in */
} HPart;

/* Internal representation of the screen */
typedef struct {
	int row;      /* nb row */
	int col;      /* nb col */
	int pixw;     /* width of the text area in pixels */
	int pixh;     /* height of the text area in pixels */
	Line *line;   /* screen */
	Line *alt;    /* alternate screen */
	Line *under;  /* image cells under the text (z < 0) */
	Line *altunder; /* the same for the alternate screen */
	Glyph *underrows; /* the rows of both */
	int underany;    /* a cell of under may hold something (0: all are empty) */
	int altunderany; /* the same for altunder */
	int *dirty;   /* rows to draw: 1 if they differ from what is shown,
	                 2 and up whatever they hold */
	Line *shown;  /* the cells each row of the window was last drawn from */
	char *shownok; /* ... which it still shows (not after its pixels moved) */
	char *shownext; /* ... with a picture or a selection, which the cells do not tell */
	int curdrawn; /* the cursor is drawn, at ocx, ocy */
	int *used;    /* per row of the screen: no cell from this one on has
	                 been written since it was cleared to the default
	                 background (a bound: fewer may be in use) */
	int *altused; /* the same for the alternate screen */
	char *tailok;    /* per row: every cell from used[y] on is the default
	                    blank (a space, no attribute, the default colours) */
	char *alttailok; /* the same for the alternate screen */
	TCursor c;    /* cursor */
	int ocx;      /* old cursor col */
	int ocy;      /* old cursor row */
	int top;      /* top    scroll limit */
	int bot;      /* bottom scroll limit */
	int mode;     /* terminal mode flags */
	int esc;      /* escape state flags */
	char trantbl[4]; /* charset table translation */
	int charset;  /* current charset */
	int icharset; /* selected charset for sequence */
	int *tabs;
	Rune lastc;   /* last printed char outside of sequence, 0 if control */
	HBlock *hist; /* rows scrolled off the top of the main screen: a ring */
	int histold;  /* it still holds rows of a cleared scrollback (trest) */
	unsigned histgen; /* changes with every change to it */
	int histi;    /* the newest row's slot (-1 before the first) */
	int histn;    /* rows kept */
	int scr;      /* rows the view is scrolled back by */
	int sync;     /* synchronized output (mode 2026) is on */
	int syncend;  /* it was turned off, and tsyncstate has not told yet */
	struct timespec synct; /* when it was turned on */
	/* the kitty keyboard protocol: the flags of each screen, and those
	 * pushed before them (the oldest go when there are too many) */
	int kbd[2], kbdstack[2][16], kbdn[2];
	/* who turned these on: the foreground process group at that time */
	pid_t owner[OWN_COUNT];
	char by[OWN_COUNT];     /* and what the shell was at (shell_state) */
	pid_t markpg;           /* the group its last mark came through */
	int shell;              /* what it is at */
} Term;

/* CSI Escape sequence structs */
/* ESC '[' [[ [<priv>] <arg> [;]] <mode> [<mode>]] */
typedef struct {
	char buf[ESC_BUF_SIZ]; /* raw string */
	size_t len;            /* raw string length */
	char priv;             /* '?' before the arguments */
	char kpriv;            /* '>', '<' or '=' there */
	int arg[ESC_ARG_SIZ];
	uint32_t sub;          /* bit i: a ':' came before arg[i], not a ';' */
	int narg;              /* nb of args */
	char mode[2];
} CSIEscape;

/* STR Escape sequence structs */
/* ESC type [[ [<priv>] <arg> [;]] <mode>] ESC '\' */
typedef struct {
	char type;             /* ESC type ... */
	char *buf;             /* allocated raw string */
	size_t siz;            /* allocation size */
	size_t len;            /* raw string length */
	char *args[STR_ARG_SIZ];
	int narg;              /* nb of args */
} STREscape;

static void execsh(char *, char **);
static void stty(char **);
static void sigchld(int);
static void ttywriteraw(const char *, size_t);

static void csidump(void);
static void csihandle(void);
static void csiparse(void);
static void csireset(void);
static void osc_color_response(int, int, int);
static int eschandle(uchar);
static void strdump(void);
static void strhandle(void);
static void strparse(void);
static void strreset(void);

static void tprinter(char *, size_t);
static void tdumpsel(void);
static void tdumpline(int);
static void tdump(void);
static void tclearregion(int, int, int, int);
static void tcursor(int);
static void tdeletechar(int);
static void tdeleteline(int);
static void tinsertblank(int);
static void tinsertblankline(int);
static int tlinelen(int);
static void tmoveto(int, int);
static void tmoveato(int, int);
static void tnewline(int);
static void tputtab(int);
static void tputc(Rune);
static void treset(void);
static void tscrollup(int, int);
static void tscrolldown(int, int);
static void tsetattr(const int *, uint32_t, int);
static void tsetchar(Rune, const Glyph *, int, int);
static void tsetdirt(int, int);
static ushort tlinkid(const char *);
static void tkbdproto(int, int, int);
static void town(int);
static void tsoftreset(void);
static void tpromptreset(int);
static int tmodestate(int, int);
static void tsoftdirt(int, int);
static void tsetscroll(int, int);
static void tswapscreen(void);
static void tsetmode(int, int, const int *, int);
static int twrite(const char *, int, int);
void tfulldirt(void);
static void tcontrolcode(uchar );
static void tdectest(char );
static void tdefutf8(char);
static int32_t tdefcolor(const int *, uint32_t, int *, int);
static void tdeftran(char);
static void tstrsequence(uchar);

static void drawregion(int, int, int, int);
static Line hline(int);
static const PRow *hrow(int);
static const HBlock *hinflated(int);
static void hfree(HBlock *);
static void hopen(HBlock *);
static void twall(void);
static void partsfree(void);
static inline int hslot(int i) { i %= HSLOTS; return i < 0 ? i + HSLOTS : i; }
int rowlen(Line, int);
static int rowlenfrom(Line, int, int);

static void selnormalize(void);
static int tselected(int, int);
static int runewidth(Rune);
static void selscroll(int, int);
static Line selline(int);
static void selgone(void);
static void selsnap(int *, int *, int);

size_t utf8decode(const char *, Rune *, size_t);
static Rune utf8decodebyte(char, size_t *);
static char utf8encodebyte(Rune, size_t);
static size_t utf8validate(Rune *, size_t);

static char base64dec_getc(const char **);

static ssize_t xwrite(int, const char *, size_t);
#ifdef __ANDROID__
void uttygone(void);
#endif

/* Globals */
static Term term;
static unsigned packed;  /* blocks of the scrollback deflated so far */
static HBlock hspare;    /* memory to fill the next block in (hput1) */
static HPart *parts;     /* the oldest first */
static int nparts;
static struct { int y1, y2; } drawnrows;  /* the rows drawregion drew last */
static int *drawfrom, *drawto, drawcap;
static uchar *findmaybuf;
static int findmaycap;
/* the search in the scrollback (tfind) */
static struct {
	int on, n;
	int miss;       /* 1: found nowhere, 2: no more that way */
	int cased;
	int cold;       /* some of the scrollback may be deflated */
	Rune r[64];
	uchar b[64];    /* each as findbyte has it */
} find;
int histsize = HISTSIZE;
int termpartly; /* the window is smaller than the rows for now, or larger */
static Selection sel;
/*
 * A selection dragged on through a program that scrolls by itself (a pager on
 * the alternate screen): the terminal has no scrollback of it. The rows that
 * scroll are followed from one picture to the next, and what leaves the
 * screen is kept here for as long as it is selected.
 */
#define SDOCMAX 20000
static struct {
	int on;         /* it is known which rows scroll: r0 to r1 */
	int held;       /* the button is still down */
	int r0, r1;
	Line *row;      /* the text, of which row[at] is on the screen at r0 */
	int n, at;
	Line *was;      /* the screen when it was looked at last */
	Line none;      /* an empty row */
	int rows;
} sdoc;
static CSIEscape csiescseq;
static STREscape strescseq;
static int iofd = 1;
static int cmdfd;
static int tty_open;
#ifdef __linux__
static int tty_ep = -1;
#endif
static int cmdnb; /* cmdfd does not block */
static int softtop, softbot = -1; /* rows tsoftdirt marked, still marked */
static pid_t pid;

static const uchar utfbyte[UTF_SIZ + 1] = {0x80,    0, 0xC0, 0xE0, 0xF0};
static const uchar utfmask[UTF_SIZ + 1] = {0xC0, 0x80, 0xE0, 0xF0, 0xF8};
static const Rune utfmin[UTF_SIZ + 1] = {       0,    0,  0x80,  0x800,  0x10000};
static const Rune utfmax[UTF_SIZ + 1] = {0x10FFFF, 0x7F, 0x7FF, 0xFFFF, 0x10FFFF};

/* Converts a diacritic to a row/column/etc number. The result is 1-base, 0
 * means "couldn't convert". Defined in rowcolumn_diacritics_helpers.c */
uint16_t diacritic_to_num(uint32_t code);

ssize_t
xwrite(int fd, const char *s, size_t len)
{
	size_t aux = len;
	ssize_t r;

	while (len > 0) {
		r = write(fd, s, len);
		if (r < 0)
			return r;
		len -= r;
		s += r;
	}

	return aux;
}

void *
xmalloc(size_t len)
{
	void *p;

	if (!(p = malloc(len)))
		die("malloc: %s\n", strerror(errno));

	return p;
}

void *
xcalloc(size_t n, size_t len)
{
	void *p;

	if (!(p = calloc(n, len)))
		die("calloc: %s\n", strerror(errno));

	return p;
}

void *
xrealloc(void *p, size_t len)
{
	if ((p = realloc(p, len)) == NULL)
		die("realloc: %s\n", strerror(errno));

	return p;
}

char *
xstrdup(const char *s)
{
	char *p;

	if ((p = strdup(s)) == NULL)
		die("strdup: %s\n", strerror(errno));

	return p;
}

size_t
utf8decode(const char *c, Rune *u, size_t clen)
{
	size_t i, j, len, type;
	Rune udecoded;

	*u = UTF_INVALID;
	if (!clen)
		return 0;
	udecoded = utf8decodebyte(c[0], &len);
	if (!BETWEEN(len, 1, UTF_SIZ))
		return 1;
	for (i = 1, j = 1; i < clen && j < len; ++i, ++j) {
		udecoded = (udecoded << 6) | utf8decodebyte(c[i], &type);
		if (type != 0)
			return j;
	}
	if (j < len)
		return 0;
	*u = udecoded;
	utf8validate(u, len);

	return len;
}

Rune
utf8decodebyte(char c, size_t *i)
{
	for (*i = 0; *i < LEN(utfmask); ++(*i))
		if (((uchar)c & utfmask[*i]) == utfbyte[*i])
			return (uchar)c & ~utfmask[*i];

	return 0;
}

size_t
utf8encode(Rune u, char *c)
{
	size_t len, i;

	len = utf8validate(&u, 0);
	if (len > UTF_SIZ)
		return 0;

	for (i = len - 1; i != 0; --i) {
		c[i] = utf8encodebyte(u, 0);
		u >>= 6;
	}
	c[0] = utf8encodebyte(u, len);

	return len;
}

/*
 * The characters that share a cell (term.h): each such number is another
 * one, or a character, and one more character after it. What was seen once
 * keeps its number: the scrollback has it, too.
 */
typedef struct {
	Rune before, last;
} Join;

static struct {
	Join *j;
	uint32_t n, cap;
	uint16_t *at;      /* by hash: the number + 1; 0 none */
	uint32_t slots;    /* a power of two, at least twice n */
} joins;

static uint32_t
joinslot(Rune before, Rune last)
{
	uint32_t i = (before * 0x9e3779b1u ^ last * 0x85ebca6bu);

	for (i ^= i >> 15; ; i++) {
		i &= joins.slots - 1;
		if (!joins.at[i] || (joins.j[joins.at[i]-1].before == before &&
		    joins.j[joins.at[i]-1].last == last))
			return i;
	}
}

/* Room for n of them. */
static void
joinroom(uint32_t n)
{
	uint32_t i;

	if (n <= joins.cap)
		return;
	joins.cap = MAX(n, joins.cap ? 2 * joins.cap : 32);
	joins.j = xrealloc(joins.j, joins.cap * sizeof(*joins.j));
	for (joins.slots = 64; joins.slots < 2 * joins.cap; joins.slots *= 2)
		;
	free(joins.at);
	joins.at = xcalloc(joins.slots, sizeof(*joins.at));
	for (i = 0; i < joins.n; i++)
		joins.at[joinslot(joins.j[i].before, joins.j[i].last)] = i + 1;
}

/* What u is with one more character; u itself if it can take no more. */
static Rune
tjoin(Rune u, Rune last)
{
	Rune all[JOINMOST];
	uint32_t i;

	if (tjoined(u, all) == JOINMOST)
		return u;
	joinroom(joins.n + 1);
	i = joinslot(u, last);
	if (!joins.at[i]) {
		if (joins.n >= JOINEDMAX - 1)
			return u;
		joins.j[joins.n++] = (Join){ u, last };
		joins.at[i] = joins.n;
	}
	return JOINED + joins.at[i] - 1;
}

int
tjoined(Rune u, Rune *out)
{
	Rune back[JOINMOST];
	int i, n = 0;

	for (; ISJOINED(u) && u - JOINED < joins.n && n < JOINMOST - 1;
	     u = joins.j[u - JOINED].before)
		back[n++] = joins.j[u - JOINED].last;
	back[n++] = u;
	for (i = 0; i < n; i++)
		out[i] = back[n-1-i];
	return n;
}

Rune
tfirst(Rune u)
{
	while (ISJOINED(u) && u - JOINED < joins.n)
		u = joins.j[u - JOINED].before;
	return u;
}

/* A cell's characters as UTF-8, up to CELLUTF bytes of it. */
#define CELLUTF (joins.n ? JOINMOST * UTF_SIZ : UTF_SIZ)
static size_t
cellencode(Rune u, char *s)
{
	Rune all[JOINMOST];
	size_t len = 0;
	int i, n;

	if (!ISJOINED(u))
		return utf8encode(u, s);
	n = tjoined(u, all);
	for (i = 0; i < n; i++)
		len += utf8encode(all[i], s + len);
	return len;
}

/* The characters that are no cell of their own, whatever the locale says. */
static int
isnocell(Rune u)
{
	return u >= 0x300 && (u <= 0x36f || BETWEEN(u, 0x200b, 0x200f) ||
	       BETWEEN(u, 0x20d0, 0x20f0) || BETWEEN(u, 0xfe00, 0xfe0f) ||
	       BETWEEN(u, 0xe0020, 0xe007f));
}

/* One of the letters flags are made of, two each. */
#define ISFLAG(u) BETWEEN(u, 0x1f1e6, 0x1f1ff)

char
utf8encodebyte(Rune u, size_t i)
{
	return utfbyte[i] | (u & ~utfmask[i]);
}

size_t
utf8validate(Rune *u, size_t i)
{
	if (!BETWEEN(*u, utfmin[i], utfmax[i]) || BETWEEN(*u, 0xD800, 0xDFFF))
		*u = UTF_INVALID;
	for (i = 1; *u > utfmax[i]; ++i)
		;

	return i;
}

char
base64dec_getc(const char **src)
{
	while (**src && !isprint((unsigned char)**src))
		(*src)++;
	return **src ? *((*src)++) : '=';  /* emulate padding if string ends */
}

char *
base64dec(const char *src)
{
	size_t in_len = strlen(src);
	char *result, *dst;
	static const signed char base64_digits[256] = {
		[43] = 62, 0, 0, 0, 63, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61,
		0, 0, 0, -1, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12,
		13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 0, 0, 0, 0,
		0, 0, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39,
		40, 41, 42, 43, 44, 45, 46, 47, 48, 49, 50, 51
	};

	if (in_len % 4)
		in_len += 4 - (in_len % 4);
	result = dst = xmalloc(in_len / 4 * 3 + 1);
	while (*src) {
		int a = base64_digits[(unsigned char) base64dec_getc(&src)];
		int b = base64_digits[(unsigned char) base64dec_getc(&src)];
		int c = base64_digits[(unsigned char) base64dec_getc(&src)];
		int d = base64_digits[(unsigned char) base64dec_getc(&src)];

		/* invalid input. 'a' can be -1, e.g. if src is "\n" (c-str) */
		if (a == -1 || b == -1)
			break;

		*dst++ = (a << 2) | ((b & 0x30) >> 4);
		if (c == -1)
			break;
		*dst++ = ((b & 0x0f) << 4) | ((c & 0x3c) >> 2);
		if (d == -1)
			break;
		*dst++ = ((c & 0x03) << 6) | d;
	}
	*dst = '\0';
	return result;
}

void
selinit(void)
{
	sel.mode = SEL_IDLE;
	sel.snap = 0;
	sel.ob.x = -1;
}

int
tlinelen(int y)
{
	int i = term.col;

	if (selline(y)[i - 1].mode & ATTR_WRAP)
		return i;

	while (i > 0 && selline(y)[i - 1].u == ' ')
		--i;

	return i;
}

/* Row y of what can be selected. */
static Line
selline(int y)
{
	int i = sdoc.at + y - sdoc.r0;

	if (!sdoc.on)
		return HLINE(y);
	/* (one that never scrolled was empty: selshift found it the same) */
	return BETWEEN(i, 0, sdoc.n - 1) ? sdoc.row[i] : sdoc.none;
}

static void
sdocfree(void)
{
	int i;

	for (i = 0; i < sdoc.n; i++)
		free(sdoc.row[i]);
	for (i = 0; sdoc.was && i < sdoc.rows; i++)
		free(sdoc.was[i]);
	free(sdoc.row);
	free(sdoc.was);
	free(sdoc.none);
	memset(&sdoc, 0, sizeof(sdoc));
}

static int
sametext(const Glyph *a, const Glyph *b)
{
	int x;

	for (x = 0; x < term.col && a[x].u == b[x].u; x++)
		;
	return x == term.col;
}

static int
blankrow(const Glyph *l)
{
	int x;

	for (x = 0; x < term.col && (l[x].u == ' ' || !l[x].u); x++)
		;
	return x == term.col;
}

/* Rows r0 to r1 of a screen, put in their place in the text. */
static void
sdocput(Line *from)
{
	int y;

	for (y = sdoc.r0; y <= sdoc.r1; y++)
		memcpy(sdoc.row[sdoc.at + y - sdoc.r0], from[y],
		       term.col * sizeof(Glyph));
}

/* Rows r0 to r1 are now those of the text from `at` on: room for them. */
static int
sdocroom(int at)
{
	int i, before = MAX(-at, 0);
	int n = MAX(sdoc.n, at + sdoc.r1 - sdoc.r0 + 1) + before;

	if (n > SDOCMAX)
		return 0;
	sdoc.row = xrealloc(sdoc.row, n * sizeof(Line));
	memmove(sdoc.row + before, sdoc.row, sdoc.n * sizeof(Line));
	for (i = 0; i < n; i++) {
		if (!BETWEEN(i, before, before + sdoc.n - 1))
			sdoc.row[i] = xcalloc(term.col, sizeof(Glyph));
	}
	sdoc.n = n;
	sdoc.at = at + before;
	return 1;
}

/* The left button is held on a program with a screen of its own, and it is
 * asked to scroll: 1 if that can be followed. */
int
selfollow(void)
{
	int y;

	if (!IS_SET(MODE_ALTSCREEN) || !sel.alt || sel.ob.x == -1 ||
	    sel.mode == SEL_IDLE)
		return 0;
	if (sdoc.held)
		return 1;
	sdocfree();
	/* words and lines are no longer looked for: this end stays as it is */
	if (sel.snap) {
		if (sel.oe.y < sel.ob.y || (sel.oe.y == sel.ob.y && sel.oe.x < sel.ob.x))
			sel.ob.x = sel.ne.x, sel.ob.y = sel.ne.y;
		else
			sel.ob.x = sel.nb.x, sel.ob.y = sel.nb.y;
		sel.snap = 0;
	}
	sdoc.held = 1;
	sdoc.rows = term.row;
	sdoc.none = xcalloc(term.col, sizeof(Glyph));
	for (y = 0; y < term.col; y++)
		sdoc.none[y].u = ' ';
	sdoc.was = xmalloc(term.row * sizeof(Line));
	for (y = 0; y < term.row; y++) {
		sdoc.was[y] = xmalloc(term.col * sizeof(Glyph));
		memcpy(sdoc.was[y], term.line[y], term.col * sizeof(Glyph));
	}
	return 1;
}

/* No more of that: what is selected stays selected. What was kept beyond it,
 * and is not on the screen, goes. */
void
selfollowed(void)
{
	int i, from, to;

	sdoc.held = 0;
	if (!sdoc.on)
		return;
	from = MAX(MIN(sel.nb.y - sdoc.r0, 0) + sdoc.at, 0);
	to = MIN(MAX(sel.ne.y, sdoc.r1) - sdoc.r0 + sdoc.at + 1, sdoc.n);
	for (i = 0; i < sdoc.n; i++) {
		if (!BETWEEN(i, from, to - 1))
			free(sdoc.row[i]);
	}
	sdoc.n = to - from;
	sdoc.at -= from;
	memmove(sdoc.row, sdoc.row + from, sdoc.n * sizeof(Line));
	sdoc.row = xrealloc(sdoc.row, sdoc.n * sizeof(Line));
}

/* From row y on that moved by d: the last of the empty rows beside it that
 * moved with it. (One that was empty before too tells by the row it came
 * from, which has something else now.) */
static int
camealong(int y, int d, int step)
{
	int last = y;

	for (y += step; BETWEEN(y, 0, term.row - 1) &&
	     BETWEEN(y - d, 0, term.row - 1) &&
	     sametext(term.line[y], sdoc.was[y-d]); y += step) {
		if (!sametext(term.line[y], sdoc.was[y]) ||
		    !sametext(term.line[y-d], sdoc.was[y-d]))
			last = y;
	}
	return last;
}

/*
 * How far the program has scrolled since this was last asked (down is more
 * than 0). It is the way by which most of the rows that changed are found
 * again; those that are not (a status line) do not scroll.
 */
int
selshift(void)
{
	int c0 = term.row, c1 = -1, y, d, n, a, b, changed = 0;
	int best = 0, by = 0, r0 = 0, r1 = 0, grow = 0;

	if (!sdoc.held || !IS_SET(MODE_ALTSCREEN))
		return 0;
	for (y = 0; y < term.row; y++) {
		if (sametext(term.line[y], sdoc.was[y]))
			continue;
		c0 = MIN(c0, y);
		c1 = y;
		changed += !blankrow(term.line[y]);
	}
	if (c1 < 0)
		return 0;
	for (d = 1 - term.row; d < term.row; d++) {
		n = 0;
		a = b = -1;
		for (y = MAX(c0, d); y <= MIN(c1, term.row - 1 + d); y++) {
			if (term.line[y][0].u != sdoc.was[y-d][0].u ||
			    !sametext(term.line[y], sdoc.was[y-d]) ||
			    blankrow(term.line[y]) ||
			    sametext(term.line[y], sdoc.was[y]))
				continue;
			n++;
			a = a < 0 ? y : a;
			b = y;
		}
		if (n && n >= best) {
			a = camealong(a, d, -1);
			b = camealong(b, d, +1);
		}
		if (n > best || (n == best && n && abs(d) < abs(by))) {
			best = n;
			by = d;
			r0 = MIN(a, a - d);
			r1 = MAX(b, b - d);
		}
	}
	/* rows that are new are not to be found, nor are those that changed
	 * for another reason */
	if (!by || 2 * best < changed - abs(by))
		by = 0;
	if (by) {
		if (!sdoc.on) {
			sdoc.r0 = r0;
			sdoc.r1 = r1;
			by = sdocroom(0) ? by : 0;
		} else {
			grow = MAX(sdoc.r0 - r0, 0);
			sdoc.r0 -= grow;
			sdoc.r1 = MAX(sdoc.r1, r1);
			if (!sdocroom(sdoc.at - grow)) {
				sdoc.r0 += grow;
				by = 0;
			}
		}
	}
	if (by) {
		sdocput(sdoc.was);
		if (sdocroom(sdoc.at - by)) {
			sdoc.on = 1;
			sel.ob.y += by;
			sel.oe.y += by;
		} else {
			by = 0;
		}
	}
	if (sdoc.on)
		sdocput(term.line);
	for (y = 0; y < term.row; y++)
		memcpy(sdoc.was[y], term.line[y], term.col * sizeof(Glyph));
	if (by) {
		LIMIT(sel.oe.y, sdoc.r0, sdoc.r1);
		selnormalize();
		tsetdirt(0, term.row - 1);
	}
	return by;
}

/* The program wrote where the selection is. */
static void
selgone(void)
{
	if (!sdoc.held)
		selclear();
}

void
selstart(int col, int row, int snap)
{
	selclear();
	row -= term.scr; /* a row of the view, kept as one of the screen */
	sel.mode = SEL_EMPTY;
	sel.type = SEL_REGULAR;
	sel.alt = IS_SET(MODE_ALTSCREEN);
	sel.snap = snap;
	sel.oe.x = sel.ob.x = col;
	sel.oe.y = sel.ob.y = row;
	selnormalize();

	if (sel.snap != 0)
		sel.mode = SEL_READY;
	tsetdirt(sel.nb.y + term.scr, sel.ne.y + term.scr);
}

/* All of the scrollback and the screen, up to the last row with text. */
void
tselectall(void)
{
	int last = term.row - 1, col;

	twall(); /* (older rows may wait to be wrapped anew) */
	while (last > HTOP && !tlinelen(last))
		last--;
	/* (not past the text: a newline would be copied after it) */
	col = MAX(tlinelen(last) - 1, 0);
	selstart(0, HTOP + term.scr, 0);
	selextend(col, last + term.scr, SEL_REGULAR, 0);
	selextend(col, last + term.scr, SEL_REGULAR, 1);
}

void
selextend(int col, int row, int type, int done)
{
	int oldey, oldex, oldsby, oldsey, oldtype;

	if (sel.mode == SEL_IDLE)
		return;
	if (done && sel.mode == SEL_EMPTY) {
		selclear();
		return;
	}

	row -= term.scr;
	/* past the rows that scroll: to the edge of them, seen from the end the
	 * selection began at (which may have scrolled out on this very side) */
	if (sdoc.on && row < sdoc.r0) {
		row = sel.ob.y < sdoc.r0 ? sdoc.r0 - 1 : sdoc.r0;
		col = sel.ob.y < sdoc.r0 ? term.col - 1 : 0;
	} else if (sdoc.on && row > sdoc.r1) {
		row = sel.ob.y > sdoc.r1 ? sdoc.r1 + 1 : sdoc.r1;
		col = sel.ob.y > sdoc.r1 ? 0 : term.col - 1;
	}
	oldey = sel.oe.y;
	oldex = sel.oe.x;
	oldsby = sel.nb.y;
	oldsey = sel.ne.y;
	oldtype = sel.type;

	sel.oe.x = col;
	sel.oe.y = row;
	selnormalize();
	sel.type = type;

	if (oldey != sel.oe.y || oldex != sel.oe.x || oldtype != sel.type || sel.mode == SEL_EMPTY)
		tsetdirt(MIN(sel.nb.y, oldsby) + term.scr, MAX(sel.ne.y, oldsey) + term.scr);

	sel.mode = done ? SEL_IDLE : SEL_READY;
}

void
selnormalize(void)
{
	int i;

	if (sel.type == SEL_REGULAR && sel.ob.y != sel.oe.y) {
		sel.nb.x = sel.ob.y < sel.oe.y ? sel.ob.x : sel.oe.x;
		sel.ne.x = sel.ob.y < sel.oe.y ? sel.oe.x : sel.ob.x;
	} else {
		sel.nb.x = MIN(sel.ob.x, sel.oe.x);
		sel.ne.x = MAX(sel.ob.x, sel.oe.x);
	}
	sel.nb.y = MIN(sel.ob.y, sel.oe.y);
	sel.ne.y = MAX(sel.ob.y, sel.oe.y);

	selsnap(&sel.nb.x, &sel.nb.y, -1);
	selsnap(&sel.ne.x, &sel.ne.y, +1);

	/* expand selection over line breaks */
	if (sel.type == SEL_RECTANGULAR)
		return;
	i = tlinelen(sel.nb.y);
	if (i < sel.nb.x)
		sel.nb.x = i;
	if (tlinelen(sel.ne.y) <= sel.ne.x)
		sel.ne.x = term.col - 1;
}

/* Whether a cell of the view is selected (tselected takes a screen row). */
int
selected(int x, int y)
{
	return tselected(x, y - term.scr);
}

int
tselected(int x, int y)
{
	if (sel.mode == SEL_EMPTY || sel.ob.x == -1 ||
			sel.alt != IS_SET(MODE_ALTSCREEN) ||
			(sdoc.on && !BETWEEN(y, sdoc.r0, sdoc.r1)))
		return 0;

	if (sel.type == SEL_RECTANGULAR)
		return BETWEEN(y, sel.nb.y, sel.ne.y)
		    && BETWEEN(x, sel.nb.x, sel.ne.x);

	return BETWEEN(y, sel.nb.y, sel.ne.y)
	    && (y != sel.nb.y || x >= sel.nb.x)
	    && (y != sel.ne.y || x <= sel.ne.x);
}

void
selsnap(int *x, int *y, int direction)
{
	int newx, newy, xt, yt;
	int delim, prevdelim;
	const Glyph *gp, *prevgp;

	switch (sel.snap) {
	case SNAP_WORD:
		/*
		 * Snap around if the word wraps around at the end or
		 * beginning of a line.
		 */
		prevgp = &HLINE(*y)[*x];
		prevdelim = ISDELIM(tfirst(prevgp->u));
		for (;;) {
			newx = *x + direction;
			newy = *y;
			if (!BETWEEN(newx, 0, term.col - 1)) {
				newy += direction;
				newx = (newx + term.col) % term.col;
				if (!BETWEEN(newy, HTOP, term.row - 1))
					break;

				if (direction > 0)
					yt = *y, xt = *x;
				else
					yt = newy, xt = newx;
				if (!(HLINE(yt)[xt].mode & ATTR_WRAP))
					break;
			}

			if (newx >= tlinelen(newy))
				break;

			gp = &HLINE(newy)[newx];
			delim = ISDELIM(tfirst(gp->u));
			if (!(gp->mode & ATTR_WDUMMY) && (delim != prevdelim
					|| (delim && gp->u != prevgp->u)))
				break;

			*x = newx;
			*y = newy;
			prevgp = gp;
			prevdelim = delim;
		}
		break;
	case SNAP_LINE:
		/*
		 * Snap around if the the previous line or the current one
		 * has set ATTR_WRAP at its end. Then the whole next or
		 * previous line will be selected.
		 */
		*x = (direction < 0) ? 0 : term.col - 1;
		if (direction < 0) {
			for (; *y > HTOP; *y += direction) {
				if (!(HLINE(*y-1)[term.col-1].mode
						& ATTR_WRAP)) {
					break;
				}
			}
		} else if (direction > 0) {
			for (; *y < term.row-1; *y += direction) {
				if (!(HLINE(*y)[term.col-1].mode
						& ATTR_WRAP)) {
					break;
				}
			}
		}
		break;
	}
}

char *
getsel(void)
{
	char *str = NULL, *ptr = NULL;
	size_t size = 0, used, most = (size_t)(term.col + 1) * CELLUTF;
	int y, lastx, linelen, wrapped;
	const Glyph *gp, *last;

	if (sel.ob.x == -1)
		return NULL;

	/* append every set & selected glyph to the selection */
	for (y = sel.nb.y; y <= sel.ne.y; y++) {
		/* room for a full row, its end and that of the text */
		used = str ? ptr - str : 0;
		if (size - used < most) {
			size = MAX(2 * size, used + most);
			str = xrealloc(str, size);
			ptr = str + used;
		}
		if ((linelen = tlinelen(y)) == 0) {
			*ptr++ = '\n';
			continue;
		}

		if (sel.type == SEL_RECTANGULAR) {
			gp = &selline(y)[sel.nb.x];
			lastx = sel.ne.x;
		} else {
			gp = &selline(y)[sel.nb.y == y ? sel.nb.x : 0];
			lastx = (sel.ne.y == y) ? sel.ne.x : term.col-1;
		}
		last = &selline(y)[MIN(lastx, linelen-1)];
		/* the row below goes on with this one: one line, and the blanks
		 * at the end of the row are in the middle of it */
		wrapped = sel.type != SEL_RECTANGULAR && lastx == term.col-1 &&
		          selline(y)[term.col-1].mode & ATTR_WRAP;
		while (!wrapped && last >= gp && last->u == ' ')
			--last;

		char *start = ptr;
		int image = 0;
		for ( ; gp <= last; ++gp) {
			if (gp->mode & (ATTR_WDUMMY | ATTR_WPAD))
				continue;
			if (gp->mode & ATTR_IMAGE) {
				image = 1;
				continue;
			}
			/* keep words on either side of a picture apart */
			if (image && ptr > start && ptr[-1] != ' ' && gp->u != ' ')
				*ptr++ = ' ';
			image = 0;
			ptr += cellencode(gp->u, ptr);
		}
		if (image && ptr == start)
			continue;

		/*
		 * Copy and pasting of line endings is inconsistent
		 * in the inconsistent terminal and GUI world.
		 * The best solution seems like to produce '\n' when
		 * something is copied from st and convert '\n' to
		 * '\r', when something to be pasted is received by
		 * st.
		 * FIXME: Fix the computer world.
		 */
		if ((y < sel.ne.y || lastx >= linelen) && !wrapped)
			*ptr++ = '\n';
	}
	*ptr = 0;
	return str;
}

void
selclear(void)
{
	sdocfree();
	if (sel.ob.x == -1)
		return;
	sel.mode = SEL_IDLE;
	sel.ob.x = -1;
	tsetdirt(sel.nb.y + term.scr, sel.ne.y + term.scr);
}

void
die(const char *errstr, ...)
{
	va_list ap;

	va_start(ap, errstr);
	vfprintf(stderr, errstr, ap);
	va_end(ap);
	term_end(1);
}

/*
 * What a program sent that is not known here: said only when asked for,
 * with UNDERTERM_DEBUG set. (It went to stderr always: a window started
 * from another terminal wrote all of it there.)
 */
static int
complaining(void)
{
	static int on = -1;

	if (on < 0)
		on = getenv("UNDERTERM_DEBUG") != NULL;
	return on;
}

void
complain(const char *fmt, ...)
{
	va_list ap;

	if (!complaining())
		return;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

void
execsh(char *cmd, char **args)
{
	char *sh, *prog, *arg;
	const struct passwd *pw;

	errno = 0;
	if ((pw = getpwuid(getuid())) == NULL) {
		if (errno)
			die("getpwuid: %s\n", strerror(errno));
		else
			die("who are you?\n");
	}

	if ((sh = getenv("SHELL")) == NULL)
		sh = (pw->pw_shell[0]) ? pw->pw_shell : cmd;

	if (args) {
		prog = args[0];
		arg = NULL;
	} else if (scroll) {
		prog = scroll;
		arg = utmp ? utmp : sh;
	} else if (utmp) {
		prog = utmp;
		arg = NULL;
	} else {
		prog = sh;
		arg = NULL;
	}
	DEFAULT(args, ((char *[]) {prog, arg, NULL}));

	unsetenv("COLUMNS");
	unsetenv("LINES");
	unsetenv("TERMCAP");
	setenv("LOGNAME", pw->pw_name, 1);
	setenv("USER", pw->pw_name, 1);
	setenv("SHELL", sh, 1);
	setenv("HOME", pw->pw_dir, 1);
	setenv("TERM", termname, 1);
	/* colours given as red, green, blue are shown as they are: programs
	 * that look for this need not fall back to the 256 of the palette */
	setenv("COLORTERM", "truecolor", 1);
	setenv("TERM_PROGRAM", "underterm", 1);
	setenv("TERM_PROGRAM_VERSION", VERSION, 1);

	signal(SIGCHLD, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	signal(SIGQUIT, SIG_DFL);
	signal(SIGTERM, SIG_DFL);
	signal(SIGALRM, SIG_DFL);

	execvp(prog, args);
	_exit(1);
}

void
sigchld(int a)
{
	int stat, n = 0;
	pid_t p;
	char msg[64];

	if ((p = waitpid(-1, &stat, WNOHANG)) < 0)
		die("waiting for pid %hd failed: %s\n", pid, strerror(errno));

	if (pid != p) {
		/* reinstall sigchld handler */
		signal(SIGCHLD, sigchld);
		return;
	}

	gr_remove_cache_dir();
	/* not die: this may have come in the middle of a malloc, and what exit
	 * runs crashed there with musl */
	if (WIFEXITED(stat) && WEXITSTATUS(stat))
		n = snprintf(msg, sizeof(msg), "child exited with status %d\n",
				WEXITSTATUS(stat));
	else if (WIFSIGNALED(stat))
		n = snprintf(msg, sizeof(msg), "child terminated due to signal %d\n",
				WTERMSIG(stat));
	if (n > 0 && write(2, msg, n) < 0)
		n = 1;
	_exit(n > 0);
}

void
stty(char **args)
{
	char cmd[_POSIX_ARG_MAX], **p, *q, *s;
	size_t n, siz;

	if ((n = strlen(stty_args)) > sizeof(cmd)-1)
		die("incorrect stty parameters\n");
	memcpy(cmd, stty_args, n);
	q = cmd + n;
	siz = sizeof(cmd) - n;
	for (p = args; p && (s = *p); ++p) {
		if ((n = strlen(s)) > siz-1)
			die("stty parameter length too long\n");
		*q++ = ' ';
		memcpy(q, s, n);
		q += n;
		siz -= n + 1;
	}
	*q = '\0';
	if (system(cmd) != 0)
		perror("Couldn't call stty");
}

/*
 * Registers the tty with an epoll that nobody waits on. Linux passes text on
 * faster for it, and for less: a million short lines take a reader that does
 * nothing 250 ms instead of 325 and 195 ms of processor time instead of 245,
 * 8 MB of text 60 instead of 70 (7.1, measured with select and poll as the
 * wait; waiting with the epoll itself is no better).
 */
static void
ttyregister(int fd)
{
#ifdef __linux__
	struct epoll_event e = { .events = EPOLLIN };

	if (tty_ep < 0)
		tty_ep = epoll_create1(EPOLL_CLOEXEC);
	if (tty_ep >= 0)
		epoll_ctl(tty_ep, EPOLL_CTL_ADD, fd, &e);
#else
	(void)fd;
#endif
}

int
ttynew(const char *line, char *cmd, const char *out, char **args)
{
	int m, s;
	struct termios tio;

	if (out) {
		term.mode |= MODE_PRINT;
		iofd = (!strcmp(out, "-")) ?
			  1 : open(out, O_WRONLY | O_CREAT, 0666);
		if (iofd < 0) {
			fprintf(stderr, "Error opening %s:%s\n",
				out, strerror(errno));
		}
	}

	if (line) {
		if ((cmdfd = open(line, O_RDWR)) < 0)
			die("open line '%s' failed: %s\n",
			    line, strerror(errno));
		dup2(cmdfd, 0);
		stty(args);
		cmdnb = fcntl(cmdfd, F_SETFL, fcntl(cmdfd, F_GETFL) | O_NONBLOCK) == 0;
		tty_open = 1;
		return cmdfd;
	}

	/* seems to work fine on linux, openbsd and freebsd */
	if (openpty(&m, &s, NULL, NULL, NULL) < 0)
		die("openpty failed: %s\n", strerror(errno));
#ifdef IUTF8
	/* text is UTF-8: in a line that the kernel edits (cat, read) a
	 * backspace takes away a whole character, not the last byte of it */
	if (tcgetattr(s, &tio) == 0) {
		tio.c_iflag |= IUTF8;
		tcsetattr(s, TCSANOW, &tio);
	}
#endif

	switch (pid = fork()) {
	case -1:
		die("fork failed: %s\n", strerror(errno));
		break;
	case 0:
#ifdef WAYLAND
		if (server_active) {
			int i;
			server_active = 0;
			signal(SIGPIPE, SIG_DFL);
			signal(SIGUSR1, SIG_DFL);
			if (term_env) {
				clearenv();
				for (i = 0; i < term_envc; i++) {
					char *e = term_env[i], *eq;
					if (!(eq = strchr(e, '=')))
						continue;
					*eq = '\0';
					setenv(e, eq + 1, 1);
					*eq = '=';
				}
			}
			if (term_shell)
				setenv("SHELL", term_shell, 1);
		}
#endif
		close(iofd);
		close(m);
		setsid(); /* create a new process group */
		dup2(s, 0);
		dup2(s, 1);
		dup2(s, 2);
		if (ioctl(s, TIOCSCTTY, NULL) < 0)
			die("ioctl TIOCSCTTY failed: %s\n", strerror(errno));
		if (s > 2)
			close(s);
#ifdef __OpenBSD__
		if (pledge("stdio getpw proc exec", NULL) == -1)
			die("pledge\n");
#endif
		execsh(cmd, args);
		break;
	default:
#ifdef __OpenBSD__
		if (pledge("stdio rpath tty proc", NULL) == -1)
			die("pledge\n");
#endif
		close(s);
		cmdfd = m;
		tty_open = 1;
		/* reads of it return at once when nothing has come (ttyread) */
		if (fcntl(m, F_SETFL, fcntl(m, F_GETFL) | O_NONBLOCK) == 0)
			cmdnb = 1;
		ttyregister(m);
#ifdef WAYLAND
		if (server_active)
			server_child_pid(pid);
		else
#endif
			signal(SIGCHLD, sigchld);
		break;
	}
	return cmdfd;
}

#ifdef TTYPUMP
/*
 * While a program redraws the screen as fast as it can, a second thread does
 * nothing but read the tty into a ring, and this one takes it from there: the
 * kernel's time for handing text on is no longer added to the time of
 * handling it. Only while the kernel is ahead, that is when reads bring a lot
 * (PUMPBIG): lines come a few at a time, the kernel being the slow one, and
 * there a second thread costs processor time and gains nothing. It sleeps
 * otherwise, and is not made before the first such flood (PUMPRATE bytes in
 * PUMPMS).
 *
 * The ring's memory is mapped twice in a row, so a piece of it never has to
 * be cut at the end. head counts the bytes put in, tail those taken out.
 */
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/eventfd.h>
#include <sys/mman.h>

#ifndef PUMPSIZ
#define PUMPSIZ  (1 << 18)
#define PUMPRATE 65536
#define PUMPMS   5
#endif
#define PUMPSOME 4096     /* worth waking up for */
#ifndef PUMPBIG
#define PUMPBIG  1024     /* bytes a read on average: the kernel is ahead */
#endif
#define PUMPLOOK 64       /* reads looked at together */

static struct {
	uchar *ring;
	atomic_size_t head, tail;
	atomic_int on;      /* the thread is reading */
	atomic_int waits;   /* the terminal sleeps until datafd says something */
	atomic_int full;    /* the thread sleeps until roomfd does */
	atomic_int stop;    /* it is to read no more */
	int startfd, datafd, roomfd;
	/* the terminal's own */
	int used;           /* text comes from the ring */
	int failed;
	size_t stuck;       /* bytes left that are no whole character yet */
} pump;

static void
pumptell(int fd)
{
	uint64_t one = 1;

	while (write(fd, &one, sizeof(one)) < 0 && errno == EINTR)
		;
}

static void
pumphear(int fd)
{
	uint64_t n;

	while (read(fd, &n, sizeof(n)) < 0 && errno == EINTR)
		;
}

static size_t
pumpleft(void)
{
	return atomic_load(&pump.head) - atomic_load(&pump.tail);
}

static void *
pumprun(void *arg)
{
	struct pollfd p = { cmdfd, POLLIN, 0 };
	const struct timespec soon = { 0, 50000 }, quiet = { 0, 3000000 };
	size_t head, room, sum;
	ssize_t r;
	int n, reads;

	(void)arg;
	for (;;) {
		pumphear(pump.startfd);
		sum = reads = 0;
		while (!atomic_load(&pump.stop)) {
			head = atomic_load_explicit(&pump.head, memory_order_relaxed);
			room = PUMPSIZ - (head - atomic_load(&pump.tail));
			if (room < PUMPSOME) {
				atomic_store(&pump.full, 1);
				if (PUMPSIZ - pumpleft() < PUMPSOME)
					pumphear(pump.roomfd);
				atomic_store(&pump.full, 0);
				continue;
			}
			r = read(cmdfd, pump.ring + head % PUMPSIZ, room);
			if (r > 0) {
				atomic_store(&pump.head, head + r);
				if (atomic_load(&pump.waits) && pumpleft() >= PUMPSOME &&
				    atomic_exchange(&pump.waits, 0))
					pumptell(pump.datafd);
				/* small pieces: the kernel is the slow one now, and
				 * a second thread only gets in its way */
				sum += r;
				if (++reads == PUMPLOOK) {
					if (sum < PUMPLOOK * PUMPBIG)
						break;
					sum = reads = 0;
				}
				continue;
			}
			if (r < 0 && errno == EINTR)
				continue;
			if (r == 0 || errno != EAGAIN)
				break; /* the terminal finds out itself */
			if ((n = ppoll(&p, 1, &soon, NULL)) == 0) {
				if (pumpleft() && atomic_exchange(&pump.waits, 0))
					pumptell(pump.datafd);
				n = ppoll(&p, 1, &quiet, NULL);
			}
			if (n == 0)
				break;
		}
		atomic_store(&pump.on, 0);
		if (atomic_exchange(&pump.waits, 0))
			pumptell(pump.datafd);
	}
	return NULL;
}

static int
pumpmake(void)
{
	pthread_t t;
	pthread_attr_t a;
	sigset_t all, old;
	uchar *m;
	int fd, ok;

	pump.startfd = eventfd(0, EFD_CLOEXEC);
	pump.roomfd = eventfd(0, EFD_CLOEXEC);
	pump.datafd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
	fd = memfd_create("tty", MFD_CLOEXEC);
	if (pump.startfd < 0 || pump.roomfd < 0 || pump.datafd < 0 || fd < 0 ||
	    ftruncate(fd, PUMPSIZ) < 0)
		return 0;
	m = mmap(NULL, 2 * PUMPSIZ, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (m == MAP_FAILED ||
	    mmap(m, PUMPSIZ, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED,
	         fd, 0) == MAP_FAILED ||
	    mmap(m + PUMPSIZ, PUMPSIZ, PROT_READ | PROT_WRITE,
	         MAP_SHARED | MAP_FIXED, fd, 0) == MAP_FAILED)
		return 0;
	close(fd);
	/* signals are the first thread's */
	sigfillset(&all);
	pthread_sigmask(SIG_SETMASK, &all, &old);
	pthread_attr_init(&a);
	pthread_attr_setstacksize(&a, 1 << 16);
	pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
	ok = pthread_create(&t, &a, pumprun, NULL) == 0;
	pthread_attr_destroy(&a);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	if (ok)
		pump.ring = m;
	return ok;
}

/* From here on the thread reads; the len bytes at s come before all that. */
static int
pumpstart(const char *s, int len)
{
	size_t tail = atomic_load(&pump.tail);

	if (pump.failed || (!pump.ring && (pump.failed = !pumpmake())))
		return 0;
	memcpy(pump.ring + tail % PUMPSIZ, s, len);
	atomic_store(&pump.head, tail + len);
	pump.stuck = 0;
	pump.used = 1;
	atomic_store(&pump.on, 1);
	pumptell(pump.startfd);
	return 1;
}

/* Handles what is in the ring. Once the thread has stopped and all is taken,
 * the start of a character left over goes to rest: its length, or -1. */
static int
pumpread(char *rest)
{
	size_t tail = atomic_load(&pump.tail), left, done = 0;
	int n, on;

	for (;;) {
		on = atomic_load(&pump.on);
		left = atomic_load(&pump.head) - tail;
		if (left <= pump.stuck || (done && on && left < PUMPSOME) ||
		    done >= PUMPSIZ)
			break;
		n = twrite((char *)pump.ring + tail % PUMPSIZ, MIN(left, PUMPSIZ / 8), 0);
		pump.stuck = n ? 0 : left;
		tail += n;
		done += n;
		atomic_store(&pump.tail, tail);
		if (PUMPSIZ - left + n >= PUMPSIZ / 2 && atomic_exchange(&pump.full, 0))
			pumptell(pump.roomfd);
	}
	if (on || left > pump.stuck)
		return -1;
	memcpy(rest, pump.ring + tail % PUMPSIZ, left);
	atomic_store(&pump.tail, tail + left);
	pump.used = 0;
	return left;
}
#endif

/*
 * For the main loop: the descriptor that tells when there is something for
 * ttyread, and in *now whether there is already.
 */
int
ttywaitfd(int *now)
{
	*now = 0;
#ifdef TTYPUMP
	if (pump.used) {
		atomic_store(&pump.waits, 1);
		if (!atomic_load(&pump.on) || pumpleft() >= pump.stuck + PUMPSOME) {
			atomic_store(&pump.waits, 0);
			*now = 1;
		}
		return pump.datafd;
	}
#endif
	return cmdfd;
}

static char readbuf[BUFSIZ];
static int readlen; /* bytes of a character that is not whole yet */

#ifdef WAYLAND
/* The line or the program is gone: a terminal of the server ends here. */
static void
ttyeof(void)
{
	if (pid <= 0)
		term_end(0);
	if (server_child_gone())
		term_end(server_child_code());
}
#endif

size_t
ttyread(void)
{
	char *const buf = readbuf;
	int buflen = readlen;
	int ret, written, turn;
	size_t got = 0;
#ifdef TTYPUMP
	static struct timespec since;
	static size_t flood, reads;
	struct timespec now;

	if (pump.used) {
		atomic_store(&pump.waits, 0);
		pumphear(pump.datafd);
		got = atomic_load(&pump.tail);
		if ((ret = pumpread(buf)) >= 0)
			readlen = ret;
		return atomic_load(&pump.tail) - got;
	}
#endif

	/*
	 * A program that prints a lot is read here a few hundred bytes at a
	 * time, as fast as the kernel passes them on: what has come while
	 * the last piece was handled is read at once, not after another
	 * round of the main loop (cmdfd does not block).
	 */
	for (turn = 0; turn < (cmdnb ? 64 : 1); turn++) {
		if (buflen >= LEN(readbuf))
			break;

		/* append read bytes to unprocessed bytes */
		ret = read(cmdfd, buf+buflen, LEN(readbuf)-buflen);

		if (ret < 0 && (errno == EAGAIN || errno == EINTR)) {
#ifdef WAYLAND
			if (errno == EAGAIN && inserver() && server_child_gone())
				term_end(server_child_code());
#endif
			break;
		}
		if (ret <= 0 && turn > 0)
			break; /* the next call says what it is */
		if (ret == 0) {
#ifdef __ANDROID__
			/* the end of one tty must not end the app */
			uttygone();
			return 0;
#else
			if (inserver()) {
#ifdef WAYLAND
				ttyeof();
#endif
				break;
			}
			term_end(0);
#endif
		}
		if (ret < 0 && errno == EIO && inserver()) {
#ifdef WAYLAND
			ttyeof();
#endif
			break;
		}
		if (ret < 0)
			die("couldn't read from shell: %s\n", strerror(errno));

		got += ret;
#ifdef TTYPUMP
		flood += ret;
		reads++;
#endif
		buflen += ret;
		written = twrite(buf, buflen, 0);
		buflen -= written;
		/* keep any incomplete UTF-8 byte sequence for the next call */
		if (buflen > 0)
			memmove(buf, buf + written, buflen);
	}
#ifdef TTYPUMP
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (cmdnb && flood >= PUMPRATE && flood >= reads * PUMPBIG &&
	    TIMEDIFF(now, since) <= PUMPMS && !inserver() &&
	    pumpstart(buf, buflen))
		buflen = 0;
	if (flood >= PUMPRATE || TIMEDIFF(now, since) > PUMPMS) {
		since = now;
		flood = reads = 0;
	}
#endif
	readlen = buflen;
	return got;
}

/* What the tty had no room for yet: sent on when it has (ttyflush). */
static struct {
	char *s;
	size_t off, len, cap; /* s[off..off+len) is left */
	size_t answers;       /* bytes of answers put in since it was empty */
} ttyq;

void
ttywrite(const char *s, size_t n, int may_echo)
{
	/* a program that asks and asks and does not read the answers */
	if (!may_echo && ttyq.len) {
		if (ttyq.answers + n > 1 << 20)
			return;
		ttyq.answers += n;
	}

	/* typing and pasting return the view to the screen */
	if (may_echo && term.scr)
		kscroll(-term.scr);

	const char *next;

	if (may_echo && IS_SET(MODE_ECHO))
		twrite(s, n, 1);

	if (!IS_SET(MODE_CRLF)) {
		ttywriteraw(s, n);
		return;
	}

	/* This is similar to how the kernel handles ONLCR for ttys */
	while (n > 0) {
		if (*s == '\r') {
			next = s + 1;
			ttywriteraw("\r\n", 2);
		} else {
			next = memchr(s, '\r', n);
			DEFAULT(next, s + n);
			ttywriteraw(s, next - s);
		}
		n -= next - s;
		s = next;
	}
}

void
ttywriteraw(const char *s, size_t n)
{
	ssize_t r;

	while (n > 0 && !ttyq.len) {
		/* one that blocks is given little at a time, as a slow line */
		r = write(cmdfd, s, cmdnb ? n : MIN(n, 256));
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 && errno == EAGAIN)
			break;
		if (r < 0)
			die("write error on tty: %s\n", strerror(errno));
		s += r;
		n -= r;
	}
	if (!n)
		return;
	if (ttyq.off + ttyq.len + n > ttyq.cap) {
		memmove(ttyq.s, ttyq.s + ttyq.off, ttyq.len);
		ttyq.off = 0;
		if (ttyq.len + n > ttyq.cap) {
			ttyq.cap = MAX(2 * ttyq.cap, ttyq.len + n);
			ttyq.s = xrealloc(ttyq.s, ttyq.cap);
		}
	}
	memcpy(ttyq.s + ttyq.off + ttyq.len, s, n);
	ttyq.len += n;
}

/*
 * What waits for the tty is written as far as it takes it. True when some
 * is left: to be called again when it can be written to.
 */
int
ttyflush(void)
{
	ssize_t r;

	while (ttyq.len) {
		r = write(cmdfd, ttyq.s + ttyq.off, cmdnb ? ttyq.len : MIN(ttyq.len, 256));
		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0 && errno == EAGAIN)
			return 1;
		if (r < 0)
			die("write error on tty: %s\n", strerror(errno));
		ttyq.off += r;
		ttyq.len -= r;
	}
	if (ttyq.cap) {
		free(ttyq.s);
		memset(&ttyq, 0, sizeof(ttyq));
	}
	return 0;
}

int
ttywaiting(void)
{
	return ttyq.len > 0;
}

/*
 * Text from elsewhere goes to the program as if typed, s changed on the
 * way: line ends (\n and \r\n) become the \r of Enter; for a program that
 * has pastes marked, ESC is left out, so the text cannot end the paste and
 * go on as if typed. It may come in parts: first and last say which this is.
 */
void
ttypaste(char *s, size_t n, int first, int last)
{
	static int cr;
	char *o = s;
	size_t i;
	int marked = xmodeset(MODE_BRCKTPASTE);

	if (tfinding()) {
		if (first)
			tfindtext(s, n);
		return;
	}
	if (first) {
		cr = 0;
		if (marked)
			ttywrite("\033[200~", 6, 0);
	}
	for (i = 0; i < n; i++) {
		if (s[i] == '\n' && cr) {
			cr = 0;
			continue;
		}
		cr = s[i] == '\r';
		if (s[i] != '\033' || !marked)
			*o++ = s[i] == '\n' ? '\r' : s[i];
	}
	ttywrite(s, o - s, 1);
	if (last && marked)
		ttywrite("\033[201~", 6, 0);
}

/*
 * The tty is one the caller opened (the Android build: a socket to the
 * app, which carries it to a shell on another machine).
 */
void
ttyuse(int fd)
{
	cmdfd = fd;
	cmdnb = fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK) == 0;
}

/*
 * The blocks with the newest `keep` rows of those that end in slot `last` of
 * the ring h (of `blocks` blocks) go to the start of a ring of their own, the
 * others are let go.
 */
static void
hmove(HBlock *h, int blocks, int last, int keep)
{
	HBlock *to = xcalloc(HBLOCKS, sizeof(HBlock));
	int i, b, n = 0;

	if (keep > 0) {
		n = last % HROWS + 1;
		n = n >= keep ? 1 : 1 + (keep - n + HROWS - 1) / HROWS;
		for (i = 0, b = last / HROWS; i < n; i++, b = b ? b - 1 : blocks - 1) {
			to[n-1-i] = h[b];
			h[b] = (HBlock){0};
		}
	}
	for (b = 0; b < blocks; b++)
		hfree(&h[b]);
	free(h);
	term.hist = to;
	term.histn = keep;
	term.histi = n ? (n - 1) * HROWS + last % HROWS : -1;
	term.histold = 0;
	term.histgen++;
}

/*
 * The scrollback is n rows at most from now on; of more than that the newest
 * stay.
 */
void
thistsize(int n)
{
	int had, keep, blocks = HBLOCKS;

	if (n == histsize)
		return;
	twall();
	had = term.histn;
	keep = MIN(had, n);
	histsize = n;
	if (!term.hist)
		return;
	hmove(term.hist, blocks, term.histi, keep);
	if (sel.ob.x != -1 && !sel.alt && sel.nb.y < -keep)
		selclear();
	if (term.scr > keep)
		term.scr = keep;
	tfulldirt();
#ifdef __GLIBC__
	if (had - keep > 1000)
		malloc_trim(0);
#endif
}

/* The scrollback is let go (not on the alternate screen, which has none). */
void
tclearhist(void)
{
	if (IS_SET(MODE_ALTSCREEN))
		return;
	selclear();
	if (term.scr)
		tfulldirt();
	partsfree();
	term.histold |= term.histn > 0;
	term.scr = term.histn = 0;
	term.histgen++;
}

/*
 * The rows of a cleared scrollback stay for those to come: clearing takes no
 * time, however long it was. When nothing happens they are let go.
 */
void
trest(void)
{
	int i, b, n;

	hinflated(-1);
	hfree(&hspare);
	/* the room the newest block has to grow, if that is much */
	b = MAX(term.histi, 0) / HROWS;
	if (term.hist && term.hist[b].at &&
	    term.hist[b].cap - term.hist[b].used > 16384) {
		term.hist[b].cap = term.hist[b].used + HPAST;
		term.hist[b].d = xrealloc(term.hist[b].d, term.hist[b].cap);
	}
	if (!term.histold)
		return;
	/* the blocks the rows kept are in, the newest's first */
	n = term.histn ? (term.histn + HROWS - 2 - term.histi % HROWS) / HROWS + 1 : 0;
	for (i = 0, b = MAX(term.histi, 0) / HROWS; i < HBLOCKS;
			i++, b = b ? b - 1 : HBLOCKS - 1) {
		if (i >= n)
			hfree(&term.hist[b]);
	}
	if (!n)
		term.histi = -1;
	term.histold = 0;
}

/*
 * A block of the scrollback is deflated: 1, or 0 when there is none left to
 * do. (Each takes a fraction of a millisecond, all of a long scrollback too
 * long for a key to wait.) The newest block stays as it is. While the
 * scrollback is searched they are inflated again instead.
 */
int
tpack(void)
{
	HBlock *b;
	uLongf len;
	uchar *z, *d;
	int i;

	if (!term.hist || term.histold)
		return find.cold = 0;
	if (find.on) {
		/* the other way: all of them are read for the first letter */
		for (i = 0; i < HBLOCKS; i++) {
			if (term.hist[i].d && !term.hist[i].at) {
				hopen(&term.hist[i]);
				return 1;
			}
		}
		return find.cold = 0;
	}
	for (i = 0; i < HBLOCKS; i++) {
		b = &term.hist[i];
		if (!b->at || b->n < HROWS || b->solid || i == term.histi / HROWS)
			continue;
		len = compressBound(b->used);
		if (!(z = malloc(len)))
			return 0;
		if (compress2(z, &len, b->d, b->used, 3) != Z_OK ||
		    len > b->used - b->used / 4 || !(d = malloc(len))) {
			free(z);
			b->solid = 1;
			return 1;
		}
		memcpy(d, z, len);
		free(z);
		i = b->used;
		hfree(b);
		*b = (HBlock){ .d = d, .n = HROWS, .used = len, .cap = i,
				.id = ++packed };
		return 1;
	}
	return 0;
}

/* All the text of the scrollback and the screen, as a selection of it. */
char *
tgetall(void)
{
	Selection keep = sel;
	char *s;
	int on = sdoc.on;

	twall();
	sdoc.on = 0;
	sel.type = SEL_REGULAR;
	sel.snap = 0;
	sel.alt = IS_SET(MODE_ALTSCREEN);
	sel.mode = SEL_IDLE;
	sel.ob.x = 0;
	sel.ob.y = IS_SET(MODE_ALTSCREEN) ? 0 : -term.histn;
	sel.oe.x = term.col - 1;
	sel.oe.y = term.row - 1;
	selnormalize();
	s = getsel();
	sel = keep;
	sdoc.on = on;
	return s;
}

void
ttyresize(int tw, int th)
{
	term.pixw = tw;
	term.pixh = th;

	struct winsize w;

	w.ws_row = term.row;
	w.ws_col = term.col;
	w.ws_xpixel = tw;
	w.ws_ypixel = th;
	if (ioctl(cmdfd, TIOCSWINSZ, &w) < 0)
		fprintf(stderr, "Couldn't set window size: %s\n", strerror(errno));
}

void
ttyhangup(void)
{
	/* we are about to exit: that the shell does is no news, and sigchld in
	 * the middle of our exit called exit again, which could hang */
	if (!inserver())
		signal(SIGCHLD, SIG_IGN);
	/* Send SIGHUP to shell */
	if (pid > 0)
		kill(pid, SIGHUP);
}

int
tattrset(int attr)
{
	int i, j;

	for (i = 0; i < term.row-1; i++) {
		for (j = 0; j < term.col-1; j++) {
			if (TLINE(i)[j].mode & attr)
				return 1;
		}
	}

	return 0;
}

void
tsetdirt(int top, int bot)
{
	int i;

	LIMIT(top, 0, term.row-1);
	LIMIT(bot, 0, term.row-1);

	for (i = top; i <= bot; i++)
		term.dirty[i] |= 2;
}

/*
 * Rows whose cells may have changed: drawn only if they differ from what
 * is shown (tsetdirt: drawn whatever they hold).
 */
static void
tsoftdirt(int top, int bot)
{
	int i;

	LIMIT(top, 0, term.row-1);
	LIMIT(bot, 0, term.row-1);

	/* rows marked by the last call and not drawn since (a flood of
	 * lines asks for the same rows at every one of them) */
	if (top >= softtop && bot <= softbot)
		return;
	{
		int *restrict d = term.dirty;

		for (i = top; i <= bot; i++)
			d[i] |= 1;
	}
	softtop = top;
	softbot = bot;
}

void
tsetdirtattr(int attr)
{
	int i, j;

	for (i = 0; i < term.row-1; i++) {
		for (j = 0; j < term.col-1; j++) {
			if (TLINE(i)[j].mode & attr) {
				tsetdirt(i, i);
				break;
			}
		}
	}
}

void
tfulldirt(void)
{
	tsetdirt(0, term.row-1);
}

/* Whether every row is drawn next, whatever it holds. */
int
talldirty(void)
{
	int i;

	for (i = 0; i < term.row && term.dirty[i] & 2; i++)
		;
	return i == term.row;
}

/* the cursor saved for the main screen [0] and the alternate one [1] */
static TCursor savedcur[2];

void
tcursor(int mode)
{
	int alt = IS_SET(MODE_ALTSCREEN);

	if (mode == CURSOR_SAVE) {
		savedcur[alt] = term.c;
	} else if (mode == CURSOR_LOAD) {
		term.c = savedcur[alt];
		tmoveto(savedcur[alt].x, savedcur[alt].y);
	}
}

void
treset(void)
{
	uint i;

	term.c = (TCursor){{
		.mode = ATTR_NULL,
		.fg = defaultfg,
		.bg = defaultbg,
		.decor = DECOR_DEFAULT_COLOR
	}, .x = 0, .y = 0, .state = CURSOR_DEFAULT};

	memset(term.tabs, 0, term.col * sizeof(*term.tabs));
	for (i = tabspaces; i < term.col; i += tabspaces)
		term.tabs[i] = 1;
	term.top = 0;
	term.bot = term.row - 1;
	term.mode = MODE_WRAP|MODE_UTF8;
	memset(term.kbd, 0, sizeof(term.kbd));
	memset(term.kbdn, 0, sizeof(term.kbdn));
	memset(term.trantbl, CS_USA, sizeof(term.trantbl));
	term.charset = 0;

	for (i = 0; i < 2; i++) {
		tmoveto(0, 0);
		tcursor(CURSOR_SAVE);
		tclearregion(0, 0, term.col-1, term.row-1);
		tswapscreen();
	}
}

/*
 * The soft reset (CSI ! p): how text is written and keys are sent is as at
 * the start; what is on the screen, the cursor's place and the modes the
 * program reads the mouse with stay.
 */
static void
tsoftreset(void)
{
	term.c.attr = (Glyph){ .fg = defaultfg, .bg = defaultbg,
			.decor = DECOR_DEFAULT_COLOR };
	term.c.state &= ~CURSOR_ORIGIN;
	term.top = 0;
	term.bot = term.row - 1;
	MODBIT(term.mode, 1, MODE_WRAP);
	MODBIT(term.mode, 0, MODE_INSERT);
	memset(term.trantbl, CS_USA, sizeof(term.trantbl));
	term.charset = 0;
	xsetmode(0, MODE_HIDE | MODE_APPCURSOR | MODE_APPKEYPAD);
}

/* The program in the foreground turns a mode on. */
static void
town(int which)
{
	pid_t p = tcgetpgrp(cmdfd);

	term.owner[which] = p > 0 ? p : 0;
	term.by[which] = p > 0 && p == term.markpg ? term.shell : SH_UNKNOWN;
}

/*
 * Whether the program that turned a mode on is gone (0: not known): there
 * is no such process group, or the shell the window was opened with is in
 * the foreground again (a killed program's children may live on).
 */
static int
tgone(int which)
{
	pid_t p = term.owner[which];

	if (p <= 0)
		return p < 0;	/* (-1: a prompt told that it is) */
	if (kill(-p, 0) < 0 && errno == ESRCH)
		return 1;
	return p != pid && pid > 0 && tcgetpgrp(cmdfd) == pid;
}

/*
 * A program that was killed, or a connection that broke, leaves the mouse,
 * the focus and the keyboard reported to a shell that takes it for typed
 * text. Asked before any of it is sent: what was turned on by a program
 * that is no more is off.
 */
void
tleftmodes(void)
{
	int i;

	for (i = OWN_KBD; i <= OWN_ALTKBD; i++) {
		if ((term.kbd[i] || term.kbdn[i]) && tgone(i))
			term.kbd[i] = term.kbdn[i] = 0;
	}
	if (xmodeset(MODE_MOUSE) && tgone(OWN_MOUSE)) {
		xsetpointermotion(0);
		xsetmode(0, MODE_MOUSE | MODE_MOUSESGR);
	}
	if (xmodeset(MODE_FOCUS) && tgone(OWN_FOCUS))
		xsetmode(0, MODE_FOCUS);
}

/*
 * Whether a mode was turned on through the process that is in the foreground
 * now, and not by the shell for its prompt. That process may only pass on
 * what a shell on another terminal or machine says (ssh, script,
 * homectl-pty): who runs behind it cannot be asked.
 */
static int
tthrough(int which)
{
	return term.owner[which] > 0 && term.by[which] != SH_PROMPT &&
	       term.owner[which] == tcgetpgrp(cmdfd);
}

/*
 * A shell is about to prompt, or (ended) says that its command ended: the
 * rest of what a killed program left.
 */
static void
tpromptreset(int ended)
{
	int i, left;

	/* No shell prompts with the mouse on or on the alternate screen: with
	 * one of those left, all is. Else only the shell's word counts, some
	 * programs mark prompts of their own while they run. */
	left = (xmodeset(MODE_MOUSE) && tthrough(OWN_MOUSE)) ||
	       (IS_SET(MODE_ALTSCREEN) && tthrough(OWN_ALTSCREEN));
	for (i = 0; i < OWN_COUNT; i++) {
		if (tthrough(i) && (left || (ended && term.by[i] == SH_RUNS)))
			term.owner[i] = -1;
	}
	tleftmodes();
	if (IS_SET(MODE_ALTSCREEN) && tgone(OWN_ALTSCREEN)) {
		tsetmode(1, 0, (const int[]){ 1049 }, 1);
		tsoftreset();
	}
	if (xmodeset(MODE_HIDE) && tgone(OWN_HIDE))
		xsetmode(0, MODE_HIDE);
	if (xmodeset(MODE_APPCURSOR | MODE_APPKEYPAD) && tgone(OWN_KEYS))
		xsetmode(0, MODE_APPCURSOR | MODE_APPKEYPAD);
}

/*
 * The shell's marks (OSC 133): A, a prompt starts; C, a command starts;
 * D, it ended. A alone does not tell when a command runs.
 */
static void
tshellmark(char c)
{
	pid_t p = tcgetpgrp(cmdfd);

	if (c != 'A' && c != 'C' && c != 'D')
		return;
	if (c != 'C')
		tpromptreset(c == 'D');
	if (p != term.markpg)
		term.shell = SH_UNKNOWN;
	term.markpg = p;
	if (c == 'C')
		term.shell = SH_RUNS;
	else if (term.shell != SH_UNKNOWN)
		term.shell = SH_PROMPT;
}

void
tnew(int col, int row)
{
	term = (Term){.c = {.attr = {.fg = defaultfg,
				     .bg = defaultbg,
				     .decor = DECOR_DEFAULT_COLOR}}};
	tresize(col, row);
	treset();
}

/*
 * Rows top to bot of what is drawn are to move up n rows (down for n < 0)
 * before the next draw: the screen scrolled, and the rows that only moved
 * are not drawn again. term.dirty is kept for the rows as they will be
 * after the move.
 */
static struct { int top, bot, n, over; } pend;

/* The move is not made after all: its rows are drawn again. */
static void
tdroppend(void)
{
	if (pend.n)
		tsoftdirt(pend.top, pend.bot);
	pend.n = 0;
}

/*
 * Whether rows top to bot scrolling by n (up: n > 0) can be shown by
 * moving what is drawn. Not with a selection (its rows are marked where
 * they were), pictures (theirs are placed by cell), a notice over the text
 * (it would move along), a scrolled view, or a
 * move waiting for other rows or the other way.
 */
static int
tcanshift(int top, int bot, int n)
{
#ifdef NO_SHIFT
	return 0;
#endif
	if (sel.ob.x != -1 || gr_image_count() || xtoasted())
		return 0;
	/* output faster than it is drawn scrolls it all away between two
	 * draws: nothing to move, and no more is tried until the next one */
	if (pend.over)
		return 0;
	if (pend.n && (pend.top != top || pend.bot != bot || (pend.n > 0) != (n > 0)))
		return 0;
	if (abs(pend.n + n) >= bot - top + 1) {
		pend.over = 1;
		return 0;
	}
	return 1;
}

/*
 * Bumped whenever cells under the text move or are cleared outside
 * tcreateunderplaceholder: a placement made again with nothing changed in
 * between needs no rewrite.
 */
static unsigned undergen;

void
tswapscreen(void)
{
	/* (its rows were followed there) */
	if (sdoc.on || sdoc.held)
		selclear();
	undergen++;
	term.scr = 0;
	Line *tmp = term.line;

	term.line = term.alt;
	term.alt = tmp;
	tmp = term.under;
	term.under = term.altunder;
	term.altunder = tmp;
	int any = term.underany;
	term.underany = term.altunderany;
	term.altunderany = any;
	int *u = term.used;
	term.used = term.altused;
	term.altused = u;
	char *ok = term.tailok;
	term.tailok = term.alttailok;
	term.alttailok = ok;
	term.mode ^= MODE_ALTSCREEN;
	tfulldirt();
}

void
tscrolldown(int orig, int n)
{
	int i, u, shift;
	Line temp;

	LIMIT(n, 0, term.bot-orig+1);
	undergen++;

	shift = n > 0 && !term.scr && tcanshift(orig, term.bot, -n);
	if (!shift) {
		tdroppend();
		tsoftdirt(orig, term.bot-n);
	}
	tclearregion(0, term.bot-n+1, term.col-1, term.bot);
	if (shift) {
		softbot = -1;
		memmove(term.dirty + orig + n, term.dirty + orig,
				(term.bot - orig + 1 - n) * sizeof(*term.dirty));
		for (i = orig; i < orig + n; i++)
			term.dirty[i] |= 1;
		pend.top = orig;
		pend.bot = term.bot;
		pend.n -= n;
	}

	/* nearly always there is nothing under the text to clear away */
	for (i = term.bot-n+1; term.underany && i <= term.bot; i++)
		memset(term.under[i], 0, term.col * sizeof(Glyph));
	for (i = term.bot; i >= orig+n; i--) {
		temp = term.line[i];
		term.line[i] = term.line[i-n];
		term.line[i-n] = temp;
		u = term.used[i];
		term.used[i] = term.used[i-n];
		term.used[i-n] = u;
		u = term.tailok[i];
		term.tailok[i] = term.tailok[i-n];
		term.tailok[i-n] = u;
		temp = term.under[i];
		term.under[i] = term.under[i-n];
		term.under[i-n] = temp;
	}

	selscroll(orig, n);
}

/* cell i is a wide letter and i+1 its second half, as hpack keeps them as one */
#define HPAIR(l, i, len) (((l)[i].mode & ATTR_WIDE) && (i)+1 < (len) && \
		(l)[(i)+1].u == 0 && (l)[(i)+1].mode == ATTR_WDUMMY && \
		hword(&(l)[(i)+1], 6) == hword(&(l)[i], 6) && \
		hword(&(l)[(i)+1], 12) == hword(&(l)[i], 12))

/* eight bytes of a cell from byte at on */
static inline uint64_t
hword(const Glyph *g, int at)
{
	uint64_t w;

	memcpy(&w, (const char *)g + at, 8);
	return w;
}

/* hpack compares a cell's looks as the 16 bytes after its character, its
 * colours, decoration and link as the 14 after its flags */
typedef char glyph_looks_follow_u[offsetof(Glyph, mode) == 4 &&
		offsetof(Glyph, link) == 6 && offsetof(Glyph, fg) == 8 &&
		offsetof(Glyph, bg) == 12 && offsetof(Glyph, decor) == 16 &&
		sizeof(Glyph) == 20 ? 1 : -1];

/* u, seven bits to a byte */
static inline uchar *
hput(uchar *o, uint64_t u)
{
	for (; u >= 0x80; u >>= 7)
		*o++ = (u & 0x7f) | 0x80;
	*o++ = u;
	return o;
}

static inline const uchar *
hget(const uchar *s, uint64_t *u)
{
	uint64_t v = 0;
	int sh = 0;

	while (*s >= 0x80) {
		v |= (uint64_t)(*s++ & 0x7f) << sh;
		sh += 7;
	}
	*u = v | (uint64_t)*s++ << sh;
	return s;
}

/*
 * The looks a row's first run is told apart from: no flags or link, the
 * colours config.def.h has for default (fixed numbers, not defaultfg and
 * defaultbg, so a reloaded configuration does not change what is kept),
 * the default decoration. HBASE0 and HBASE1 are the same as hword gives
 * them at 4 and 12.
 */
#define HBASE_FG 258
#define HBASE_BG 259
#define HBASE0 ((uint64_t)HBASE_FG << 32)
#define HBASE1 ((uint64_t)DECOR_DEFAULT_COLOR << 32 | HBASE_BG)

static void
hbase(Glyph *g)
{
	memset(g, 0, sizeof(*g));
	g->fg = HBASE_FG;
	g->bg = HBASE_BG;
	g->decor = DECOR_DEFAULT_COLOR;
}

#ifdef __SSE2__
/* Four cells with these looks (their 16 bytes) and no character. */
static inline void
hlooks(__m128i k[5], uint64_t k0, uint64_t k1)
{
	__m128i l = _mm_set_epi64x(k1, k0);

	k[0] = _mm_slli_si128(l, 4);
	k[1] = _mm_or_si128(_mm_srli_si128(l, 12), _mm_slli_si128(l, 8));
	k[2] = _mm_or_si128(_mm_srli_si128(l, 8), _mm_slli_si128(l, 12));
	k[3] = _mm_srli_si128(l, 4);
	k[4] = l;
}

/*
 * The characters of sixteen cells as bytes, when all of them are ASCII and
 * have the looks `k` is made of (hlooks): 0 if one is not or does not.
 * Four cells are five vectors: with the looks taken off, all that is left
 * in them is a character each, in a place of its own.
 */
static inline int
hsixteen(uchar *o, const Glyph *g, const __m128i k[5])
{
	const __m128i m0 = _mm_setr_epi32(-1, 0, 0, 0), m1 = _mm_setr_epi32(0, -1, 0, 0),
			m2 = _mm_setr_epi32(0, 0, -1, 0), m3 = _mm_setr_epi32(0, 0, 0, -1);
	__m128i a, b, c, d, bad = _mm_setzero_si128(), u[4];
	int i;

	for (i = 0; i < 4; i++) {
		const __m128i *v = (const __m128i *)(g + 4 * i);

		a = _mm_xor_si128(_mm_loadu_si128(v), k[0]);
		b = _mm_xor_si128(_mm_loadu_si128(v + 1), k[1]);
		c = _mm_xor_si128(_mm_loadu_si128(v + 2), k[2]);
		d = _mm_xor_si128(_mm_loadu_si128(v + 3), k[3]);
		bad = _mm_or_si128(bad, _mm_xor_si128(_mm_loadu_si128(v + 4),
				k[4]));
		bad = _mm_or_si128(bad, _mm_or_si128(
				_mm_or_si128(_mm_andnot_si128(m0, a), _mm_andnot_si128(m1, b)),
				_mm_or_si128(_mm_andnot_si128(m2, c), _mm_andnot_si128(m3, d))));
		u[i] = _mm_or_si128(_mm_or_si128(a, b), _mm_or_si128(c, d));
	}
	if (_mm_movemask_epi8(_mm_cmpeq_epi8(bad, _mm_setzero_si128())) != 0xffff)
		return 0;
	/* (what is past 0x7f stays past it, and 0 stays 0) */
	a = _mm_packus_epi16(_mm_packs_epi32(u[0], u[1]), _mm_packs_epi32(u[2], u[3]));
	if (_mm_movemask_epi8(_mm_or_si128(a, _mm_cmpeq_epi8(a, _mm_setzero_si128()))))
		return 0;
	_mm_storeu_si128((__m128i *)o, a);
	return 1;
}
#endif

/* A row's first len cells as a scrollback row, at p, where there is room for
 * PROOM(len) bytes: how many it takes. */
static size_t
hpack(PRow *p, const Glyph *l, int len)
{
	const Glyph *g, *b;
	uchar *o, *f, *e;
	ushort m0;
	uint64_t u, k0, k1, w0, w1, pk0, pk1;
	int i, n, pair, fl, c, odd = 0;

	o = p->d;
	pk0 = HBASE0;
	pk1 = HBASE1;
	/*
	 * Runs of cells that look the same: a cell's looks (flags, link,
	 * colours, decoration) are the 16 bytes after its character, so
	 * one comparison tells whether it goes on the run.
	 */
	for (i = 0; i < len; ) {
		b = &l[i];
		m0 = HPAIR(l, i, len) ? b->mode & ~ATTR_WIDE : b->mode;
		odd |= m0;
		/* the run's looks as two words, its flags as the header has them */
		k0 = (hword(b, 4) & ~(uint64_t)0xffff) | m0;
		k1 = hword(b, 12);
		/* the header, with room as if the count were under 128 */
		f = o;
		e = f + 2;
		fl = 0;
		if (k1 == pk1 && (uint32_t)k0 == (uint32_t)pk0) {
			/* the same but for the letters' colour, if that */
			if (k0 != pk0 && b->fg < 0x4000) {
				fl = 2;
				c = b->fg >= 0x80;
				e[0] = b->fg | c << 7;
				e[1] = b->fg >> 7;
				e += 1 + c;
				goto cells;
			}
		}
		if (k0 != pk0 || k1 != pk1)
			fl = ((ushort)k0 != (ushort)pk0) |
			     ((k0 ^ pk0) >> 32 != 0) << 1 |
			     ((uint32_t)k1 != (uint32_t)pk1) << 2 |
			     ((k1 ^ pk1) >> 32 != 0) << 3 |
			     ((k0 >> 16 & 0xffff) != (pk0 >> 16 & 0xffff)) << 4;
		if (fl & 1)
			e = hput(e, m0);
		if (fl & 2)
			e = hput(e, b->fg);
		if (fl & 4)
			e = hput(e, b->bg);
		if (fl & 8)
			e = hput(e, b->decor);
		if (fl & 16)
			e = hput(e, b->link);
cells:
		o = e;
		n = 0;
#ifdef __SSE2__
		/* (words of a colour each are over before that) */
		if (len - i >= 16 && !(b->mode & ATTR_WIDE) &&
		    hword(b + 15, 4) == k0 && hword(b + 15, 12) == k1 &&
		    hword(b + 7, 4) == k0 && hword(b + 7, 12) == k1) {
			__m128i like[5];

			hlooks(like, k0, k1);
			while (len - i >= 16 && n < 0x7fff - 16 &&
			       hsixteen(o, &l[i], like))
				i += 16, n += 16, o += 16;
			/* what is left at the row's end: its last sixteen,
			 * some of them once more */
			if (n && i < len && len - i < 16 && n < 0x7fff - 16 &&
			    hsixteen(o - (16 - (len - i)), &l[len-16], like)) {
				o += len - i;
				n += len - i;
				i = len;
			}
		}
#endif
		/* the usual cells: ASCII, narrow, as the run looks */
		if (!(k0 & ATTR_WIDE)) {
			for (; i < len && n < 0x7fff; i++, n++) {
				g = &l[i];
				if (((hword(g, 4) ^ k0) | (hword(g, 12) ^ k1)) != 0 ||
				    g->u - 1 >= 0x7f)
					break;
				*o++ = g->u;
			}
			/* the next run, which is not a wide letter of this one */
			if (n && i < len && !(l[i].mode & ATTR_WIDE) &&
			    ((hword(&l[i], 4) ^ k0) | (hword(&l[i], 12) ^ k1)) != 0)
				goto counted;
		}
		for (; i < len && n < 0x7fff; i++, n++) {
			g = &l[i];
			w0 = hword(g, 4);
			w1 = hword(g, 12);
			if (g->u - 1 < 0x7f && w0 == k0 && w1 == k1 &&
			    !(w0 & ATTR_WIDE)) {
				/* the usual cell: ASCII, narrow, as the run looks */
				*o++ = g->u;
				continue;
			}
			if (g->u - 0x80 < 0x4000 - 0x80 && w0 == k0 && w1 == k1 &&
			    !(w0 & ATTR_WIDE)) {
				/* the same in most other alphabets: hput's two bytes */
				*o++ = g->u | 0x80;
				*o++ = g->u >> 7;
				continue;
			}
			pair = HPAIR(l, i, len);
			if (pair)
				w0 &= ~(uint64_t)ATTR_WIDE;
			if (n && (w0 != k0 || w1 != k1))
				break;
			u = g->u;
			if (pair || !u) {
				/* a wide letter with its half, or a lone 0 */
				*o++ = 0;
				u = pair ? u + 1 : 0;
				i += pair;
			}
			o = hput(o, u);
		}
counted:
		/* a longer run's count takes a byte or two more */
		if (n >= 0x80) {
			c = n >= 0x4000 ? 2 : 1;
			memmove(f + 2 + c, f + 2, o - (f + 2));
			o += c;
		}
		f[0] = fl;
		hput(f + 1, n);
		pk0 = k0;
		pk1 = k1;
	}
	p->len = len;
	p->nbytes = o - p->d;
	p->odd = (odd & (ATTR_WRAP | ATTR_WIDE | ATTR_WDUMMY | ATTR_WPAD |
			ATTR_IMAGE)) != 0;
	p->mode0 = len ? l[0].mode : 0;
	return PSIZE(p->nbytes);
}

/* The first cells of a scrollback row, max of them at most: how many. */
static int
hunpack(const PRow *p, Glyph *out, int max)
{
	const uchar *s = p->d, *e = s + p->nbytes;
	Glyph g;
	uint64_t u, v;
	ushort m0;
	int x = 0, n, i, fl, pair;

	hbase(&g);
	while (s < e && x < max) {
		fl = *s++;
		s = hget(s, &v);
		n = v;
		if (fl & 1)
			s = hget(s, &v), g.mode = v;
		if (fl & 2)
			s = hget(s, &v), g.fg = v;
		if (fl & 4)
			s = hget(s, &v), g.bg = v;
		if (fl & 8)
			s = hget(s, &v), g.decor = v;
		if (fl & 16)
			s = hget(s, &v), g.link = v;
		m0 = g.mode;
		for (i = 0; i < n && x < max; i++) {
			pair = 0;
			if (*s == 0) {
				s++;
				pair = *s != 0;
			}
			if (*s < 0x80)
				u = *s++;
			else
				s = hget(s, &u);
			g.u = u - pair;
			g.mode = pair ? m0 | ATTR_WIDE : m0;
			out[x++] = g;
			if (pair && x < max) {
				out[x] = g;
				out[x].u = 0;
				out[x++].mode = ATTR_WDUMMY;
			}
		}
		g.mode = m0;
		/* the rest of a run cut short: stepped over */
		for (; i < n; i++) {
			if (*s == 0)
				s++;
			while (*s++ >= 0x80)
				;
		}
	}
	return x;
}

static void
hfree(HBlock *b)
{
	free(b->d);
	free(b->at);
	*b = (HBlock){0};
}

/* The rows of a deflated block, in o. */
static void
hinflate(const HBlock *b, HBlock *o)
{
	uLongf len = b->cap;
	uint32_t at;
	int i;

	if (o->cap < len + HPAST) {
		o->cap = len + HPAST;
		o->d = xrealloc(o->d, o->cap);
	}
	if (!o->at)
		o->at = xmalloc(HROWS * sizeof(*o->at));
	if (uncompress(o->d, &len, b->d, b->used) != Z_OK || len != b->cap)
		die("the scrollback can't be read: out of memory?\n");
	for (i = 0, at = 0; i < b->n; i++) {
		o->at[i] = at;
		at += PSIZE(((PRow *)(o->d + at))->nbytes);
	}
	o->n = b->n;
	o->used = len;
}

/* ... and those rows in its place. */
static void
hopen(HBlock *b)
{
	HBlock o = {0};

	hinflate(b, &o);
	hfree(b);
	*b = o;
}

/* The last blocks read are kept inflated: that one, or with -1 they go. */
static const HBlock *
hinflated(int i)
{
	static HBlock c[2];
	static int last;

	if (i < 0) {
		hfree(&c[0]);
		hfree(&c[1]);
		return NULL;
	}
	if (c[last].id != term.hist[i].id) {
		last = !last;
		if (c[last].id != term.hist[i].id) {
			hinflate(&term.hist[i], &c[last]);
			c[last].id = term.hist[i].id;
		}
	}
	return &c[last];
}

/* The row in a slot of the ring, until another is asked for. */
static const PRow *
hrow(int slot)
{
	const HBlock *b = &term.hist[slot / HROWS];

	slot %= HROWS;
	if (slot >= b->n)
		return NULL;
	if (!b->at) {
		/* (a search goes through all of them, for every letter typed) */
		if (find.on)
			hopen((HBlock *)b);
		else
			b = hinflated(b - term.hist);
	}
	return (const PRow *)(b->d + b->at[slot]);
}

/* Where the next row of a block goes, with room for `most` bytes. It is
 * filled where there is room to spare, the same memory for one after the
 * other. */
static PRow *
hroom(HBlock *b, size_t most)
{
	size_t need = b->used + most + HPAST;

	if (!b->at)
		b->at = xmalloc(HROWS * sizeof(*b->at));
	if (!b->d) {
		b->d = hspare.d;
		b->cap = hspare.cap;
		hspare = (HBlock){0};
	}
	if (need > b->cap) {
		b->cap = MAX(need, MIN(2 * (size_t)b->cap, UINT32_MAX));
		b->d = xrealloc(b->d, b->cap);
	}
	return (PRow *)(b->d + b->used);
}

/* The row put there is so many bytes. A block that is full gets memory of
 * its own of just its size. */
static void
hfilled(HBlock *b, size_t size)
{
	uchar *d;

	b->at[b->n++] = b->used;
	b->used += size;
	if (b->n == HROWS) {
		d = xmalloc(b->used + HPAST);
		memcpy(d, b->d, b->used);
		free(hspare.d);
		hspare.d = b->d;
		hspare.cap = b->cap;
		b->d = d;
		b->cap = b->used + HPAST;
	}
}

/* A row more in a block that is not full. */
static void
hput1(HBlock *b, const Glyph *l, int len)
{
	hfilled(b, hpack(hroom(b, PROOM(len)), l, len));
}

/* ... which is packed already. */
static void
hputp(HBlock *b, const PRow *p)
{
	size_t size = PSIZE(p->nbytes);

	memcpy(hroom(b, size), p, size);
	hfilled(b, size);
}

/* The newest n rows are taken off the scrollback. */
static void
hdrop(int n)
{
	HBlock *b;
	int k;

	for (term.histn -= n; n > 0; n -= k) {
		b = &term.hist[term.histi / HROWS];
		k = MIN(n, term.histi % HROWS + 1);
		if (k == b->n) {
			hfree(b);
		} else {
			if (!b->at)
				hopen(b);
			b->n -= k;
			b->used = b->at[b->n];
			b->solid = 0;
		}
		if ((term.histi -= k) < 0 && term.histn)
			term.histi = HSLOTS - 1;
	}
	term.histgen++;
}

/* A row more: the oldest goes when the scrollback is full. */
static inline void
hadd(const Glyph *l, int len)
{
	HBlock *b;

	if (++term.histi >= HSLOTS)
		term.histi = 0;
	b = &term.hist[term.histi / HROWS];
	if (term.histi % HROWS == 0) {
		/* the block of the oldest rows, all gone by now: filled anew */
		hfree(b);
	} else if (!b->at) {
		hopen(b);
	}
	hput1(b, l, len);
	if (term.histn < histsize)
		term.histn++;
	else if (nparts)
		partsfree(); /* older than all there is room for */
}

/*
 * The scrollback row in a slot of the ring at the screen's width, to read.
 * The last few asked for stay as they are (one row asked for again is the
 * same memory) until the scrollback changes.
 */
static Line
hline(int slot)
{
	static struct { int slot, col; unsigned gen; Line l; } c[8];
	static int next;
	const PRow *h;
	int i, x;

	for (i = 0; i < 8; i++) {
		if (c[i].l && c[i].slot == slot && c[i].gen == term.histgen &&
		    c[i].col == term.col)
			return c[i].l;
	}
	i = next = (next + 1) % 8;
	if (c[i].col != term.col || !c[i].l)
		c[i].l = xrealloc(c[i].l, term.col * sizeof(Glyph));
	c[i].slot = slot;
	c[i].col = term.col;
	c[i].gen = term.histgen;
	h = hrow(slot);
	x = h ? hunpack(h, c[i].l, MIN(h->len, term.col)) : 0;
	for (; x < term.col; x++) {
		c[i].l[x] = (Glyph){ .u = ' ', .fg = defaultfg, .bg = defaultbg,
				.decor = DECOR_DEFAULT_COLOR };
	}
	return c[i].l;
}

void
tscrollup(int orig, int n)
{
	int i, u, shift;
	Line temp;

	LIMIT(n, 0, term.bot-orig+1);
	undergen++;

	/* rows leaving the top of the main screen go to the scrollback */
	if (orig == 0 && !IS_SET(MODE_ALTSCREEN) && histsize > 0) {
		for (i = 0; i < n; i++) {
			hadd(term.line[i], rowlenfrom(term.line[i], term.col,
						term.used[i]));
		}
		term.histgen++;
		if (term.scr > 0) {
			/* the view stays on the rows it shows (but for the
			 * oldest ones, which may be gone) */
			term.scr = MIN(term.scr + n, term.histn);
			tsoftdirt(0, term.row-1);
		}
	}

	shift = n > 0 && !term.scr && tcanshift(orig, term.bot, n);
	if (n == 1 && term.tailok[orig] && sel.ob.x == -1 && orig != term.c.y &&
	    term.c.attr.fg == defaultfg && term.c.attr.bg == defaultbg &&
	    term.c.attr.decor == DECOR_DEFAULT_COLOR) {
		/* tclearregion for the usual row: past its words it is the
		 * default blank already */
		const Glyph b = { .u = ' ', .fg = defaultfg, .bg = defaultbg,
				.decor = DECOR_DEFAULT_COLOR };
		const Glyph blank[4] = { b, b, b, b };
		Line l = term.line[orig];

		for (i = 0; i + 4 <= term.used[orig]; i += 4)
			memcpy(l + i, blank, sizeof(blank));
		for (; i < term.used[orig]; i++)
			l[i] = b;
		term.used[orig] = 0;
		term.dirty[orig] |= 1;
	} else {
		tclearregion(0, orig, term.col-1, orig+n-1);
	}
	if (shift) {
		softbot = -1;
		memmove(term.dirty + orig, term.dirty + orig + n,
				(term.bot - orig + 1 - n) * sizeof(*term.dirty));
		for (i = term.bot - n + 1; i <= term.bot; i++)
			term.dirty[i] |= 1;
		pend.top = orig;
		pend.bot = term.bot;
		pend.n += n;
	} else {
		tdroppend();
		tsoftdirt(orig+n, term.bot);
	}

	for (i = orig; term.underany && i < orig+n; i++)
		memset(term.under[i], 0, term.col * sizeof(Glyph));
	/*
	 * The rows move up by n and the n cleared ones go to the bottom.
	 * One line at a time, the usual case, is a move of each table of
	 * rows and not an exchange for every row.
	 */
	if (n == 1 && orig < term.bot) {
		size_t cnt = term.bot - orig;

		temp = term.line[orig];
		memmove(term.line + orig, term.line + orig + 1, cnt * sizeof(Line));
		term.line[term.bot] = temp;
		u = term.used[orig];
		memmove(term.used + orig, term.used + orig + 1, cnt * sizeof(*term.used));
		term.used[term.bot] = u;
		u = term.tailok[orig];
		memmove(term.tailok + orig, term.tailok + orig + 1, cnt);
		term.tailok[term.bot] = u;
		/* (without pictures all of these are the same empty row) */
		if (term.underany) {
			temp = term.under[orig];
			memmove(term.under + orig, term.under + orig + 1, cnt * sizeof(Line));
			term.under[term.bot] = temp;
		}
	} else {
		for (i = orig; i <= term.bot-n; i++) {
			temp = term.line[i];
			term.line[i] = term.line[i+n];
			term.line[i+n] = temp;
			u = term.used[i];
			term.used[i] = term.used[i+n];
			term.used[i+n] = u;
			u = term.tailok[i];
			term.tailok[i] = term.tailok[i+n];
			term.tailok[i+n] = u;
			temp = term.under[i];
			term.under[i] = term.under[i+n];
			term.under[i+n] = temp;
		}
	}

	selscroll(orig, -n);
}

/*
 * Scrolls the view by n rows into the scrollback (n > 0) or back toward the
 * screen (n < 0). Returns 0 on the alternate screen, which has none.
 */
/*
 * The view goes to the prompt before (dir > 0) or after the one at its top,
 * that prompt at the top; past the last one, back to the bottom. 0 where
 * there is no scrollback (the alternate screen).
 */
int
tpromptjump(int dir)
{
	const PRow *h;
	int s;

	if (IS_SET(MODE_ALTSCREEN))
		return 0;
	for (s = term.scr + (dir > 0 ? 1 : -1); s > 0 && s <= term.histn;
			s += dir > 0 ? 1 : -1) {
		h = hrow(hslot(term.histi - s + 1));
		if (h && h->len > 0 && (h->mode0 & ATTR_PROMPT))
			break;
	}
	if (s > term.histn && nparts) {
		twall();
		return tpromptjump(dir);
	}
	if (s > term.histn)
		return 1;
	return kscroll(MAX(s, 0) - term.scr);
}

/* The rows of the scrollback, and how many of them the view is back: none
 * that the window can show while a program has the other screen. */
int
tscrollback(int *back)
{
	int i, n = term.histn;

	if (IS_SET(MODE_ALTSCREEN))
		return 0;
	for (i = 0; i < nparts; i++)
		n += parts[i].histn;
	*back = term.scr;
	return n;
}

/* The view goes to so many rows back, counted when all are wrapped. */
void
tscrollto(int back)
{
	twall();
	kscroll(back - term.scr);
}

int
kscroll(int n)
{
	int scr;

	if (IS_SET(MODE_ALTSCREEN))
		return 0;
	if (n > term.histn - term.scr)
		twall();
	scr = term.scr + n;
	LIMIT(scr, 0, term.histn);
	if (scr != term.scr) {
		/* the rows shown move down by as many as the view goes back */
		if (tcanshift(0, term.row-1, term.scr - scr)) {
			pend.top = 0;
			pend.bot = term.row-1;
			pend.n += term.scr - scr;
		} else {
			tdroppend();
		}
		term.scr = scr;
		tsoftdirt(0, term.row-1);
	}
	return 1;
}

/*
 * Search in the screen and the scrollback. What is found is the selection,
 * so it is shown, copied and moved with its text as one. Upper and lower
 * case are one unless the text searched for has an upper case letter.
 */
static int
findeq(Rune u, Rune r)
{
	if ((u = tfirst(u)) == r)
		return 1;
	if (find.cased)
		return 0;
	if (u < 128)
		return BETWEEN(u, 'A', 'Z') && u + 32 == r;
	return towlower(u) == r;
}

/*
 * A character as one byte, to look for the text in the packed rows: two that
 * findeq calls equal have the same. Others may, too (all but ASCII is seven
 * bits of it), so what is found that way is only a row worth looking at.
 */
static uchar findfold[0x600];  /* of those up to there, two bytes in a row */

static uchar
findbyte(Rune u)
{
	u = tfirst(u);
	if (u >= 0x80 && !find.cased)
		u = towlower(u);
	if (u >= 0x80)
		return 0x80 | (u & 0x7f);
	return !find.cased && BETWEEN(u, 'A', 'Z') ? u + 32 : u;
}

/* Whether the n > 0 bytes at b are in the len at t, after which 16 more can
 * be read. */
static int
findbytes(const uchar *t, int len, const uchar *b, int n)
{
	int i, end = len - n;

#ifdef __SSE2__
	const __m128i first = _mm_set1_epi8(b[0]), last = _mm_set1_epi8(b[n-1]);
	unsigned m;

	for (i = 0; i <= end; i += 16) {
		m = _mm_movemask_epi8(_mm_and_si128(
			_mm_cmpeq_epi8(first, _mm_loadu_si128((const __m128i *)(t + i))),
			_mm_cmpeq_epi8(last, _mm_loadu_si128((const __m128i *)(t + i + n - 1)))));
		if (end - i < 15)
			m &= (2u << (end - i)) - 1;
		for (; m; m &= m - 1) {
			if (!memcmp(t + i + __builtin_ctz(m), b, n))
				return 1;
		}
	}
#else
	for (i = 0; i <= end; i++) {
		if (t[i] == b[0] && !memcmp(t + i, b, n))
			return 1;
	}
#endif
	return 0;
}

/*
 * Whether the text searched for may begin in a row of the scrollback: 0 if
 * not. The row is not laid out as cells for that, its characters are only
 * brought together, a byte each: a letter typed goes through all the rows.
 */
static int
findmay(int slot)
{
	uchar *t = findmaybuf;
	int cap = findmaycap;
	const PRow *p = hrow(slot);
	const uchar *s, *e;
	uchar *o;
	uint64_t v;
	int n, fl, i, mode = 0, wraps = 0;
#ifdef __SSE2__
	const __m128i lower = _mm_set1_epi8(find.cased ? 0 : 32);
#endif

	if (!p)
		return 1;
	if (cap < p->len + (int)LEN(find.b) + 32) {
		cap = p->len + LEN(find.b) + 256;
		t = xrealloc(t, cap);
		findmaybuf = t;
		findmaycap = cap;
	}
	o = t;
	for (s = p->d, e = s + p->nbytes; s < e; ) {
		fl = *s++;
		if (*s < 0x80)
			n = *s++;
		else
			s = hget(s, &v), n = v;
		if (fl) {
			if (fl & 1)
				s = hget(s, &v), mode = v;
			for (i = fl >> 1; i; i &= i - 1)
				s = hget(s, &v);
		}
		if (p->odd) {
			/* cells that are passed over, or not: looked at */
			if (mode & (ATTR_WIDE | ATTR_WDUMMY | ATTR_WPAD))
				return 1;
			wraps |= mode & ATTR_WRAP;
		}
		while (n > 0) {
#ifdef __SSE2__
			/* the next sixteen, or what is left, all ASCII */
			__m128i a = _mm_loadu_si128((const __m128i *)s), up;

			i = MIN(n, 16);
			if (!(_mm_movemask_epi8(_mm_or_si128(a, _mm_cmpeq_epi8(a,
					_mm_setzero_si128()))) & ((1 << i) - 1))) {
				up = _mm_and_si128(_mm_cmpgt_epi8(a, _mm_set1_epi8('A' - 1)),
						_mm_cmplt_epi8(a, _mm_set1_epi8('Z' + 1)));
				a = _mm_or_si128(a, _mm_and_si128(up, lower));
				_mm_storeu_si128((__m128i *)o, a);
				n -= i;
				s += i;
				o += i;
				continue;
			}
#endif
			for (i = MIN(n, 32), n -= i; i > 0; i--) {
				if (*s && *s < 0x80) {
					*o++ = findfold[*s++];
				} else if (*s && s[1] < sizeof(findfold) >> 7) {
					*o++ = findfold[(*s & 0x7f) | s[1] << 7];
					s += 2;
				} else {
					fl = *s == 0;  /* a wide letter, or a 0 */
					s = hget(s + fl, &v);
					*o++ = findbyte(v - (fl && v));
				}
			}
		}
	}
	/* the row's empty end is spaces */
	n = MIN(term.col - p->len, find.n);
	if (n > 0) {
		memset(o, ' ', n);
		o += n;
	}
	if (findbytes(t, o - t, find.b, find.n))
		return 1;
	/* it may go on in the next row */
	for (i = MIN(find.n - 1, o - t); wraps && i > 0; i--) {
		if (!memcmp(o - i, find.b, i))
			return 1;
	}
	return 0;
}

/* Whether the text searched for is at x, y, going on where the row is
 * wrapped, and where it ends. */
static int
findat(int x, int y, int *ex, int *ey)
{
	Line l = HLINE(y);
	int i;

	for (i = 0; i < find.n; x++) {
		if (x == term.col) {
			if (y == term.row - 1 || !(l[x-1].mode & ATTR_WRAP))
				return 0;
			y++, x = 0;
			l = HLINE(y);
		}
		if (i && l[x].mode & (ATTR_WDUMMY | ATTR_WPAD))
			continue;
		if (l[x].mode & (ATTR_WDUMMY | ATTR_IMAGE) || !findeq(l[x].u, find.r[i]))
			return 0;
		*ex = x + (l[x].mode & ATTR_WIDE && x + 1 < term.col);
		*ey = y;
		i++;
	}
	return 1;
}

/*
 * To what is found next: older (dir > 0) or newer (dir < 0) than what is
 * selected, or that one still if the text searched for is there (dir 0).
 * With nothing selected the search goes up from the end of the view.
 */
void
tfindgo(int dir)
{
	int x, y, ex, ey, here = sel.ob.x != -1 && sel.alt == IS_SET(MODE_ALTSCREEN);
	int step = dir < 0 ? 1 : -1, top, from, again = 0;

	if (!find.on)
		return;
	if (find.n)
		twall();
	top = HTOP;
	tfulldirt();
	find.miss = 0;
	if (!find.n) {
		selclear();
		return;
	}
	y = here ? sel.nb.y : term.row - 1 - term.scr;
	x = here ? sel.nb.x + (dir ? step : 0) : term.col - 1;
	from = y;
again:
	for (; BETWEEN(y, top, term.row - 1); y += step, x = step < 0 ? term.col - 1 : 0) {
		Line l;

		if (y < 0 && !findmay(hslot(y + term.histi + 1)))
			continue;
		l = HLINE(y);
		for (; BETWEEN(x, 0, term.col - 1); x += step) {
			if (!findeq(l[x].u, find.r[0]))
				continue;
			if (!findat(x, y, &ex, &ey)) {
				/* (it may have read rows enough for another
				 * one to be in that memory: hline) */
				l = HLINE(y);
				continue;
			}
			selclear();
			/* not in the view: to the middle of it */
			if (!BETWEEN(y + term.scr, 0, term.row - 1) ||
			    !BETWEEN(ey + term.scr, 0, term.row - 1))
				kscroll(term.row / 2 - y - term.scr);
			selstart(x, y + term.scr, 0);
			selextend(ex, ey + term.scr, SEL_REGULAR, 0);
			selextend(ex, ey + term.scr, SEL_REGULAR, 1);
			tfulldirt();
			find.miss = 0;
			return;
		}
	}
	find.miss = dir && here ? 2 : 1;
	if (find.miss == 2)
		return;
	/* neither here nor above: from the end of the screen to here, once */
	selclear();
	if (!dir && !again) {
		again = 1;
		top = from;
		y = term.row - 1, x = term.col - 1;
		goto again;
	}
}

/* Starts and ends the search. */
void
tfind(int on)
{
	if (on == find.on)
		return;
	find.on = find.cold = on;
	find.n = find.miss = 0;
	selclear();
	tfulldirt();
}

int
tfinding(void)
{
	return find.on;
}

/* There is something for tpack to do now, before anything is quiet. */
int
tfindcold(void)
{
	return find.on && (find.cold || nparts);
}

/* Text typed or pasted while searching; NULL takes the last letter away. */
void
tfindtext(const char *s, size_t n)
{
	size_t l;
	int i;
	Rune r;

	if (!s)
		find.n -= find.n > 0;
	for (; s && n > 0 && (uchar)*s >= ' ' && find.n < LEN(find.r); s += l, n -= l) {
		if (!(l = utf8decode(s, &r, n)))
			break;
		/* (a cell is found by its first character) */
		if (runewidth(r) == 3 && (isnocell(r) || wcwidth(r) == 0))
			continue;
		find.r[find.n++] = r;
	}
	/* all of it in lower case is compared so (findeq) */
	for (find.cased = i = 0; i < find.n; i++)
		find.cased |= towlower(find.r[i]) != find.r[i];
	for (i = 0; i < find.n; i++)
		find.b[i] = findbyte(find.r[i]);
	for (i = 0; i < (int)sizeof(findfold); i++)
		findfold[i] = findbyte(i);
	tfindgo(0);
}

/* The line that shows the search, and the row of the view it goes in. */
int
tfindbar(char *buf, size_t size)
{
	static const char *end[] = { "", "  not found", "  no more" };
	size_t n = snprintf(buf, size, " Find: ");
	int i;

	for (i = 0; i < find.n && n + UTF_SIZ + 14 < size; i++)
		n += utf8encode(find.r[i], buf + n);
	snprintf(buf + n, size - n, "%s ", find.n ? end[find.miss] : "");
	/* not over what was found */
	return sel.ob.x != -1 && sel.ne.y + term.scr == term.row - 1 ? 0 : term.row - 1;
}

/* Rows in one page of the view. */
int
tpagerows(void)
{
	return MAX(term.row - 1, 1);
}

/*
 * What the output read since the last call says of its update: 1: it goes
 * on until its end is marked (mode 2026), 2: that was the end, 0: neither.
 */
int
tsyncstate(void)
{
	int end = term.syncend;

	term.syncend = 0;
	return term.sync ? 1 : end ? 2 : 0;
}

/*
 * Whether drawing waits for the application to finish an update (mode
 * 2026). One left open is given up on after SYNC_TIMEOUT. *wait gets the
 * ms left until then.
 */
int
tsyncwait(const struct timespec *now, double *wait)
{
	double left;

	if (!term.sync)
		return 0;
	left = SYNC_TIMEOUT - TIMEDIFF((*now), term.synct);
	if (left <= 0) {
		term.sync = 0;
		return 0;
	}
	*wait = left;
	return 1;
}

void
selscroll(int orig, int n)
{
	/* rows scrolled off the main screen's top: its scrollback moved too */
	int top = (orig == 0 && n < 0) ? HTOP : orig;
	int lo = (orig == 0 && n < 0) ? HTOP : term.top;

	if (sel.ob.x == -1 || sel.alt != IS_SET(MODE_ALTSCREEN))
		return;
	if (sdoc.held || sdoc.on) { /* (selshift sees to it) */
		selgone();
		return;
	}

	if (BETWEEN(sel.nb.y, top, term.bot) != BETWEEN(sel.ne.y, top, term.bot)) {
		selclear();
	} else if (BETWEEN(sel.nb.y, top, term.bot)) {
		/* its rows are drawn again where it was and where it is now
		 * (its ends follow the text, which selnormalize looks at) */
		tsetdirt(sel.nb.y + term.scr, sel.ne.y + term.scr);
		sel.ob.y += n;
		sel.oe.y += n;
		if (sel.ob.y < lo || sel.ob.y > term.bot ||
		    sel.oe.y < lo || sel.oe.y > term.bot) {
			selclear();
		} else {
			selnormalize();
			tsetdirt(sel.nb.y + term.scr, sel.ne.y + term.scr);
		}
	}
}

void
tnewline(int first_col)
{
	int y = term.c.y;

	if (y == term.bot) {
		tscrollup(term.top, 1);
	} else {
		y++;
	}
	tmoveto(first_col ? 0 : term.c.x, y);
}

/*
 * The numbers of a control sequence: those after a ':' belong to the one
 * before them (4:3, 38:2::r:g:b) and are marked in sub. More than there is
 * room for are stepped over, so the sequence still is what it is.
 */
void
csiparse(void)
{
	char *p = csiescseq.buf, *end = p + csiescseq.len;
	int v;

	csiescseq.narg = 0;
	*end = '\0';
	if (*p == '?')
		csiescseq.priv = 1, p++;
	else if (BETWEEN(*p, '<', '>'))
		csiescseq.kpriv = *p++;

	for (;;) {
		for (v = 0; BETWEEN(*p, '0', '9'); p++)
			v = MIN(v * 10 + (*p - '0'), 65535);
		if (csiescseq.narg < ESC_ARG_SIZ)
			csiescseq.arg[csiescseq.narg++] = v;
		if (*p != ';' && *p != ':')
			break;
		if (*p++ == ':' && csiescseq.narg < ESC_ARG_SIZ)
			csiescseq.sub |= 1u << csiescseq.narg;
	}
	csiescseq.mode[0] = *p;
	csiescseq.mode[1] = p < end ? p[1] : '\0';
}

/* for absolute user moves, when decom is set */
void
tmoveato(int x, int y)
{
	tmoveto(x, y + ((term.c.state & CURSOR_ORIGIN) ? term.top: 0));
}

void
tmoveto(int x, int y)
{
	int miny, maxy;

	if (term.c.state & CURSOR_ORIGIN) {
		miny = term.top;
		maxy = term.bot;
	} else {
		miny = 0;
		maxy = term.row - 1;
	}
	term.c.state &= ~CURSOR_WRAPNEXT;
	term.c.x = LIMIT(x, 0, term.col-1);
	term.c.y = LIMIT(y, miny, maxy);
}

void
tsetchar(Rune u, const Glyph *attr, int x, int y)
{
	static const char *vt100_0[62] = { /* 0x41 - 0x7e */
		"↑", "↓", "→", "←", "█", "▚", "☃", /* A - G */
		0, 0, 0, 0, 0, 0, 0, 0, /* H - O */
		0, 0, 0, 0, 0, 0, 0, 0, /* P - W */
		0, 0, 0, 0, 0, 0, 0, " ", /* X - _ */
		"◆", "▒", "␉", "␌", "␍", "␊", "°", "±", /* ` - g */
		"␤", "␋", "┘", "┐", "┌", "└", "┼", "⎺", /* h - o */
		"⎻", "─", "⎼", "⎽", "├", "┤", "┴", "┬", /* p - w */
		"│", "≤", "≥", "π", "≠", "£", "·", /* x - ~ */
	};

	/*
	 * The table is proudly stolen from rxvt.
	 */
	if (term.trantbl[term.charset] == CS_GRAPHIC0 &&
	   BETWEEN(u, 0x41, 0x7e) && vt100_0[u - 0x41])
		utf8decode(vt100_0[u - 0x41], &u, UTF_SIZ);

	if (term.line[y][x].mode & ATTR_WIDE) {
		if (x+1 < term.col) {
			term.line[y][x+1].u = ' ';
			term.line[y][x+1].mode &= ~ATTR_WDUMMY;
		}
	} else if (x > 0 && (term.line[y][x].mode & ATTR_WDUMMY)) {
		term.line[y][x-1].u = ' ';
		term.line[y][x-1].mode &= ~ATTR_WIDE;
	}

	if (u == ' ' && term.line[y][x].mode & ATTR_IMAGE &&
	    tgetisclassicplaceholder(&term.line[y][x])) {
		// This is a workaround: don't overwrite classic placement
		// placeholders with space symbols (unlike Unicode placeholders
		// which must be overwritten by anything).
		term.line[y][x].bg = attr->bg;
		USED(y, x + 1);
		term.dirty[y] |= 1;
		return;
	}

	term.dirty[y] |= 1;
	/* the mark of a prompt stays with the row, whatever is written there */
	if (x == 0 && (term.line[y][0].mode & ATTR_PROMPT)) {
		term.line[y][0] = *attr;
		term.line[y][0].mode |= ATTR_PROMPT;
	} else {
		term.line[y][x] = *attr;
	}
	term.line[y][x].u = u;
	/* a wide character's second half and the cell after it are its caller's */
	USED(y, MIN(x + 3, term.col));

	if (u == IMAGE_PLACEHOLDER_CHAR || u == IMAGE_PLACEHOLDER_CHAR_OLD) {
		term.line[y][x].u = 0;
		term.line[y][x].mode |= ATTR_IMAGE;
	}
}

void
tclearregion(int x1, int y1, int x2, int y2)
{
	int x, y, temp, keep, plain, was, end;
	Glyph *gp, blank;

	if (x1 > x2)
		temp = x1, x1 = x2, x2 = temp;
	if (y1 > y2)
		temp = y1, y1 = y2, y2 = temp;

	LIMIT(x1, 0, term.col-1);
	LIMIT(x2, 0, term.col-1);
	LIMIT(y1, 0, term.row-1);
	LIMIT(y2, 0, term.row-1);

	/* what a cleared cell holds, the same for all of them */
	memset(&blank, 0, sizeof(blank));
	blank.u = ' ';
	blank.fg = term.c.attr.fg;
	blank.bg = term.c.attr.bg;
	blank.decor = term.c.attr.decor;
	blank.link = 0;

	plain = blank.fg == defaultfg && blank.bg == defaultbg &&
			blank.decor == DECOR_DEFAULT_COLOR;

	for (y = y1; y <= y2; y++) {
		term.dirty[y] |= 1;
		was = term.used[y];
		if (term.c.attr.bg != defaultbg)
			USED(y, x2 + 1);
		else if (x2 + 1 >= term.used[y])
			term.used[y] = MIN(term.used[y], x1);
		/* the selection goes when a cell of it is cleared: only a
		 * row it reaches needs the cells looked at */
		if (sel.ob.x != -1 && BETWEEN(y, sel.nb.y, sel.ne.y)) {
			for (x = x1; x <= x2; x++) {
				if (tselected(x, y)) {
					selgone();
					break;
				}
			}
		}
		gp = term.line[y] + x1;
		/* the shell clears the row of its prompt as it draws it:
		 * the mark of the prompt stays */
		keep = x1 == 0 && y == term.c.y ? gp[0].mode & ATTR_PROMPT : 0;
		/*
		 * The cells past the ones in use are the default blank
		 * already when the row says so: a row that scrolls off with
		 * a few words in it is cleared as far as the words went, not
		 * across the screen. Otherwise all the cells asked for are
		 * written, and the row's word on its tail is set anew.
		 */
		end = x2;
		if (plain && term.tailok[y]) {
			end = MIN(x2, was - 1);
		} else if (plain) {
			term.tailok[y] = x2 == term.col - 1 && x1 <= term.used[y];
		} else if (x2 >= term.used[y]) {
			term.tailok[y] = 0;
		}
		if (end >= x1) {
			/* one cell, then what is filled copied on, twice as
			 * much each time */
			gp[0] = blank;
			for (x = 1; x < end - x1 + 1; x += temp) {
				temp = MIN(x, end - x1 + 1 - x);
				memcpy(gp + x, gp, temp * sizeof(Glyph));
			}
			gp[0].mode |= keep;
		}
		if (keep)
			USED(y, 1);
#ifdef TAILCHECK
		if (term.tailok[y]) {
			for (x = term.used[y]; x < term.col; x++) {
				Glyph *c = &term.line[y][x];
				if (c->u != ' ' || c->mode || c->fg != defaultfg ||
				    c->bg != defaultbg || c->decor != DECOR_DEFAULT_COLOR)
					die("tail of row %d not blank at %d (used %d): u %x mode %x\n",
							y, x, term.used[y], c->u, c->mode);
			}
		}
#endif
	}
}

/// Fills a rectangle area with an image placeholder. The starting point is the
/// cursor. Adds empty lines if needed. The placeholder will be marked as
/// classic.
void tcreateimgplaceholder(uint32_t image_id, uint32_t placement_id, int cols,
			   int rows, char do_not_move_cursor,
			   Glyph *text_underneath) {
	uint32_t covered = 0; /* the image that was at the same place */

	for (int row = 0; row < rows; ++row) {
		int y = term.c.y;
		term.dirty[y] |= 1;
		USED(y, term.col);
		for (int col = 0; col < cols; ++col) {
			int x = term.c.x + col;
			if (x >= term.col)
				break;
			Glyph *gp = &term.line[y][x];
			if (tselected(x, y))
				selgone();
			if (text_underneath) {
				Glyph *to_save = gp;
				// If there is already a classic placeholder,
				// use the text underneath it. This will leave
				// holes in images, but at least we are
				// guaranteed to restore the original text.
				if (gp->mode & ATTR_IMAGE &&
				    tgetisclassicplaceholder(gp)) {
					Glyph *under =
						gr_get_glyph_underneath_image(
							tgetimgid(gp),
							tgetimgplacementid(gp),
							tgetimgcol(gp),
							tgetimgrow(gp));
					if (under)
						to_save = under;
				}
				text_underneath[cols * row + col] = *to_save;
			}
			if (!covered && gp->mode & ATTR_IMAGE &&
			    tgetisclassicplaceholder(gp) &&
			    tgetimgrow(gp) == row + 1 && tgetimgcol(gp) == col + 1 &&
			    tgetimgid(gp) != image_id)
				covered = tgetimgid(gp);
			gp->mode = ATTR_IMAGE;
			gp->u = 0;
			tsetimgrow(gp, row + 1);
			tsetimgcol(gp, col + 1);
			tsetimgid(gp, image_id);
			tsetimgplacementid(gp, placement_id);
			tsetimgdiacriticcount(gp, 3);
			tsetisclassicplaceholder(gp, 1);
		}
		// If moving the cursor is not allowed and this is the last line
		// of the terminal, we are done.
		if (do_not_move_cursor && y == term.row - 1)
			break;
		// Move the cursor down, maybe creating a new line. The x is
		// preserved (we never change term.c.x in the loop above).
		if (row != rows - 1)
			tnewline(/*first_col=*/0);
	}
	if (do_not_move_cursor) {
		// Return the cursor to the original position.
		tmoveto(term.c.x, term.c.y - rows + 1);
	} else {
		// Move the cursor beyond the last column, as required by the
		// protocol. If the cursor goes beyond the screen edge, insert a
		// newline to match the behavior of kitty.
		if (term.c.x + cols >= term.col)
			tnewline(/*first_col=*/1);
		else
			tmoveto(term.c.x + cols, term.c.y);
	}
	if (covered)
		gr_image_covered(covered);
}

int gr_has_image_cells(uint32_t image_id) {
	for (int y = 0; y < term.row; y++) {
		Line rows[] = { term.line[y], term.alt[y], term.under[y],
		                term.altunder[y] };
		for (int i = 0; i < LEN(rows); i++)
			for (int x = 0; x < term.col; x++)
				if (rows[i][x].mode & ATTR_IMAGE &&
				    tgetimgid(&rows[i][x]) == image_id)
					return 1;
	}
	return 0;
}

void gr_for_each_image_cell(int (*callback)(void *data, Glyph *gp),
			    void *data) {
	undergen++;
	for (int row = 0; row < term.row; ++row) {
		for (int col = 0; col < term.col; ++col) {
			Glyph *gp = &term.line[row][col];
			if (gp->mode & ATTR_IMAGE) {
				if (callback(data, gp))
					term.dirty[row] |= 1;
			}
			gp = &term.under[row][col];
			if (gp->mode & ATTR_IMAGE) {
				if (callback(data, gp))
					term.dirty[row] |= 1;
				/* a deleted placement leaves no text here */
				if (!(gp->mode & ATTR_IMAGE))
					memset(gp, 0, sizeof(Glyph));
			}
			gp = &term.altunder[row][col];
			if (gp->mode & ATTR_IMAGE) {
				callback(data, gp);
				if (!(gp->mode & ATTR_IMAGE))
					memset(gp, 0, sizeof(Glyph));
			}
		}
	}
}

/* an empty row for the layer under the text where the view shows scrollback */
static Line noimages;

void gr_for_each_shown_image(void (*callback)(uint32_t image_id,
					      uint32_t placement_id)) {
	uint32_t img = 0, plc = 0;

	for (int y = 0; y < term.row; y++) {
		Line rows[2] = { TLINE(y), tunderline(y) };
		for (int i = 0; i < 2; i++) {
			for (int x = 0; rows[i] && x < term.col; x++) {
				Glyph *gp = &rows[i][x];
				if (!(gp->mode & ATTR_IMAGE) ||
				    (tgetimgid(gp) == img &&
				     tgetimgplacementid(gp) == plc))
					continue;
				img = tgetimgid(gp);
				plc = tgetimgplacementid(gp);
				callback(img, plc);
			}
		}
	}
}

Line tunderline(int y) {
	return y < term.scr ? noimages : term.under[y - term.scr];
}

/*
 * The picture under the text that the compositor puts over the window
 * itself (xlayer): a video, drawn into memory a GPU can read. Its cells of
 * the window hold their background only, and nothing is done in them for a new
 * picture: that is not a change of its rows, which may hold other pictures
 * beside it.
 */
static struct {
	int on, x, y, cols, rows;
	uint32_t image_id, placement_id;
	int fresh;	/* another picture than the last time */
} laid;

/// Places an image under the text, starting at the cursor. The cells of an
/// earlier placement with the same ids are cleared first: placing again moves
/// it, as in kitty.
/* the last placement under the text: made again (a video's next frame) with
 * nothing changed in between, its cells are all still there and none
 * elsewhere */
static struct {
	uint32_t image_id, placement_id;
	int x, y, cols, rows, row, col;
	unsigned gen;
	int valid;
} last;

/*
 * Columns [*x0, *x1) of row y are the last placement's, as it wrote them
 * (one stripe of image row *row, columns from 1): 0 when that is not known.
 */
int
tunderspan(int y, int *x0, int *x1, uint32_t *image_id,
	   uint32_t *placement_id, int *row)
{
	if (term.scr || !last.valid || last.gen != undergen || last.row != term.row ||
	    last.col != term.col || y < last.y || y >= last.y + last.rows ||
	    last.rows > 511 || last.cols > 511 || last.x >= term.col)
		return 0;
	*x0 = last.x;
	*x1 = MIN(last.x + last.cols, term.col);
	*image_id = last.image_id;
	*placement_id = last.placement_id;
	*row = y - last.y + 1;
	return 1;
}

/* Whether any cell of row y may be selected (tselected() for the row). */
int
selectedrow(int y)
{
	if (sel.mode == SEL_EMPTY || sel.ob.x == -1 ||
	    sel.alt != IS_SET(MODE_ALTSCREEN))
		return 0;
	if (sdoc.on && !BETWEEN(y, sdoc.r0, sdoc.r1))
		return 0;
	return BETWEEN(y - term.scr, sel.nb.y, sel.ne.y);
}

void tcreateunderplaceholder(uint32_t image_id, uint32_t placement_id,
			     int cols, int rows, char do_not_move_cursor) {
	int same = last.valid && last.gen == undergen &&
		   last.image_id == image_id && last.placement_id == placement_id &&
		   last.x == term.c.x && last.y == term.c.y && last.cols == cols &&
		   last.rows == rows && last.row == term.row && last.col == term.col;

	if (!same) {
		for (int y = 0; y < term.row; ++y) {
			for (int x = 0; x < term.col; ++x) {
				Glyph *gp = &term.under[y][x];
				if ((gp->mode & ATTR_IMAGE) &&
				    tgetimgid(gp) == image_id &&
				    tgetimgplacementid(gp) == placement_id) {
					memset(gp, 0, sizeof(Glyph));
					term.dirty[y] |= 1;
				}
			}
		}
	}
	laid.fresh |= laid.image_id == image_id;
	for (int row = 0; row < rows; ++row) {
		int y = term.c.y + row;
		if (y >= term.row)
			break;
		if (same && laid.on && laid.image_id == image_id &&
		    laid.placement_id == placement_id)
			break;
		term.dirty[y] |= 1;
		/* the same placement again: its cells are as they were written
		 * (nothing else writes them without bumping undergen) */
		if (same)
			continue;
		for (int col = 0; col < cols; ++col) {
			int x = term.c.x + col;
			if (x >= term.col)
				break;
			Glyph g;
			memset(&g, 0, sizeof(Glyph));
			g.mode = ATTR_IMAGE;
			tsetimgrow(&g, row + 1);
			tsetimgcol(&g, col + 1);
			tsetimgid(&g, image_id);
			tsetimgplacementid(&g, placement_id);
			tsetimgdiacriticcount(&g, 3);
			tsetisclassicplaceholder(&g, 1);
			term.under[y][x] = g;
			term.underany = 1;
		}
	}
	last.image_id = image_id;
	last.placement_id = placement_id;
	last.x = term.c.x;
	last.y = term.c.y;
	last.cols = cols;
	last.rows = rows;
	last.row = term.row;
	last.col = term.col;
	last.gen = undergen;
	last.valid = 1;
	if (!do_not_move_cursor)
		tmoveto(MIN(term.c.x + cols, term.col - 1),
			MIN(term.c.y + rows - 1, term.row - 1));
}

void gr_schedule_image_redraw_by_id(uint32_t image_id) {
	/* (if it is elsewhere too, it is not the last one's only placement) */
	if (laid.on && laid.image_id == image_id) {
		laid.fresh = 1;
		return;
	}
	for (int row = 0; row < term.row; ++row) {
		if (term.dirty[row])
			continue;
		for (int col = 0; col < term.col; ++col) {
			Glyph *gp = &term.line[row][col];
			if (!(gp->mode & ATTR_IMAGE))
				gp = &term.under[row][col];
			if (gp->mode & ATTR_IMAGE) {
				uint32_t cell_image_id = tgetimgid(gp);
				if (cell_image_id == image_id) {
					term.dirty[row] |= 1;
					break;
				}
			}
		}
	}
}

void
tdeletechar(int n)
{
	int dst, src, size;
	Glyph *line;

	LIMIT(n, 0, term.col - term.c.x);

	dst = term.c.x;
	src = term.c.x + n;
	size = term.col - src;
	line = term.line[term.c.y];
	USED(term.c.y, term.col);

	memmove(&line[dst], &line[src], size * sizeof(Glyph));
	tclearregion(term.col-n, term.c.y, term.col-1, term.c.y);
}

void
tinsertblank(int n)
{
	int dst, src, size;
	Glyph *line;

	LIMIT(n, 0, term.col - term.c.x);

	dst = term.c.x + n;
	src = term.c.x;
	size = term.col - dst;
	line = term.line[term.c.y];
	USED(term.c.y, term.col);

	memmove(&line[dst], &line[src], size * sizeof(Glyph));
	tclearregion(src, term.c.y, dst - 1, term.c.y);
}

void
tinsertblankline(int n)
{
	if (BETWEEN(term.c.y, term.top, term.bot))
		tscrolldown(term.c.y, n);
}

void
tdeleteline(int n)
{
	if (BETWEEN(term.c.y, term.top, term.bot))
		tscrollup(term.c.y, n);
}

int32_t
tdefcolor(const int *attr, uint32_t sub, int *npar, int l)
{
	int32_t idx = -1;
	uint r, g, b;
	int n, i = *npar;

	/* 38:5:n, 38:2:r:g:b and 38:2:space:r:g:b, one argument with its parts */
	for (n = 0; i + n + 1 < l && (sub >> (i + n + 1) & 1); n++)
		;
	if (n) {
		*npar += n;
		if (attr[i + 1] == 5 && n >= 2 && attr[i + 2] <= 255)
			return attr[i + 2];
		if (attr[i + 1] != 2 || n < 4)
			return -1;
		i += n > 4 ? 3 : 2;
		return attr[i] <= 255 && attr[i+1] <= 255 && attr[i+2] <= 255 ?
				TRUECOLOR(attr[i], attr[i+1], attr[i+2]) : -1;
	}
	if (i + 1 >= l)
		return -1;

	switch (attr[*npar + 1]) {
	case 2: /* direct color in RGB space */
		if (*npar + 4 >= l) {
			complain(
				"erresc(38): Incorrect number of parameters (%d)\n",
				*npar);
			break;
		}
		r = attr[*npar + 2];
		g = attr[*npar + 3];
		b = attr[*npar + 4];
		*npar += 4;
		if (!BETWEEN(r, 0, 255) || !BETWEEN(g, 0, 255) || !BETWEEN(b, 0, 255))
			complain( "erresc: bad rgb color (%u,%u,%u)\n",
				r, g, b);
		else
			idx = TRUECOLOR(r, g, b);
		break;
	case 5: /* indexed color */
		if (*npar + 2 >= l) {
			complain(
				"erresc(38): Incorrect number of parameters (%d)\n",
				*npar);
			break;
		}
		*npar += 2;
		if (!BETWEEN(attr[*npar], 0, 255))
			complain( "erresc: bad fgcolor %d\n", attr[*npar]);
		else
			idx = attr[*npar];
		break;
	case 0: /* implemented defined (only foreground) */
	case 1: /* transparent */
	case 3: /* direct color in CMY space */
	case 4: /* direct color in CMYK space */
	default:
		complain(
		        "erresc(38): gfx attr %d unknown\n", attr[*npar]);
		break;
	}

	return idx;
}

void
tsetattr(const int *attr, uint32_t sub, int l)
{
	int i;
	int32_t idx;

	for (i = 0; i < l; i++) {
		if (sub >> i & 1)
			continue; /* part of one that has no parts here */
		switch (attr[i]) {
		case 0:
			term.c.attr.mode &= ~(
				ATTR_BOLD       |
				ATTR_FAINT      |
				ATTR_ITALIC     |
				ATTR_UNDERLINE  |
				ATTR_BLINK      |
				ATTR_REVERSE    |
				ATTR_INVISIBLE  |
				ATTR_STRUCK     );
			term.c.attr.fg = defaultfg;
			term.c.attr.bg = defaultbg;
			term.c.attr.decor = DECOR_DEFAULT_COLOR;
			break;
		case 1:
			term.c.attr.mode |= ATTR_BOLD;
			break;
		case 2:
			term.c.attr.mode |= ATTR_FAINT;
			break;
		case 3:
			term.c.attr.mode |= ATTR_ITALIC;
			break;
		case 4:
			term.c.attr.mode |= ATTR_UNDERLINE;
			tsetdecorstyle(&term.c.attr, 0);
			/* 4:3, a style; in 4;3 the 3 is italic */
			if (i + 1 < l && (sub >> (i + 1) & 1)) {
				idx = attr[++i];
				if (BETWEEN(idx, 1, 5)) {
					tsetdecorstyle(&term.c.attr, idx);
				} else if (idx == 0) {
					term.c.attr.mode &= ~ATTR_UNDERLINE;
					tsetdecorstyle(&term.c.attr, 0);
				} else {
					complain(
						"erresc: unknown underline "
						"style %d\n",
						idx);
				}
			}
			break;
		case 5: /* slow blink */
			/* FALLTHROUGH */
		case 6: /* rapid blink */
			term.c.attr.mode |= ATTR_BLINK;
			break;
		case 7:
			term.c.attr.mode |= ATTR_REVERSE;
			break;
		case 8:
			term.c.attr.mode |= ATTR_INVISIBLE;
			break;
		case 9:
			term.c.attr.mode |= ATTR_STRUCK;
			break;
		case 21:
			term.c.attr.mode |= ATTR_UNDERLINE;
			tsetdecorstyle(&term.c.attr, UNDERLINE_DOUBLE);
			break;
		case 22:
			term.c.attr.mode &= ~(ATTR_BOLD | ATTR_FAINT);
			break;
		case 23:
			term.c.attr.mode &= ~ATTR_ITALIC;
			break;
		case 24:
			term.c.attr.mode &= ~ATTR_UNDERLINE;
			tsetdecorstyle(&term.c.attr, 0);
			break;
		case 25:
			term.c.attr.mode &= ~ATTR_BLINK;
			break;
		case 27:
			term.c.attr.mode &= ~ATTR_REVERSE;
			break;
		case 28:
			term.c.attr.mode &= ~ATTR_INVISIBLE;
			break;
		case 29:
			term.c.attr.mode &= ~ATTR_STRUCK;
			break;
		case 38:
			if ((idx = tdefcolor(attr, sub, &i, l)) >= 0)
				term.c.attr.fg = idx;
			break;
		case 39: /* set foreground color to default */
			term.c.attr.fg = defaultfg;
			break;
		case 48:
			if ((idx = tdefcolor(attr, sub, &i, l)) >= 0)
				term.c.attr.bg = idx;
			break;
		case 49: /* set background color to default */
			term.c.attr.bg = defaultbg;
			break;
		case 58:
			if ((idx = tdefcolor(attr, sub, &i, l)) >= 0)
				tsetdecorcolor(&term.c.attr, idx);
			break;
		case 59:
			tsetdecorcolor(&term.c.attr, DECOR_DEFAULT_COLOR);
			break;
		default:
			if (BETWEEN(attr[i], 30, 37)) {
				term.c.attr.fg = attr[i] - 30;
			} else if (BETWEEN(attr[i], 40, 47)) {
				term.c.attr.bg = attr[i] - 40;
			} else if (BETWEEN(attr[i], 90, 97)) {
				term.c.attr.fg = attr[i] - 90 + 8;
			} else if (BETWEEN(attr[i], 100, 107)) {
				term.c.attr.bg = attr[i] - 100 + 8;
			} else {
				complain(
					"erresc(default): gfx attr %d unknown\n",
					attr[i]);
				csidump();
			}
			break;
		}
	}
}

void
tsetscroll(int t, int b)
{
	int temp;

	LIMIT(t, 0, term.row-1);
	LIMIT(b, 0, term.row-1);
	if (t > b) {
		temp = t;
		t = b;
		b = temp;
	}
	term.top = t;
	term.bot = b;
}

void
tsetmode(int priv, int set, const int *args, int narg)
{
	int alt; const int *lim;

	for (lim = args + narg; args < lim; ++args) {
		if (priv) {
			switch (*args) {
			case 1: /* DECCKM -- Cursor key */
				xsetmode(set, MODE_APPCURSOR);
				if (set)
					town(OWN_KEYS);
				break;
			case 5: /* DECSCNM -- Reverse video */
				xsetmode(set, MODE_REVERSE);
				break;
			case 6: /* DECOM -- Origin */
				MODBIT(term.c.state, set, CURSOR_ORIGIN);
				tmoveato(0, 0);
				break;
			case 7: /* DECAWM -- Auto wrap */
				MODBIT(term.mode, set, MODE_WRAP);
				break;
			case 0:  /* Error (IGNORED) */
			case 2:  /* DECANM -- ANSI/VT52 (IGNORED) */
			case 3:  /* DECCOLM -- Column  (IGNORED) */
			case 4:  /* DECSCLM -- Scroll (IGNORED) */
			case 8:  /* DECARM -- Auto repeat (IGNORED) */
			case 18: /* DECPFF -- Printer feed (IGNORED) */
			case 19: /* DECPEX -- Printer extent (IGNORED) */
			case 42: /* DECNRCM -- National characters (IGNORED) */
			case 12: /* att610 -- Start blinking cursor (IGNORED) */
				break;
			case 25: /* DECTCEM -- Text Cursor Enable Mode */
				if (!set && !xmodeset(MODE_HIDE))
					town(OWN_HIDE);
				xsetmode(!set, MODE_HIDE);
				break;
			case 9:    /* X10 mouse compatibility mode */
				xsetpointermotion(0);
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEX10);
				if (set)
					town(OWN_MOUSE);
				break;
			case 1000: /* 1000: report button press */
				xsetpointermotion(0);
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEBTN);
				if (set)
					town(OWN_MOUSE);
				break;
			case 1002: /* 1002: report motion on button press */
				xsetpointermotion(0);
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEMOTION);
				if (set)
					town(OWN_MOUSE);
				break;
			case 1003: /* 1003: enable all mouse motions */
				xsetpointermotion(set);
				xsetmode(0, MODE_MOUSE);
				xsetmode(set, MODE_MOUSEMANY);
				if (set)
					town(OWN_MOUSE);
				break;
			case 1004: /* 1004: send focus events to tty */
				xsetmode(set, MODE_FOCUS);
				if (set)
					town(OWN_FOCUS);
				break;
			case 1006: /* 1006: extended reporting mode */
				xsetmode(set, MODE_MOUSESGR);
				break;
			case 1034: /* 1034: enable 8-bit mode for keyboard input */
				xsetmode(set, MODE_8BIT);
				break;
			case 1049: /* swap screen & set/restore cursor as xterm */
				if (!allowaltscreen)
					break;
				tcursor((set) ? CURSOR_SAVE : CURSOR_LOAD);
				/* FALLTHROUGH */
			case 47: /* swap screen buffer */
			case 1047: /* swap screen buffer */
				if (!allowaltscreen)
					break;
				alt = IS_SET(MODE_ALTSCREEN);
				if (alt) {
					tclearregion(0, 0, term.col-1,
							term.row-1);
				}
				if (set)
					town(OWN_ALTSCREEN);
				if (set ^ alt) /* set is always 1 or 0 */
					tswapscreen();
				if (*args != 1049)
					break;
				/* FALLTHROUGH */
			case 1048: /* save/restore cursor (like DECSC/DECRC) */
				tcursor((set) ? CURSOR_SAVE : CURSOR_LOAD);
				break;
			case 2004: /* 2004: bracketed paste mode */
				xsetmode(set, MODE_BRCKTPASTE);
				break;
			case 2026: /* synchronized output: draw when it ends */
				term.syncend = !set && (term.sync || term.syncend);
				term.sync = set;
				if (set)
					clock_gettime(CLOCK_MONOTONIC, &term.synct);
				break;
			case 2027: /* emoji put together are one: always so */
				break;
			/* Not implemented mouse modes. See comments there. */
			case 1001: /* mouse highlight mode; can hang the
				      terminal by design when implemented. */
			case 1005: /* UTF-8 mouse mode; will confuse
				      applications not supporting UTF-8
				      and luit. */
			case 1015: /* urxvt mangled mouse mode; incompatible
				      and can be mistaken for other control
				      codes. */
				break;
			default:
				complain(
					"erresc: unknown private set/reset mode %d\n",
					*args);
				break;
			}
		} else {
			switch (*args) {
			case 0:  /* Error (IGNORED) */
				break;
			case 2:
				xsetmode(set, MODE_KBDLOCK);
				break;
			case 4:  /* IRM -- Insertion-replacement */
				MODBIT(term.mode, set, MODE_INSERT);
				break;
			case 12: /* SRM -- Send/Receive */
				MODBIT(term.mode, !set, MODE_ECHO);
				break;
			case 20: /* LNM -- Linefeed/new line */
				MODBIT(term.mode, set, MODE_CRLF);
				break;
			default:
				complain(
					"erresc: unknown set/reset mode %d\n",
					*args);
				break;
			}
		}
	}
}

/* A mode as DECRQM tells it: 1 set, 2 not set, 0 not known here. */
static int
tmodestate(int priv, int n)
{
	static const struct { int n; uint flag; } win[] = {
		{ 1, MODE_APPCURSOR }, { 5, MODE_REVERSE }, { 9, MODE_MOUSEX10 },
		{ 1000, MODE_MOUSEBTN }, { 1002, MODE_MOUSEMOTION },
		{ 1003, MODE_MOUSEMANY }, { 1004, MODE_FOCUS },
		{ 1006, MODE_MOUSESGR }, { 1034, MODE_8BIT },
		{ 2004, MODE_BRCKTPASTE },
	};
	int i, on = -1;

	if (priv && n == 2027) /* emoji put together are one: always so */
		return 3;
	for (i = 0; priv && i < LEN(win); i++) {
		if (win[i].n == n)
			on = xmodeset(win[i].flag);
	}
	switch (priv ? n : -n) {
	case 6: on = (term.c.state & CURSOR_ORIGIN) != 0; break;
	case 7: on = IS_SET(MODE_WRAP); break;
	case 25: on = !xmodeset(MODE_HIDE); break;
	case 47: case 1047: case 1049: on = IS_SET(MODE_ALTSCREEN); break;
	case 2026: on = term.sync != 0; break;
	case -2: on = xmodeset(MODE_KBDLOCK); break;
	case -4: on = IS_SET(MODE_INSERT); break;
	case -12: on = !IS_SET(MODE_ECHO); break;
	case -20: on = IS_SET(MODE_CRLF); break;
	}
	return on < 0 ? 0 : on ? 1 : 2;
}

void
csihandle(void)
{
	char buf[40];
	int len;

	/*
	 * With a private mark most of them are something else (CSI ? 4 m asks
	 * about a keyboard mode, CSI ? 1 s keeps the mode 1): only those known.
	 */
	if ((csiescseq.priv && (!csiescseq.mode[0] ||
	     !strchr("hlJKSnu$", csiescseq.mode[0]))) ||
	    (csiescseq.kpriv && csiescseq.mode[0] != 'u' && csiescseq.mode[0] != 'q'))
		goto unknown;

	switch (csiescseq.mode[0]) {
	default:
	unknown:
		complain( "erresc: unknown csi ");
		csidump();
		/* die(""); */
		break;
	case '@': /* ICH -- Insert <n> blank char */
		DEFAULT(csiescseq.arg[0], 1);
		tinsertblank(csiescseq.arg[0]);
		break;
	case 'A': /* CUU -- Cursor <n> Up */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x, term.c.y-csiescseq.arg[0]);
		break;
	case 'B': /* CUD -- Cursor <n> Down */
	case 'e': /* VPR --Cursor <n> Down */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x, term.c.y+csiescseq.arg[0]);
		break;
	case 'i': /* MC -- Media Copy */
		switch (csiescseq.arg[0]) {
		case 0:
			tdump();
			break;
		case 1:
			tdumpline(term.c.y);
			break;
		case 2:
			tdumpsel();
			break;
		case 4:
			term.mode &= ~MODE_PRINT;
			break;
		case 5:
			term.mode |= MODE_PRINT;
			break;
		}
		break;
	case 'c': /* DA -- Device Attributes */
		if (csiescseq.arg[0] == 0)
			ttywrite(vtiden, strlen(vtiden), 0);
		break;
	case 'b': /* REP -- if last char is printable print it <n> more times */
		LIMIT(csiescseq.arg[0], 1, 65535);
		if (term.lastc)
			while (csiescseq.arg[0]-- > 0)
				tputc(term.lastc);
		break;
	case 'C': /* CUF -- Cursor <n> Forward */
	case 'a': /* HPR -- Cursor <n> Forward */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x+csiescseq.arg[0], term.c.y);
		break;
	case 'D': /* CUB -- Cursor <n> Backward */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(term.c.x-csiescseq.arg[0], term.c.y);
		break;
	case 'E': /* CNL -- Cursor <n> Down and first col */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(0, term.c.y+csiescseq.arg[0]);
		break;
	case 'F': /* CPL -- Cursor <n> Up and first col */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(0, term.c.y-csiescseq.arg[0]);
		break;
	case 'g': /* TBC -- Tabulation clear */
		switch (csiescseq.arg[0]) {
		case 0: /* clear current tab stop */
			term.tabs[term.c.x] = 0;
			break;
		case 3: /* clear all the tabs */
			memset(term.tabs, 0, term.col * sizeof(*term.tabs));
			break;
		default:
			goto unknown;
		}
		break;
	case 'G': /* CHA -- Move to <col> */
	case '`': /* HPA */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveto(csiescseq.arg[0]-1, term.c.y);
		break;
	case 'H': /* CUP -- Move to <row> <col> */
	case 'f': /* HVP */
		DEFAULT(csiescseq.arg[0], 1);
		DEFAULT(csiescseq.arg[1], 1);
		tmoveato(csiescseq.arg[1]-1, csiescseq.arg[0]-1);
		break;
	case 'I': /* CHT -- Cursor Forward Tabulation <n> tab stops */
		DEFAULT(csiescseq.arg[0], 1);
		tputtab(csiescseq.arg[0]);
		break;
	case '$':
		if (csiescseq.mode[1] != 'p')
			goto unknown;
		/* DECRQM: is a mode set (1), not set (2) or not known (0) */
		len = snprintf(buf, sizeof(buf), "\033[%s%d;%d$y",
				csiescseq.priv ? "?" : "", csiescseq.arg[0],
				tmodestate(csiescseq.priv, csiescseq.arg[0]));
		ttywrite(buf, len, 0);
		break;
	case '!':
		if (csiescseq.mode[1] != 'p')
			goto unknown;
		tsoftreset(); /* DECSTR */
		break;
	case 'J': /* ED -- Clear screen */
		switch (csiescseq.arg[0]) {
		case 0: /* below */
			tclearregion(term.c.x, term.c.y, term.col-1, term.c.y);
			if (term.c.y < term.row-1) {
				tclearregion(0, term.c.y+1, term.col-1,
						term.row-1);
			}
			break;
		case 1: /* above */
			if (term.c.y > 0)
				tclearregion(0, 0, term.col-1, term.c.y-1);
			tclearregion(0, term.c.y, term.c.x, term.c.y);
			break;
		case 2: /* all */
			tclearregion(0, 0, term.col-1, term.row-1);
			break;
		case 3: /* the scrollback */
			tclearhist();
			break;
		default:
			goto unknown;
		}
		break;
	case 'K': /* EL -- Clear line */
		switch (csiescseq.arg[0]) {
		case 0: /* right */
			tclearregion(term.c.x, term.c.y, term.col-1,
					term.c.y);
			break;
		case 1: /* left */
			tclearregion(0, term.c.y, term.c.x, term.c.y);
			break;
		case 2: /* all */
			tclearregion(0, term.c.y, term.col-1, term.c.y);
			break;
		}
		break;
	case 'S': /* SU -- Scroll <n> line up */
		if (csiescseq.priv) break;
		DEFAULT(csiescseq.arg[0], 1);
		tscrollup(term.top, csiescseq.arg[0]);
		break;
	case 'T': /* SD -- Scroll <n> line down */
		DEFAULT(csiescseq.arg[0], 1);
		tscrolldown(term.top, csiescseq.arg[0]);
		break;
	case 'L': /* IL -- Insert <n> blank lines */
		DEFAULT(csiescseq.arg[0], 1);
		tinsertblankline(csiescseq.arg[0]);
		break;
	case 'l': /* RM -- Reset Mode */
		tsetmode(csiescseq.priv, 0, csiescseq.arg, csiescseq.narg);
		break;
	case 'M': /* DL -- Delete <n> lines */
		DEFAULT(csiescseq.arg[0], 1);
		tdeleteline(csiescseq.arg[0]);
		break;
	case 'X': /* ECH -- Erase <n> char */
		DEFAULT(csiescseq.arg[0], 1);
		tclearregion(term.c.x, term.c.y,
				term.c.x + csiescseq.arg[0] - 1, term.c.y);
		break;
	case 'P': /* DCH -- Delete <n> char */
		DEFAULT(csiescseq.arg[0], 1);
		tdeletechar(csiescseq.arg[0]);
		break;
	case 'Z': /* CBT -- Cursor Backward Tabulation <n> tab stops */
		DEFAULT(csiescseq.arg[0], 1);
		tputtab(-csiescseq.arg[0]);
		break;
	case 'd': /* VPA -- Move to <row> */
		DEFAULT(csiescseq.arg[0], 1);
		tmoveato(term.c.x, csiescseq.arg[0]-1);
		break;
	case 'h': /* SM -- Set terminal mode */
		tsetmode(csiescseq.priv, 1, csiescseq.arg, csiescseq.narg);
		break;
	case 'm': /* SGR -- Terminal attribute (color) */
		tsetattr(csiescseq.arg, csiescseq.sub, csiescseq.narg);
		break;
	case 'n': /* DSR -- Device Status Report */
		switch (csiescseq.arg[0]) {
		case 5: /* Status Report "OK" `0n` */
			ttywrite("\033[0n", sizeof("\033[0n") - 1, 0);
			break;
		case 6: /* Report Cursor Position (CPR) "<row>;<column>R" */
			len = snprintf(buf, sizeof(buf), "\033[%s%i;%iR",
			               csiescseq.priv ? "?" : "",
			               term.c.y+1, term.c.x+1);
			ttywrite(buf, len, 0);
			break;
		default:
			goto unknown;
		}
		break;
	case 'r': /* DECSTBM -- Set Scrolling Region */
		if (csiescseq.priv) {
			goto unknown;
		} else {
			DEFAULT(csiescseq.arg[0], 1);
			DEFAULT(csiescseq.arg[1], term.row);
			tsetscroll(csiescseq.arg[0]-1, csiescseq.arg[1]-1);
			tmoveato(0, 0);
		}
		break;
	case 's': /* DECSC -- Save cursor position (ANSI.SYS) */
		tcursor(CURSOR_SAVE);
		break;
	case 'u': /* DECRC -- Restore cursor position (ANSI.SYS) */
		if (csiescseq.priv || csiescseq.kpriv) {
			tkbdproto(csiescseq.priv ? '?' : csiescseq.kpriv,
			          csiescseq.narg ? csiescseq.arg[0] : 0,
			          csiescseq.narg > 1 ? csiescseq.arg[1] : 0);
		} else {
			tcursor(CURSOR_LOAD);
		}
		break;
	case ' ':
		switch (csiescseq.mode[1]) {
		case 'q': /* DECSCUSR -- Set Cursor Style (0: the user's) */
			if (xsetcursor(csiescseq.arg[0]))
				goto unknown;
			break;
		default:
			goto unknown;
		}
		break;
	case 'q': /* XTVERSION -- the terminal's name and version */
		if (csiescseq.kpriv != '>' || csiescseq.arg[0])
			goto unknown;
		len = snprintf(buf, sizeof(buf), "\033P>|underterm(%s)\033\\", VERSION);
		ttywrite(buf, len, 0);
		break;
	case 't': /* XTWINOPS -- Window manipulation */
		switch (csiescseq.arg[0]) {
		case 14: /* Report text area size in pixels. */
			len = snprintf(buf, sizeof(buf), "\033[4;%i;%it",
					term.pixh, term.pixw);
			ttywrite(buf, len, 0);
			break;
		case 16: /* Report character cell size in pixels. */
			len = snprintf(buf, sizeof(buf), "\033[6;%i;%it",
					term.pixh / term.row,
					term.pixw / term.col);
			ttywrite(buf, len, 0);
			break;
		case 18: /* Report the size of the text area in characters. */
			len = snprintf(buf, sizeof(buf), "\033[8;%i;%it",
					term.row, term.col);
			ttywrite(buf, len, 0);
			break;
		default:
			goto unknown;
		}
		break;
	}
}

void
csidump(void)
{
	size_t i;
	uint c;

	if (!complaining())
		return;
	fprintf(stderr, "ESC[");
	for (i = 0; i < csiescseq.len; i++) {
		c = csiescseq.buf[i] & 0xff;
		if (isprint(c)) {
			putc(c, stderr);
		} else if (c == '\n') {
			fprintf(stderr, "(\\n)");
		} else if (c == '\r') {
			fprintf(stderr, "(\\r)");
		} else if (c == 0x1b) {
			fprintf(stderr, "(\\e)");
		} else {
			fprintf(stderr, "(%02x)", c);
		}
	}
	putc('\n', stderr);
}

void
csireset(void)
{
	/* all but the text, which is only read as far as len */
	memset((char *)&csiescseq + offsetof(CSIEscape, len), 0,
			sizeof(csiescseq) - offsetof(CSIEscape, len));
}

void
osc_color_response(int num, int index, int is_osc4)
{
	int n;
	char buf[32];
	unsigned char r, g, b;

	if (xgetcolor(is_osc4 ? num : index, &r, &g, &b)) {
		complain( "erresc: failed to fetch %s color %d\n",
		        is_osc4 ? "osc4" : "osc",
		        is_osc4 ? num : index);
		return;
	}

	n = snprintf(buf, sizeof buf, "\033]%s%d;rgb:%02x%02x/%02x%02x/%02x%02x\007",
	             is_osc4 ? "4;" : "", num, r, r, g, g, b, b);
	if (n < 0 || n >= sizeof(buf)) {
		fprintf(stderr, "error: %s while printing %s response\n",
		        n < 0 ? "snprintf failed" : "truncation occurred",
		        is_osc4 ? "osc4" : "osc");
	} else {
		ttywrite(buf, n, 0);
	}
}

static void
picture(char *buf, size_t len)
{
	if (!gr_parse_command(buf, len))
		return;
	GraphicsCommandResult *res = &graphics_command_result;
	if (res->create_placeholder &&
	    res->placeholder.under) {
		tcreateunderplaceholder(
			res->placeholder.image_id,
			res->placeholder.placement_id,
			res->placeholder.columns,
			res->placeholder.rows,
			res->placeholder.do_not_move_cursor);
	} else if (res->create_placeholder) {
		tcreateimgplaceholder(
			res->placeholder.image_id,
			res->placeholder.placement_id,
			res->placeholder.columns,
			res->placeholder.rows,
			res->placeholder.do_not_move_cursor,
			res->placeholder.text_underneath);
	}
	if (res->response[0])
		ttywrite(res->response, strlen(res->response),
			 0);
	if (res->redraw)
		tfulldirt();
}

/* OSC 1337 and kitty carry the same base64 PNG after different headers */
static char *
inlinepng(char *buf, size_t len)
{
	static const char header[] = "Ga=T,f=100,q=2;";
	char *data, *field, *next;
	int show = 0;

	if (len < 19 || len > 32 * 1024 * 1024)
		return NULL;
	data = memchr(buf + 10, ':', MIN(len - 10, 4096));
	if (!data || strncmp(data + 1, "iVBORw0KGgo", 11))
		return NULL;
	*data++ = 0;
	for (field = strtok_r(buf + 10, ";", &next); field;
	     field = strtok_r(NULL, ";", &next))
		if (!strncmp(field, "inline=", 7))
			show = !strcmp(field, "inline=1");
	if (!show || (size_t)(data - buf) < sizeof(header) - 1)
		return NULL;
	data -= sizeof(header) - 1;
	memcpy(data, header, sizeof(header) - 1);
	return data;
}

/*
 * One larger than the window is made to fit in it, whole, with a row left for
 * what comes after: at its own size only a corner of a photo would be seen.
 * That is the key to give along with it, or nothing.
 */
static const char *
picturefit(const char *png)
{
	static char key[24];
	char start[33];
	uchar *head;
	double w, h, roomw, roomh;
	int cols = term.col - term.c.x, rows = MAX(term.row - 1, 1);

	*key = 0;
	snprintf(start, sizeof(start), "%s", png);
	if (strlen(start) < 32 || term.pixw < 1 || term.pixh < 1)
		return key;
	/* its first 24 bytes, of which the last 8 are how large it is */
	head = (uchar *)base64dec(start);
	w = head[16] * 16777216.0 + (head[17] << 16 | head[18] << 8 | head[19]);
	h = head[20] * 16777216.0 + (head[21] << 16 | head[22] << 8 | head[23]);
	free(head);
	roomw = (double)term.pixw / term.col * cols;
	roomh = (double)term.pixh / term.row * rows;
	if (w > roomw && w * roomh >= h * roomw)
		snprintf(key, sizeof(key), ",c=%d", cols);
	else if (h > roomh)
		snprintf(key, sizeof(key), ",r=%d", rows);
	return key;
}

/* a picture that OSC 1337 brought, as inlinepng() has made it */
static void
inlinepicture(char *cmd, size_t len)
{
	char *data = strchr(cmd, ';') + 1, *fitted;
	const char *key = picturefit(data);
	size_t n;

	if (!*key) {
		picture(cmd, len);
		return;
	}
	fitted = xmalloc(len + strlen(key) + 1);
	n = snprintf(fitted, len + strlen(key) + 1, "%.*s%s;",
			(int)(data - 1 - cmd), cmd, key);
	memcpy(fitted + n, data, len - (data - cmd) + 1);
	picture(fitted, len + strlen(key));
	free(fitted);
}

void
strhandle(void)
{
	char *p = NULL, *dec;
	int j, narg, par;
	const struct { int idx; char *str; } osc_table[] = {
		{ defaultfg, "foreground" },
		{ defaultbg, "background" },
		{ defaultcs, "cursor" }
	};

	term.esc &= ~(ESC_STR_END|ESC_STR);
	strescseq.buf[strescseq.len] = 0;
	if (strescseq.type == ']' && strescseq.len >= 10 &&
	    !memcmp(strescseq.buf, "1337;File=", 10)) {
		p = inlinepng(strescseq.buf, strescseq.len);
		if (p)
			inlinepicture(p, strescseq.len - (p - strescseq.buf));
		return;
	}
	strparse();
	par = (narg = strescseq.narg) ? atoi(strescseq.args[0]) : 0;

	switch (strescseq.type) {
	case ']': /* OSC -- Operating System Command */
		switch (par) {
		case 0:
			if (narg > 1) {
				xsettitle(strescseq.args[1]);
				xseticontitle(strescseq.args[1]);
			}
			return;
		case 1:
			if (narg > 1)
				xseticontitle(strescseq.args[1]);
			return;
		case 2:
			if (narg > 1)
				xsettitle(strescseq.args[1]);
			return;
		case 8: /* hyperlink: 8;params;address, an empty address ends it */
			if (narg > 2) {
				/* the address may hold ';': put them back */
				for (j = 3; j < narg; j++)
					strescseq.args[j][-1] = ';';
				term.c.attr.link = tlinkid(strescseq.args[2]);
			} else {
				term.c.attr.link = 0;
			}
			return;
		case 133: /* shell integration: A, where a prompt starts */
			if (narg > 1)
				tshellmark(strescseq.args[1][0]);
			if (narg > 1 && strescseq.args[1][0] == 'A' &&
			    !IS_SET(MODE_ALTSCREEN)) {
				term.line[term.c.y][0].mode |= ATTR_PROMPT;
				USED(term.c.y, 1);
			}
			return;
		case 52: /* manipulate selection data */
			if (narg > 2 && allowwindowops) {
				dec = base64dec(strescseq.args[2]);
				if (dec) {
					xsetsel(dec);
					xclipcopy();
				} else {
					complain( "erresc: invalid base64\n");
				}
			}
			return;
#if defined(WAYLAND) && !defined(__ANDROID__)
		case 1337:
			if (narg > 1 && !strncmp(strescseq.args[1],
					"SetBackgroundImageFile=", 23)) {
				dec = base64dec(strescseq.args[1] + 23);
				xsetbackground(dec);
				free(dec);
			}
			return;
#endif
		case 10: /* set dynamic VT100 text foreground color */
		case 11: /* set dynamic VT100 text background color */
		case 12: /* set dynamic text cursor color */
			if (narg < 2)
				break;
			p = strescseq.args[1];
			if ((j = par - 10) < 0 || j >= LEN(osc_table))
				break; /* shouldn't be possible */

			if (!strcmp(p, "?")) {
				osc_color_response(par, osc_table[j].idx, 0);
			} else if (xsetcolorname(osc_table[j].idx, p)) {
				complain( "erresc: invalid %s color: %s\n",
				        osc_table[j].str, p);
			} else {
				tfulldirt();
			}
			return;
		case 4: /* color set */
			if (narg < 3)
				break;
			p = strescseq.args[2];
			/* FALLTHROUGH */
		case 104: /* color reset */
			j = (narg > 1) ? atoi(strescseq.args[1]) : -1;

			if (p && !strcmp(p, "?")) {
				osc_color_response(j, 0, 1);
			} else if (xsetcolorname(j, p)) {
				if (par == 104 && narg <= 1) {
					xloadcols();
					return; /* color reset without parameter */
				}
				complain( "erresc: invalid color j=%d, p=%s\n",
				        j, p ? p : "(null)");
			} else {
				/*
				 * TODO if defaultbg color is changed, borders
				 * are dirty
				 */
				tfulldirt();
			}
			return;
		case 110: /* reset dynamic VT100 text foreground color */
		case 111: /* reset dynamic VT100 text background color */
		case 112: /* reset dynamic text cursor color */
			if (narg != 1)
				break;
			if ((j = par - 110) < 0 || j >= LEN(osc_table))
				break; /* shouldn't be possible */
			if (xsetcolorname(osc_table[j].idx, NULL)) {
				complain( "erresc: %s color not found\n", osc_table[j].str);
			} else {
				tfulldirt();
			}
			return;
		}
		break;
	case 'k': /* old title set compatibility */
		xsettitle(strescseq.args[0]);
		return;
	case '_': /* APC */
		picture(strescseq.buf, strescseq.len);
		return;
	case 'P': /* DCS -- Device Control String */
	case '^': /* PM -- Privacy Message */
	case 'X': /* SOS -- Start of String */
		return;
	}

	complain( "erresc: unknown str ");
	strdump();
}

void
strparse(void)
{
	int c;
	char *p = strescseq.buf;

	strescseq.narg = 0;
	strescseq.buf[strescseq.len] = '\0';

	if (*p == '\0')
		return;

	while (strescseq.narg < STR_ARG_SIZ) {
		strescseq.args[strescseq.narg++] = p;
		while ((c = *p) != ';' && c != '\0')
			++p;
		if (c == '\0')
			return;
		*p++ = '\0';
	}
}

void
strdump(void)
{
	size_t i;
	uint c;

	if (!complaining())
		return;
	fprintf(stderr, "ESC%c", strescseq.type);
	for (i = 0; i < strescseq.len; i++) {
		c = strescseq.buf[i] & 0xff;
		if (c == '\0') {
			putc('\n', stderr);
			return;
		} else if (isprint(c)) {
			putc(c, stderr);
		} else if (c == '\n') {
			fprintf(stderr, "(\\n)");
		} else if (c == '\r') {
			fprintf(stderr, "(\\r)");
		} else if (c == 0x1b) {
			fprintf(stderr, "(\\e)");
		} else {
			fprintf(stderr, "(%02x)", c);
		}
	}
	fprintf(stderr, "ESC\\\n");
}

void
strreset(void)
{
	strescseq = (STREscape){
		.buf = xrealloc(strescseq.buf, STR_BUF_SIZ),
		.siz = STR_BUF_SIZ,
	};
}

void
sendbreak(const Arg *arg)
{
	if (tcsendbreak(cmdfd, 0))
		perror("Error sending break");
}

void
tprinter(char *s, size_t len)
{
	if (iofd != -1 && xwrite(iofd, s, len) < 0) {
		perror("Error writing to output file");
		close(iofd);
		iofd = -1;
	}
}

void
toggleprinter(const Arg *arg)
{
	term.mode ^= MODE_PRINT;
}

void
printscreen(const Arg *arg)
{
	tdump();
}

void
printsel(const Arg *arg)
{
	tdumpsel();
}

void
tdumpsel(void)
{
	char *ptr;

	if ((ptr = getsel())) {
		tprinter(ptr, strlen(ptr));
		free(ptr);
	}
}

void
tdumpline(int n)
{
	char buf[JOINMOST * UTF_SIZ];
	const Glyph *bp, *end;

	bp = &term.line[n][0];
	end = &bp[MIN(tlinelen(n), term.col) - 1];
	if (bp != end || bp->u != ' ') {
		for ( ; bp <= end; ++bp)
			tprinter(buf, cellencode(bp->u, buf));
	}
	tprinter("\n", 1);
}

void
tdump(void)
{
	int i;

	for (i = 0; i < term.row; ++i)
		tdumpline(i);
}

void
tputtab(int n)
{
	uint x = term.c.x;

	if (n > 0) {
		while (x < term.col && n--)
			for (++x; x < term.col && !term.tabs[x]; ++x)
				/* nothing */ ;
	} else if (n < 0) {
		while (x > 0 && n++)
			for (--x; x > 0 && !term.tabs[x]; --x)
				/* nothing */ ;
	}
	term.c.x = LIMIT(x, 0, term.col-1);
}

void
tdefutf8(char ascii)
{
	if (ascii == 'G')
		term.mode |= MODE_UTF8;
	else if (ascii == '@')
		term.mode &= ~MODE_UTF8;
}

void
tdeftran(char ascii)
{
	static char cs[] = "0B";
	static int vcs[] = {CS_GRAPHIC0, CS_USA};
	char *p;

	if (!ascii || (p = strchr(cs, ascii)) == NULL) {
		complain( "esc unhandled charset: ESC ( %c\n", ascii);
	} else {
		term.trantbl[term.icharset] = vcs[p - cs];
	}
}

void
tdectest(char c)
{
	int x, y;

	if (c == '8') { /* DEC screen alignment test. */
		for (x = 0; x < term.col; ++x) {
			for (y = 0; y < term.row; ++y)
				tsetchar('E', &term.c.attr, x, y);
		}
	}
}

void
tstrsequence(uchar c)
{
	switch (c) {
	case 0x90:   /* DCS -- Device Control String */
		c = 'P';
		break;
	case 0x9f:   /* APC -- Application Program Command */
		c = '_';
		break;
	case 0x9e:   /* PM -- Privacy Message */
		c = '^';
		break;
	case 0x9d:   /* OSC -- Operating System Command */
		c = ']';
		break;
	}
	strreset();
	strescseq.type = c;
	term.esc |= ESC_STR;
}

void
tcontrolcode(uchar ascii)
{
	switch (ascii) {
	case '\t':   /* HT */
		tputtab(1);
		return;
	case '\b':   /* BS */
		tmoveto(term.c.x-1, term.c.y);
		return;
	case '\r':   /* CR */
		tmoveto(0, term.c.y);
		return;
	case '\f':   /* LF */
	case '\v':   /* VT */
	case '\n':   /* LF */
		/* go to first col if the mode is set */
		tnewline(IS_SET(MODE_CRLF));
		return;
	case '\a':   /* BEL */
		if (term.esc & ESC_STR_END) {
			/* backwards compatibility to xterm */
			strhandle();
		} else {
			xbell();
		}
		break;
	case '\033': /* ESC */
		csireset();
		term.esc &= ~(ESC_CSI|ESC_ALTCHARSET|ESC_TEST|ESC_UTF8|ESC_SKIP);
		term.esc |= ESC_START;
		return;
	case '\016': /* SO (LS1 -- Locking shift 1) */
	case '\017': /* SI (LS0 -- Locking shift 0) */
		term.charset = 1 - (ascii - '\016');
		return;
	case '\032': /* SUB */
		tsetchar('?', &term.c.attr, term.c.x, term.c.y);
		/* FALLTHROUGH */
	case '\030': /* CAN: the sequence under way is given up */
		csireset();
		term.esc = 0;
		break;
	case '\005': /* ENQ (IGNORED) */
	case '\000': /* NUL (IGNORED) */
	case '\021': /* XON (IGNORED) */
	case '\023': /* XOFF (IGNORED) */
	case 0177:   /* DEL (IGNORED) */
		return;
	case 0x80:   /* TODO: PAD */
	case 0x81:   /* TODO: HOP */
	case 0x82:   /* TODO: BPH */
	case 0x83:   /* TODO: NBH */
	case 0x84:   /* TODO: IND */
		break;
	case 0x85:   /* NEL -- Next line */
		tnewline(1); /* always go to first col */
		break;
	case 0x86:   /* TODO: SSA */
	case 0x87:   /* TODO: ESA */
		break;
	case 0x88:   /* HTS -- Horizontal tab stop */
		term.tabs[term.c.x] = 1;
		break;
	case 0x89:   /* TODO: HTJ */
	case 0x8a:   /* TODO: VTS */
	case 0x8b:   /* TODO: PLD */
	case 0x8c:   /* TODO: PLU */
	case 0x8d:   /* TODO: RI */
	case 0x8e:   /* TODO: SS2 */
	case 0x8f:   /* TODO: SS3 */
	case 0x91:   /* TODO: PU1 */
	case 0x92:   /* TODO: PU2 */
	case 0x93:   /* TODO: STS */
	case 0x94:   /* TODO: CCH */
	case 0x95:   /* TODO: MW */
	case 0x96:   /* TODO: SPA */
	case 0x97:   /* TODO: EPA */
	case 0x98:   /* TODO: SOS */
	case 0x99:   /* TODO: SGCI */
		break;
	case 0x9a:   /* DECID -- Identify Terminal */
		ttywrite(vtiden, strlen(vtiden), 0);
		break;
	case 0x9b:   /* TODO: CSI */
	case 0x9c:   /* TODO: ST */
		break;
	case 0x90:   /* DCS -- Device Control String */
	case 0x9d:   /* OSC -- Operating System Command */
	case 0x9e:   /* PM -- Privacy Message */
	case 0x9f:   /* APC -- Application Program Command */
		tstrsequence(ascii);
		return;
	}
	/* only CAN, SUB, \a and C1 chars interrupt a sequence */
	term.esc &= ~(ESC_STR_END|ESC_STR);
}

/*
 * returns 1 when the sequence is finished and it hasn't to read
 * more characters for this sequence, otherwise 0
 */
int
eschandle(uchar ascii)
{
	switch (ascii) {
	case '[':
		term.esc |= ESC_CSI;
		return 0;
	case '#':
		term.esc |= ESC_TEST;
		return 0;
	case '%':
		term.esc |= ESC_UTF8;
		return 0;
	case 'P': /* DCS -- Device Control String */
	case '_': /* APC -- Application Program Command */
	case '^': /* PM -- Privacy Message */
	case ']': /* OSC -- Operating System Command */
	case 'k': /* old title set compatibility */
	case 'X': /* SOS -- Start of String */
		tstrsequence(ascii);
		return 0;
	case 'n': /* LS2 -- Locking shift 2 */
	case 'o': /* LS3 -- Locking shift 3 */
		term.charset = 2 + (ascii - 'n');
		break;
	case '(': /* GZD4 -- set primary charset G0 */
	case ')': /* G1D4 -- set secondary charset G1 */
	case '*': /* G2D4 -- set tertiary charset G2 */
	case '+': /* G3D4 -- set quaternary charset G3 */
		term.icharset = ascii - '(';
		term.esc |= ESC_ALTCHARSET;
		return 0;
	case 'D': /* IND -- Linefeed */
		if (term.c.y == term.bot) {
			tscrollup(term.top, 1);
		} else {
			tmoveto(term.c.x, term.c.y+1);
		}
		break;
	case 'E': /* NEL -- Next line */
		tnewline(1); /* always go to first col */
		break;
	case 'H': /* HTS -- Horizontal tab stop */
		term.tabs[term.c.x] = 1;
		break;
	case 'M': /* RI -- Reverse index */
		if (term.c.y == term.top) {
			tscrolldown(term.top, 1);
		} else {
			tmoveto(term.c.x, term.c.y-1);
		}
		break;
	case 'Z': /* DECID -- Identify Terminal */
		ttywrite(vtiden, strlen(vtiden), 0);
		break;
	case 'c': /* RIS -- Reset to initial state */
		treset();
		resettitle();
		xloadcols();
		term.sync = 0;
		xsetpointermotion(0);
		xsetmode(0, MODE_HIDE | MODE_MOUSE | MODE_MOUSESGR | MODE_FOCUS |
				MODE_BRCKTPASTE | MODE_APPCURSOR | MODE_APPKEYPAD |
				MODE_8BIT | MODE_KBDLOCK | MODE_REVERSE);
		break;
	case '=': /* DECPAM -- Application keypad */
		xsetmode(1, MODE_APPKEYPAD);
		town(OWN_KEYS);
		break;
	case '>': /* DECPNM -- Normal keypad */
		xsetmode(0, MODE_APPKEYPAD);
		break;
	case '7': /* DECSC -- Save Cursor */
		tcursor(CURSOR_SAVE);
		break;
	case '8': /* DECRC -- Restore Cursor */
		tcursor(CURSOR_LOAD);
		break;
	case '\\': /* ST -- String Terminator */
		if (term.esc & ESC_STR_END)
			strhandle();
		break;
	default:
		if (BETWEEN(ascii, 0x20, 0x2f)) {
			/* ESC SP F, ESC $ ( C: what follows is part of it */
			term.esc |= ESC_SKIP;
			return 0;
		}
		complain( "erresc: unknown sequence ESC 0x%02X '%c'\n",
			(uchar) ascii, isprint(ascii)? ascii:'.');
		break;
	}
	return 1;
}

/* The cell written last, left of the cursor; NULL if there is none. */
static Glyph *
tcellbefore(int *x)
{
	*x = term.c.state & CURSOR_WRAPNEXT ? term.c.x : term.c.x - 1;
	if (*x > 0 && (term.line[term.c.y][*x].mode & ATTR_WDUMMY))
		--*x;
	if (*x < 0 || (term.line[term.c.y][*x].mode & (ATTR_IMAGE | ATTR_WDUMMY)))
		return NULL;
	return &term.line[term.c.y][*x];
}

/* That cell gets one more character. */
static void
tjoincell(Glyph *g, int x, Rune u)
{
	if (tselected(x, term.c.y))
		selgone();
	g->u = tjoin(g->u, u);
	USED(term.c.y, MIN(x + 2, term.col));
	term.dirty[term.c.y] |= 1;
}

/* That cell, just left of the cursor, is to be two; 0: there is no room. */
static int
twiden(Glyph *g, int x)
{
	Glyph keep = *g;

	if (g->mode & ATTR_WIDE)
		return 1;
	if ((term.c.state & CURSOR_WRAPNEXT) || x + 1 != term.c.x)
		return 0;
	tsetchar(' ', &keep, x + 1, term.c.y);
	g->mode |= ATTR_WIDE;
	term.line[term.c.y][x+1].u = '\0';
	term.line[term.c.y][x+1].mode = ATTR_WDUMMY;
	USED(term.c.y, x + 2);
	if (x + 2 < term.col)
		tmoveto(x + 2, term.c.y);
	else
		term.c.state |= CURSOR_WRAPNEXT;
	return 1;
}

/* A character that is no cell of its own: a part of the one before it. */
static void
tputmark(Rune u)
{
	Glyph *g;
	Rune first;
	int x;

	if (!(g = tcellbefore(&x)))
		return;
	first = tfirst(g->u);
	/* U+FE0F: the character before is to be an emoji, two cells (a digit,
	 * too, which then gets a key around it) */
	if (u == 0xfe0f) {
		if (!(isemojibase(first) || BETWEEN(first, '0', '9') ||
		      first == '#' || first == '*'))
			return;
		twiden(g, x);
		if (!(g->mode & ATTR_WIDE))
			return;
	}
	/* those that only tell where a line may end, or which way it goes */
	if (u < 0x300 || u == 0x61c || u == 0x180e || u == 0x200b ||
	    BETWEEN(u, 0x200e, 0x200f) || BETWEEN(u, 0x202a, 0x202e) ||
	    BETWEEN(u, 0x2060, 0x206f) || u == 0xfeff)
		return;
	/* U+200C and U+200D between letters matter where letters are joined */
	if (BETWEEN(u, 0x200c, 0x200d) && !isemojibase(first) && first < 0x590)
		return;
	if (g->u != ' ' && g->u >= 0x20)
		tjoincell(g, x, u);
}

/*
 * A character with a width that goes into the cell before it all the same:
 * an emoji after U+200D, a skin's colour, a flag's second letter. 0: it
 * does not.
 */
static int
tputjoined(Rune u)
{
	Rune all[JOINMOST], first;
	Glyph *g;
	int n, x;

	if (term.lastc == 0x200d ? !isemojibase(u) :
	    !BETWEEN(u, 0x1f3fb, 0x1f3ff) && !ISFLAG(u))
		return 0;
	if (!term.lastc || !(g = tcellbefore(&x)))
		return 0;
	n = tjoined(g->u, all);
	first = all[0];
	if (n == JOINMOST)
		return 0;
	if (term.lastc == 0x200d) {
		if (all[n-1] != 0x200d || !isemojibase(first))
			return 0;
	} else if (ISFLAG(u)) {
		if (n != 1 || !ISFLAG(first))
			return 0;
	} else if (!isemojibase(first) || ISFLAG(first) || all[n-1] == 0x200d) {
		return 0;
	}
	if (!twiden(g, x))
		return 0;
	tjoincell(g, x, u);
	term.lastc = u;
	return 1;
}

void
tputc(Rune u)
{
	char c[UTF_SIZ];
	int control;
	int width, len;
	Glyph *gp;

	control = ISCONTROL(u);
	if (u < 127 || !IS_SET(MODE_UTF8)) {
		c[0] = u;
		width = len = 1;
	} else {
		len = utf8encode(u, c);
		if (!control && (width = wcwidth(u)) == -1)
			width = 1;
	}

	if (IS_SET(MODE_PRINT))
		tprinter(c, len);

	/*
	 * STR sequence must be checked before anything else
	 * because it uses all following characters until it
	 * receives a ESC, a SUB, a ST or any other C1 control
	 * character.
	 */
	if (term.esc & ESC_STR) {
		/* (in UTF-8 C1 characters are not control ones: they are part
		 * of it, and do not leave the rest to be printed) */
		if (u == '\a' || u == 030 || u == 032 || u == 033 ||
		   (ISCONTROLC1(u) && !IS_SET(MODE_UTF8))) {
			term.esc &= ~(ESC_START|ESC_STR);
			term.esc |= ESC_STR_END;
			goto check_control_code;
		}

		if (strescseq.len+len >= strescseq.siz) {
			/*
			 * Here is a bug in terminals. If the user never sends
			 * some code to stop the str or esc command, then st
			 * will stop responding. But this is better than
			 * silently failing with unknown characters. At least
			 * then users will report back.
			 *
			 * In the case users ever get fixed, here is the code:
			 */
			/*
			 * term.esc = 0;
			 * strhandle();
			 */
			if (strescseq.siz > (SIZE_MAX - UTF_SIZ) / 2)
				return;
			strescseq.siz *= 2;
			strescseq.buf = xrealloc(strescseq.buf, strescseq.siz);
		}

		memmove(&strescseq.buf[strescseq.len], c, len);
		strescseq.len += len;
		return;
	}

check_control_code:
	/*
	 * Actions of control codes must be performed as soon they arrive
	 * because they can be embedded inside a control sequence, and
	 * they must not cause conflicts with sequences.
	 */
	if (control) {
		/* in UTF-8 mode ignore handling C1 control characters */
		if (IS_SET(MODE_UTF8) && ISCONTROLC1(u))
			return;
		tcontrolcode(u);
		/*
		 * control codes are not shown ever
		 */
		if (!term.esc)
			term.lastc = 0;
		return;
	} else if (term.esc & ESC_START) {
		if (term.esc & ESC_CSI) {
			csiescseq.buf[csiescseq.len++] = u;
			if (BETWEEN(u, 0x40, 0x7E)
					|| csiescseq.len >= \
					sizeof(csiescseq.buf)-1) {
				term.esc = 0;
				csiparse();
				csihandle();
			}
			return;
		} else if (term.esc & ESC_SKIP) {
			if (BETWEEN(u, 0x20, 0x2f))
				return;
		} else if (term.esc & ESC_UTF8) {
			tdefutf8(u);
		} else if (term.esc & ESC_ALTCHARSET) {
			tdeftran(u);
		} else if (term.esc & ESC_TEST) {
			tdectest(u);
		} else {
			if (!eschandle(u))
				return;
			/* sequence already finished */
		}
		term.esc = 0;
		/*
		 * All characters which form part of a sequence are not
		 * printed
		 */
		return;
	}
	if (tselected(term.c.x, term.c.y))
		selgone();

	// wcwidth is broken on some systems, set the width to 0 if it's a known
	// diacritic used for images.
	uint16_t num = diacritic_to_num(u);
	if (num != 0)
		width = 0;
	// Set the width to 1 if it's an image placeholder character.
	if (u == IMAGE_PLACEHOLDER_CHAR || u == IMAGE_PLACEHOLDER_CHAR_OLD)
		width = 1;
	/* an emoji by default is two cells, whatever the locale says */
	if (width == 1 && isemojipresentation(u))
		width = 2;
	if (isnocell(u))
		width = 0;
	if (width > 0 && u >= 0xa9 && tputjoined(u))
		return;

	if (width == 0) {
		// A combining char: the row or column of an image character, or
		// a part of the character before it.
		if (term.c.y <= 0 && term.c.x <= 0)
			return;
		else if (term.c.x == 0)
			gp = &term.line[term.c.y-1][term.col-1];
		else if (term.c.state & CURSOR_WRAPNEXT)
			gp = &term.line[term.c.y][term.c.x];
		else
			gp = &term.line[term.c.y][term.c.x-1];
		if (num && (gp->mode & ATTR_IMAGE)) {
			unsigned diaccount = tgetimgdiacriticcount(gp);
			if (diaccount == 0)
				tsetimgrow(gp, num);
			else if (diaccount == 1)
				tsetimgcol(gp, num);
			else if (diaccount == 2)
				tsetimg4thbyteplus1(gp, num);
			tsetimgdiacriticcount(gp, diaccount + 1);
		} else {
			tputmark(u);
		}
		term.lastc = u;
		return;
	}

	gp = &term.line[term.c.y][term.c.x];
	if (IS_SET(MODE_WRAP) && (term.c.state & CURSOR_WRAPNEXT)) {
		gp->mode |= ATTR_WRAP;
		USED(term.c.y, term.c.x + 1);
		tnewline(1);
		gp = &term.line[term.c.y][term.c.x];
	}

	if (IS_SET(MODE_INSERT) && term.c.x+width < term.col) {
		memmove(gp+width, gp, (term.col - term.c.x - width) * sizeof(Glyph));
		gp->mode &= ~ATTR_WIDE;
		USED(term.c.y, term.col);
	}

	if (term.c.x+width > term.col) {
#ifndef NO_WPAD_MARK
		/*
		 * a wide character that does not fit goes to the next row:
		 * the line goes on there, and the cell left empty is no
		 * part of its text
		 */
		if (IS_SET(MODE_WRAP) && gp->u == ' ' && !(gp->mode & ATTR_IMAGE) &&
		    term.c.x == term.col-1)
			gp->mode |= ATTR_WRAP | ATTR_WPAD, USED(term.c.y, term.col);
#endif
		if (IS_SET(MODE_WRAP))
			tnewline(1);
		else
			tmoveto(term.col - width, term.c.y);
		gp = &term.line[term.c.y][term.c.x];
	}

	tsetchar(u, &term.c.attr, term.c.x, term.c.y);
	term.lastc = u;

	if (width == 2) {
		gp->mode |= ATTR_WIDE;
		if (term.c.x+1 < term.col) {
			if ((gp[1].mode & ATTR_WIDE) && term.c.x+2 < term.col) {
				gp[2].u = ' ';
				gp[2].mode &= ~ATTR_WDUMMY;
			}
			gp[1].u = '\0';
			gp[1].mode = ATTR_WDUMMY;
		}
	}
	if (term.c.x+width < term.col) {
		tmoveto(term.c.x+width, term.c.y);
	} else {
		term.c.state |= CURSOR_WRAPNEXT;
	}
}

/*
 * The colours most programs use, as tsetattr sets them: 38;5;N and 48;5;N
 * (N up to 255), 38;2;R;G;B and 48;2;R;G;B, one or a letter's and its
 * background's, and 0 alone. s is what follows ESC [. Returns the length
 * with the m; 0: anything else, and nothing is set.
 */
static inline int
tputcolour(const uchar *s, int len)
{
	uint32_t v[3], c, set[2] = { term.c.attr.fg, term.c.attr.bg };
	int i, n = 0, want, which, turn;

	if (len < 38) /* (the longest is two of 38;2;255;255;255m) */
		return 0;
	if (s[0] == '0' && s[1] == 'm') {
		const int none = 0;

		tsetattr(&none, 0, 1);
		return 2;
	}
	for (turn = 0; turn < 2; turn++) {
		if ((s[n] != '3' && s[n] != '4') || s[n+1] != '8' ||
		    s[n+2] != ';' || (s[n+3] != '5' && s[n+3] != '2') ||
		    s[n+4] != ';')
			return 0;
		which = s[n] == '4';
		want = s[n+3] == '5' ? 1 : 3;
		for (i = 0, n += 5; i < want; i++) {
			if ((v[i] = s[n++] - '0') > 9)
				return 0;
			if ((c = s[n] - '0') <= 9) {
				v[i] = v[i] * 10 + c;
				if ((c = s[++n] - '0') <= 9) {
					v[i] = v[i] * 10 + c;
					n++;
				}
			}
			if (v[i] > 255 || (s[n] != ';' &&
			    (s[n] != 'm' || i != want - 1)))
				return 0;
			n++;
		}
		set[which] = want == 1 ? v[0] : TRUECOLOR(v[0], v[1], v[2]);
		if (s[n-1] == 'm') {
			term.c.attr.fg = set[0];
			term.c.attr.bg = set[1];
			return n;
		}
	}
	return 0;
}

/*
 * A control sequence (ESC [ ... letter) that is all there, done in one go as
 * tputc would byte by byte. Returns its length; 0 when it is not whole, has
 * anything unusual in it, or is not one: then it is tputc's.
 */
static int
tputcsi(const char *s, int len)
{
	int arg[ESC_ARG_SIZ], narg = 0, v = 0, n;
	uint32_t sub = 0;
	uchar c;

	if (len < 3 || s[0] != '\033' || s[1] != '[' || term.esc || IS_SET(MODE_PRINT))
		return 0;
	if ((n = tputcolour((const uchar *)s + 2, len - 2)) > 0)
		return n + 2;
	len = MIN(len, (int)sizeof(csiescseq.buf) - 4);
	/* colours, most of them: read as csiparse does, but on the way */
	for (n = 2; n < len; n++) {
		c = s[n];
		if (BETWEEN(c, '0', '9')) {
			v = MIN(v * 10 + (c - '0'), 65535);
			continue;
		}
		if (c != ';' && c != ':' && c != 'm')
			break;
		if (narg < ESC_ARG_SIZ)
			arg[narg++] = v;
		if (c == 'm') {
			if (complaining())
				break;
			tsetattr(arg, sub, narg);
			return n + 1;
		}
		if (c == ':' && narg < ESC_ARG_SIZ)
			sub |= 1u << narg;
		v = 0;
	}
	for (; n < len && BETWEEN((uchar)s[n], 0x20, 0x3f); n++)
		;
	if (n >= len || !BETWEEN((uchar)s[n], 0x40, 0x7e))
		return 0;
	csireset();
	memcpy(csiescseq.buf, s + 2, n - 1);
	csiescseq.len = n - 1;
	csiparse();
	csihandle();
	return n + 1;
}

/*
 * What tputc would make of a character past ASCII: 1 or 2 for one that is
 * just written into that many cells, 3 for anything else (combining, an
 * image's placeholder or its diacritics). Worked out once per character.
 */
static int
runewidth(Rune u)
{
	static uchar seen[0x10000];
	int w;

	if (u >= LEN(seen))
		return 3;
	if (!seen[u]) {
		/* (as in tputc, whatever the locale says) */
		w = isnocell(u) ? 0 : isemojipresentation(u) ? 2 : wcwidth(u);
		if (w == -1)
			w = 1;
		seen[u] = ISCONTROL(u) || !BETWEEN(w, 1, 2) || diacritic_to_num(u) ||
			u == IMAGE_PLACEHOLDER_CHAR || u == IMAGE_PLACEHOLDER_CHAR_OLD ? 3 : w;
	}
	return seen[u];
}

/* How many of the bytes, up to n, are printable ASCII. */
static inline int
asciirun(const uchar *b, int n)
{
	int i = 0;

#ifdef __SSE2__
	for (; n - i >= 16; i += 16) {
		__m128i v = _mm_loadu_si128((const __m128i *)(b + i));
		int m = _mm_movemask_epi8(_mm_and_si128(
				_mm_cmpgt_epi8(v, _mm_set1_epi8(0x1f)),
				_mm_cmplt_epi8(v, _mm_set1_epi8(0x7f))));

		if (m != 0xffff)
			return i + __builtin_ctz(~m);
	}
#endif
	while (i < n && BETWEEN(b[i], 0x20, 0x7e))
		i++;
	return i;
}

/*
 * A run of printable characters written straight into the cursor's row, as
 * tputc would one at a time, when nothing tputc does besides writing the
 * cell and moving the cursor can apply: no sequence under way, no print,
 * insert or origin mode, no line drawing charset, no pending wrap, no
 * selection. Stops at the row's end, at a cell that is wide, a wide
 * character's second half or an image, and at a character that is not
 * whole, not valid or not simply written. Returns the bytes taken (0: let
 * tputc do it).
 */
static int
tputrun(const char *s, int len)
{
	const uchar *b = (const uchar *)s;
	int x = term.c.x, y = term.c.y, i, n, w;
	int utf8 = IS_SET(MODE_UTF8);
	/* a cell's looks: the 16 bytes after its character */
	uint64_t w0 = hword(&term.c.attr, 4), w1 = hword(&term.c.attr, 12);
	Rune u = 0, last = 0;
	Line line;

	if (term.esc || (term.c.state & (CURSOR_WRAPNEXT|CURSOR_ORIGIN)) ||
	    term.lastc == 0x200d || IS_SET(MODE_PRINT) || IS_SET(MODE_INSERT) ||
	    term.trantbl[term.charset] == CS_GRAPHIC0 ||
	    (sel.mode != SEL_EMPTY && sel.ob.x != -1))
		return 0;
	line = term.line[y];
	/* the first cell of a row may hold the mark of a prompt: tsetchar's */
	if (x == 0 && (line[0].mode & ATTR_PROMPT))
		return 0;
	i = 0;
	/* past what the row has in use its cells are the default blank:
	 * nothing in them to look at before they are written */
	if (x >= term.used[y] && term.tailok[y] &&
	    (n = asciirun(b, MIN(len, term.col - x))) > 0) {
		char *l = (char *)&line[x];
#ifdef __SSE2__
		const __m128i looks = _mm_set_epi64x(w1, w0);

		for (; i < n; i++, l += sizeof(Glyph)) {
			_mm_storeu_si128((__m128i *)(l + 4), looks);
			((Glyph *)l)->u = b[i];
		}
#else
		for (; i < n; i++, l += sizeof(Glyph)) {
			((Glyph *)l)->u = b[i];
			memcpy(l + 4, &w0, 8);
			memcpy(l + 12, &w1, 8);
		}
#endif
		x += n;
		last = b[n-1];
		/* most runs end at the row's or the word's end */
		if (i < len && b[i] < 0x20)
			goto written;
	}
	for (; i < len && x < term.col; i += n, x += w) {
		u = b[i];
		n = w = 1;
		if (!BETWEEN(u, 0x20, 0x7e)) {
			if (!utf8 || u < 0xc2 || u > 0xef)
				break;
			if (u < 0xe0) {
				if (len - i < 2 || (b[i+1] & 0xc0) != 0x80)
					break;
				u = (u & 0x1f) << 6 | (b[i+1] & 0x3f);
				n = 2;
			} else {
				if (len - i < 3 || (b[i+1] & 0xc0) != 0x80 ||
				    (b[i+2] & 0xc0) != 0x80)
					break;
				u = (u & 0x0f) << 12 | (b[i+1] & 0x3f) << 6 |
					(b[i+2] & 0x3f);
				if (u < 0x800 || BETWEEN(u, 0xd800, 0xdfff))
					break;
				n = 3;
			}
			if ((w = runewidth(u)) > 2)
				break;
		}
		if (line[x].mode & (ATTR_WIDE|ATTR_WDUMMY|ATTR_IMAGE))
			break;
		if (w == 2) {
			/* one that ends the row is tputc's */
			if (x + 2 >= term.col ||
			    (line[x+1].mode & (ATTR_WIDE|ATTR_WDUMMY|ATTR_IMAGE)))
				break;
			line[x+1].u = '\0';
			line[x+1].mode = ATTR_WDUMMY;
		}
		line[x].u = last = u;
		memcpy((char *)&line[x] + 4, &w0, 8);
		memcpy((char *)&line[x] + 12, &w1, 8);
		if (w == 2)
			line[x].mode |= ATTR_WIDE;
	}
	if (i == 0)
		return 0;
written:
	term.dirty[y] |= 1;
	term.lastc = last;
	USED(y, x);
	/* tputc moves right after each character, and at the last column
	 * stays and waits to wrap */
	tmoveto(MIN(x, term.col - 1), y);
	if (x >= term.col)
		term.c.state |= CURSOR_WRAPNEXT;
	return i;
}

/*
 * The text of a string sequence (a picture in base64, mostly) up to its first
 * byte that is not plain ASCII is kept in one go, as tputc would byte by
 * byte. Its length; the rest is tputc's.
 */
static int
tputstr(const char *s, int len)
{
	int n = 0;

#ifdef __SSE2__
	const __m128i lo = _mm_set1_epi8(0x1f), hi = _mm_set1_epi8(0x7f);

	/* (bytes from 0x80 are negative here) */
	for (; n + 16 <= len; n += 16) {
		__m128i v = _mm_loadu_si128((const __m128i *)(s + n));
		int plain = _mm_movemask_epi8(_mm_and_si128(
			_mm_cmpgt_epi8(v, lo), _mm_cmplt_epi8(v, hi)));
		if (plain != 0xffff) {
			len = n + __builtin_ctz(~plain);
			n = len;
			break;
		}
	}
#endif
	while (n < len && BETWEEN((uchar)s[n], 0x20, 0x7e))
		n++;
	if (!n)
		return 0;
	while (strescseq.len + n >= strescseq.siz) {
		if (strescseq.siz > (SIZE_MAX - UTF_SIZ) / 2)
			return 0;
		strescseq.siz *= 2;
		strescseq.buf = xrealloc(strescseq.buf, strescseq.siz);
	}
	memcpy(strescseq.buf + strescseq.len, s, n);
	strescseq.len += n;
	return n;
}

int
twrite(const char *buf, int buflen, int show_ctrl)
{
	int charsize;
	Rune u;
	int n;

	for (n = 0; n < buflen; n += charsize) {
#ifndef NO_ASCII_FAST
		if (buf[n] == '\033' && !show_ctrl) {
			if ((charsize = tputcsi(buf + n, buflen - n)) > 0)
				continue;
		} else if ((charsize = tputrun(buf + n, buflen - n)) > 0) {
			continue;
		} else if ((buf[n] == '\n' || buf[n] == '\r') && !term.esc &&
		           !IS_SET(MODE_PRINT) && !show_ctrl) {
			/* the end of a line, as tputc and tcontrolcode do it */
			if (buf[n] == '\r') {
				term.c.x = 0;
				term.c.state &= ~CURSOR_WRAPNEXT;
			} else {
				tnewline(IS_SET(MODE_CRLF));
			}
			term.lastc = 0;
			charsize = 1;
			continue;
		}
#endif
		if ((term.esc & ESC_STR) && !IS_SET(MODE_PRINT) &&
		    (charsize = tputstr(buf + n, buflen - n)) > 0)
			continue;
		if (term.esc == (ESC_START|ESC_CSI) && !IS_SET(MODE_PRINT)) {
			/*
			 * The numbers and separators of a control sequence
			 * are only kept until its last byte comes: taken here
			 * in one go, as tputc would one by one. The last byte
			 * and anything else is tputc's.
			 */
			for (charsize = 0; n + charsize < buflen &&
			     BETWEEN((uchar)buf[n + charsize], 0x20, 0x3f) &&
			     csiescseq.len < sizeof(csiescseq.buf) - 2; charsize++)
				csiescseq.buf[csiescseq.len++] = buf[n + charsize];
			if (charsize > 0)
				continue;
		}
		if (!(buf[n] & 0x80)) {
			/* one byte in UTF-8 and without it: the bytes of an
			 * escape sequence, mostly */
			u = buf[n];
			charsize = 1;
		} else if (IS_SET(MODE_UTF8)) {
			/* process a complete utf8 char */
			charsize = utf8decode(buf + n, &u, buflen - n);
			if (charsize == 0)
				break;
		} else {
			u = buf[n] & 0xFF;
			charsize = 1;
		}
		if (show_ctrl && ISCONTROL(u)) {
			if (u & 0x80) {
				u &= 0x7f;
				tputc('^');
				tputc('[');
			} else if (u != '\n' && u != '\r' && u != '\t') {
				u ^= 0x40;
				tputc('^');
			}
		}
		tputc(u);
	}
	return n;
}

/* Cells of a row in use: all of a wrapped one, else up to the last one written. */
int
rowlen(Line l, int col)
{
	return rowlenfrom(l, col, col);
}

/* rowlen for a row with nothing in use from cell `used` on. */
static int
rowlenfrom(Line l, int col, int used)
{
	if (l[col-1].mode & ATTR_WRAP)
		return col;
	col = used;
	while (col > 0 && l[col-1].u == ' ' && l[col-1].mode == 0 &&
	       l[col-1].bg == defaultbg)
		col--;
	return col;
}

static Line
newrow(int col, const Glyph *blank)
{
	Line l = xmalloc(col * sizeof(Glyph));
	int x;

	for (x = 0; x < col; x++)
		l[x] = *blank;
	return l;
}

/* A row of cells for a Wrap: room for col of them. */
static HRow *
hnew(int col)
{
	HRow *h = xmalloc(sizeof(HRow) + col * sizeof(Glyph));

	h->cap = col;
	h->len = 0;
	return h;
}

/*
 * Rows being wrapped at a new width. They stay packed (as the scrollback
 * keeps them) all the way: one old row at a time is laid out as cells, and
 * each new row is packed as soon as it is complete. Laid out as cells all at
 * once, a full scrollback took twenty bytes a cell and a whole width a row:
 * 100000 short lines made 360 MB for a moment.
 */
typedef struct {
	HBlock *dst;  /* the new rows */
	int cap;      /* blocks there is room for */
	int n;        /* rows made */
	int col;      /* their width */
	int open;     /* the last of them is in d, not packed yet */
	int joined;   /* the next old row goes on in it */
	HRow *h;      /* the old row */
	HRow *d;
	Glyph blank;
	int cx;       /* the cursor's cell in the old row, -1: not in this one */
	int waits;    /* the cursor waits after its cell (CURSOR_WRAPNEXT) */
	int ncx, ncy; /* where it is now */
	int pending;  /* ... and waits there */
} Wrap;

static Wrap wrapping; /* of the parts, as far as twrapsome came */

static void
wrapnew(Wrap *w, int col, int rows, Glyph blank)
{
	*w = (Wrap){ .col = col, .cap = rows / HROWS + 2, .blank = blank,
			.cx = -1, .ncy = -1 };
	w->dst = xcalloc(w->cap, sizeof(HBlock));
	w->h = hnew(col);
	w->d = hnew(col);
}

/* The row being made is complete: packed. */
static void
wrapclose(Wrap *w)
{
	if (w->open)
		hput1(&w->dst[(w->n - 1) / HROWS], w->d->g, w->d->len);
	w->open = 0;
}

/* The block for one row more. */
static HBlock *
wrapslot(Wrap *w)
{
	wrapclose(w);
	if (w->n == w->cap * HROWS) {
		w->dst = xrealloc(w->dst, 2 * w->cap * sizeof(HBlock));
		memset(w->dst + w->cap, 0, w->cap * sizeof(HBlock));
		w->cap *= 2;
	}
	return &w->dst[w->n++ / HROWS];
}

/* A new row to make, in d. */
static void
wrapopen(Wrap *w)
{
	wrapslot(w);
	w->d->len = 0;
	w->open = 1;
}

/* The old row in h, of the width ocol; `last`: there is none after it. */
static void
wraprow(Wrap *w, int ocol, int last)
{
	const Glyph *l = w->h->g;
	int i, x, len = w->h->len, col = w->col, joined = w->joined;
	HRow *d = w->d;
	Glyph g;

	for (i = 0; i < len && !(l[i].mode & ATTR_IMAGE); i++)
		;
	if (i < len) {
		/* a row of a picture: cut, never joined */
		wrapopen(w);
		for (i = 0; i < MIN(len, col); i++) {
			d->g[i] = l[i];
			d->g[i].mode &= ~ATTR_WRAP;
		}
		d->len = i;
		if (w->cx >= 0) {
			w->ncy = w->n - 1;
			w->ncx = MIN(w->cx, col-1);
		}
		wrapclose(w);
		w->joined = 0;
		return;
	}
	w->joined = len == ocol && (l[ocol-1].mode & ATTR_WRAP) && !last;
	if (!joined || !w->open)
		wrapopen(w);
	x = d->len;
	for (i = 0; i < len; i++) {
		g = l[i];
		g.mode &= ~ATTR_WRAP;
		if (g.mode & (ATTR_WDUMMY | ATTR_WPAD)) {
			/* went with its first half, or was only filling */
			if (i == w->cx) {
				w->ncy = w->n - 1;
				w->ncx = MAX(x-1, 0);
			}
			continue;
		}
		if ((g.mode & ATTR_WIDE) && col < 2) {
			g.mode &= ~ATTR_WIDE;
			g.u = ' ';
		}
		if (x + ((g.mode & ATTR_WIDE) ? 2 : 1) > col) {
			if (x < col) {
				d->g[x] = w->blank;
				d->g[x].mode = ATTR_WPAD;
			}
			d->g[col-1].mode |= ATTR_WRAP;
			d->len = col;
			wrapopen(w);
			x = 0;
		}
		if (i == w->cx) {
			w->ncy = w->n - 1;
			w->ncx = x;
		}
		d->g[x++] = g;
		if (g.mode & ATTR_WIDE) {
			d->g[x] = g;
			d->g[x].u = '\0';
			d->g[x++].mode = ATTR_WDUMMY;
		}
		d->len = x;
		if (i == w->cx && w->waits) {
			/* the cursor waits after this cell */
			if (x < col)
				w->ncx = x;
			else
				w->pending = 1;
		}
	}
}

/* An old row of the scrollback (NULL: an empty one). */
static void
wrappacked(Wrap *w, const PRow *p, int ocol)
{
	if (p && !p->odd && !w->joined && p->len <= w->col && w->col > 1) {
		/* nearly all of them: it stays as it is */
		hputp(wrapslot(w), p);
		return;
	}
	if (p && p->len > w->h->cap) {
		free(w->h);
		w->h = hnew(p->len);
	}
	w->h->len = p ? hunpack(p, w->h->g, p->len) : 0;
	wraprow(w, ocol, 0);
}

/* The rows are taken from it. */
static void
wrapend(Wrap *w)
{
	free(w->h);
	free(w->d);
	*w = (Wrap){0};
}

static void
partfree(HPart *q)
{
	int i;

	for (i = 0; i < q->blocks; i++)
		hfree(&q->hist[i]);
	free(q->hist);
}

/* One part more, at the end or (at 0) the start of them. */
static void
partadd(int at, HPart q)
{
	parts = xrealloc(parts, (nparts + 1) * sizeof(*parts));
	memmove(parts + at + 1, parts + at, (nparts - at) * sizeof(*parts));
	parts[at] = q;
	nparts++;
}

/* The parts are let go. */
static void
partsfree(void)
{
	HPart done = { .hist = wrapping.dst, .blocks = wrapping.cap };

	partfree(&done);
	wrapend(&wrapping);
	while (nparts > 0)
		partfree(&parts[--nparts]);
	free(parts);
	parts = NULL;
}

/*
 * Goes on with what a resize left (HPart): the next `max` rows, the oldest
 * first, or some more, to the end of a line. When all of them are done they
 * are the scrollback again, with the rows that came since. 1 while there are
 * more.
 */
int
twrapsome(int max)
{
	Wrap *w = &wrapping;
	HPart *q;
	HBlock *b;
	const PRow *p;
	int i, slot;

	if (!nparts)
		return 0;
	if (!w->dst)
		wrapnew(w, term.col, parts->histn, parts->blank);
	for (; nparts && (max > 0 || w->joined); max--) {
		q = parts;
		slot = q->histi - q->histn + 1;
		slot += slot < 0 ? q->blocks * HROWS : 0;
		b = &q->hist[slot / HROWS];
		if (b->d && !b->at)
			hopen(b);
		wrappacked(w, slot % HROWS < b->n ? (const PRow *)(b->d +
				b->at[slot % HROWS]) : NULL, q->col);
		q->histn--;
		if (slot % HROWS == HROWS - 1)
			hfree(b);
		if (q->histn > 0)
			continue;
		partfree(q);
		memmove(parts, parts + 1, --nparts * sizeof(*parts));
		if (nparts)
			w->blank = parts->blank;
	}
	if (nparts)
		return 1;

	for (i = term.histn - 1; i >= 0; i--) {
		slot = hslot(term.histi - i);
		if ((p = hrow(slot)))
			hputp(wrapslot(w), p);
		if (slot % HROWS == HROWS - 1)
			hfree(&term.hist[slot / HROWS]);
	}
	wrapclose(w);
	for (i = 0; i < HBLOCKS; i++)
		hfree(&term.hist[i]);
	free(term.hist);
	hmove(w->dst, w->cap, w->n - 1, MIN(w->n, histsize));
	wrapend(w);
	partsfree();
	hinflated(-1);
	return 0;
}

/* All of it: what asks for the oldest rows does this first. */
static void
twall(void)
{
	while (twrapsome(INT_MAX))
		;
}

/*
 * The main screen and its scrollback at a new size. Lines the terminal
 * wrapped are joined and wrapped again at the new width (a row with image
 * cells keeps its columns: the picture cannot be folded); the last rows
 * stay on the screen and the others are the scrollback. The oldest rows of a
 * long one are left for later (HPart). c is the main screen's cursor and
 * follows its cell. Returns the new screen.
 */
static Line *
treflow(Line *scr, int col, int row, TCursor *c)
{
	int ocol = term.col, orow = term.row, hn;
	/* old rows that make all of a screen, however many go in one */
	int need = 2 * row * (col / ocol + 2), near = MAX(HNEAR, 2 * need);
	int nsrc, used, k, i, len, top, first = 0;
	int ocy = c->y, cy, cx = c->x, ncy, ncx;
	int pending = 0;
	const PRow *p;
	HBlock *b;
	Wrap w;
	Line *new;
	const Glyph *l;
	Glyph blank = { .u = ' ', .fg = c->attr.fg, .bg = c->attr.bg,
			.decor = c->attr.decor };

	LIMIT(ocy, 0, orow-1);
	LIMIT(cx, 0, ocol-1);
	if (nparts && term.histn < (col == ocol ? row : need))
		twall();
	hn = term.histn;
	/* rows in use: down to the cursor or the last one written */
	for (used = orow; used > ocy+1 && rowlen(scr[used-1], ocol) == 0; used--)
		;
	nsrc = hn + used;
	cy = ocy + hn;

	new = xmalloc(row * sizeof(Line));
	for (i = 0; i < row; i++)
		new[i] = newrow(col, &blank);
	if (col == ocol) {
		/* the same width: only what goes from the screen to the
		 * scrollback, or comes back from it */
		top = MIN(MAX(nsrc - row, 0), cy);
		for (k = MIN(top, hn); k < MIN(top + row, nsrc); k++) {
			if (k < hn) {
				if ((p = hrow(hslot(term.histi - hn + 1 + k))))
					hunpack(p, new[k-top], MIN(p->len, col));
				continue;
			}
			l = scr[k-hn];
			len = rowlen(scr[k-hn], ocol);
			if (k == cy)
				len = MAX(len, cx+1);
			if (k < top)
				histsize > 0 ? hadd(l, len) : (void)0;
			else
				memcpy(new[k-top], l, len * sizeof(Glyph));
		}
		if (top < hn)
			hdrop(hn - top);
		ncy = cy;
		ncx = cx;
		pending = c->state & CURSOR_WRAPNEXT;
		goto done;
	}

	wrapnew(&w, col, MIN(nsrc, 2 * near + used), blank);
	if (w.h->cap < ocol) {
		free(w.h);
		w.h = hnew(ocol);
	}
	w.waits = c->state & CURSOR_WRAPNEXT;
	if (wrapping.dst) {
		/* what is done of the parts is one more, at that width */
		wrapclose(&wrapping);
		partadd(0, (HPart){ .hist = wrapping.dst, .blocks = wrapping.cap,
				.histi = wrapping.n - 1, .histn = wrapping.n,
				.col = wrapping.col, .blank = wrapping.blank });
		wrapend(&wrapping);
	}
	/* from the start of a line on */
	for (first = hn > 2 * near ? hn - near : 0; first > 0; first--) {
		p = hrow(hslot(term.histi - hn + first));
		if (!p || !p->odd || p->len != ocol)
			break;
		hunpack(p, w.h->g, ocol);
		if (!(w.h->g[ocol-1].mode & ATTR_WRAP))
			break;
	}
	for (k = first; k < nsrc; k++) {
		/* the old row k: from the scrollback (taken out of it, when
		 * all of that is) or the screen */
		if (k < hn) {
			i = hslot(term.histi - hn + 1 + k);
			wrappacked(&w, hrow(i), ocol);
			if (!first && i % HROWS == HROWS - 1)
				hfree(&term.hist[i / HROWS]);
			continue;
		}
		len = rowlen(scr[k-hn], ocol);
		if (k == cy)
			len = MAX(len, cx+1);
		memcpy(w.h->g, scr[k-hn], len * sizeof(Glyph));
		w.h->len = len;
		w.cx = k == cy ? cx : -1;
		wraprow(&w, ocol, k + 1 == nsrc);
	}
	wrapclose(&w);
	ncy = w.ncy;
	ncx = w.ncx;
	pending = w.pending;
	if (ncy < 0) {
		ncy = MAX(w.n-1, 0);
		ncx = 0;
	}

	/* the last rows are the screen, but the cursor's row is always on it */
	top = MIN(MAX(w.n - row, 0), ncy);
	for (k = top; k < MIN(top + row, w.n); k++) {
		b = &w.dst[k / HROWS];
		p = (const PRow *)(b->d + b->at[k % HROWS]);
		hunpack(p, new[k-top], MIN(p->len, col));
	}
	/* those above it are the scrollback, as many as it holds */
	if (first > 0) {
		hdrop(hn - first);
		partadd(nparts, (HPart){ .hist = term.hist, .blocks = HBLOCKS,
				.histi = term.histi, .histn = first, .col = ocol,
				.blank = blank });
	} else {
		for (k = 0; k < HBLOCKS; k++)
			hfree(&term.hist[k]);
		free(term.hist);
	}
	term.hist = w.dst;
	term.histn = w.n;
	term.histi = w.n - 1;
	hdrop(w.n - top);
	hmove(w.dst, w.cap, term.histi, MIN(top, histsize));
	wrapend(&w);

done:
	for (i = 0; i < orow; i++)
		free(scr[i]);
	free(scr);
	scr = new;
	hinflated(-1);
	term.histgen++;
	term.scr = 0;

	c->y = ncy - top;
	c->x = MIN(ncx, col-1);
	c->state &= ~CURSOR_WRAPNEXT;
	if (pending)
		c->state |= CURSOR_WRAPNEXT;
	return scr;
}

void
tresize(int col, int row)
{
	int i, x, slide, pending;
	int alt = IS_SET(MODE_ALTSCREEN);
	int minrow = MIN(row, term.row);
	int mincol = MIN(col, term.col);
	Line *prim, *scnd;
	TCursor *pc = alt ? &savedcur[0] : &term.c;
	const Glyph *a = alt ? &term.c.attr : &savedcur[1].attr;

	if (col < 1 || row < 1) {
		fprintf(stderr,
		        "tresize: error resizing to %dx%d\n", col, row);
		return;
	}
	if (!term.hist) {
		term.hist = xcalloc(HBLOCKS, sizeof(HBlock));
		term.histi = -1;
	}
	if (term.row > 0)
		selclear();

	/* the layers under the text start empty at the new size */
	undergen++;
	/* (one piece for all, which takes no memory before a picture comes) */
	free(term.underrows);
	if (!(term.underrows = calloc(2 * (size_t)row * col, sizeof(Glyph))))
		die("calloc: %s\n", strerror(errno));
	term.under = xrealloc(term.under, row * sizeof(Line));
	term.altunder = xrealloc(term.altunder, row * sizeof(Line));
	for (i = 0; i < row; i++) {
		term.under[i] = term.underrows + (size_t)i * col;
		term.altunder[i] = term.underrows + (size_t)(row + i) * col;
	}
	term.underany = term.altunderany = 0;
	noimages = xrealloc(noimages, col * sizeof(Glyph));
	memset(noimages, 0, col * sizeof(Glyph));

	prim = alt ? term.alt : term.line;
	scnd = alt ? term.line : term.alt;

	/*
	 * the alternate screen: slid to keep the cursor on it, then cut or
	 * padded (a full-screen program draws it again)
	 */
	slide = MAX(term.c.y - row + 1, 0);
	for (i = 0; i < slide; i++)
		free(scnd[i]);
	if (slide > 0)
		memmove(scnd, scnd + slide, row * sizeof(Line));
	for (i = slide + row; i < term.row; i++)
		free(scnd[i]);
	scnd = xrealloc(scnd, row * sizeof(Line));
	for (i = 0; i < row; i++) {
		scnd[i] = i < minrow ? xrealloc(scnd[i], col * sizeof(Glyph))
				     : xmalloc(col * sizeof(Glyph));
		for (x = i < minrow ? mincol : 0; x < col; x++) {
			scnd[i][x] = (Glyph){ .u = ' ', .fg = a->fg,
					.bg = a->bg, .decor = a->decor };
		}
	}

	/* the main screen and its scrollback */
	if (term.row > 0) {
		prim = treflow(prim, col, row, pc);
	} else {
		prim = xrealloc(prim, row * sizeof(Line));
		for (i = 0; i < row; i++)
			prim[i] = newrow(col, &(Glyph){ .u = ' ', .fg = pc->attr.fg,
					.bg = pc->attr.bg, .decor = pc->attr.decor });
	}
	term.line = alt ? scnd : prim;
	term.alt = alt ? prim : scnd;

	for (i = 0; i < term.row; i++)
		free(term.shown[i]);
	term.shown = xrealloc(term.shown, row * sizeof(Line));
	term.shownok = xrealloc(term.shownok, row);
	term.shownext = xrealloc(term.shownext, row);
	for (i = 0; i < row; i++) {
		term.shown[i] = xmalloc(col * sizeof(Glyph));
		term.shownok[i] = term.shownext[i] = 0;
	}
	term.curdrawn = 0;
	term.dirty = xrealloc(term.dirty, row * sizeof(*term.dirty));
	memset(term.dirty, 0, row * sizeof(*term.dirty));
	softbot = -1;
	term.used = xrealloc(term.used, row * sizeof(int));
	term.altused = xrealloc(term.altused, row * sizeof(int));
	term.tailok = xrealloc(term.tailok, row);
	term.alttailok = xrealloc(term.alttailok, row);
	for (i = 0; i < row; i++) {
		term.used[i] = term.altused[i] = col;
		term.tailok[i] = term.alttailok[i] = 0;
	}
	term.tabs = xrealloc(term.tabs, col * sizeof(*term.tabs));
	if (col > term.col) {
		memset(term.tabs + term.col, 0, sizeof(*term.tabs) * (col - term.col));
		/* on from the last stop there is */
		for (x = MAX(term.col - 1, 0); x > 0 && !term.tabs[x]; x--)
			;
		for (x += tabspaces; x < col; x += tabspaces)
			term.tabs[x] = 1;
	}
	/* update terminal size */
	term.col = col;
	term.row = row;
	/* reset scrolling region */
	tsetscroll(0, row-1);
	/* make use of the LIMIT in tmoveto (it drops a waiting wrap) */
	pending = !alt && (term.c.state & CURSOR_WRAPNEXT);
	tmoveto(term.c.x, term.c.y);
	if (pending)
		term.c.state |= CURSOR_WRAPNEXT;
	pend.n = 0;
	tfulldirt();
}

void
resettitle(void)
{
	xsettitle(NULL);
}

/* Whether a row has a picture: in its cells, or under them. */
static int
rowimage(Line l, Line under)
{
	int x;

	for (x = 0; x < term.col; x++) {
		if ((l[x].mode | under[x].mode) & ATTR_IMAGE)
			return 1;
	}
	return 0;
}

/* Whether a row of the laid picture has another one beside it. */
static int
laidbeside(Line l, Line under)
{
	int x;

	for (x = 0; x < term.col; x++) {
		if (x == laid.x)
			x += laid.cols;
		if (x < term.col && ((l[x].mode | under[x].mode) & ATTR_IMAGE))
			return 1;
	}
	return 0;
}

/* Whether nothing is to be seen over the picture put under the text last. */
static int
tlaybare(void)
{
	int x, y, x1 = last.x + last.cols;
	Line l;

	if (term.scr || !last.valid || last.gen != undergen ||
	    last.row != term.row || last.col != term.col ||
	    x1 > term.col || last.y + last.rows > term.row || xoverlaid())
		return 0;
	if (!xmodeset(MODE_HIDE) && BETWEEN(term.c.y, last.y, last.y + last.rows - 1) &&
	    BETWEEN(term.c.x, last.x - 1, x1))
		return 0;
	for (y = last.y; y < last.y + last.rows; y++) {
		if (selectedrow(y))
			return 0;
		l = TLINE(y);
		for (x = last.x; x < x1; x++) {
			if (l[x].u != ' ' || l[x].mode)
				return 0;
		}
	}
	return 1;
}

/* Decide who shows the picture in the frame about to be drawn. */
static void
tlay(void)
{
	int on, y;

	on = term.underany && tlaybare() &&
		xlayer(last.image_id, last.placement_id, last.x, last.y,
				last.cols, last.rows, laid.fresh || !laid.on ||
				laid.image_id != last.image_id);
	laid.fresh = 0;
	if (!on && !laid.on)
		return;
	if (on && laid.on && laid.image_id == last.image_id &&
	    laid.placement_id == last.placement_id && laid.x == last.x && laid.y == last.y &&
	    laid.cols == last.cols && laid.rows == last.rows)
		return;
	if (!on)
		xlayer(0, 0, 0, 0, 0, 0, 0);
	/* the rows it was in are drawn with their picture again, the rows it
	 * is in now without */
	for (y = laid.y; laid.on && y < MIN(laid.y + laid.rows, term.row); y++)
		term.dirty[y] |= 1;
	laid.on = on;
	laid.image_id = on ? last.image_id : 0;
	laid.placement_id = last.placement_id;
	laid.x = last.x;
	laid.y = last.y;
	laid.cols = last.cols;
	laid.rows = last.rows;
	for (y = laid.y; on && y < laid.y + laid.rows; y++)
		term.dirty[y] |= 1;
}

/* cell x of a row looks as it is shown */
#define SHOWNSAME(l, sh, x) ((l)[x].u == (sh)[x].u && \
		(l)[x].mode == (sh)[x].mode && (l)[x].fg == (sh)[x].fg && \
		(l)[x].bg == (sh)[x].bg && (l)[x].decor == (sh)[x].decor)
/* ... and is a space of nothing but its background, as it was */
#define SHOWNBLANK(l, sh, x) (SHOWNSAME(l, sh, x) && (l)[x].u == ' ' && \
		!(l)[x].mode)

/* Whether a row has text that goes right to left. */
static int
rowrtl(Line l)
{
	int x;

	for (x = 0; x < term.col; x++)
		if (isrtl(tfirst(l[x].u)))
			return 1;
	return 0;
}

/*
 * Whether a program with a screen of its own gave cell x of row y a background
 * that is not the terminal's: the room beside it is painted in it too, or a
 * frame of another colour is seen around the program (xborder).
 */
int
tbacked(int x, int y, Glyph *g)
{
	if (!IS_SET(MODE_ALTSCREEN))
		return 0;
	*g = TLINE(y)[x];
	return (g->mode & ATTR_REVERSE ? g->fg : g->bg) != defaultbg &&
		!(g->mode & ATTR_IMAGE);
}

/* The first and the last row were drawn with the room above and below them in
 * the colours of their cells: only if all cells have one, as a status bar or
 * what a program filled, not for a word that stands out in its row. */
static char edged[2];
static uint32_t edgedbg[2]; /* 1 + the colour, if it is one for all of them */

int
tedgerow(int y)
{
	return y == 0 ? edged[0] : y == term.row - 1 && edged[1];
}

/* If that is not so any more, or the row they were drawn for has moved (as
 * rows top to bot did), all of the row is drawn again. */
static void
tedges(int top, int bot)
{
	Glyph g;
	uint32_t bg, one;
	int i, x, y, moved, same;

	for (i = 0; i < 2; i++) {
		y = i ? term.row - 1 : 0;
		moved = BETWEEN(y, top, bot);
		if (!term.dirty[y] && !moved)
			continue;
		for (x = 0, one = 0, same = 1; x < term.col && tbacked(x, y, &g); x++) {
			bg = g.mode & ATTR_REVERSE ? g.fg : g.bg;
			one = x ? one : bg;
			/* (bold or dim makes another one of the text's) */
			same &= bg == one && !(g.mode & ATTR_REVERSE);
		}
		if (edged[i] != (x == term.col) || (moved && edged[i] &&
		    (!same || one + 1 != edgedbg[i]))) {
			term.shownok[y] = 0;
			term.dirty[y] |= 1;
		}
		edged[i] = x == term.col;
		edgedbg[i] = edged[i] && same ? one + 1 : 0;
	}
}

void
drawregion(int x1, int y1, int x2, int y2)
{
	int *from = drawfrom, *to = drawto;
	int y, x, ext, a, b;
	Line l, sh;

	if (drawcap < term.row) {
		drawcap = term.row;
		from = drawfrom = xrealloc(from, drawcap * sizeof(*from));
		to = drawto = xrealloc(to, drawcap * sizeof(*to));
	}
	xstartimagedraw(term.dirty, term.row);
	tedges(0, -1);

	/*
	 * A row that only may have changed is not drawn when its cells are
	 * the ones it shows, unless more than the cells decides what it
	 * looks like: a picture or a selection, now or when it was drawn.
	 */
	for (y = y1; y < y2; y++) {
		if (!term.dirty[y])
			continue;
		l = TLINE(y);
		if (laid.on && BETWEEN(y, laid.y, laid.y + laid.rows - 1))
			ext = laidbeside(l, tunderline(y)) ? 1 : 2; /* (nothing selected) */
		else
			ext = selectedrow(y) || rowimage(l, tunderline(y));
		from[y] = x1;
		to[y] = x2;
		if (term.dirty[y] == 1 && term.shownok[y] && ext != 1 &&
		    ext == term.shownext[y]) {
			sh = term.shown[y];
			for (x = 0; x < term.col && SHOWNSAME(l, sh, x); x++)
				;
			if (x == term.col) {
				term.dirty[y] = 0, softbot = -1;
				continue;
			}
			/* text that goes right to left is shown in other
			 * columns than its own (bidi.h): so is what changed */
			if (ext || rowrtl(l) || rowrtl(sh))
				goto whole;
			/*
			 * Only the cells from the first that changed to the last
			 * are drawn, with as much on each side as reaches a
			 * blank cell after another blank one: nothing drawn
			 * beyond them reaches in, a glyph that goes a cell past
			 * its own is drawn whole, words are shaped whole.
			 */
			a = x;
			for (b = term.col - 1; SHOWNSAME(l, sh, b); b--)
				;
			while (a > 0 && !(SHOWNBLANK(l, sh, a) &&
			       SHOWNBLANK(l, sh, a - 1)))
				a--;
			while (b < term.col - 1 && !(SHOWNBLANK(l, sh, b) &&
			       SHOWNBLANK(l, sh, b + 1)))
				b++;
			from[y] = MAX(x1, a);
			to[y] = MIN(x2, b + 1);
		}
whole:
		memcpy(term.shown[y], l, term.col * sizeof(Glyph));
		term.shownok[y] = 1;
		term.shownext[y] = ext;
	}

	/* in passes: the pictures under the text go to X in one piece */
	for (y = y1; y < y2; y++) {
		if (term.dirty[y])
			xdrawline_back(TLINE(y), from[y], y, to[y]);
	}
	xflushunder();
	drawnrows.y1 = y2;
	drawnrows.y2 = -1;
	for (y = y1; y < y2; y++) {
		if (!term.dirty[y])
			continue;

		drawnrows.y1 = MIN(drawnrows.y1, y);
		drawnrows.y2 = y;
		term.dirty[y] = 0;
		softbot = -1;
		xdrawline_front(TLINE(y), from[y], y, to[y]);
	}

	xfinishimagedraw();
}

/*
 * What the rows show moves with their pixels (xscroll): rows top to bot up
 * n (down for n < 0). The rows moved out of show nothing known. A row
 * whose flags say it is to be drawn stays so where it goes.
 */
static void
tshownmove(int top, int bot, int n)
{
	int h = bot - top + 1, k = abs(n), i, from;
	Line *rows = xmalloc(h * sizeof(Line));
	char *ok = xmalloc(2 * h), *ext = ok + h;

	for (i = 0; i < h; i++) {
		/* row top+i gets what row top+i+n showed; the k left over go
		 * where nothing known is shown */
		from = i + n;
		if (from >= 0 && from < h) {
			rows[i] = term.shown[top + from];
			ok[i] = term.shownok[top + from];
			ext[i] = term.shownext[top + from];
		} else {
			rows[i] = term.shown[top + (n > 0 ? i - (h - k) : i + (h - k))];
			ok[i] = 0;
			ext[i] = 0;
		}
	}
	for (i = 0; i < h; i++) {
		term.shown[top + i] = rows[i];
		term.shownok[top + i] = ok[i];
		term.shownext[top + i] = ext[i];
		if (!ok[i])
			term.dirty[top + i] |= 1;
	}
	free(rows);
	free(ok);
}

/*
 * For a picture of the window made anew that is to look as the last one
 * did: rows[y] says whether row y is not to. 0 when more than the cells of
 * the rows decides that, and any of it may be different.
 */
int
tchangedrows(uchar *rows)
{
	int y, x;
	Line l;

	if (term.scr || pend.n || laid.on || sel.ob.x != -1 ||
	    gr_image_count() || xoverlaid())
		return 0;
	for (y = 0; y < term.row; y++) {
		rows[y] = term.dirty[y] != 0;
		if (term.dirty[y] != 1 || !term.shownok[y] || term.shownext[y])
			continue;
		l = TLINE(y);
		for (x = 0; x < term.col && SHOWNSAME(l, term.shown[y], x); x++)
			;
		rows[y] = x < term.col;
	}
	/* the cursor where it was and where it is */
	rows[MIN(term.ocy, term.row-1)] = rows[term.c.y] = 1;
	return 1;
}

void
draw(void)
{
	int cx = term.c.x, ocx = term.ocx, ocy = term.ocy, i, n, gone, moved;
	int x1, x2, trail = 0;
	Line l;

	if (!xstartdraw())
		return;

	/* adjust cursor position */
	LIMIT(term.ocx, 0, term.col-1);
	LIMIT(term.ocy, 0, term.row-1);
	if (term.ocx > 0 && (term.line[term.ocy][term.ocx].mode & ATTR_WDUMMY))
		term.ocx--;
	if (cx > 0 && (term.line[term.c.y][cx].mode & ATTR_WDUMMY))
		cx--;

	if (term.curdrawn && (term.scr || pend.n)) {
		/* the cursor stays drawn in a row that moves or that
		 * xdrawcursor will not come to: that row is drawn again */
		term.shownok[term.ocy] = 0;
		term.dirty[term.ocy] |= 1;
		term.curdrawn = 0;
	}
	/*
	 * What the cursor was drawn over may be part of a glyph wider than a
	 * cell (a ligature): then it is drawn again with the cells around it,
	 * as one that changed. The cell on its own (xdrawcursor) would leave
	 * a piece of another glyph there.
	 */
	gone = !term.curdrawn;
	if (term.curdrawn && rowrtl(term.line[term.ocy])) {
		/* it was over a glyph of another column: all of the row */
		term.shownok[term.ocy] = 0;
		term.dirty[term.ocy] |= 1;
		gone = 1;
	} else if (term.curdrawn && term.shownok[term.ocy] && !term.shownext[term.ocy]) {
		l = term.line[term.ocy];
		if ((term.ocx > 0 && l[term.ocx-1].u != ' ') ||
		    (term.ocx < term.col-1 && l[term.ocx+1].u != ' ')) {
			term.shown[term.ocy][term.ocx].u = ~(Rune)0;
			term.dirty[term.ocy] |= 1;
			gone = 1;
		}
	} else if (term.curdrawn && term.dirty[term.ocy]) {
		/* (all of the row is drawn) */
		gone = !term.shownok[term.ocy] || term.shownext[term.ocy] == 1;
	}
	moved = pend.n != 0;
	/* what the cursor's trail was drawn over (it moves with the rows) */
	for (i = 0; i < term.row; i++) {
		if (!xtrailcells(i, &x1, &x2))
			continue;
		trail = 1;
		for (; x1 <= MIN(x2, term.col - 1); x1++)
			term.shown[i][x1].u = ~(Rune)0;
		term.dirty[i] |= 1;
	}
	if (pend.n && termpartly) {
		/* some of these rows have no pixels that could be moved */
		tdirtrows(pend.top, pend.bot);
		pend.n = 0;
	}
	if (pend.n) {
		tshownmove(pend.top, pend.bot, pend.n);
		xscroll(pend.top, pend.bot, pend.n);
		tedges(pend.top, pend.bot);
		for (i = pend.top; i <= pend.bot; i++) {
			/* (not moved: see xscroll) */
			if (BETWEEN(i + pend.n, pend.top, pend.bot) &&
			    xrowh(i) != xrowh(i + pend.n)) {
				term.shownok[i] = 0;
				term.dirty[i] |= 1;
			}
		}
		pend.n = 0;
		if (trail)
			tdirtrows(0, term.row - 1);
	}
	pend.over = 0;
	/* what the scroll bar was drawn over, if there is no room beside it */
	if ((n = xbarcells(moved))) {
		for (i = 0; i < term.row; i++) {
			term.shown[i][MAX(term.col - n, 0)].u = ~(Rune)0;
			term.dirty[i] |= 1;
		}
	}
	tlay();
	if (term.scr) {
		/*
		 * a scrolled view: screen rows are drawn lower than their
		 * number, so one that changed redraws it all; the cursor is
		 * off (xdrawcursor with its old place as the new one only
		 * takes the old one away, and that row is being redrawn)
		 */
		for (i = 0; i < term.row && !term.dirty[i]; i++)
			;
		if (i < term.row)
			tsoftdirt(0, term.row-1);
		drawregion(0, 0, term.col, term.row);
		xdrawtrail(-1, -1);
		xdrawtoast();
		xdrawbar(drawnrows.y1, drawnrows.y2, moved);
		xfinishdraw();
		return;
	}
	drawregion(0, 0, term.col, term.row);
	xdrawtrail(cx, term.c.y);
	xdrawcursor(cx, term.c.y, term.line[term.c.y][cx],
			gone ? -1 : term.ocx, term.ocy,
			term.line[term.ocy][term.ocx]);
	term.ocx = cx;
	term.ocy = term.c.y;
	term.curdrawn = 1;
	xdrawtoast();
	xdrawbar(drawnrows.y1, drawnrows.y2, moved);
	xfinishdraw();
	if (ocx != term.ocx || ocy != term.ocy)
		xximspot(term.ocx, term.ocy);
}

void
redraw(void)
{
	tfulldirt();
	draw();
}

/*
 * The kitty keyboard protocol, as programs set it: CSI ? u asks for the
 * flags, CSI > f u pushes them, CSI < n u pops n, CSI = f ; m u sets them
 * (m 1: these, 2: these too, 3: not these). Each screen has its own.
 */
static void
tkbdproto(int how, int a, int b)
{
	int s = IS_SET(MODE_ALTSCREEN) ? 1 : 0, n = term.kbdn[s];
	char buf[32];

	switch (how) {
	case '?':
		snprintf(buf, sizeof(buf), "\033[?%du", term.kbd[s]);
		ttywrite(buf, strlen(buf), 0);
		break;
	case '>':
		town(OWN_KBD + s);
		if (n == LEN(term.kbdstack[s])) {
			memmove(term.kbdstack[s], term.kbdstack[s] + 1,
			        (n - 1) * sizeof(int));
			n--;
		}
		term.kbdstack[s][n++] = term.kbd[s];
		term.kbd[s] = a & 31;
		break;
	case '<':
		for (DEFAULT(a, 1); a > 0 && n > 0; a--)
			term.kbd[s] = term.kbdstack[s][--n];
		if (n == 0)	/* all that was pushed is popped: off */
			term.kbd[s] = 0;
		break;
	case '=':
		DEFAULT(b, 1);
		if (a)
			town(OWN_KBD + s);
		if (b == 1)
			term.kbd[s] = a & 31;
		else if (b == 2)
			term.kbd[s] |= a & 31;
		else if (b == 3)
			term.kbd[s] &= ~a;
		break;
	}
	term.kbdn[s] = n;
}

/* The flags of the screen shown: 0 when no program asked for the protocol. */
int
tkbdflags(void)
{
	int s = IS_SET(MODE_ALTSCREEN) ? 1 : 0;

	if (term.kbd[s])
		tleftmodes();
	return term.kbd[s];
}

/* ---- links: OSC 8 addresses by number, and addresses in the text ---- */

static char *linkurl[65536];
static ushort lastlink, nextlink;

/* The number of an address (cells keep it): a new one unless it was the
 * last; after 65535 of them the oldest numbers are taken again. */
static ushort
tlinkid(const char *uri)
{
	if (!*uri)
		return 0;
	if (lastlink && !strcmp(linkurl[lastlink], uri))
		return lastlink;
	if (++nextlink == 0)
		nextlink = 1;
	free(linkurl[nextlink]);
	linkurl[nextlink] = xstrdup(uri);
	return lastlink = nextlink;
}

static int
urlchar(Rune r)
{
	return r > ' ' && r != 0x7f && !(r < 128 && strchr("<>\"`{}|\\^", r));
}

static int
hasprefix(const Rune *r, int n, const char *p)
{
	int i;

	for (i = 0; p[i]; i++)
		if (i >= n || r[i] != (uchar)p[i])
			return 0;
	return 1;
}

void
tdirtrows(int top, int bot)
{
	LIMIT(top, 0, term.row-1);
	LIMIT(bot, 0, term.row-1);
	tsetdirt(top, bot);
}

/* What says of the cell at x, y and the one right of it, in an unscrolled view. */
int
tcellgoeson(int x, int y, int (*says)(const Glyph *, const Glyph *))
{
	return x + 1 < term.col && says(&term.line[y][x], &term.line[y][x+1]);
}

/*
 * The link at a cell of the screen as shown: the address (to free), and
 * the first and last cell of it (it may go on over wrapped rows). NULL
 * when there is none: no OSC 8 link, nor an address written there.
 */
char *
tlinkat(int col, int row, int *x1, int *y1, int *x2, int *y2)
{
	static const char *schemes[] = { "https://", "http://", "ftp://",
		"file://", "mailto:", "www." };
	Rune *r;
	Glyph *g;
	char *url = NULL, *o;
	int r0 = row, r1 = row, n, k, a, b, p, e, i, open;
	ushort id;

	if (col < 0 || row < 0 || col >= term.col || row >= term.row)
		return NULL;
	while (r0 > 0 && row - r0 < 8 && (TLINE(r0-1)[term.col-1].mode & ATTR_WRAP))
		r0--;
	while (r1 < term.row-1 && r1 - row < 8 && (TLINE(r1)[term.col-1].mode & ATTR_WRAP))
		r1++;
	n = (r1 - r0 + 1) * term.col;
	k = (row - r0) * term.col + col;
	r = xmalloc(n * sizeof(*r));
	g = xmalloc(n * sizeof(*g));
	for (i = 0; i < n; i++) {
		g[i] = TLINE(r0 + i / term.col)[i % term.col];
		/* the second half of a wide letter goes with it */
		r[i] = g[i].mode & ATTR_WDUMMY ? 'x' : g[i].mode & ATTR_IMAGE ? ' ' : tfirst(g[i].u);
	}
	if ((id = g[k].link) && linkurl[id]) {
		for (a = k; a > 0 && g[a-1].link == id; a--)
			;
		for (b = k + 1; b < n && g[b].link == id; b++)
			;
		url = xstrdup(linkurl[id]);
	} else if (urlchar(r[k])) {
		for (a = k; a > 0 && urlchar(r[a-1]); a--)
			;
		for (b = k + 1; b < n && urlchar(r[b]); b++)
			;
		/* the first address in the word that starts at or before the cell */
		for (p = a; p <= k; p++) {
			for (i = 0; i < LEN(schemes); i++)
				if (hasprefix(r + p, b - p, schemes[i]))
					break;
			if (i < LEN(schemes))
				break;
		}
		if (p > k)
			goto none;
		/* not the stops after it, nor a bracket it did not open */
		for (e = b; e > p; e--) {
			if (!strchr(".,;:!?'\")]}>", r[e-1] < 128 ? r[e-1] : 'a') ||
			    r[e-1] >= 128)
				break;
			if (r[e-1] == ')') {
				for (open = 0, i = p; i < e - 1; i++)
					open += (r[i] == '(') - (r[i] == ')');
				if (open > 0)
					break;
			}
		}
		if (k >= e || e - p < 8)
			goto none;
		a = p, b = e;
		url = o = xmalloc(8 + 4 * (b - a) + 1);
		if (hasprefix(r + a, b - a, "www."))
			o += sprintf(o, "https://");
		for (i = a; i < b; i++)
			if (!(g[i].mode & ATTR_WDUMMY))
				o += utf8encode(r[i], o);
		*o = '\0';
	} else {
		goto none;
	}
	*x1 = a % term.col, *y1 = r0 + a / term.col;
	*x2 = (b - 1) % term.col, *y2 = r0 + (b - 1) / term.col;
none:
	free(r);
	free(g);
	return url;
}

Glyph
getglyphat(int col, int row)
{
	return TLINE(row)[col];
}

/* ---- the terminal goes on in another program (hot.h) ---- */

#ifndef __ANDROID__
static const HotField hotglyph[] = {
	HF(Glyph, u), HF(Glyph, mode), HF(Glyph, link), HF(Glyph, fg),
	HF(Glyph, bg), HF(Glyph, decor),
};
static const HotField hotjoin[] = {
	HF(Join, before), HF(Join, last),
};
static const HotField hotcursor[] = {
	HF(TCursor, attr), HF(TCursor, x), HF(TCursor, y), HF(TCursor, state),
};
static const HotField hotterm[] = {
	HF(Term, row), HF(Term, col), HF(Term, pixw), HF(Term, pixh),
	HF(Term, underany), HF(Term, altunderany), HF(Term, c), HF(Term, top),
	HF(Term, bot), HF(Term, mode), HF(Term, esc), HF(Term, trantbl),
	HF(Term, charset), HF(Term, icharset), HF(Term, lastc), HF(Term, scr),
	HF(Term, sync), HF(Term, syncend), HF(Term, synct), HF(Term, kbd),
	HF(Term, kbdstack), HF(Term, kbdn), HF(Term, owner), HF(Term, by),
	HF(Term, markpg), HF(Term, shell),
};
static const HotField hotcsi[] = {
	HF(CSIEscape, buf), HF(CSIEscape, len), HF(CSIEscape, priv),
	HF(CSIEscape, kpriv), HF(CSIEscape, arg), HF(CSIEscape, sub),
	HF(CSIEscape, narg), HF(CSIEscape, mode),
};
static const HotField hotblock[] = {
	HF(HBlock, n), HF(HBlock, used), HF(HBlock, cap), HF(HBlock, id),
	HF(HBlock, solid),
};
typedef struct {
	int fd, nb, io, pid;
} HotTty;
static const HotField hottty[] = {
	HF(HotTty, fd), HF(HotTty, nb), HF(HotTty, io), HF(HotTty, pid),
};
typedef struct {
	int rows, size, i, n, slots;
	unsigned packed;
} HotHist;
static const HotField hothist[] = {
	HF(HotHist, rows), HF(HotHist, size), HF(HotHist, i), HF(HotHist, n),
	HF(HotHist, slots), HF(HotHist, packed),
};

/* The program's output is read no further: what was read is handled. */
int
ttyhold(void)
{
#ifdef TTYPUMP
	int left;

	if (pump.used) {
		atomic_store(&pump.stop, 1);
		while ((left = pumpread(readbuf)) < 0) {
			if (atomic_exchange(&pump.full, 0))
				pumptell(pump.roomfd);
			nanosleep(&(struct timespec){ 0, 100000 }, NULL);
		}
		readlen = left;
	}
	atomic_store(&pump.stop, 0);
#endif
	return cmdfd;
}

static void
tsaverows(const char *name, Line *l)
{
	int y;

	hotbegin(name, sizeof(Glyph), (size_t)term.row * term.col, hotglyph,
			LEN(hotglyph));
	for (y = 0; y < term.row; y++)
		hotmore(l[y], term.col * sizeof(Glyph));
}

void
tsave(void)
{
	HotTty t = { cmdfd, cmdnb, iofd, pid };
	HotHist h = { HROWS, histsize };
	HBlock *b;
	unsigned i, len;

	/* the rows that are not wrapped to this width yet; not cleared ones */
	twall();
	trest();
	hotput("tty", &t, sizeof(t), 1, hottty, LEN(hottty));
	hotkeep(cmdfd);
	if (iofd > 2)
		hotkeep(iofd);
	hotput("unread", readbuf, 1, readlen, NULL, 0);
	hotput("unsent", ttyq.s + ttyq.off, 1, ttyq.len, NULL, 0);

	hotput("term", &term, sizeof(term), 1, hotterm, LEN(hotterm));
	hotput("savedcur", savedcur, sizeof(TCursor), LEN(savedcur), hotcursor,
			LEN(hotcursor));
	hotput("tabs", term.tabs, sizeof(int), term.col, NULL, 0);
	hotput("csi", &csiescseq, sizeof(csiescseq), 1, hotcsi, LEN(hotcsi));
	hotput("strtype", &strescseq.type, 1, 1, NULL, 0);
	hotput("str", strescseq.buf, 1, strescseq.len, NULL, 0);
	tsaverows("line", term.line);
	tsaverows("alt", term.alt);
	if (term.underany)
		tsaverows("under", term.under);
	if (term.altunderany)
		tsaverows("altunder", term.altunder);

	hotput("lastlink", &lastlink, sizeof(lastlink), 1, NULL, 0);
	hotput("nextlink", &nextlink, sizeof(nextlink), 1, NULL, 0);
	for (i = len = 0; i < LEN(linkurl); i++)
		len += linkurl[i] ? 3 + strlen(linkurl[i]) : 0;
	hotbegin("links", 1, len, NULL, 0);
	for (i = 0; i < LEN(linkurl); i++) {
		if (!linkurl[i])
			continue;
		hotmore((uchar []){ i & 255, i >> 8 }, 2);
		hotmore(linkurl[i], strlen(linkurl[i]) + 1);
	}

	hotput("joined", joins.j, sizeof(Join), joins.n, hotjoin, LEN(hotjoin));

	/* the scrollback, packed as it is */
	if (term.hist && term.histn > 0) {
		h.i = term.histi;
		h.n = term.histn;
		h.slots = HBLOCKS;
		h.packed = packed;
	}
	hotput("hist", &h, sizeof(h), 1, hothist, LEN(hothist));
	for (i = 0; (int)i < h.slots; i++) {
		b = &term.hist[i];
		hotput("block", b, sizeof(*b), 1, hotblock, LEN(hotblock));
		hotput("rows", b->d, 1, b->d ? b->used : 0, NULL, 0);
		hotput("rowsat", b->at, sizeof(*b->at), b->at ? b->n : 0, NULL, 0);
	}
}

static void
tloadrows(const char *name, Line *l)
{
	HotPiece h;
	int y;

	if (!hotfind(name, &h))
		return;
	for (y = 0; y < term.row; y++)
		hotcopy(&h, (size_t)y * term.col, l[y], sizeof(Glyph), term.col,
				hotglyph, LEN(hotglyph));
}

/* What tsave wrote: 1. In place of tnew. */
int
tload(void)
{
	Term was = {0};
	HotTty t = { -1, 0, 1, 0 };
	HotHist h = {0};
	HotPiece p;
	HBlock *b;
	size_t n;
	const char *s, *e;
	int i, now;

	if (!hotget("tty", &t, sizeof(t), 1, hottty, LEN(hottty)) ||
	    !hotget("term", &was, sizeof(was), 1, hotterm, LEN(hotterm)) ||
	    was.row < 1 || was.col < 1)
		return 0;
	cmdfd = t.fd;
	cmdnb = t.nb;
	iofd = t.io;
	pid = t.pid;
	readlen = hotget("unread", readbuf, 1, sizeof(readbuf), NULL, 0);
	if (hotfind("unsent", &p) && p.n) {
		ttyq.s = xmalloc(p.n);
		ttyq.off = 0;
		ttyq.len = ttyq.cap = hotcopy(&p, 0, ttyq.s, 1, p.n, NULL, 0);
	}

	tnew(was.col, was.row);
	hotget("term", &term, sizeof(term), 1, hotterm, LEN(hotterm));
	hotget("savedcur", savedcur, sizeof(TCursor), LEN(savedcur), hotcursor,
			LEN(hotcursor));
	hotget("tabs", term.tabs, sizeof(int), term.col, NULL, 0);
	hotget("csi", &csiescseq, sizeof(csiescseq), 1, hotcsi, LEN(hotcsi));
	if (hotget("strtype", &strescseq.type, 1, 1, NULL, 0) &&
	    hotfind("str", &p)) {
		strescseq.siz = MAX(p.n + 1, STR_BUF_SIZ);
		strescseq.buf = xrealloc(strescseq.buf, strescseq.siz);
		strescseq.len = hotcopy(&p, 0, strescseq.buf, 1, p.n, NULL, 0);
	}
	tloadrows("line", term.line);
	tloadrows("alt", term.alt);
	for (i = 0; i < term.row; i++) {
		term.used[i] = term.altused[i] = term.col;
		term.tailok[i] = term.alttailok[i] = 0;
	}
	if (term.underany)
		tloadrows("under", term.under);
	if (term.altunderany)
		tloadrows("altunder", term.altunder);

	hotget("lastlink", &lastlink, sizeof(lastlink), 1, NULL, 0);
	hotget("nextlink", &nextlink, sizeof(nextlink), 1, NULL, 0);
	if (hotfind("links", &p)) {
		for (s = (const char *)p.d, e = s + p.n; s + 3 <= e; s += strlen(s) + 1) {
			i = (uchar)s[0] | (uchar)s[1] << 8;
			free(linkurl[i]);
			linkurl[i] = xstrdup(s += 2);
		}
	}

	if (hotfind("joined", &p) && p.n && p.n < JOINEDMAX) {
		joinroom(p.n);
		n = hotcopy(&p, 0, joins.j, sizeof(Join), p.n, hotjoin, LEN(hotjoin));
		for (joins.n = 0; joins.n < n; joins.n++) {
			Join *j = &joins.j[joins.n];

			/* (each goes on from an earlier one) */
			if (j->before >= JOINED + joins.n)
				j->before = 0xfffd;
			joins.at[joinslot(j->before, j->last)] = joins.n + 1;
		}
	}

	term.histi = -1;
	term.histn = 0;
	if (hotget("hist", &h, sizeof(h), 1, hothist, LEN(hothist)) && h.slots &&
	    h.rows == HROWS) {
		/* a ring as long as it was, and then as the settings are now */
		now = histsize;
		histsize = h.size;
		free(term.hist);
		term.hist = xcalloc(HBLOCKS, sizeof(HBlock));
		for (i = 0; i < h.slots && i < HBLOCKS; i++) {
			b = &term.hist[i];
			hotget("block", b, sizeof(*b), 1, hotblock, LEN(hotblock));
			n = hotfind("rows", &p) ? p.n : 0;
			if (n) {
				b->d = xcalloc(1, n + HPAST);
				hotcopy(&p, 0, b->d, 1, n, NULL, 0);
			}
			if (hotfind("rowsat", &p) && p.n) {
				b->at = xcalloc(HROWS, sizeof(*b->at));
				hotcopy(&p, 0, b->at, sizeof(*b->at), HROWS, NULL, 0);
				b->cap = n + HPAST;
			}
		}
		packed = h.packed;
		term.histi = h.i;
		term.histn = h.n;
		thistsize(now);
	}
	LIMIT(term.scr, 0, term.histn);
	term.histgen++;
	tfulldirt();
	return 1;
}

/* The screen has this size already. */
int
tsized(int col, int row)
{
	return term.col == col && term.row == row;
}

#ifdef WAYLAND
void
term_server_shutdown(void)
{
	int i, b;

	if (tty_open) {
		if (cmdfd > 2)
			close(cmdfd);
		tty_open = 0;
	}
#ifdef __linux__
	if (tty_ep >= 0) {
		close(tty_ep);
		tty_ep = -1;
	}
#endif
	if (iofd > 2)
		close(iofd);
	iofd = 1;
	if (term.line) {
		for (i = 0; i < term.row; i++)
			free(term.line[i]);
		free(term.line);
		term.line = NULL;
	}
	if (term.alt) {
		for (i = 0; i < term.row; i++)
			free(term.alt[i]);
		free(term.alt);
		term.alt = NULL;
	}
	if (term.shown) {
		for (i = 0; i < term.row; i++)
			free(term.shown[i]);
		free(term.shown);
		term.shown = NULL;
	}
	free(term.under);
	free(term.altunder);
	free(term.underrows);
	free(term.dirty);
	free(term.shownok);
	free(term.shownext);
	free(term.used);
	free(term.altused);
	free(term.tailok);
	free(term.alttailok);
	free(term.tabs);
	term.under = term.altunder = NULL;
	term.underrows = NULL;
	term.dirty = NULL;
	term.shownok = term.shownext = NULL;
	term.used = term.altused = NULL;
	term.tailok = term.alttailok = NULL;
	term.tabs = NULL;
	if (term.hist) {
		b = HBLOCKS;
		for (i = 0; i < b; i++)
			hfree(&term.hist[i]);
		free(term.hist);
		term.hist = NULL;
	}
	hfree(&hspare);
	partsfree();
	sdocfree();
	free(noimages);
	noimages = NULL;
	free(joins.j);
	free(joins.at);
	joins.j = NULL;
	joins.at = NULL;
	joins.n = joins.cap = joins.slots = 0;
	free(strescseq.buf);
	strescseq.buf = NULL;
	strescseq.siz = strescseq.len = 0;
	free(ttyq.s);
	memset(&ttyq, 0, sizeof(ttyq));
	free(drawfrom);
	free(drawto);
	drawfrom = drawto = NULL;
	drawcap = 0;
	free(findmaybuf);
	findmaybuf = NULL;
	findmaycap = 0;
	for (i = 0; i < (int)LEN(linkurl); i++) {
		free(linkurl[i]);
		linkurl[i] = NULL;
	}
}
#endif

/* The program inside is that of before: its tty, as ttynew gives it. */
int
ttyresume(void)
{
	siginfo_t si = {0};

	ttyregister(cmdfd);
	fcntl(cmdfd, F_SETFD, FD_CLOEXEC);
	signal(SIGCHLD, sigchld);
	/* (its end may have come while nobody listened) */
	if (waitid(P_PID, pid, &si, WEXITED | WNOHANG | WNOWAIT) == 0 &&
	    si.si_pid == pid)
		raise(SIGCHLD);
	return cmdfd;
}
#endif
