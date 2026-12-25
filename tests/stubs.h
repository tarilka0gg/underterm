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
void gr_remove_cache_dir(void) {}
int gr_image_count(void) { return 0; }
void xscroll(int a, int b, int c) {}
Glyph *gr_get_glyph_underneath_image(uint32_t a, uint32_t b, int c, int d) { return NULL; }
int xtoasted(void) { return 0; }
int xoverlaid(void) { return 0; }
int xlayer(uint32_t a, uint32_t b, int c, int d, int e, int f, int g) { return 0; }
