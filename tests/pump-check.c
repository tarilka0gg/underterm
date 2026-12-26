#define TTYPUMP
/* at work nearly always, and its ring often full */
#define PUMPSIZ  (1 << 16)
#define PUMPRATE 1
#define PUMPMS   1000
#define _GNU_SOURCE
#include <locale.h>
#include "term.c"
#include "rowcolumn_diacritics_helpers.c"
/* config and window stubs */
char *utmp = NULL, *scroll = NULL, *stty_args = "", *vtiden = "\033[?6c", *termname = "st-256color";
wchar_t *worddelimiters = L" ";
int allowaltscreen = 1, allowwindowops = 0;
unsigned int tabspaces = 8, defaultfg = 258, defaultbg = 259, defaultcs = 256;
GraphicsCommandResult graphics_command_result;
void xbell(void) {}
void xclipcopy(void) {}
void xdrawcursor(int a, int b, Glyph c, int d, int e, Glyph f) {}
void xdrawline_back(Line a, int b, int c, int d) {}
void xdrawline_front(Line a, int b, int c, int d) {}
void xflushunder(void) {}
void xfinishdraw(void) {}
void xdrawtoast(void) {}
int xbarcells(int moved) { return 0; }
void xdrawbar(int y1, int y2, int moved) {}
int xtoasted(void) { return 0; }
int xoverlaid(void) { return 0; }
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
static int ended;
void xsettitle(char *a) { if (a && !strcmp(a, "the end")) ended = 1; }
int xstartdraw(void) { return 0; }
void xximspot(int a, int b) {}
int gr_parse_command(char *a, size_t b) { return 0; }
void gr_remove_cache_dir(void) {}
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
	for (y = 0; y < term.row; y++) {
		
		for (x = 0; x < term.col; x++) {
			Glyph *g = &term.line[y][x];
			MIX(g->u); MIX(g->mode); MIX(g->fg); MIX(g->bg); MIX(g->decor);
		}
	}
	MIX(term.c.x); MIX(term.c.y); MIX(term.c.state); MIX(term.c.attr.mode); MIX(term.c.attr.fg);
	MIX(term.lastc); MIX(term.esc); MIX(term.charset); MIX(term.top); MIX(term.bot); MIX(term.mode);
}
/*
 * Output read by a second thread while it pours (TTYPUMP in term.c) must
 * leave the same screen and scrollback as when it is handled directly:
 * random text goes through a real pty in bursts, with pauses and cut anywhere.
 */
#include <pty.h>
#include <sys/wait.h>
static unsigned long long state(void) {
	unsigned long long sum = 1469598103934665603ULL, *h = &sum;
	int k, j;
	dump(h);
	for (k = 0; k < term.histn; k++) {
		const PRow *p = hrow(hslot(term.histi - k));
		MIX(p->len); MIX(p->nbytes);
		for (j = 0; j < p->nbytes; j++) MIX(p->d[j]);
	}
	return sum;
}
int main(int argc, char **argv) {
	int rounds = argc > 1 ? atoi(argv[1]) : 40, r, k, pumped = 0;
	size_t cap = 3 << 20, len, n;
	char *buf = malloc(cap + 65536);
	if (!setlocale(LC_CTYPE, "C.UTF-8")) return 1;
	for (r = 0; r < rounds; r++) {
		unsigned long long want, got;
		size_t size = r % 4 == 0 ? 20000 : 300000 + rnd() % (cap - 300000);
		int null, slow = r % 3 == 1, m;
		pid_t p;
		len = 0;
		while (len < size) {
			unsigned q = rnd() % 100;
			if (q < 50) for (k = rnd() % 100; k > 0; k--) buf[len++] = 0x20 + rnd() % 95;
			else if (q < 75) len += sprintf(buf + len, "\r\n");
			else if (q < 90) { const char *o = others[rnd() % 8]; len += sprintf(buf + len, "%s", o); }
			else len += sprintf(buf + len, "\033[38;5;%dm", rnd() % 256);
		}
		len += sprintf(buf + len, "\033]0;the end\007");
		null = open("/dev/null", O_RDWR);
		cmdfd = null;
		tnew(80 + r % 9, 24); term.histn = 0; term.histold = 1; trest(); ended = 0;
		for (n = 0; n < len;) { int c = MIN(len - n, 4096), w = twrite(buf + n, c, 0); n += w ? w : c; }
		want = state();
		close(null);

		tnew(80 + r % 9, 24); term.histn = 0; term.histold = 1; trest(); ended = 0;
		{
			struct termios t; int s;
			if (openpty(&m, &s, NULL, NULL, NULL) < 0) { puts("no pty"); return 1; }
			tcgetattr(s, &t); cfmakeraw(&t); tcsetattr(s, TCSANOW, &t);
			if (!(p = fork())) {
				for (n = 0; n < len;) {
					size_t c = slow ? 1 + rnd() % 60000 : 65536;
					ssize_t w = write(s, buf + n, MIN(c, len - n));
					if (w <= 0) _exit(1);
					n += w;
					if (slow && rnd() % 8 == 0) usleep(rnd() % 9000);
				}
				pause();
			}
			close(s);
		}
		/* the thread knows one tty: this one takes its number */
		if (r == 0) { cmdfd = m; if (m != 60) { cmdfd = dup2(m, 60); close(m); } }
		else { dup2(m, 60); close(m); cmdfd = 60; }
		fcntl(cmdfd, F_SETFL, O_NONBLOCK); cmdnb = 1;
		while (!ended) {
			int now, fd = ttywaitfd(&now);
			struct pollfd f = { fd, POLLIN, 0 };
			if (!now && poll(&f, 1, 10000) <= 0) { printf("pump-check: round %d stands still\n", r); return 1; }
			ttyread();
			pumped += pump.used;
			if (rnd() % 64 == 0) usleep(rnd() % 3000); /* drawing */
		}
		while (pump.used) { int now; struct pollfd f = { ttywaitfd(&now), POLLIN, 0 }; if (!now) poll(&f, 1, 1000); ttyread(); }
		got = state();
		kill(p, SIGKILL); waitpid(p, NULL, 0);
		if (got != want) { printf("pump-check: round %d differs\n", r); return 1; }
	}
	if (!pumped) { puts("pump-check: the thread was never used"); return 1; }
	printf("pump-check: %d rounds through a pty as handled directly, %d reads by the thread\n", rounds, pumped);
	return 0;
}
