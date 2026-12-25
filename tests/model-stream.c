#include <locale.h>
#include "term.c"
#include "rowcolumn_diacritics_helpers.c"
/* config and window stubs */
char *utmp = NULL, *scroll = NULL, *stty_args = "", *vtiden = "\033[?6c", *termname = "st-256color";
wchar_t *worddelimiters = L" ";
int allowaltscreen = 1, allowwindowops = 0;
unsigned int tabspaces = 8, defaultfg = 258, defaultbg = 259, defaultcs = 256;
GraphicsCommandResult graphics_command_result;
void ttygone(void) { exit(0); }
void xbell(void) {}
void xclipcopy(void) {}
void xdrawcursor(int a, int b, Glyph c, int d, int e, Glyph f) {}
void xdrawline_back(Line a, int b, int c, int d) {}
void xdrawline_front(Line a, int b, int c, int d) {}
void xflushunder(void) {}
void xfinishdraw(void) {}
void xdrawtoast(void) {}
int xtoasted(void) { return 0; }
int xoverlaid(void) { return 0; }
int xlayer(uint32_t a, uint32_t b, int c, int d, int e, int f, int g) { return 0; }
void xfinishimagedraw(void) {}
void xstartimagedraw(int *a, int b) {}
int xgetcolor(int a, unsigned char *b, unsigned char *c, unsigned char *d) { return 1; }
void xloadcols(void) {}
int xsetcolorname(int a, const char *b) { return 0; }
int xsetcursor(int a) { return 0; }
void xseticontitle(char *a) {}
static unsigned winmode;
void xsetmode(int set, unsigned int f) { MODBIT(winmode, set, f); }
int xmodeset(unsigned int f) { return (winmode & f) != 0; }
void xsetpointermotion(int a) {}
void xsetsel(char *a) {}
void xsettitle(char *a) {}
int xstartdraw(void) { return 0; }
void xximspot(int a, int b) {}
int gr_parse_command(char *a, size_t b) { return 0; }
int gr_image_count(void) { return 0; }
void xscroll(int a, int b, int c) {}
Glyph *gr_get_glyph_underneath_image(uint32_t a, uint32_t b, int c, int d) { return NULL; }

static unsigned long long rs = 88172645463325252ULL;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)rs; }
static const char *pieces[] = {
	"\r\n", "\n", "\r", "\t", "\b", "\177", "\033[A", "\033[2B", "\033[5C", "\033[3D", "\033[H", "\033[10;70H",
	"\033[K", "\033[1K", "\033[2J", "\033[L", "\033[M", "\033[3P", "\033[2@", "\033[4X", "\033[1;31m", "\033[0m",
	"\033[7m", "\033[38;5;208m", "\033[4h", "\033[4l", "\033[?6h", "\033[?6l", "\033[5;15r", "\033[r", "\033[?7l",
	"\033[?7h", "\033(0", "\033(B", "\016", "\017", "\0337", "\0338", "\033]0;title\007", "\033[?1049h", "\033[?1049l",
	"\xc3\xa9", "\xe6\x97\xa5\xe6\x9c\xac", "\xcc\x81", "\033D", "\033M", "\033E", "\033[S", "\033[T", "\033[20G",
	"\033[1@", "\xe2\x94\x80",
};
/* text past ASCII, whole, broken and combining (streams after the first half) */
static const char *others[] = {
	"\xd0\xbf\xd1\x80\xd0\xb8\xd0\xb2\xd1\x96\xd1\x82", "\xe6\xbc\xa2\xe5\xad\x97a", "\xc4\x85\xc4\x99 x", "\xef\xbd\xb1",
	"\xe2\x9d\xa4\xef\xb8\x8f", "\xf0\x9f\x98\x80", "\xe2\x80\x8d", "\xe2\x80\x8b", "\xcc\x85", "\xcc\x8d", "\xf4\x8e\xbb\xae",
	"\xee\xba\xae", "\xc2\x85", "\xc2\x9b", "\xc2\xa0", "\xc0\x80", "\xc1\xbf", "\xe0\x80\x80", "\xe0\xa0\x80", "\xed\xa0\x80", "\xef\xbf\xbf",
	"\xd0", "\xe6\x97", "\x80", "\xff", "\xf8", "\xe6""a", "\xe2\x96\x88\xe2\x96\x88\xe2\x96\x88",
};
static void dump(unsigned long long *h) {
	int x, y;
#define MIX(v) (*h = (*h ^ (unsigned long long)(v)) * 1099511628211ULL)
#ifdef CHECK_USED
	for (y = 0; y < term.row; y++) for (x = term.used[y]; x < term.col; x++) { Glyph *g = &term.line[y][x];
		if (g->u != ' ' || g->mode || g->bg != defaultbg) { fprintf(stderr, "used %d but cell %d,%d is u %x mode %x\n", term.used[y], x, y, g->u, g->mode); abort(); } }
#endif
	/* no half of a wide character stands alone */
	for (y = 0; y < term.row; y++) for (x = 0; x < term.col; x++) {
		int second = x + 1 < term.col && (term.line[y][x+1].mode & ATTR_WDUMMY);
		if (!(term.line[y][x].mode & ATTR_WIDE) != !second || (!x && (term.line[y][0].mode & ATTR_WDUMMY))) {
			fprintf(stderr, "half a wide character at %d,%d\n", x, y); exit(1); }
	}
	for (y = 0; y < term.row; y++) {
		MIX(term.dirty[y] != 0);
		for (x = 0; x < term.col; x++) {
			Glyph *g = &term.line[y][x];
			MIX(g->u); MIX(g->mode); MIX(g->fg); MIX(g->bg); MIX(g->decor);
		}
	}
	MIX(term.c.x); MIX(term.c.y); MIX(term.c.state); MIX(term.c.attr.mode); MIX(term.c.attr.fg);
	MIX(term.lastc); MIX(term.esc); MIX(term.charset); MIX(term.top); MIX(term.bot); MIX(term.mode);
}
int main(int argc, char **argv) {
	int streams = argc > 1 ? atoi(argv[1]) : 2000, s, k;
	static char buf[1 << 16];
	if (!setlocale(LC_CTYPE, "C.UTF-8") || wcwidth(0x65e5) != 2) { fprintf(stderr, "no UTF-8 locale\n"); return 1; }
	/* some streams ask the terminal something: its answers go nowhere */
	if ((cmdfd = open("/dev/null", O_RDWR)) < 0) return 1;
	for (s = 0; s < streams; s++) {
		unsigned long long h = 1469598103934665603ULL;
		int len = 0;
		tnew(80 + s % 7, 24 + s % 3);
		while (len < 6000) {
			unsigned r = rnd() % 100;
			if (s >= streams / 2 && r < 45) {
				int n = 1 + rnd() % 20;
				for (k = 0; k < n; k++) {
					const char *p = others[rnd() % (sizeof(others) / sizeof(*others))];
					memcpy(buf + len, p, strlen(p)); len += strlen(p);
				}
			} else if (r < 12) {   /* wide characters, then back to a random column */
				int n = 1 + rnd() % 6;
				for (k = 0; k < n; k++) { memcpy(buf + len, "\xe6\x97\xa5", 3); len += 3; }
				len += sprintf(buf + len, "\033[%dG", 1 + rnd() % 90);
			} else if (r < 60) {   /* ASCII run */
				int n = 1 + rnd() % 120;
				for (k = 0; k < n; k++) buf[len++] = 0x20 + rnd() % 95;
			} else {
				const char *p = pieces[rnd() % (sizeof(pieces) / sizeof(*pieces))];
				memcpy(buf + len, p, strlen(p)); len += strlen(p);
			}
		}
		/* fed in random chunks, cut anywhere (even mid-sequence) */
		for (k = 0; k < len;) {
			int n = 1 + rnd() % 300, w;
			if (k + n > len) n = len - k;
			w = twrite(buf + k, n, s % 5 == 0);
			k += w ? w : n;  /* an incomplete UTF-8 tail: as ttyread would, move on */
			dump(&h);
			memset(term.dirty, 0, term.row * sizeof(*term.dirty)); softbot = -1;
		}
		printf("%016llx\n", h);
	}
	return 0;
}
