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

#include "term.h"
#include "win.h"
#include "graphics.h"
#include "keeper/gen/width.h"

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

/* rows of scrollback kept (their memory is taken as they fill) */
#ifndef HISTSIZE
#define HISTSIZE 10000
#endif
/* a synchronized update left open is drawn anyway after this many ms */
#define SYNC_TIMEOUT 200

/* macros */
/* row y of the view: scrollback above, the screen below */
#define TLINE(y)		((y) < term.scr ? hline(((y) + term.histi - \
				term.scr + 1 + HISTSIZE) % HISTSIZE) : \
				term.line[(y) - term.scr])
/*
 * row y counted from the screen's top: the scrollback is above it, at
 * -1 (the newest) down to HTOP. The selection is kept in these rows.
 */
#define HLINE(y)		((y) < 0 ? hline(((y) + term.histi + 1 + \
				HISTSIZE) % HISTSIZE) : term.line[(y)])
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
	int nbytes;    /* of d in use */
	int cap;       /* bytes there is room for */
	ushort mode0;  /* the flags of its first cell */
	uchar d[];
} PRow;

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
	PRow **hist;  /* rows scrolled off the top of the main screen: a ring */
	unsigned histgen; /* changes with every change to it */
	size_t histbytes; /* memory its rows take */
	int histi;    /* the newest row's slot */
	int histn;    /* rows kept */
	/*
	 * The rows of the main screen and its scrollback have numbers: gone is
	 * the first one's of the screen, gone - histn the oldest one's kept. A
	 * row in the scrollback keeps its number, and what it says does not
	 * change, as long as epoch is the same.
	 */
	uint32_t gone, epoch;
	int scr;      /* rows the view is scrolled back by */
	int sync;     /* synchronized output (mode 2026) is on */
	struct timespec synct; /* when it was turned on */
	/* the kitty keyboard protocol: the flags of each screen, and those
	 * pushed before them (the oldest go when there are too many) */
	int kbd[2], kbdstack[2][16], kbdn[2];
	/* who turned these on: the foreground process group at that time */
	pid_t owner[OWN_COUNT];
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
static void trenumber(void);
static void tpromptreset(void);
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
int rowlen(Line, int);
static int rowlenfrom(Line, int, int);

static void selnormalize(void);
static int tselected(int, int);
static void selscroll(int, int);
static void selsnap(int *, int *, int);

size_t utf8decode(const char *, Rune *, size_t);
static Rune utf8decodebyte(char, size_t *);
static char utf8encodebyte(Rune, size_t);
static size_t utf8validate(Rune *, size_t);

static char base64dec_getc(const char **);

static ssize_t xwrite(int, const char *, size_t);

/* Globals */
static Term term;
static Selection sel;
static CSIEscape csiescseq;
static STREscape strescseq;
static int iofd = 1;
static int cmdfd;
static int cmdnb; /* cmdfd does not block */
static int softtop, softbot = -1; /* rows tsoftdirt marked, still marked */
/* the scrollback's rows may take this many bytes together, the oldest go when
 * they take more: a row can be 30 bytes or 3000. 0: as many as they like */
size_t histbytesmax;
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

#if CLUSTERS
/* The strings of cells that hold several characters. */
static struct {
	char *text;             /* one after the other */
	uint32_t *at;           /* where each begins, and where the last ends */
	uint32_t *slot;         /* by hash: a string's number + 1; 0 none */
	uint32_t len, cap;      /* of text */
	uint32_t n, nslot;      /* strings; slots, a power of two */
} clusters;

static uint32_t
clusterhash(const char *s, int n)
{
	uint32_t h = 2166136261u;

	while (n-- > 0)
		h = (h ^ (uchar)*s++) * 16777619u;
	return h ^ h >> 15;
}

/* Room for one string of n bytes more, within CLUSTERBYTES; 0: no. */
static int
clusterroom(int n)
{
	uint32_t i, k, slots = clusters.nslot;

	if (!slots || 2 * (clusters.n + 1) > slots)
		slots = MAX(256, 2 * slots);
	if (clusters.len + n + (slots / 2 + 1 + slots) * sizeof(uint32_t) > CLUSTERBYTES)
		return 0;
	if (clusters.len + n > clusters.cap) {
		clusters.cap = MAX(2 * clusters.cap, 1024);
		clusters.text = xrealloc(clusters.text, clusters.cap);
	}
	if (slots != clusters.nslot) {
		clusters.at = xrealloc(clusters.at, (slots / 2 + 1) * sizeof(uint32_t));
		clusters.at[clusters.n] = clusters.len;
		free(clusters.slot);
		clusters.slot = xmalloc(slots * sizeof(uint32_t));
		memset(clusters.slot, 0, slots * sizeof(uint32_t));
		clusters.nslot = slots;
		for (k = 0; k < clusters.n; k++) {
			i = clusterhash(clusters.text + clusters.at[k], clusters.at[k+1] - clusters.at[k]);
			while (clusters.slot[i &= slots - 1])
				i++;
			clusters.slot[i] = k + 1;
		}
	}
	return 1;
}

/* What a cell that holds u holds with a mark after it: u still, if there is
 * no room for that. */
static Rune
clusterwith(Rune u, Rune mark)
{
	char s[CELLTEXT + UTF_SIZ];
	int n = celltext(u, s), i, runes, tries;
	uint32_t h, k;

	for (i = runes = 0; i < n; i++)
		runes += (s[i] & 0xc0) != 0x80;
	if (runes >= CLUSTERRUNES)
		return u;
	n += utf8encode(mark, s + n);
	h = clusterhash(s, n);
	/* (strings made to meet in one place do not make this slow) */
	for (tries = 0; clusters.nslot && tries < 64; tries++) {
		if (!(k = clusters.slot[(h + tries) & (clusters.nslot - 1)]))
			break;
		if (clusters.at[k] - clusters.at[k-1] == n && !memcmp(clusters.text + clusters.at[k-1], s, n))
			return CLUSTER + k - 1;
	}
	if (tries == 64 || !clusterroom(n))
		return u;
	memcpy(clusters.text + clusters.len, s, n);
	clusters.len += n;
	clusters.at[++clusters.n] = clusters.len;
	while (clusters.slot[h &= clusters.nslot - 1])
		h++;
	clusters.slot[h] = clusters.n;
	return CLUSTER + clusters.n - 1;
}

/* A mark joins the character the cursor is behind. */
static void
tjoin(Rune u)
{
	int x = term.c.x, y = term.c.y;
	Glyph *g;
	Rune with;

	if (!(widthbits(u) & 8) || (!(term.c.state & CURSOR_WRAPNEXT) && --x < 0))
		return;
	if (term.line[y][x].mode & ATTR_WDUMMY && x > 0)
		x--;
	g = &term.line[y][x];
	/* U+FE0F stays only where it made an emoji of two cells: so one can
	 * tell from the text alone how wide it is */
	if (g->mode & (ATTR_WDUMMY | ATTR_IMAGE) || g->u < ' ' ||
	    (u == 0xfe0f && !(g->mode & ATTR_WIDE)))
		return;
	if ((with = clusterwith(g->u, u)) != g->u) {
		g->u = with;
		term.dirty[y] |= 1;
		USED(y, x + 1);
	}
}
#endif

/* The text of a cell that holds u, at most CELLTEXT bytes, as UTF-8 without a
 * 0 at the end. Returns its length. */
int
celltext(Rune u, char *s)
{
#if CLUSTERS
	if (u >= CLUSTER && u - CLUSTER < clusters.n) {
		const uint32_t *at = &clusters.at[u - CLUSTER];

		memcpy(s, clusters.text + at[0], at[1] - at[0]);
		return at[1] - at[0];
	}
#endif
	return utf8encode(u, s);
}

/* The first character of a cell that holds u: the one with a width. */
Rune
cellbase(Rune u)
{
#if CLUSTERS
	if (u >= CLUSTER && u - CLUSTER < clusters.n)
		utf8decode(clusters.text + clusters.at[u - CLUSTER], &u, UTF_SIZ);
#endif
	return u;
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
	static const char base64_digits[256] = {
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

	if (HLINE(y)[i - 1].mode & ATTR_WRAP)
		return i;

	while (i > 0 && HLINE(y)[i - 1].u == ' ')
		--i;

	return i;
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
			sel.alt != IS_SET(MODE_ALTSCREEN))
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
		prevdelim = ISDELIM(prevgp->u);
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
			delim = ISDELIM(gp->u);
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
	char *str, *ptr;
	size_t bufsize, n;
	int y, lastx, linelen, wrapped;
	const Glyph *gp, *last;

	if (sel.ob.x == -1)
		return NULL;

	bufsize = (size_t)(term.col+1) * (sel.ne.y-sel.nb.y+1) * UTF_SIZ;
	ptr = str = xmalloc(bufsize);

	/* append every set & selected glyph to the selection */
	for (y = sel.nb.y; y <= sel.ne.y; y++) {
#if CLUSTERS
		/* a cell can have more bytes: room for this row, at worst */
		if (bufsize - (ptr - str) <= (size_t)(term.col+1) * CELLTEXT) {
			bufsize += bufsize / 2 + (size_t)(term.col+1) * CELLTEXT;
			n = ptr - str;
			str = xrealloc(str, bufsize);
			ptr = str + n;
		}
#endif
		if ((linelen = tlinelen(y)) == 0) {
			*ptr++ = '\n';
			continue;
		}

		if (sel.type == SEL_RECTANGULAR) {
			gp = &HLINE(y)[sel.nb.x];
			lastx = sel.ne.x;
		} else {
			gp = &HLINE(y)[sel.nb.y == y ? sel.nb.x : 0];
			lastx = (sel.ne.y == y) ? sel.ne.x : term.col-1;
		}
		last = &HLINE(y)[MIN(lastx, linelen-1)];
		/* the row below goes on with this one: one line, and the blanks
		 * at the end of the row are in the middle of it */
		wrapped = sel.type != SEL_RECTANGULAR && lastx == term.col-1 &&
		          HLINE(y)[term.col-1].mode & ATTR_WRAP;
		while (!wrapped && last >= gp && last->u == ' ')
			--last;

		for ( ; gp <= last; ++gp) {
			if (gp->mode & (ATTR_WDUMMY | ATTR_WPAD))
				continue;

			if (gp->mode & ATTR_IMAGE) {
				// TODO: Copy diacritics as well
				ptr += utf8encode(IMAGE_PLACEHOLDER_CHAR, ptr);
				continue;
			}

			ptr += celltext(gp->u, ptr);
		}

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
	exit(1);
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
	int stat;
	pid_t p;

	if ((p = waitpid(-1, &stat, WNOHANG)) < 0)
		die("waiting for pid %hd failed: %s\n", pid, strerror(errno));

	if (pid != p) {
		/* reinstall sigchld handler */
		signal(SIGCHLD, sigchld);
		return;
	}

	if (WIFEXITED(stat) && WEXITSTATUS(stat))
		die("child exited with status %d\n", WEXITSTATUS(stat));
	else if (WIFSIGNALED(stat))
		die("child terminated due to signal %d\n", WTERMSIG(stat));
	_exit(0);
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
	static int ep = -1;
	struct epoll_event e = { .events = EPOLLIN };

	if (ep < 0)
		ep = epoll_create1(EPOLL_CLOEXEC);
	if (ep >= 0)
		epoll_ctl(ep, EPOLL_CTL_ADD, fd, &e);
#else
	(void)fd;
#endif
}

int
ttynew(const char *line, char *cmd, const char *out, char **args)
{
	int m, s;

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
		return cmdfd;
	}

	/* seems to work fine on linux, openbsd and freebsd */
	if (openpty(&m, &s, NULL, NULL, NULL) < 0)
		die("openpty failed: %s\n", strerror(errno));

	switch (pid = fork()) {
	case -1:
		die("fork failed: %s\n", strerror(errno));
		break;
	case 0:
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
		/* reads of it return at once when nothing has come (ttyread) */
		if (fcntl(m, F_SETFL, fcntl(m, F_GETFL) | O_NONBLOCK) == 0)
			cmdnb = 1;
		ttyregister(m);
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
		for (;;) {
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

size_t
ttyread(void)
{
	static char buf[BUFSIZ];
	static int buflen = 0;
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
			buflen = ret;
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
		if (buflen >= LEN(buf))
			break;

		/* append read bytes to unprocessed bytes */
		ret = read(cmdfd, buf+buflen, LEN(buf)-buflen);

		if (ret < 0 && (errno == EAGAIN || errno == EINTR))
			break;
		if (ret <= 0 && turn > 0)
			break; /* the next call says what it is */
		if (ret == 0 || (ret < 0 && errno == EIO)) {
			/* nothing more will come (Linux says EIO when nobody
			 * has the other side open any more) */
			ttygone();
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
	    TIMEDIFF(now, since) <= PUMPMS &&
	    pumpstart(buf, buflen))
		buflen = 0;
	if (flood >= PUMPRATE || TIMEDIFF(now, since) > PUMPMS) {
		since = now;
		flood = reads = 0;
	}
#endif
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
		if (r < 0 && errno == EIO)
			return; /* nobody is left to read it */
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
		if (r < 0 && errno == EIO)
			break;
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

/* What a row of the scrollback takes, malloc's own part too. */
static inline size_t
hsize(const PRow *p)
{
	return p ? sizeof(PRow) + p->cap + 16 : 0;
}

/* The n oldest rows of the scrollback are let go, and their memory. */
static void
thistdrop(int n)
{
	int i;

	for (; n > 0 && term.histn > 0; n--, term.histn--) {
		i = (term.histi - term.histn + 1 + HISTSIZE) % HISTSIZE;
		term.histbytes -= hsize(term.hist[i]);
		free(term.hist[i]);
		term.hist[i] = NULL;
	}
	term.histgen++;
	term.scr = MIN(term.scr, term.histn);
}

/* Places that go where their cells go, when the rows are counted anew or
 * wrapped at another width. */
static Place **follow;
static int nfollow, followcap;

/* on: *p stays the place of the same cell from now on; 0: no longer. */
void
tfollow(Place *p, int on)
{
	int i;

	for (i = 0; i < nfollow && follow[i] != p; i++)
		;
	if (on && i == nfollow) {
		if (nfollow == followcap)
			follow = xrealloc(follow, (followcap = 2 * followcap + 16) * sizeof(*follow));
		follow[nfollow++] = p;
	} else if (!on && i < nfollow) {
		follow[i] = follow[--nfollow];
	}
}

/* The rows are counted anew, from the oldest one kept: another epoch. */
static void
trenumber(void)
{
	uint32_t by = term.histn - term.gone;
	int i;

	term.epoch++;
	term.gone = term.histn;
	for (i = 0; i < nfollow; i++)
		follow[i]->row += by;
}

/* The scrollback is let go (not on the alternate screen, which has none). */
void
tclearhist(void)
{
	int i;

	if (IS_SET(MODE_ALTSCREEN))
		return;
	selclear();
	if (term.scr)
		tfulldirt();
	if (histbytesmax)
		thistdrop(term.histn);
	term.scr = term.histn = 0;
	term.histgen++;
	/* (of those above the screen nobody has to hear any more) */
	for (i = 0; i < nfollow; i++) {
		if ((int32_t)(term.gone - follow[i]->row) > 0)
			*follow[i] = (Place){ term.gone, 0 };
	}
	trenumber();
}

/* All the text of the scrollback and the screen, as a selection of it. */
char *
tgetall(void)
{
	Selection keep = sel;
	char *s;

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
	/* Send SIGHUP to shell */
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
		return 0;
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

/* A shell is about to prompt: the rest of what a killed program left. */
static void
tpromptreset(void)
{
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

void
tnew(int col, int row)
{
	term = (Term){.c = {.attr = {.fg = defaultfg,
				     .bg = defaultbg,
				     .decor = DECOR_DEFAULT_COLOR}}, .epoch = 1};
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

/* A row's first len cells as a scrollback row, in p's memory when it fits. */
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

static PRow *
hpack(PRow *p, const Glyph *l, int len)
{
	static uchar *buf;
	static int bufcap;
	const Glyph *g, *b;
	uchar *o, *f, *e;
	ushort m0;
	uint64_t u, k0, k1, w0, w1, pk0, pk1;
	int i, n, need, pair, fl, c;

	/* at most a run of 25 bytes and six bytes a cell */
	if (bufcap < len * 31 + 32) {
		bufcap = len * 31 + 32;
		buf = xrealloc(buf, bufcap);
	}
	o = buf;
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
	need = o - buf;
	/* a slot of the ring is used again and again: its memory is kept
	 * unless it is too small, or far larger than the row */
	if (!p || p->cap < need || p->cap > 2 * need + 64) {
		free(p);
		p = xmalloc(sizeof(PRow) + need);
		p->cap = need;
	}
	p->len = len;
	p->nbytes = need;
	p->mode0 = len ? l[0].mode : 0;
	memcpy(p->d, buf, need);
	return p;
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
	PRow *h = term.hist[slot];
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
	if (orig == 0 && !IS_SET(MODE_ALTSCREEN)) {
		for (i = 0; i < n; i++) {
			term.histi = (term.histi + 1) % HISTSIZE;
			/* a full scrollback: the row this one replaces has long
			 * left the cache, so those to come are asked for ahead */
			if (term.histn == HISTSIZE) {
				const char *old = (const char *)term.hist[(term.histi + 6) % HISTSIZE];

				__builtin_prefetch(old, 1);
				__builtin_prefetch(old + 64, 1);
			}
			term.histbytes -= hsize(term.hist[term.histi]);
			term.hist[term.histi] = hpack(term.hist[term.histi],
					term.line[i], rowlenfrom(term.line[i], term.col, term.used[i]));
			term.histbytes += hsize(term.hist[term.histi]);
			if (term.histn < HISTSIZE)
				term.histn++;
			while (histbytesmax && term.histbytes > histbytesmax && term.histn > 1)
				thistdrop(1);
			if (++term.gone == UINT32_MAX)
				trenumber();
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
	PRow *h;
	int s;

	if (IS_SET(MODE_ALTSCREEN))
		return 0;
	for (s = term.scr + (dir > 0 ? 1 : -1); s > 0 && s <= term.histn;
			s += dir > 0 ? 1 : -1) {
		h = term.hist[((term.histi - s + 1) % HISTSIZE + HISTSIZE) % HISTSIZE];
		if (h && h->len > 0 && (h->mode0 & ATTR_PROMPT))
			break;
	}
	if (s > term.histn)
		return 1;
	return kscroll(MAX(s, 0) - term.scr);
}

int
kscroll(int n)
{
	int scr;

	if (IS_SET(MODE_ALTSCREEN))
		return 0;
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
static struct {
	int on, n;
	int miss;       /* 1: found nowhere, 2: no more that way */
	int cased;
	Rune r[64];
} find;

static int
findeq(Rune u, Rune r)
{
	if (u == r)
		return 1;
	if (find.cased)
		return 0;
	if (u < 128)
		return BETWEEN(u, 'A', 'Z') && u + 32 == r;
	return towlower(u) == r;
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
		if (l[x].mode & (ATTR_WDUMMY | ATTR_IMAGE) || !findeq(cellbase(l[x].u), find.r[i]))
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
	int step = dir < 0 ? 1 : -1, top = HTOP, again = 0;

	if (!find.on)
		return;
	tfulldirt();
	find.miss = 0;
	if (!find.n) {
		selclear();
		return;
	}
	y = here ? sel.nb.y : term.row - 1 - term.scr;
	x = here ? sel.nb.x + (dir ? step : 0) : term.col - 1;
again:
	for (; BETWEEN(y, top, term.row - 1); y += step, x = step < 0 ? term.col - 1 : 0) {
		Line l = HLINE(y);

		for (; BETWEEN(x, 0, term.col - 1); x += step) {
			if (!findeq(cellbase(l[x].u), find.r[0]) || !findat(x, y, &ex, &ey))
				continue;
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
	/* neither here nor above: from the end of the screen, once */
	selclear();
	if (!dir && !again) {
		again = 1;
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
	find.on = on;
	find.n = find.miss = 0;
	selclear();
	tfulldirt();
}

int
tfinding(void)
{
	return find.on;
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
		/* (a letter is found with any marks, and these are not looked for) */
		if (!CLUSTERS || !(widthbits(r) & 8))
			find.r[find.n++] = r;
	}
	/* all of it in lower case is compared so (findeq) */
	for (find.cased = i = 0; i < find.n; i++)
		find.cased |= towlower(find.r[i]) != find.r[i];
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

/*
 * Cells x-1 and x of a row go separate ways: one is cleared, moved or cut off.
 * A wide character in both of them goes, as in other terminals. Its half left
 * alone took the cell before it along when it was written over.
 */
static void
tpart(Line l, int x)
{
	if (x > 0 && x < term.col && (l[x].mode & ATTR_WDUMMY) && (l[x-1].mode & ATTR_WIDE)) {
		ushort wrap = l[x].mode & ATTR_WRAP;

		l[x-1].u = ' ';
		l[x-1].mode &= ~ATTR_WIDE;
		l[x] = l[x-1];
		l[x].mode = (l[x].mode & ~ATTR_PROMPT) | wrap;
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
					selclear();
					break;
				}
			}
		}
		tpart(term.line[y], x1);
		tpart(term.line[y], x2 + 1);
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
#ifdef TAILCHECK
		if (term.tailok[y]) {
			for (x = term.used[y]; x < term.col; x++) {
				Glyph *c = &term.line[y][x];
				if (c->u != ' ' || (c->mode & ~keep) || c->fg != defaultfg ||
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
	for (int row = 0; row < rows; ++row) {
		int y = term.c.y;
		term.dirty[y] |= 1;
		USED(y, term.col);
		tpart(term.line[y], term.c.x);
		tpart(term.line[y], term.c.x + cols);
		for (int col = 0; col < cols; ++col) {
			int x = term.c.x + col;
			if (x >= term.col)
				break;
			Glyph *gp = &term.line[y][x];
			if (tselected(x, y))
				selclear();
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
	tpart(line, dst);
	tpart(line, src);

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
	tpart(line, src);
	tpart(line, term.col - n);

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
				term.sync = set;
				if (set)
					clock_gettime(CLOCK_MONOTONIC, &term.synct);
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
		case 'q': /* DECSCUSR -- Set Cursor Style */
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
			if (narg > 1 && strescseq.args[1][0] == 'A')
				tpromptreset();
			if (narg > 1 && strescseq.args[1][0] == 'A' &&
			    !IS_SET(MODE_ALTSCREEN))
				term.line[term.c.y][0].mode |= ATTR_PROMPT;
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
	case '_': /* APC -- Application Program Command */
		if (gr_parse_command(strescseq.buf, strescseq.len)) {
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
			return;
		}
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
	char buf[CELLTEXT];
	const Glyph *bp, *end;

	bp = &term.line[n][0];
	end = &bp[MIN(tlinelen(n), term.col) - 1];
	if (bp != end || bp->u != ' ') {
		for ( ; bp <= end; ++bp)
			tprinter(buf, celltext(bp->u, buf));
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
		/* the table is our own: the C library's differs from one
		 * system to the next (what it is made of: keeper/mkwidth.py) */
		if (!control)
			width = widthbits(u) & 3;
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
		selclear();

	if (width == 0) {
		uint16_t num = diacritic_to_num(u);

		// It's probably a combining char. It joins the cell before
		// (tjoin), or denotes the row and column of an image character.
		if (term.c.state & CURSOR_WRAPNEXT)
			gp = &term.line[term.c.y][term.c.x];
		else if (term.c.x > 0)
			gp = &term.line[term.c.y][term.c.x-1];
		else if (term.c.y > 0)
			gp = &term.line[term.c.y-1][term.col-1];
		else
			return;
		if (num && (gp->mode & ATTR_IMAGE)) {
			unsigned diaccount = tgetimgdiacriticcount(gp);
			if (diaccount == 0)
				tsetimgrow(gp, num);
			else if (diaccount == 1)
				tsetimgcol(gp, num);
			else if (diaccount == 2)
				tsetimg4thbyteplus1(gp, num);
			tsetimgdiacriticcount(gp, diaccount + 1);
		}
		/* U+FE0F: the character before is to be an emoji, two cells */
		if (u == 0xfe0f && !(term.c.state & CURSOR_WRAPNEXT) &&
		    term.c.x > 0 && term.c.x < term.col) {
			Glyph *b = &term.line[term.c.y][term.c.x-1];
			if (!(b->mode & (ATTR_WIDE|ATTR_WDUMMY|ATTR_IMAGE)) && isemojibase(b->u)) {
				Glyph keep = *b;
				int x = term.c.x;
				tsetchar(' ', &keep, x, term.c.y);
				/* (a half left alone at x made it clear b) */
				*b = keep;
				b->mode |= ATTR_WIDE;
				term.line[term.c.y][x].u = '\0';
				term.line[term.c.y][x].mode = ATTR_WDUMMY;
				USED(term.c.y, x + 1);
				if (x + 1 < term.col)
					tmoveto(x + 1, term.c.y);
				else
					term.c.state |= CURSOR_WRAPNEXT;
			}
		}
#if CLUSTERS
		tjoin(u);
#endif
		term.lastc = u;
		return;
	}

	gp = &term.line[term.c.y][term.c.x];
	if (IS_SET(MODE_WRAP) && (term.c.state & CURSOR_WRAPNEXT)) {
		/* (a wide character at the row's end: the cursor waits on its
		 * first half, the mark goes on the last cell all the same) */
		term.line[term.c.y][term.col-1].mode |= ATTR_WRAP;
		USED(term.c.y, term.col);
		tnewline(1);
		gp = &term.line[term.c.y][term.c.x];
	}

	if (IS_SET(MODE_INSERT) && term.c.x+width < term.col) {
		tpart(term.line[term.c.y], term.c.x);
		tpart(term.line[term.c.y], term.col - width);
		memmove(gp+width, gp, (term.col - term.c.x - width) * sizeof(Glyph));
		gp->mode &= ~ATTR_WIDE;
		USED(term.c.y, term.col);
	}

	if (width > term.col) {
		/* one column has no room for it: a space, as when resized */
		u = ' ';
		width = 1;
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
 * image's placeholder or its diacritics, a control character).
 */
static inline int
runewidth(Rune u)
{
	int w = widthbits(u) & 3;

	return w && u != IMAGE_PLACEHOLDER_CHAR && u != IMAGE_PLACEHOLDER_CHAR_OLD ? w : 3;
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
	    IS_SET(MODE_PRINT) || IS_SET(MODE_INSERT) ||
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

/* A row being made by treflow: room for col cells. */
static HRow *
hnew(int col)
{
	HRow *h = xmalloc(sizeof(HRow) + col * sizeof(Glyph));

	h->cap = col;
	h->len = 0;
	return h;
}

/*
 * A long history made narrow is many rows, more than are kept. The first many
 * of the n in dst go while treflow works, not at its end: at one column all
 * of them would be 600 MB. Returns how many stay.
 */
static int
tdropold(PRow **dst, int n, int many)
{
	int i;

	for (i = 0; i < many; i++)
		free(dst[i]);
	memmove(dst, dst + many, (n - many) * sizeof(PRow *));
	return n - many;
}

/*
 * The main screen and its scrollback at a new size. Lines the terminal
 * wrapped are joined and wrapped again at the new width (a row with image
 * cells keeps its columns: the picture cannot be folded); the last rows
 * stay on the screen and the others are the scrollback. c is the main
 * screen's cursor and follows its cell. Returns the new screen.
 *
 * The rows stay packed (as the scrollback keeps them) all the way: one
 * old row at a time is laid out as cells, and each new row is packed as
 * soon as it is complete. Laid out as cells all at once, a full
 * scrollback took twenty bytes a cell and a whole width a row: 100000
 * short lines made 360 MB for a moment.
 */
typedef struct {
	Place *p;
	int was, is;    /* the row, counted from the oldest there was, or is */
	int x;
} Follow;

static int
byplace(const void *a, const void *b)
{
	const Follow *f = a, *g = b;

	return f->was != g->was ? f->was - g->was : f->x - g->x;
}

static Line *
treflow(Line *scr, int col, int row, TCursor *c)
{
	int ocol = term.col, orow = term.row, hn = term.histn;
	int nsrc, used, n = 0, cap, k, i, x, len, top, nh, wrapped, joined;
	int ocy = c->y, cy, cx = c->x, ncy = -1, ncx = 0, pending = 0;
	int open = 0, hcap, dropped = 0, nf = 0, fx;
	Follow *fol = nfollow ? xmalloc(nfollow * sizeof(*fol)) : NULL;
	PRow **dst, *p;
	HRow *h, *d;
	const Glyph *l;
	Glyph blank = { .u = ' ', .fg = c->attr.fg, .bg = c->attr.bg,
			.decor = c->attr.decor };
	Glyph g;

	LIMIT(ocy, 0, orow-1);
	LIMIT(cx, 0, ocol-1);
	/* rows in use: down to the cursor or the last one written */
	for (used = orow; used > ocy+1 && rowlen(scr[used-1], ocol) == 0; used--)
		;
	nsrc = hn + used;
	cy = ocy + hn;
	cap = nsrc + 16;
	dst = xmalloc(cap * sizeof(PRow *));
	hcap = ocol;
	h = hnew(hcap);
	d = hnew(col);
	for (i = 0; i < nfollow; i++) {
		x = (int32_t)(term.gone - follow[i]->row);
		LIMIT(x, -INT_MAX / 2, INT_MAX / 2);
		fol[i] = (Follow){ follow[i], MIN(hn - x, nsrc), 0, follow[i]->x };
	}
	if (nfollow > 1)
		qsort(fol, nfollow, sizeof(*fol), byplace);
	/* (those that are gone already stay as far away) */
	for (; nf < nfollow && fol[nf].was < 0; nf++)
		fol[nf].is = fol[nf].was;

/* the row being made is complete: packed */
#define HCLOSE() do { if (open) { dst[n-1] = hpack(NULL, d->g, d->len); open = 0; } } while (0)
/* a new row to make, in d (the cursor's row says which are kept at the end:
 * none may go once it is there) */
#define HOPEN() do { \
		HCLOSE(); \
		if (n == cap && ncy < 0 && n - HISTSIZE - row > cap / 3) { \
			dropped += n - HISTSIZE - row; \
			n = tdropold(dst, n, n - HISTSIZE - row); \
		} \
		if (n == cap) \
			dst = xrealloc(dst, (cap *= 2) * sizeof(PRow *)); \
		dst[n++] = NULL; \
		d->len = 0; \
		open = 1; \
	} while (0)
/* the places in the old row k, up to cell i of it, are in the last of the
 * new rows, at at; fx is the next one's cell */
#define FOLLOWED(i, at) do { \
		for (; nf < nfollow && fol[nf].was == k && fol[nf].x <= (i); nf++) { \
			fol[nf].is = dropped + n - 1; \
			fol[nf].x = (at); \
		} \
		fx = nf < nfollow && fol[nf].was == k ? fol[nf].x : INT_MAX; \
	} while (0)

	for (k = 0, joined = 0, wrapped = 0; k < nsrc; k++, joined = wrapped) {
		/* the old row k: from the scrollback (taken out of it) or the screen */
		if (k < hn) {
			i = (term.histi - hn + 1 + k + 2*HISTSIZE) % HISTSIZE;
			p = term.hist[i];
			term.hist[i] = NULL;
			if (col == ocol) {
				/* the same width: the row as it is */
				dst[n++] = p;
				FOLLOWED(INT_MAX, fol[nf].x);
				continue;
			}
			if (p->len > hcap) {
				hcap = p->len;
				h = xrealloc(h, sizeof(HRow) + hcap * sizeof(Glyph));
			}
			h->len = hunpack(p, h->g, p->len);
			free(p);
		} else {
			len = rowlen(scr[k-hn], ocol);
			if (k == cy)
				len = MAX(len, cx+1);
			if (col == ocol) {
				dst[n++] = hpack(NULL, scr[k-hn], len);
				FOLLOWED(INT_MAX, fol[nf].x);
				continue;
			}
			memcpy(h->g, scr[k-hn], len * sizeof(Glyph));
			h->len = len;
		}
		l = h->g;
		len = h->len;
		wrapped = len == ocol && (l[ocol-1].mode & ATTR_WRAP) && k+1 < nsrc;
		for (i = 0; i < len && !(l[i].mode & ATTR_IMAGE); i++)
			;
		if (i < len) {
			/* a row of a picture: cut, never joined */
			HOPEN();
			FOLLOWED(INT_MAX, MIN(fol[nf].x, col-1));
			for (i = 0; i < MIN(len, col); i++) {
				d->g[i] = l[i];
				d->g[i].mode &= ~ATTR_WRAP;
			}
			if (i < len && (l[i].mode & ATTR_WDUMMY)) {
				d->g[i-1].u = ' ';
				d->g[i-1].mode &= ~ATTR_WIDE;
			}
			d->len = i;
			if (k == cy) {
				ncy = n-1;
				ncx = MIN(cx, col-1);
			}
			HCLOSE();
			wrapped = 0;
			continue;
		}
		if (!joined || !open)
			HOPEN();
		x = d->len;
		FOLLOWED(-1, 0);
		for (i = 0; i < len; i++) {
			g = l[i];
			g.mode &= ~ATTR_WRAP;
			if (g.mode & (ATTR_WDUMMY | ATTR_WPAD)) {
				/* went with its first half, or was only filling */
				if (k == cy && i == cx) {
					ncy = n-1;
					ncx = MAX(x-1, 0);
				}
				continue;
			}
			if ((g.mode & ATTR_WIDE) && col < 2) {
				g.mode &= ~ATTR_WIDE;
				g.u = ' ';
			}
			if (x + ((g.mode & ATTR_WIDE) ? 2 : 1) > col) {
				if (x < col) {
					d->g[x] = blank;
					d->g[x].mode = ATTR_WPAD;
				}
				d->g[col-1].mode |= ATTR_WRAP;
				d->len = col;
				HOPEN();
				x = 0;
			}
			if (i >= fx)
				FOLLOWED(i, x);
			if (k == cy && i == cx) {
				ncy = n-1;
				ncx = x;
			}
			d->g[x++] = g;
			if (g.mode & ATTR_WIDE) {
				d->g[x] = g;
				d->g[x].u = '\0';
				d->g[x++].mode = ATTR_WDUMMY;
			}
			d->len = x;
			if (k == cy && i == cx && (c->state & CURSOR_WRAPNEXT)) {
				/* the cursor waits after this cell */
				if (x < col)
					ncx = x;
				else
					pending = 1;
			}
		}
		/* (behind its last cell) */
		FOLLOWED(INT_MAX, x);
	}
	HCLOSE();
	for (; nf < nfollow; nf++)
		fol[nf].is = dropped + n;
#undef HOPEN
#undef HCLOSE
#undef FOLLOWED
	free(h);
	free(d);
	for (i = 0; i < orow; i++)
		free(scr[i]);
	if (col == ocol) {
		ncy = cy;
		ncx = cx;
		pending = c->state & CURSOR_WRAPNEXT;
	} else if (ncy < 0) {
		ncy = MAX(n-1, 0);
		ncx = 0;
	}

	/* the last rows are the screen, but the cursor's row is always on it */
	top = MAX(n - row, 0);
	if (ncy < top)
		top = ncy;
	for (k = top + row; k < n; k++)
		free(dst[k]);
	nh = MIN(top, HISTSIZE);
	for (k = 0; k < top - nh; k++)
		free(dst[k]);
	/* slots kept for reuse after the scrollback was cleared */
	for (k = 0; k < HISTSIZE; k++) {
		if (term.hist[k]) {
			free(term.hist[k]);
			term.hist[k] = NULL;
		}
	}
	term.histbytes = 0;
	for (k = 0; k < nh; k++) {
		term.hist[k] = dst[top - nh + k];
		term.histbytes += hsize(term.hist[k]);
	}
	/* rows as wide as before keep their numbers, unless some came back to
	 * the screen, where they may change */
	term.histn = nh;
	term.gone += top - hn;
	for (i = 0; i < nfollow; i++) {
		if (fol[i].x >= col) {
			fol[i].is++;
			fol[i].x = 0;
		}
		*fol[i].p = (Place){ term.gone + (uint32_t)(fol[i].is - dropped - top), fol[i].x };
	}
	free(fol);
	if (col != ocol || top < hn)
		trenumber();
	term.histi = nh ? nh-1 : 0;
	while (histbytesmax && term.histbytes > histbytesmax && term.histn > 1)
		thistdrop(1);
	term.histgen++;
	term.scr = 0;

	scr = xrealloc(scr, row * sizeof(Line));
	for (i = 0; i < row; i++) {
		scr[i] = newrow(col, &blank);
		if (top + i < n) {
			hunpack(dst[top+i], scr[i], MIN(dst[top+i]->len, col));
			free(dst[top+i]);
		}
	}
	free(dst);

	c->y = ncy - top;
	c->x = MIN(ncx, col-1);
	c->state &= ~CURSOR_WRAPNEXT;
	if (pending)
		c->state |= CURSOR_WRAPNEXT;
#ifdef __GLIBC__
	/* many rows were freed and made again: the memory given back */
	if (nh > 1000)
		malloc_trim(0);
#endif
	return scr;
}

void
tresize(int col, int row)
{
	int i, x, slide, pending;
	int alt = IS_SET(MODE_ALTSCREEN);
	int minrow = MIN(row, term.row);
	int mincol = MIN(col, term.col);
	int *bp;
	Line *prim, *scnd;
	TCursor *pc = alt ? &savedcur[0] : &term.c;
	const Glyph *a = alt ? &term.c.attr : &savedcur[1].attr;

	if (col < 1 || row < 1) {
		fprintf(stderr,
		        "tresize: error resizing to %dx%d\n", col, row);
		return;
	}
	if (!term.hist) {
		/* (not written to: only what is used of it takes memory) */
		if (!(term.hist = calloc(HISTSIZE, sizeof(PRow *))))
			die("calloc: %s\n", strerror(errno));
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
		if (i < minrow && col < term.col)
			tpart(scnd[i], col);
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
		bp = term.tabs + term.col;

		memset(bp, 0, sizeof(*term.tabs) * (col - term.col));
		while (--bp > term.tabs && !*bp)
			/* nothing */ ;
		for (bp += tabspaces; bp < term.tabs + col; bp += tabspaces)
			*bp = 1;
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

void
drawregion(int x1, int y1, int x2, int y2)
{
	static int *from, *to, cap;
	int y, x, ext, a, b;
	Line l, sh;

	if (cap < term.row) {
		cap = term.row;
		from = xrealloc(from, cap * sizeof(*from));
		to = xrealloc(to, cap * sizeof(*to));
	}
	xstartimagedraw(term.dirty, term.row);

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
			if (ext)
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
	for (y = y1; y < y2; y++) {
		if (!term.dirty[y])
			continue;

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

void
draw(void)
{
	int cx = term.c.x, ocx = term.ocx, ocy = term.ocy, i;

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
	if (pend.n) {
		tshownmove(pend.top, pend.bot, pend.n);
		xscroll(pend.top, pend.bot, pend.n);
		pend.n = 0;
	}
	pend.over = 0;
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
		xdrawtoast();
		xfinishdraw();
		return;
	}
	drawregion(0, 0, term.col, term.row);
	xdrawcursor(cx, term.c.y, term.line[term.c.y][cx],
			term.ocx, term.ocy, term.line[term.ocy][term.ocx]);
	term.ocx = cx;
	term.ocy = term.c.y;
	term.curdrawn = 1;
	xdrawtoast();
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
static ushort lastlink;

/* The number of an address (cells keep it): a new one unless it was the
 * last; after 65535 of them the oldest numbers are taken again. */
static ushort
tlinkid(const char *uri)
{
	static ushort next;

	if (!*uri)
		return 0;
	if (lastlink && !strcmp(linkurl[lastlink], uri))
		return lastlink;
	if (++next == 0)
		next = 1;
	free(linkurl[next]);
	linkurl[next] = xstrdup(uri);
	return lastlink = next;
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
		r[i] = g[i].mode & ATTR_WDUMMY ? 'x' : g[i].mode & ATTR_IMAGE ? ' ' : cellbase(g[i].u);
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
		url = o = xmalloc(8 + CELLTEXT * (b - a) + 1);
		if (hasprefix(r + a, b - a, "www."))
			o += sprintf(o, "https://");
		for (i = a; i < b; i++)
			if (!(g[i].mode & ATTR_WDUMMY))
				o += celltext(g[i].u, o);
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
