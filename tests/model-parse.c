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

int main(void) {
	if (!setlocale(LC_CTYPE, "C.UTF-8")) { fprintf(stderr, "no UTF-8 locale\n"); return 1; }
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, ptys)) { perror("socketpair"); return 1; }
	ttyuse(ptys[0]);
	selinit();
	tnew(80, 24);
	colours();
	privates();
	notprinted();
	replies();
	if (!fails) puts("model-parse: sequences are understood, left out and answered as they should be");
	return fails != 0;
}
