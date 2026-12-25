/*
 * A front end that only remembers, for the tests of the frame maker: the
 * functions of win.h fill in struct front (core.c does the same for the
 * keeper). It is included after term.c by the session and by the client it
 * is compared with.
 */
#include "../frame.h"

struct front front;

char *utmp = NULL, *scroll = NULL, *stty_args = "", *vtiden = "\033[?62c", *termname = "underterm-256color";
wchar_t *worddelimiters = L" ";
int allowaltscreen = 1, allowwindowops = 0;
unsigned int tabspaces = 8, defaultfg = 258, defaultbg = 259, defaultcs = 256;
GraphicsCommandResult graphics_command_result;

/* the palette nobody has changed: any will do, as long as each differs */
static uint32_t
frontcolour(int i)
{
	return i * 0x010309u & 0xffffff;
}

static void
frontreset(void)
{
	int i;

	memset(&front, 0, sizeof(front));
	front.cursorshape = 2;
	for (i = 0; i < 260; i++)
		front.palette[i] = frontcolour(i);
}

void xsetmode(int set, unsigned int f) { MODBIT(front.mode, set, f); }
int xmodeset(unsigned int f) { return (front.mode & f) != 0; }
int xsetcursor(int n) { if (!BETWEEN(n, 0, 7)) return 1; front.cursorshape = n; return 0; }
void xbell(void) { front.bells++; }
void ttygone(void) {}
void xsettitle(char *s) { snprintf(front.title, sizeof(front.title), "%s", s ? s : ""); }
void xseticontitle(char *s) { (void)s; }

void
xloadcols(void)
{
	int i;

	for (i = 0; i < 260; i++) {
		front.palette[i] = frontcolour(i);
		front.changed[i] = 0;
	}
}

int
xsetcolorname(int i, const char *name)
{
	uint v;

	if (!BETWEEN(i, 0, 259))
		return 1;
	if (!name) {
		front.palette[i] = frontcolour(i);
		front.changed[i] = 0;
		return 0;
	}
	if (name[0] != '#' || strlen(name) != 7 || sscanf(name + 1, "%6x", &v) != 1)
		return 1;
	front.palette[i] = v;
	front.changed[i] = 1;
	return 0;
}

int
xgetcolor(int i, unsigned char *r, unsigned char *g, unsigned char *b)
{
	if (!BETWEEN(i, 0, 259))
		return 1;
	*r = front.palette[i] >> 16;
	*g = front.palette[i] >> 8;
	*b = front.palette[i];
	return 0;
}

void xclipcopy(void) {}
void xsetsel(char *s) { free(s); }
void xdrawcursor(int a, int b, Glyph c, int d, int e, Glyph f) {}
void xdrawline_back(Line a, int b, int c, int d) {}
void xdrawline_front(Line a, int b, int c, int d) {}
void xflushunder(void) {}
void xfinishdraw(void) {}
void xdrawtoast(void) {}
void xfinishimagedraw(void) {}
void xstartimagedraw(int *a, int b) {}
void xsetpointermotion(int a) {}
int xstartdraw(void) { return 0; }
void xximspot(int a, int b) {}
void xscroll(int a, int b, int c) {}
int xtoasted(void) { return 0; }
int xoverlaid(void) { return 0; }
int xlayer(uint32_t a, uint32_t b, int c, int d, int e, int f, int g) { return 0; }
int gr_image_count(void) { return 0; }
int gr_parse_command(char *a, size_t b) { return 0; }
Glyph *gr_get_glyph_underneath_image(uint32_t a, uint32_t b, int c, int d) { return NULL; }
void gr_clientcell(const Glyph *l, int x, Glyph *g) { (void)l, (void)x, (void)g; }
