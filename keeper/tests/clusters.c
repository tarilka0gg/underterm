/*
 * Several characters in one cell (CLUSTERS): what joins, what does not, what
 * is copied and found, and that a table that is full does no harm.
 */
#include <locale.h>
#include "../../term.c"
#include "../../rowcolumn_diacritics_helpers.c"
#include "frame-front.h"

static int fails;

static void
expect(const char *what, int ok)
{
	if (!ok) {
		fprintf(stderr, "clusters: %s\n", what);
		fails++;
	}
}

static void put(const char *s) { twrite(s, strlen(s), 0); }

/* the text of cell x, y is s */
static int
has(int x, int y, const char *s)
{
	char buf[CELLTEXT + 1];

	buf[celltext(term.line[y][x].u, buf)] = 0;
	return !strcmp(buf, s);
}

static int
copies(int x1, int y1, int x2, int y2, const char *want)
{
	char *s;
	int ok;

	selstart(x1, y1, 0);
	selextend(x2, y2, SEL_REGULAR, 0);
	selextend(x2, y2, SEL_REGULAR, 1);
	s = getsel();
	ok = s && !strcmp(s, want);
	if (!ok)
		fprintf(stderr, "  copied: %s\n", s ? s : "nothing");
	free(s);
	selclear();
	return ok;
}

static unsigned long long rs = 88172645463325252ULL;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)(rs >> 11); }

int
main(void)
{
	static char buf[1 << 20];
	const char *lines;
	char s[8];
	Rune e, a[3];
	uint32_t before;
	int i, k, n;

	setlocale(LC_CTYPE, "C.UTF-8");
	cmdfd = open("/dev/null", O_RDWR);
	selinit();
	tnew(20, 6);
	put("e\u0301x");
	expect("an accent joins its letter", has(0, 0, "e\u0301") && has(1, 0, "x") && term.c.x == 2);
	e = term.line[0][0].u;
	put("\r\ne\u0301");
	expect("the same characters are the same number", term.line[1][0].u == e && e >= CLUSTER);
	put("\u0323");
	expect("a second mark", has(0, 1, "e\u0301\u0323") && has(0, 0, "e\u0301"));
	put("\033[2J\033[H\u2764\ufe0fb");
	expect("U+FE0F widens and stays", has(0, 0, "\u2764\ufe0f") && term.line[0][0].mode & ATTR_WIDE &&
	       has(2, 0, "b"));
	put("\033[2J\033[Hx\ufe0fy");
	expect("U+FE0F after a letter is left out", has(0, 0, "x") && has(1, 0, "y"));
	put("\033[2J\033[H\U0001f469\u200d\U0001f4bb!");
	expect("a joiner stays with the first, the next has its own cells", has(0, 0, "\U0001f469\u200d") &&
	       has(2, 0, "\U0001f4bb") && has(4, 0, "!"));
	put("\033[2J\033[H\u1112\u1161\u11ab!");
	expect("a syllable in parts", has(0, 0, "\u1112\u1161\u11ab") && term.line[0][0].mode & ATTR_WIDE &&
	       has(2, 0, "!"));
	put("\033[2J\033[Ha\u200b\u202e\u2066\u200e\ufeffb");
	expect("characters that only steer are left out", has(0, 0, "a") && has(1, 0, "b"));
	put("\033[2J\033[H\u0301a");
	expect("a mark with nothing before it is left out", has(0, 0, "a"));
	put("\033[2J\033[1;19H\u65e5\u0301");
	expect("a mark on a wide character that ends the row", has(18, 0, "\u65e5\u0301") && term.c.y == 0);
	put("z");
	expect("and the row still wraps", term.line[0][19].mode & ATTR_WRAP && has(0, 1, "z"));
	put("\033[2J\033[1;20Hq\u0301z");
	expect("a mark on the last column", has(19, 0, "q\u0301") && has(0, 1, "z"));
	put("\033[2J\033[Ha");
	for (i = 0; i < 100; i++)
		put("\u0301");
	expect("no more than 32 characters in a cell", celltext(term.line[0][0].u, buf) == 1 + 31 * 2);

	put("\033[2J\033[Hcafe\u0301 https://a.b/cafe\u0301/x");
	expect("copied with its marks", copies(0, 0, 3, 0, "cafe\u0301"));
	i = 0;
	lines = tlinkat(8, 0, &i, &i, &i, &i);
	expect("an address keeps its marks", lines && !strcmp(lines, "https://a.b/cafe\u0301/x"));
	tfind(1);
	tfindtext("caFe", 4);
	expect("letter case counts", sel.ob.x == -1);
	tfind(0);
	tfind(1);
	tfindtext("cafe\u0301", 6);
	expect("found, marks or not", sel.ob.x != -1);
	tfind(0);

	tnew(2, 2);
	put("\U0001f600\u200d");
	expect("a mark where the first character fills the row", has(0, 0, "\U0001f600\u200d"));

	/* through the scrollback and back, at another width */
	tnew(20, 3);
	for (i = 0; i < 30; i++)
		put("o\u0308o\u0308o\u0308 \u65e5\u0301 u\u0308ber\r\n");
	tresize(7, 3);
	tresize(20, 3);
	expect("through the scrollback", celltext(HLINE(-5)[0].u, buf) == 3 && !memcmp(buf, "o\u0308", 3) &&
	       copies(0, 0, 9, 0, "o\u0308o\u0308o\u0308 \u65e5\u0301 u\u0308be"));

	/* a program that makes nothing but new ones */
	tnew(80, 24);
	for (k = 0; k < 40; k++) {
		for (n = 0; n < sizeof(buf) - 200; ) {
			a[0] = 'a' + rnd() % 26;
			n += utf8encode(a[0], buf + n);
			for (i = rnd() % 6; i > 0; i--)
				n += utf8encode(0x300 + rnd() % 0x70, buf + n);
		}
		twrite(buf, n, 0);
	}
	expect("the table has its limit", clusters.len + clusters.nslot * 4 + clusters.n * 4 <= CLUSTERBYTES &&
	       clusters.n > 20000);
	before = clusters.n;
	put("\033[2J\033[He\u0301\u0302\u0303\u0304\u0305\u0306x");
	expect("full: what is known still joins", before == clusters.n && celltext(term.line[0][0].u, s) >= 1 &&
	       cellbase(term.line[0][0].u) == 'e' && has(1, 0, "x"));
	if (!fails)
		printf("clusters: %u different ones in %u KB\n", clusters.n,
		       (unsigned)(clusters.len + clusters.nslot * 6) >> 10);
	return fails != 0;
}
