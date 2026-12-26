#define HNEAR 30  /* a resize leaves most of the scrollback for later */
#include "stubs.h"
static unsigned long long rs = 88172645463325252ULL;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)rs; }
static void feed(const char *s, int n) { int k = 0, w; while (k < n) { w = twrite(s + k, n - k, 0); if (!w) break; k += w; } }
#define FAIL(...) do { fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); exit(1); } while (0)

/* every logical line (rows joined where wrapped), trailing blanks and blank end lines dropped */
static Rune *text; static int ntext, captext;
static void put(Rune r) { if (ntext == captext) text = realloc(text, (captext = captext ? captext * 2 : 4096) * sizeof(Rune)); text[ntext++] = r; }
static int extract(int *curoff) {
	int y, x, len, lines = 0, off = 0, lastnon = 0;
	twall();
	ntext = 0; *curoff = -1;
	for (y = HTOP; y < term.row; y++) {
		Line l = HLINE(y);
		len = rowlen(l, term.col);
		if (y == term.c.y) { for (x = 0, *curoff = off + ((term.c.state & CURSOR_WRAPNEXT) ? 1 : 0); x < term.c.x; x++) if (!(l[x].mode & (ATTR_WPAD|ATTR_WDUMMY))) ++*curoff; }
		for (x = 0; x < len; x++) {
			if (l[x].mode & ATTR_WPAD) continue;
			if (l[x].mode & ATTR_WDUMMY) { if (x == 0 || !(l[x-1].mode & ATTR_WIDE)) FAIL("stray half at %d,%d", x, y); continue; }
			if ((l[x].mode & ATTR_WIDE) && (x + 1 >= term.col || !(l[x+1].mode & ATTR_WDUMMY))) FAIL("wide without half at %d,%d col %d", x, y, term.col);
			put(l[x].u); off++;
		}
		if (!(len == term.col && (l[term.col-1].mode & ATTR_WRAP))) {
			while (ntext > lastnon && text[ntext-1] == ' ') ntext--;
			put('\n'); lines++; off = 0;
			if (ntext > 1 && text[ntext-2] != '\n') lastnon = ntext;
		}
	}
	ntext = lastnon;
	if (term.c.x < 0 || term.c.x >= term.col || term.c.y < 0 || term.c.y >= term.row) FAIL("cursor out");
	if (term.histn < 0 || term.histn > HISTSIZE || term.scr < 0 || term.scr > term.histn) FAIL("hist out");
	return lines;
}
static int blocks(void) { int i, n = 0; for (i = 0; i < HBLOCKS; i++) n += term.hist[i].d != NULL; return n; }
static void touchall(void) {
	int y, x; volatile unsigned sum = 0;
	for (y = 0; y < term.row; y++) for (x = term.used[y]; x < term.col; x++) { Glyph *g = &term.line[y][x];
		if (g->u != ' ' || g->mode || g->bg != defaultbg) FAIL("used %d but cell %d,%d is u %x mode %x", term.used[y], x, y, g->u, g->mode); }
	for (y = 0; y < term.row; y++) for (x = 0; x < term.col; x++) { sum += TLINE(y)[x].u + tunderline(y)[x].u + selected(x, y); }
	for (y = HTOP; y < term.row; y++) sum += HLINE(y)[term.col-1].u;
}
static const char *pieces[] = {
	"\r\n", "\n", "\r", "\t", "\b", "\033[A", "\033[2B", "\033[5C", "\033[3D", "\033[H", "\033[10;70H",
	"\033[K", "\033[2J", "\033[3J", "\033[L", "\033[M", "\033[3P", "\033[2@", "\033[1;31m", "\033[0m", "\033[4h", "\033[4l",
	"\033[5;15r", "\033[r", "\033[?7l", "\033[?7h", "\0337", "\0338", "\033[?1049h", "\033[?1049l", "\033[?47h", "\033[?47l",
	"\xe6\x97\xa5\xe6\x9c\xac", "\033D", "\033M", "\033E", "\033[S", "\033[T", "\033[5S", "\033[?2026h", "\033[?2026l",
	"\r\n", "\r\n", "\r\n", "\n\n\n\n\n\n\n\n",
};
int main(int argc, char **argv) {
	int rounds = argc > 1 ? atoi(argv[1]) : 300, r, i, k, n;
	static char buf[1 << 16];
	setlocale(LC_CTYPE, "C.UTF-8"); selinit();
	/* 0: a row kept in the scrollback comes back cell for cell */
	for (r = 0; r < 20000; r++) {
		static Glyph in[600], out[600]; static PRow *p; size_t size; int len = rnd() % 600, same, cut;
		Glyph g = { .u = 'a' };
		for (i = 0; i < len; i++) {
			if (rnd() % (1 + rnd() % 40) == 0) { g.mode = rnd() & 0xffff; g.fg = rnd(); g.bg = rnd(); g.decor = rnd(); }
			k = rnd() % 20; g.u = k < 14 ? 32 + rnd() % 95 : k < 16 ? rnd() % 256 : k < 19 ? rnd() % 0x110000 : rnd();
			in[i] = g;
		}
		if (!p) p = malloc(PROOM(600));
		size = hpack(p, in, len);
		if (size > PROOM(len) || size != PSIZE(p->nbytes) || size % 4) FAIL("pack: size");
		cut = rnd() % 4 ? len : rnd() % (len + 1);
		if (hunpack(p, out, cut) != cut || p->len != len) FAIL("pack: length");
		for (i = 0, same = 1; i < cut; i++) same &= in[i].u == out[i].u && in[i].mode == out[i].mode && in[i].fg == out[i].fg && in[i].bg == out[i].bg && in[i].decor == out[i].decor;
		if (!same || (len && p->mode0 != in[0].mode)) FAIL("pack: cells differ");
	}
	/* 1: rows scrolled off are the scrollback, in order */
	tnew(80, 24);
	for (i = 0; i < 500; i++) { n = sprintf(buf, "line %d\r\n", i); feed(buf, n); }
	if (term.histn != 500 - 23) FAIL("histn %d", term.histn);
	for (i = 0; i < term.histn; i++) { sprintf(buf, "line %d", i); for (k = 0; buf[k]; k++) if (HLINE(i - term.histn)[k].u != (Rune)buf[k]) FAIL("hist row %d", i); }
	kscroll(10); if (TLINE(0)[5].u != HLINE(-10)[5].u || term.scr != 10) FAIL("view");
	kscroll(100000); if (term.scr != term.histn) FAIL("view top");
	feed("x\r\n", 3); if (term.scr != term.histn) FAIL("view kept %d %d", term.scr, term.histn);
	kscroll(-100000); if (term.scr) FAIL("view bottom");
	feed("\033[3J", 4); if (term.histn) FAIL("3J");
	/* a cleared one is let go, in the middle of the ring too, and fills again */
	for (r = 0; r < 60; r++) {
		int old = rnd() % 3000, more = 24 + rnd() % 3000, kept;
		for (i = 0; i < old; i++) feed("old\r\n", 5);
		feed("\033[3J", 4);
		for (i = 0; i < more; i++) { n = sprintf(buf, "new %d\r\n", i); feed(buf, n); }
		if (r % 2) trest();
		if (r % 3) while (tpack()) ;
		kept = blocks();
		if (r % 2 && (kept - 2) * HROWS >= term.histn) FAIL("%d blocks kept for %d", kept, term.histn);
		for (i = 0; i < term.histn && i < more - 24; i++) { sprintf(buf, "new %d", more - 24 - i); for (k = 0; buf[k]; k++) if (HLINE(-1 - i)[k].u != (Rune)buf[k]) FAIL("round %d: row %d is not %s", r, i, buf); }
		if (r % 7 == 0) { feed("\033[3J", 4); trest(); if (blocks()) FAIL("not empty"); }
	}
	feed("\033[3J", 4); trest();
	/* ring wraps */
	for (i = 0; i < HISTSIZE + 700; i++) { n = sprintf(buf, "L%d\r\n", i); feed(buf, n); }
	if (term.histn != HISTSIZE) FAIL("ring");
	sprintf(buf, "L%d", HISTSIZE + 700 - 24); if (HLINE(-1)[1].u != (Rune)buf[1] || HLINE(-1)[strlen(buf)-1].u != (Rune)buf[strlen(buf)-1]) FAIL("ring newest");
	/* 2: resizing keeps every line's text and the cursor's place in its line */
	for (r = 0; r < rounds; r++) {
		Rune *before; int nb, lb, cb, ca, la, steps, col = 20 + rnd() % 150, row = 5 + rnd() % 50;
		tnew(col, row); selinit();
		n = 20 + rnd() % 400;
		for (i = 0; i < n; i++) {
			int len = rnd() % 4 ? rnd() % 60 : rnd() % 500, m = 0;
			for (k = 0; k < len; k++) {
				if (rnd() % 9 == 0) { memcpy(buf + m, "\xe6\x97\xa5", 3); m += 3; }
				else buf[m++] = (rnd() % 7 == 0 && k + 1 < len) ? ' ' : 'a' + rnd() % 26;
			}
			if (i + 1 < n) { buf[m++] = '\r'; buf[m++] = '\n'; } else if (m == 0 || buf[m-1] == ' ') buf[m++] = '$';
			feed(buf, m);
		}
		if (r % 3 == 0) feed("\033[?1049h", 8);  /* resized while a full-screen program is up */
		if (r % 3 == 0) { feed("\033[?1049l", 8); extract(&cb); feed("\033[?1049h", 8); }
		lb = extract(&cb); if (r % 3 == 0) { feed("\033[?1049l", 8); lb = extract(&cb); feed("\033[?1049h", 8); }
		nb = ntext; before = malloc(nb * sizeof(Rune)); memcpy(before, text, nb * sizeof(Rune));
		steps = 1 + rnd() % 6;
		for (k = 0; k < steps; k++) {
			int ncol = rnd() % 5 ? 4 + rnd() % 200 : term.col, nrow = 2 + rnd() % 60;
			int ox = term.c.x, oy = term.c.y, os = term.c.state, oc = term.col, om = term.line[term.c.y][term.c.x].mode, om1 = term.c.x ? term.line[term.c.y][term.c.x-1].mode : 0;
			if (rnd() % 4 == 0) kscroll(rnd() % 50);
			if (rnd() % 2) while (tpack()) ;
			tresize(ncol, nrow); touchall();
			/* what is left of it is done in part, or not, when the next one comes */
			while (rnd() % 3) if (!twrapsome(1 + rnd() % 200)) break;
			if (k + 1 < steps && rnd() % 2) { touchall(); if (rnd() % 3 == 0) kscroll(rnd() % 90); continue; }
			if (r % 3 == 0) feed("\033[?1049l", 8);
			la = extract(&ca);
			if (term.histn == HISTSIZE) break;  /* the oldest rows were dropped */
			if (ntext != nb || memcmp(text, before, nb * sizeof(Rune))) {
				for (i = 0; i < MIN(nb, ntext) && text[i] == before[i]; i++);
				{ int j; fprintf(stderr,"B:"); for (j=MAX(i-70,0); j<MIN(i+30,nb); j++) fputc(before[j]<128?before[j]:'#',stderr); fprintf(stderr,"\nA:"); for (j=MAX(i-70,0); j<MIN(i+30,ntext); j++) fputc(text[j]<128?text[j]:'#',stderr); fprintf(stderr,"\n"); }
				FAIL("round %d step %d: text differs at %d of %d/%d (to %dx%d)", r, k, i, nb, ntext, ncol, nrow);
			}
			if (ca != cb && r % 3) fprintf(stderr, "was x %d y %d st %d col %d mode %x prev %x; now x %d y %d st %d mode %x\n", ox, oy, os, oc, om, om1, term.c.x, term.c.y, term.c.state, term.line[term.c.y][term.c.x].mode);
			if (ca != cb && r % 3) FAIL("round %d step %d: cursor at %d, was %d (to %dx%d)", r, k, ca, cb, ncol, nrow);
			if (r % 3 == 0) feed("\033[?1049h", 8);
		}
		free(before);
	}
	/* 3: everything mixed, for the address checker */
	for (r = 0; r < rounds; r++) {
		tnew(10 + rnd() % 120, 3 + rnd() % 40); selinit();
		for (i = 0; i < 400; i++) {
			unsigned t = rnd() % 100; int m = 0;
			if (t < 45) { n = 1 + rnd() % 200; for (k = 0; k < n; k++) buf[m++] = 0x20 + rnd() % 95; feed(buf, m); }
			else if (t < 80) { const char *p = pieces[rnd() % (sizeof(pieces) / sizeof(*pieces))]; feed(p, strlen(p)); }
			else if (t < 84) tresize(1 + rnd() % 150, 1 + rnd() % 50);
			else if (t < 86) { trest(); if (t < 85) while (tpack()) ; }
			else if (t < 88) {
				/* where the scroll bar is dragged to */
				int to = rnd() % 3 ? rnd() % 300 : INT_MAX / 2, back = 0, all;
				tscrollto(to);
				if ((all = tscrollback(&back)) && (all != term.histn || back != MIN(to, all)))
					FAIL("round %d: scrolled to %d of %d, not %d", r, back, all, to);
			}
			else if (t < 89) kscroll((int)(rnd() % 80) - 40);
			else if (t < 93) selstart(rnd() % term.col, rnd() % term.row, rnd() % 3);
			else if (t < 97) selextend(rnd() % term.col, rnd() % term.row, 1 + rnd() % 2, rnd() % 2);
			else if (t < 99) free(getsel());
			else ttywrite("a", 0, 1);
			touchall(); draw();
		}
	}
	puts("ok");
	return 0;
}
