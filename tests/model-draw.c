#include "stubs3.h"
/* a model of the window: what each cell last drew, and where a cursor is drawn */
#define FAIL(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); abort(); } while (0)
static Glyph shadow[128][512]; static char cur[128][512]; static long moved, drawn;
int gr_image_count(void) { return 0; }
int xstartdraw(void) { return 1; }
void xfinishdraw(void) {}
void xdrawtoast(void) {}
int xbarcells(int moved) { return 0; }
void xdrawbar(int y1, int y2, int moved) {}
static char selsh[128][512];
void xdrawline_back(Line l, int x1, int y, int x2) { int x; for (x = x1; x < x2; x++) { shadow[y][x] = l[x]; cur[y][x] = 0; selsh[y][x] = selected(x, y); } drawn++; }
static int dbg;
void xdrawcursor(int cx, int cy, Glyph g, int ox, int oy, Glyph og) { selsh[oy][ox] = selected(ox, oy); selsh[cy][cx] = selected(cx, cy); if (dbg) fprintf(stderr, "  xdrawcursor new %d,%d old %d,%d\n", cx, cy, ox, oy); shadow[oy][ox] = og; cur[oy][ox] = 0; cur[cy][cx] = 1; }
void xscroll(int top, int bot, int n) {
	int h = bot - top + 1 - abs(n);
	if (h <= 0) return;
	if (n > 0) { memmove(shadow[top], shadow[top + n], h * sizeof(shadow[0])); memmove(cur[top], cur[top + n], h * sizeof(cur[0])); memmove(selsh[top], selsh[top + n], h * sizeof(selsh[0])); }
	else { memmove(shadow[top - n], shadow[top], h * sizeof(shadow[0])); memmove(cur[top - n], cur[top], h * sizeof(cur[0])); memmove(selsh[top - n], selsh[top], h * sizeof(selsh[0])); }
	moved++;
}
static unsigned long long rs = 88172645463325252ULL;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)rs; }
static void feed(const char *s, int n) { int k = 0, w; while (k < n) { w = twrite(s + k, n - k, 0); if (!w) break; k += w; } }
static char oplog[4096]; static int oplen;
static void check(const char *what, int r, int i) {
	int x, y, cx = term.c.x;
	if (getenv("DBG") && r == atoi(getenv("DBG")) && i >= 590) { fprintf(stderr, "step %d: ops %s| before draw: c %d,%d oc %d,%d scr %d alt %d dirty1 %d\n", i, oplog, term.c.x, term.c.y, term.ocx, term.ocy, term.scr, IS_SET(MODE_ALTSCREEN)!=0, term.dirty[1]); }
	oplen = 0; oplog[0] = 0; dbg = getenv("DBG") && r == atoi(getenv("DBG")) && i >= 594;
	if (dbg) fprintf(stderr, "  col %d row %d mode(10,1) %x mode(11,1) %x\n", term.col, term.row, term.line[1][10].mode, term.col > 11 ? term.line[1][11].mode : -1);
	draw();
	if (!term.scr && cx > 0 && (term.line[term.c.y][cx].mode & ATTR_WDUMMY)) cx--;
	for (y = 0; y < term.row; y++) for (x = 0; x < term.col; x++) {
		Glyph a = shadow[y][x], b = TLINE(y)[x];
		if (a.u != b.u || ((a.mode ^ b.mode) & ~(ATTR_WRAP|ATTR_WPAD)) || a.fg != b.fg || a.bg != b.bg)
			FAIL("round %d step %d after %s: cell %d,%d shows u %x, is u %x (scr %d)", r, i, what, x, y, a.u, b.u, term.scr);
		if (selsh[y][x] != selected(x, y))
			FAIL("round %d step %d after %s: cell %d,%d drawn selected %d, is %d (scr %d)", r, i, what, x, y, selsh[y][x], selected(x, y), term.scr);
		/* (st itself leaves a cursor behind on a wide character's second half that has lost its first) */
		if (!term.scr && cur[y][x] != (y == term.c.y && x == cx) && !(term.line[y][x].mode & ATTR_WDUMMY) && !(term.line[term.c.y][cx].mode & ATTR_WDUMMY))
			FAIL("round %d step %d after %s: cursor mark %d at %d,%d, cursor at %d,%d", r, i, what, cur[y][x], x, y, cx, term.c.y);
	}
}
static const char *pieces[] = {
	"\r\n", "\n", "\r", "\t", "\b", "\033[A", "\033[2B", "\033[5C", "\033[3D", "\033[H", "\033[10;70H", "\033[99;1H",
	"\033[K", "\033[2J", "\033[3J", "\033[L", "\033[M", "\033[3L", "\033[2M", "\033[3P", "\033[2@", "\033[1;31m", "\033[0m", "\033[4h", "\033[4l",
	"\033[5;15r", "\033[r", "\033[3;20r", "\033[?7l", "\033[?7h", "\0337", "\0338", "\033[?1049h", "\033[?1049l",
	"\xe6\x97\xa5\xe6\x9c\xac", "\033D", "\033M", "\033E", "\033[S", "\033[T", "\033[5S", "\033[3T", "\033[?25l", "\033[?25h",
	"\r\n", "\r\n", "\r\n", "\n\n\n", "\033M\033M", "\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n\n",
};
int main(int argc, char **argv) {
	int rounds = argc > 1 ? atoi(argv[1]) : 300, r, i, k, n; static char buf[1 << 14];
	setlocale(LC_CTYPE, "C.UTF-8");
	for (r = 0; r < rounds; r++) {
		selinit(); tnew(10 + rnd() % 100, 3 + rnd() % 40); memset(cur, 0, sizeof cur); memset(shadow, 0, sizeof shadow); memset(selsh, 0, sizeof selsh);
		tfulldirt(); check("start", r, -1);
		for (i = 0; i < 600; i++) {
			unsigned t = rnd() % 100; int m = 0, reps = 1 + rnd() % 4; const char *what = "text";
			while (reps--) {   /* several things between two draws */
				t = rnd() % 100;
				oplen += sprintf(oplog + oplen, "%u ", t);
				if (t < 40) { n = 1 + rnd() % 60; for (k = 0; k < n; k++) buf[m++] = 0x20 + rnd() % 95; feed(buf, m); m = 0; }
				else if (t < 88) { int pi = rnd() % (sizeof(pieces) / sizeof(*pieces)); const char *p = pieces[pi]; oplen += sprintf(oplog + oplen, "[p%d] ", pi); feed(p, strlen(p)); what = "sequence"; }
				else if (t < 90) { tresize(2 + rnd() % 120, 2 + rnd() % 45); what = "resize"; memset(cur, 0, sizeof cur); memset(selsh, 0, sizeof selsh); }
				else if (t < 94) { kscroll((int)(rnd() % 40) - 20); what = "view"; }
				else if (t < 96) { selstart(rnd() % term.col, rnd() % term.row, rnd() % 3); what = "select"; }
				else if (t < 98) { selextend(rnd() % term.col, rnd() % term.row, 1 + rnd() % 2, rnd() % 2); what = "select"; }
				else if (t < 99) { selclear(); what = "unselect"; }
				else ttywrite("a", 0, 1);
			}
			check(what, r, i);
		}
	}
	printf("ok: %ld moves, %ld rows drawn\n", moved, drawn);
	return 0;
}
