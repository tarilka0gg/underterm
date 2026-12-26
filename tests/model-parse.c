/*
 * What programs send and what they are answered: colours and underlines with
 * their parts after colons, long sequences, private forms that are not to be
 * taken for others, strings and unknown sequences that must not be printed.
 */
#include <sys/socket.h>
#include "stubs3.h"
int gr_image_count(void) { return 0; }
int xstartdraw(void) { return 0; }
void xfinishdraw(void) {}
void xdrawtoast(void) {}
int xbarcells(int moved) { return 0; }
void xdrawbar(int y1, int y2, int moved) {}
void xdrawline_back(Line a, int b, int c, int d) {}
void xdrawcursor(int a, int b, Glyph c, int d, int e, Glyph f) {}
void xscroll(int a, int b, int c) {}

static int fails, ptys[2];
static void expect(const char *what, int ok) { if (!ok) { fprintf(stderr, "model-parse: %s\n", what); fails++; } }
static void put(const char *s) { twrite(s, strlen(s), 0); }
/* a clean terminal, s written to it */
static void fresh(const char *s) { put("\033c"); put(s); }
/* what s is answered with */
static const char *answer(const char *s) {
	static char buf[4096]; ssize_t n;
	put(s);
	n = recv(ptys[1], buf, sizeof(buf) - 1, MSG_DONTWAIT);
	buf[n > 0 ? n : 0] = 0;
	return buf;
}
static int answers(const char *s, const char *want) {
	const char *got = answer(s);
	if (!strcmp(got, want)) return 1;
	fprintf(stderr, "model-parse: \"%s\" is answered \"%s\"\n", s + 1, *got ? got + 1 : got);
	return 0;
}
static int blank(void) {
	int x, y;
	for (y = 0; y < term.row; y++) for (x = 0; x < term.col; x++) if (term.line[y][x].u != ' ') return 0;
	return 1;
}
#define A term.c.attr

static void colours(void) {
	fresh("\033[4;31m");
	expect("4;31 is underlined and red", (A.mode & ATTR_UNDERLINE) && A.fg == 1);
	fresh("\033[4;3m");
	expect("4;3 is underlined and italic", (A.mode & ATTR_UNDERLINE) && (A.mode & ATTR_ITALIC) && tgetdecorstyle(&A) == 0);
	fresh("\033[4:3m");
	expect("4:3 is a curly underline, not italic", tgetdecorstyle(&A) == UNDERLINE_CURLY && !(A.mode & ATTR_ITALIC));
	fresh("\033[4:3;31m");
	expect("4:3;31 is curly and red", tgetdecorstyle(&A) == UNDERLINE_CURLY && A.fg == 1);
	fresh("\033[4:3m\033[4:0m");
	expect("4:0 takes the underline off", !(A.mode & ATTR_UNDERLINE));
	fresh("\033[4:3;58:2::10:20:30;1m");
	expect("58:2::r:g:b", tgetdecorcolor(&A) == TRUECOLOR(10, 20, 30) && (A.mode & ATTR_BOLD));
	fresh("\033[58:2:10:20:30m");
	expect("58:2:r:g:b", tgetdecorcolor(&A) == TRUECOLOR(10, 20, 30));
	fresh("\033[38:5:99;48:2::1:2:3m");
	expect("38:5:n;48:2::r:g:b", A.fg == 99 && A.bg == TRUECOLOR(1, 2, 3));
	fresh("\033[38;5;99;48;2;1;2;3;7m");
	expect("38;5;n;48;2;r;g;b;7", A.fg == 99 && A.bg == TRUECOLOR(1, 2, 3) && (A.mode & ATTR_REVERSE));
	fresh("\033[0;1;3;4;38;2;1;2;3;48;2;4;5;6;58;2;7;8;9;9m");
	expect("20 parameters", A.fg == TRUECOLOR(1, 2, 3) && A.bg == TRUECOLOR(4, 5, 6) && tgetdecorcolor(&A) == TRUECOLOR(7, 8, 9) && (A.mode & ATTR_STRUCK));
	fresh("\033[31;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;0;32mx");
	expect("40 parameters: still a sequence", term.line[0][0].u == 'x' && term.line[0][1].u == ' ');
	fresh("\033[38m\033[38;2m\033[38;2;1m\033[38:2m\033[38:9:9m\033[48:2:999:1:1mx");
	expect("colours cut short", A.fg == defaultfg && A.bg == defaultbg);
}

static void privates(void) {
	fresh("\033[?4m\033[>4;2m\033[>4m");
	expect("CSI ? 4 m and CSI > 4 m are not an underline", A.mode == 0);
	fresh("\033[5;5H\0337\033[8;8H\033[?1049s\033[9;9H\0338");
	expect("CSI ? s does not save the cursor", term.c.x == 4 && term.c.y == 4);
	fresh("\033[?5W\033[?1;2r\033[=1;1x\033[<1;1;1M");
	expect("unknown private forms do nothing", term.bot == term.row - 1 && blank());
	fresh("\033[99999999999999999999B");
	expect("a huge number is a large one", term.c.y == term.row - 1);
	fresh("\033[4294967297;5H");
	expect("a number over 32 bits does not wrap", term.c.y == term.row - 1);
	fresh("\033[3\030Ax");
	expect("CAN gives a sequence up", term.line[0][0].u == 'A' && term.line[0][1].u == 'x');
}

static void notprinted(void) {
	static const char *s[] = { "\033 F", "\033 G", "\033$(C", "\033-A", "\033%G", "\033#6",
		"\033Xa string\033\\", "\033^private\033\\", "\033_other\033\\", "\033P+q544e\033\\", "\033P$qm\033\\",
		"\033]9;4;1;50\033\\", "\033]777;notify;a;b\007", "\033]1337;x=y\007", "\033]66;s=2;big\007",
		"\033]2;title \xc2\x9c more\007", "\033]0;\xc2\x85\xc2\x90\007", "\033]8;;http://a/\xc2\x9f\007\033]8;;\007",
		"\033[?2027h", "\033[?2031h", "\033[?2048h", "\033[>4;1m", "\033[!p", "\033[1$}", "\033[1\"q", "\033[22;0;0t", "\033[23;0;0t",
		"\033[?996n", "\033[>c", "\033[=c", "\033[?2027$p", "\033[>0q", "\033[1;1'z", "\033[2'{", };
	int i;
	for (i = 0; i < LEN(s); i++) {
		fresh(s[i]);
		if (!blank() || term.esc) { fprintf(stderr, "model-parse: \"ESC%s\" is printed, or does not end\n", s[i] + 1); fails++; }
		answer("");
	}
}

static void replies(void) {
	fresh("\033[3;7H"); answer("");
	expect("cursor place", answers("\033[6n", "\033[3;7R"));
	expect("cursor place, private form", answers("\033[?6n", "\033[?3;7R"));
	expect("status", answers("\033[5n", "\033[0n"));
	expect("attributes", answers("\033[c\033[0c", "\033[?6c\033[?6c"));
	expect("nothing for DA2 and DA3", answers("\033[>c\033[=c", ""));
	expect("name", answers("\033[>q", "\033P>|underterm(0)\033\\"));
	expect("name, as asked by most", answers("\033[>0q", "\033P>|underterm(0)\033\\"));
	expect("keyboard flags", answers("\033[?u", "\033[?0u"));
}

/* cmdfd is a terminal whose foreground group is ours, or the socket again */
static void behind(int on) {
	static int sock = -1, slave; int m; char *name;
	if (!on) { close(cmdfd); close(slave); cmdfd = sock; return; }
	sock = cmdfd;
	signal(SIGHUP, SIG_IGN); /* it is closed again */
	setsid();
	if ((m = posix_openpt(O_RDWR | O_NOCTTY)) < 0 || grantpt(m) || unlockpt(m) || !(name = ptsname(m)) || (slave = open(name, O_RDWR)) < 0) { perror("model-parse: a terminal"); exit(1); }
	ioctl(slave, TIOCSCTTY, 0);
	cmdfd = m;
	expect("a terminal of our own", tcgetpgrp(cmdfd) == getpgrp());
}

static void modes(void) {
	pid_t dead; int i;
	fresh(""); answer("");
	expect("modes not set", answers("\033[?1$p\033[?1003$p\033[?1049$p\033[?2004$p", "\033[?1;2$y\033[?1003;2$y\033[?1049;2$y\033[?2004;2$y"));
	expect("modes set", answers("\033[?1003;1004;1006;2004;2026;1049h\033[?1003$p\033[?1006$p\033[?1049$p\033[?2026$p\033[?25$p\033[?7$p",
		"\033[?1003;1$y\033[?1006;1$y\033[?1049;1$y\033[?2026;1$y\033[?25;1$y\033[?7;1$y"));
	expect("modes not known", answers("\033[?2027$p\033[?31337$p\033[99$p", "\033[?2027;0$y\033[?31337;0$y\033[99;0$y"));
	put("\033[?25l\033[?1h\033=\033[4h");
	fresh("");
	expect("ESC c turns every mode off", winmode == 0 && !IS_SET(MODE_ALTSCREEN) && !IS_SET(MODE_INSERT) && !term.sync);
	fresh("\033[5;10r\033[?6h\033[?7l\033[4h\033[?1h\033[?25l\033[1;31mabc\033[!p");
	expect("CSI ! p", winmode == 0 && term.bot == term.row - 1 && IS_SET(MODE_WRAP) && !IS_SET(MODE_INSERT) && A.mode == 0 && A.fg == defaultfg && term.line[4][0].u == 'a');

	/* a program that is gone, and one that is not (this one) */
	if (!(dead = fork())) { setpgid(0, 0); _exit(0); }
	waitpid(dead, NULL, 0);
	put("\033c$ gh dash\033[>1u\033[?1049h\033[>1u\033[?1003;1006;1004h\033[?25l\033[5;9r\033[31mtext");
	for (i = 0; i < OWN_COUNT; i++) term.owner[i] = getpgrp();
	put("\033]133;A\007");
	expect("a program that runs keeps its modes", tkbdflags() == 1 && xmodeset(MODE_MOUSEMANY) && xmodeset(MODE_FOCUS) && xmodeset(MODE_HIDE) && IS_SET(MODE_ALTSCREEN));
	for (i = 0; i < OWN_COUNT; i++) term.owner[i] = dead;
	expect("the keyboard of a killed one", tkbdflags() == 0);
	expect("the mouse and focus of a killed one", !xmodeset(MODE_MOUSE | MODE_MOUSESGR | MODE_FOCUS));
	expect("the screen stays until the next prompt", IS_SET(MODE_ALTSCREEN) && xmodeset(MODE_HIDE));
	put("\033]133;A\007");
	expect("and then goes", !IS_SET(MODE_ALTSCREEN) && !xmodeset(MODE_HIDE) && term.bot == term.row - 1 && A.fg == defaultfg && term.line[0][2].u == 'g' && term.c.x == 9);
	expect("its keyboard on the main screen too", term.kbd[0] == 0 && term.kbdn[0] == 0);
	/* the same behind ssh, script or homectl-pty: that is all there is to
	 * ask, and it runs on (the terminal of behind() is one, with this
	 * program in the foreground) */
	behind(1);
#define ON "\033[>1u\033[?1049h\033[>1u\033[?1003;1006;1004h\033[?25l"
	put("\033c\033]133;A\007$ chat" ON "text");
	tleftmodes();
	expect("behind ssh: nothing goes while it runs", tkbdflags() == 1 && xmodeset(MODE_MOUSEMANY) && xmodeset(MODE_FOCUS) && IS_SET(MODE_ALTSCREEN));
	put("\033]133;A\007");
	expect("behind ssh: all goes at the prompt", winmode == 0 && !IS_SET(MODE_ALTSCREEN) && term.kbdn[0] == 0 && term.kbdn[1] == 0);
	put("\033c" ON "\033]133;A\007");
	expect("... also at the first one", winmode == 0 && !IS_SET(MODE_ALTSCREEN) && term.kbdn[0] == 0);
	put("\033c\033]133;A\007\033]133;C\007\033[>1u\033[?1004h\033]133;A\007");
	expect("a program with marks of its own keeps its modes", tkbdflags() == 1 && xmodeset(MODE_FOCUS));
	put("\033c\033]133;A\007\033]133;C\007\033[>1u\033[?1004h\033]133;D;137\007");
	expect("until the shell says that it ended", tkbdflags() == 0 && !xmodeset(MODE_FOCUS));
	put("\033[=5u\033[?1004h\033]133;A\007");
	expect("what the shell sets for its prompt stays", tkbdflags() == 5 && xmodeset(MODE_FOCUS));
	put("\033]133;C\007\033[?1003h\033]133;D\007\033]133;A\007");
	expect("... also when the mouse of a command goes", tkbdflags() == 5 && xmodeset(MODE_FOCUS) && !xmodeset(MODE_MOUSE));
	behind(0);
	fresh("\033[?1000h");
	expect("not known who: kept", (tleftmodes(), xmodeset(MODE_MOUSEBTN)));
	fresh("");
}

static int pastes(const char *in, const char *want) {
	static char got[4096]; char buf[256]; ssize_t n;
	strcpy(buf, in);
	ttypaste(buf, strlen(buf), 1, 1);
	n = recv(ptys[1], got, sizeof(got) - 1, MSG_DONTWAIT);
	got[n > 0 ? n : 0] = 0;
	return !strcmp(got, want);
}

static void pasting(void) {
	enum { BIG = 3 << 20 };
	char *big = malloc(BIG + 12), *got = malloc(BIG + 12); size_t n = 0, i; ssize_t r; int k;
	fresh(""); answer("");
	expect("line ends are Enter once", pastes("a\nb\r\nc\n\nd\r", "a\rb\rc\r\rd\r"));
	put("\033[?2004h");
	expect("a paste is marked, and cannot end itself", pastes("a\033[201~\nrm -r x", "\033[200~a[201~\rrm -r x\033[201~"));
	/* far more than the tty takes at once: it waits, and none is lost */
	for (i = 0; i < BIG; i++) big[i] = 'a' + i % 23;
	memcpy(got, big, BIG);
	ttypaste(got, BIG, 1, 1);
	expect("a large paste waits", ttywaiting());
	put("\033[5n");
	for (k = 0; n < BIG + 16 && k < 100000; k++) {
		ttyflush();
		r = recv(ptys[1], got + (n < BIG ? n : 0), n < BIG ? BIG + 12 - n : 64, MSG_DONTWAIT);
		if (r > 0) n += r;
	}
	expect("and comes whole, in order", n == BIG + 12 + 4 && !ttywaiting() && !memcmp(got + 6, big, BIG - 4096));
	/* asking for ever without reading does not take memory for ever */
	for (i = 0; i < 1000000; i++) twrite("\033[5n", 4, 0);
	expect("answers nobody reads are given up", ttyq.len <= (1 << 20) + 64);
	while (ttywaiting()) { ttyflush(); while (recv(ptys[1], got, BIG, MSG_DONTWAIT) > 0) ; }
	answer(""); fresh("");
	free(big); free(got);
}

static int copies(int x1, int y1, int x2, int y2, int type, const char *want) {
	char *g; int ok;
	selstart(x1, y1, 0); selextend(x2, y2, type, 0); selextend(x2, y2, type, 1);
	g = getsel(); ok = g && !strcmp(g, want); free(g); selclear();
	return ok;
}

static void copying(void) {
	int i;
	fresh("");
	for (i = 0; i < 79; i++) put("x");
	put(" and on\r\nnext");
	expect("a wrapped row is copied as one line", copies(77, 0, 1, 2, SEL_REGULAR, "xx and on\nne"));
	expect("a rectangle is its rows", copies(78, 0, 79, 1, SEL_RECTANGULAR, "x\n\n"));
	fresh("");
}

int main(void) {
	pid_t kid; int st;
	/* (in a child: a shell makes this process the leader of its group, which cannot have a terminal of its own) */
	if ((kid = fork())) return waitpid(kid, &st, 0) == kid && WIFEXITED(st) ? WEXITSTATUS(st) : 1;
	if (!setlocale(LC_CTYPE, "C.UTF-8")) { fprintf(stderr, "no UTF-8 locale\n"); return 1; }
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, ptys)) { perror("socketpair"); return 1; }
	ttyuse(ptys[0]);
	selinit();
	tnew(80, 24);
	colours();
	privates();
	notprinted();
	replies();
	modes();
	twrite("\033(\0", 3, 0); /* no charset: read out of bounds once */
	pasting();
	copying();
	if (!fails) puts("model-parse: sequences are understood, left out and answered as they should be");
	return fails != 0;
}
