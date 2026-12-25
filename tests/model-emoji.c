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

/*
 * A text-style emoji (❤) with U+FE0F after it takes two cells, as Unicode's
 * tables and the programs counting with them have it; without U+FE0F, or
 * after a letter, it stays as it was.
 */
static int fails;
static void expect(const char *what, int ok) { if (!ok) { fprintf(stderr, "model-emoji: %s\n", what); fails++; } }
static void put(const char *s) { twrite(s, strlen(s), 0); }
int main(void) {
	if (!setlocale(LC_CTYPE, "C.UTF-8") || wcwidth(0x65e5) != 2) { fprintf(stderr, "no UTF-8 locale\n"); return 1; }
	tnew(10, 3);
	put("a\xe2\x9d\xa4\xef\xb8\x8f" "b");            /* a ❤️ b */
	expect("❤️ is wide", term.line[0][1].u == 0x2764 && (term.line[0][1].mode & ATTR_WIDE));
	expect("its second cell", term.line[0][2].mode == ATTR_WDUMMY);
	expect("b after it", term.line[0][3].u == 'b' && term.c.x == 4);
	put("\r\n\xe2\x9d\xa4" "b");                       /* ❤ b: no U+FE0F */
	expect("plain ❤ stays narrow", !(term.line[1][0].mode & ATTR_WIDE) && term.line[1][1].u == 'b');
	put("\r\nx\xef\xb8\x8f" "y");                      /* a letter is not widened */
	expect("letter stays", !(term.line[2][0].mode & ATTR_WIDE) && term.line[2][1].u == 'y');
	put("\033[1;9H\xe2\x9d\xa4\xef\xb8\x8f");          /* in the last but one column */
	expect("❤️ at the edge", (term.line[0][8].mode & ATTR_WIDE) && term.line[0][9].mode == ATTR_WDUMMY);
	put("\033[1;10H\xe2\x98\xba\xef\xb8\x8f");          /* in the last column: no room, as it was */
	expect("last column unchanged", !(term.line[0][9].mode & ATTR_WIDE));
	put("\033[2;1H\033[1K\033[2;4H\xe6\x97\xa5\033[2;4H\033[1K\033[2;4H\xe2\x9d\xa4\xef\xb8\x8f"); /* over half a wide one */
	expect("❤️ over half a wide character", term.line[1][3].u == 0x2764 && (term.line[1][3].mode & ATTR_WIDE));
	if (!fails) puts("model-emoji: text-style emoji with U+FE0F take two cells");
	return fails != 0;
}
