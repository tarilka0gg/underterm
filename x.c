/* See LICENSE for license details. */
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <limits.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <time.h>
#include <unistd.h>
#include <libgen.h>
#include <sys/inotify.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <strings.h>
#include <wchar.h>
#include <wctype.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/cursorfont.h>
#include <X11/keysym.h>
#include <X11/Xft/Xft.h>
#include <hb.h>
#include <hb-ft.h>
#include <X11/XKBlib.h>

char *argv0;
#include "arg.h"
#include "term.h"
#include "win.h"
#include "graphics.h"

/* types used in config.h */
typedef struct {
	uint mod;
	KeySym keysym;
	void (*func)(const Arg *);
	const Arg arg;
} Shortcut;

typedef struct {
	uint mod;
	uint button;
	void (*func)(const Arg *);
	const Arg arg;
	uint  release;
} MouseShortcut;

typedef struct {
	KeySym k;
	uint mask;
	char *s;
	/* three-valued logic variables: 0 indifferent, 1 on, -1 off */
	signed char appkey;    /* application keypad */
	signed char appcursor; /* application cursor */
} Key;

/* X modifiers */
#define XK_ANY_MOD    UINT_MAX
#define XK_NO_MOD     0
#define XK_SWITCH_MOD (1<<13|1<<14)

/* function definitions used in config.h */
static void clipcopy(const Arg *);
static void copyorint(const Arg *);
static void clippaste(const Arg *);
static void numlock(const Arg *);
static void selpaste(const Arg *);
static void zoom(const Arg *);
static void zoomabs(const Arg *);
static void zoomreset(const Arg *);
static void ttysend(const Arg *);
static void scrollend(const Arg *);
static void clearhist(const Arg *);
static void wheelup(const Arg *);
static void promptjump(const Arg *);
void search(const Arg *);
static void wheeldown(const Arg *);
static void pageup(const Arg *);
static void pagedown(const Arg *);
static void previewimage(const Arg *);
static void showimageinfo(const Arg *);
static void togglegrdebug(const Arg *);
static void dumpgrstate(const Arg *);
static void unloadimages(const Arg *);
static void toggleimages(const Arg *);

/* config.h for applying patches and the configuration. */
#include "config.h"

/* XEMBED messages */
#define XEMBED_FOCUS_IN  4
#define XEMBED_FOCUS_OUT 5

/* macros */
#define IS_SET(flag)		((win.mode & (flag)) != 0)
#define TRUERED(x)		(((x) & 0xff0000) >> 8)
#define TRUEGREEN(x)		(((x) & 0xff00))
#define TRUEBLUE(x)		(((x) & 0xff) << 8)

typedef XftDraw *Draw;
typedef XftColor Color;
typedef XftGlyphFontSpec GlyphFontSpec;

/* Purely graphic info */
typedef struct {
	int tw, th; /* tty width and height */
	int w, h; /* window width and height */
	int hborderpx, vborderpx;
	int ch; /* char height */
	int cw; /* char width  */
	int mode; /* window state/mode flags */
	int cursor; /* cursor style */
} TermWindow;

typedef struct {
	Display *dpy;
	Colormap cmap;
	Window win;
	Drawable buf;
	GlyphFontSpec *specbuf; /* font spec buffer used for rendering */
	Atom xembed, wmdeletewin, netwmname, netwmiconname, netwmpid;
	/* drag and drop (XDND): the source, its version, what we take */
	Atom xdndaware, xdndenter, xdndposition, xdndstatus, xdndleave;
	Atom xdnddrop, xdndfinished, xdndselection, xdndcopy, xdndtypelist;
	Atom xdnduris, xdndtext;
	Window xdndsrc;
	int xdndver;
	Atom xdndtype;
	struct {
		XIM xim;
		XIC xic;
		XPoint spot;
		XVaNestedList spotlist;
	} ime;
	Draw draw;
	Visual *vis;
	XSetWindowAttributes attrs;
	int scr;
	int isfixed; /* is fixed geometry? */
	int l, t; /* left and top offset */
	int gm; /* geometry mask */
} XWindow;

typedef struct {
	Atom xtarget;
	char *primary, *clipboard;
} XSelection;

/* Font structure */
#define Font Font_
typedef struct {
	int height;
	int width;
	int ascent;
	int descent;
	int badslant;
	int badweight;
	short lbearing;
	short rbearing;
	XftFont *match;
	FcFontSet *set;
	FcPattern *asked;   /* what it was asked for by */
	FcPattern *pattern; /* the same with what the configuration adds */
} Font;

/* Drawing Context */
typedef struct {
	Color *col;
	size_t collen;
	Font font, bfont, ifont, ibfont;
	GC gc;
} DC;

static inline ushort sixd_to_16bit(int);
static int xmakeglyphfontspecs(XftGlyphFontSpec *, const Glyph *, int, int, int);
static void hbunloadfonts(void);
static void xcopied(const char *);
#ifdef WAYLAND
static void wldrawpreedit(void);
#endif
static int kittykey(KeySym, KeySym, KeySym, uint, const char *, int, int);
static int xlinkclick(int, int);
static int xlinkhover(int, int, int);
static int toasttick(const struct timespec *, double *);
static int barkey(KeySym, uint);
static void dragscrolltick(double *);
static void xdrawglyphfontspecs(const XftGlyphFontSpec *, Glyph, int, int, int);
static void xdrawglyph(Glyph, int, int);
static void xdrawimages(Glyph, Line, int x1, int y1, int x2);
/*
 * Braille drawn by st itself, not from a font: on in the Wayland build, off
 * under X (where the look is left as it was) unless asked for.
 */
#ifndef NATIVE_BRAILLE
#ifdef WAYLAND
#define NATIVE_BRAILLE 1
#else
#define NATIVE_BRAILLE 0
#endif
#endif

/* bold text in one of the eight basic colours takes the bright one
 * (as st has always done; the Wayland build can turn it off in its file) */
static int boldbright = 1;
/* dim text is half way to its background, not at half its brightness
 * (which turns a colour dark and saturated); set in the Wayland build's file */
static int faintblend = 0;
/* the side of a Braille dot, as a part of the room it has */
static float brailledot = 0.45f;
/* "->", "==" and the like as the font joins them (HarfBuzz) */
static int ligatures = 1;
/* a short notice in the corner when text was copied */
static int copynotice = 1;
#ifdef __ANDROID__
static int scrollbar = 0; /* (a finger moves the text itself) */
#else
static int scrollbar = 1;
#endif
/* what opens a link that is Ctrl+clicked (the address is its argument) */
static char *linkopen = "xdg-open";
/* rows a notch of the wheel moves the view by; 0: as config.h has it */
static int wheellines = 0;

/* 0: draw cells whole, 1: only their background, 2: only their text */
static int drawpass = 0;
static void xdrawoneimagecell(Glyph, int x, int y);
static void xclear(int, int, int, int);
static int xgeommasktogravity(int);
static int ximopen(Display *);
static void ximinstantiate(Display *, XPointer, XPointer);
static void ximdestroy(XIM, XPointer, XPointer);
static int xicdestroy(XIC, XPointer, XPointer);
static void xinit(int, int);
static void cresize(int, int);
static void xresize(int, int);
static void xhints(void);
static int xloadcolor(int, const char *, Color *);
static int xloadfont(Font *, FcPattern *);
static void xloadfonts(const char *, double);
static int xfontopens(const char *);
static Font *xstyledfont(int);
static void xunloadfont(Font *);
static void xunloadfonts(void);
static void xsetenv(void);
static void xseturgency(int);
static int evcol(XEvent *);
static int evrow(XEvent *);

static void expose(XEvent *);
static void visibility(XEvent *);
static void unmap(XEvent *);
static void kpress(XEvent *);
static void cmessage(XEvent *);
static void resize(XEvent *);
static void focus(XEvent *);
static uint buttonmask(uint);
static int mouseaction(XEvent *, uint);
static void brelease(XEvent *);
static void bpress(XEvent *);
static void bmotion(XEvent *);
static void propnotify(XEvent *);
static void selnotify(XEvent *);
static void krelease(XEvent *);
static void xdndmessage(XClientMessageEvent *);
static void xdndreceive(Atom);
static void xuserfiles(void);
static void xnotice(const char *, int);
static void xunnotice(const char *);
static void selclear_(XEvent *);
static void selrequest(XEvent *);
static void setsel(char *, Time);
static void mousesel(XEvent *, int);
static void mousereport(XEvent *);
static char *kmap(KeySym, uint);
static int match(uint, uint);

static void run(void);
static void usage(void);

static void (*handler[LASTEvent])(XEvent *) = {
	[KeyPress] = kpress,
	[KeyRelease] = krelease,
	[ClientMessage] = cmessage,
	[ConfigureNotify] = resize,
	[VisibilityNotify] = visibility,
	[UnmapNotify] = unmap,
	[Expose] = expose,
	[FocusIn] = focus,
	[FocusOut] = focus,
	[MotionNotify] = bmotion,
	[ButtonPress] = bpress,
	[ButtonRelease] = brelease,
/*
 * Uncomment if you want the selection to disappear when you select something
 * different in another window.
 */
/*	[SelectionClear] = selclear_, */
	[SelectionNotify] = selnotify,
/*
 * PropertyNotify is only turned on when there is some INCR transfer happening
 * for the selection retrieval.
 */
	[PropertyNotify] = propnotify,
	[SelectionRequest] = selrequest,
};

/* Globals */
static DC dc;
static XWindow xw;
static XSelection xsel;
static TermWindow win;
static unsigned int mouse_col = 0, mouse_row = 0;

/* Font Ring Cache */
enum {
	FRC_NORMAL,
	FRC_ITALIC,
	FRC_BOLD,
	FRC_ITALICBOLD,
	FRC_COLOR = 4 /* an emoji, looked up in a colour font */
};

typedef struct {
	XftFont *font;
	int flags;
	Rune unicodep;
} Fontcache;

/* Fontcache is an array now. A new font will be appended to the array. */
static Fontcache *frc = NULL;
static int frclen = 0;
static int frccap = 0;
static char *usedfont = NULL;
static double usedfontsize = 0;
static double defaultfontsize = 0;

static char *opt_class = NULL;
static char **opt_cmd  = NULL;
static char *opt_embed = NULL;
static char *opt_font  = NULL;
static char *opt_geom  = NULL;
static char *opt_io    = NULL;
static char *opt_line  = NULL;
static char *opt_name  = NULL;
static char *opt_title = NULL;

static uint buttons; /* bit field of pressed buttons */
static int linkclick; /* the press opened a link: its release does nothing */
static uint heldkey; /* the key last pressed, while it is held (X11) */

#include "settings.h"
#include "settle.h"

void
clipcopy(const Arg *dummy)
{
	Atom clipboard;

	free(xsel.clipboard);
	xsel.clipboard = NULL;

	if (xsel.primary != NULL) {
		xsel.clipboard = xstrdup(xsel.primary);
		clipboard = XInternAtom(xw.dpy, "CLIPBOARD", 0);
		XSetSelectionOwner(xw.dpy, clipboard, xw.win, CurrentTime);
		xcopied(xsel.clipboard);
	}
}

/* Ctrl+C: copy if text is selected, else send ^C (interrupt) */
void
copyorint(const Arg *dummy)
{
	char *sel = getsel();

	if (sel != NULL && *sel != '\0') {
		free(sel);
		clipcopy(NULL);
		selclear();
	} else {
		free(sel);
		if (!kittykey('c', 'c', 'c', ControlMask, "\003", 1, 1))
			ttywrite("\003", 1, 1);
	}
}

void
clippaste(const Arg *dummy)
{
	Atom clipboard;

	clipboard = XInternAtom(xw.dpy, "CLIPBOARD", 0);
	/* what it holds comes first: it may be a picture (see selnotify) */
	XConvertSelection(xw.dpy, clipboard, XInternAtom(xw.dpy, "TARGETS", 0),
			clipboard, xw.win, CurrentTime);
}

void
selpaste(const Arg *dummy)
{
	XConvertSelection(xw.dpy, XA_PRIMARY, xsel.xtarget, XA_PRIMARY,
			xw.win, CurrentTime);
}

void
numlock(const Arg *dummy)
{
	win.mode ^= MODE_NUMLOCK;
}

void
zoom(const Arg *arg)
{
	Arg larg;

	larg.f = usedfontsize + arg->f;
	zoomabs(&larg);
}

void
zoomabs(const Arg *arg)
{
	xunloadfonts();
	xloadfonts(usedfont, arg->f);
	cresize(0, 0);
	redraw();
	xhints();
}

void
zoomreset(const Arg *arg)
{
	Arg larg;

	if (defaultfontsize > 0) {
		larg.f = defaultfontsize;
		zoomabs(&larg);
	}
}

/*
 * The wheel and Shift+PageUp/PageDown move the view through the
 * scrollback; on the alternate screen, which has none, they send what
 * they always sent.
 */
void
wheelup(const Arg *arg)
{
	if (!kscroll(arg->i ? arg->i : wheellines ? wheellines : 3))
		ttywrite("\031", 1, 1);
}

/* To the oldest row of the scrollback, or back to the screen. */
void
scrollend(const Arg *arg)
{
	kscroll(arg->i > 0 ? histsize : -histsize);
}

void
clearhist(const Arg *arg)
{
	tclearhist();
}

void
promptjump(const Arg *arg)
{
	tpromptjump(arg->i);
}

/* Starts the search in the scrollback; again: to the match before. */
void
search(const Arg *arg)
{
	if (tfinding())
		tfindgo(1);
	else
		tfind(1);
}

/*
 * A key while searching: 1 if it was for the search, 2 if it may be a
 * shortcut but nothing else.
 */
static int
searchkey(KeySym k, uint state, const char *buf, int len)
{
	int plain = !(state & (ControlMask | Mod1Mask | Mod4Mask));

	if (!tfinding())
		return 0;
	if (k == XK_Escape) {
		tfind(0);
	} else if (k == XK_Return || k == XK_KP_Enter) {
		tfindgo(state & ShiftMask ? -1 : 1);
	} else if (k == XK_Up && plain) {
		tfindgo(1);
	} else if (k == XK_Down && plain) {
		tfindgo(-1);
	} else if (k == XK_BackSpace) {
		if (plain)
			tfindtext(NULL, 0);
		else
			tfind(0), tfind(1);
	} else if (state & ControlMask && (k == XK_c || k == XK_C)) {
		char *s = getsel(); /* what was found is copied, as always */

		if (s && *s) {
			free(s);
			return 2;
		}
		free(s);
		tfind(0);
	} else if (plain && len > 0 && (uchar)buf[0] >= ' ' && buf[0] != 0177) {
		tfindtext(buf, len);
	} else {
		return 2;
	}
	return 1;
}

void
wheeldown(const Arg *arg)
{
	if (!kscroll(-(arg->i ? arg->i : wheellines ? wheellines : 3)))
		ttywrite("\005", 1, 1);
}

void
pageup(const Arg *arg)
{
	if (!kscroll(tpagerows()))
		ttywrite("\033[5;2~", 6, 1);
}

void
pagedown(const Arg *arg)
{
	if (!kscroll(-tpagerows()))
		ttywrite("\033[6;2~", 6, 1);
}

void
ttysend(const Arg *arg)
{
	ttywrite(arg->s, strlen(arg->s), 1);
}

void
previewimage(const Arg *arg)
{
	Glyph g = getglyphat(mouse_col, mouse_row);
	if (g.mode & ATTR_IMAGE) {
		uint32_t image_id = tgetimgid(&g);
		fprintf(stderr, "Clicked on placeholder %u/%u, x=%d, y=%d\n",
			image_id, tgetimgplacementid(&g), tgetimgcol(&g),
			tgetimgrow(&g));
		gr_preview_image(image_id, arg->s);
	}
}

void
showimageinfo(const Arg *arg)
{
	Glyph g = getglyphat(mouse_col, mouse_row);
	if (g.mode & ATTR_IMAGE) {
		uint32_t image_id = tgetimgid(&g);
		fprintf(stderr, "Clicked on placeholder %u/%u, x=%d, y=%d\n",
			image_id, tgetimgplacementid(&g), tgetimgcol(&g),
			tgetimgrow(&g));
		char stcommand[256] = {0};
		size_t len = snprintf(stcommand, sizeof(stcommand), "%s -e less", argv0);
		if (len > sizeof(stcommand) - 1) {
			fprintf(stderr, "Executable name too long: %s\n",
				argv0);
			return;
		}
		gr_show_image_info(image_id, tgetimgplacementid(&g),
				   tgetimgcol(&g), tgetimgrow(&g),
				   tgetisclassicplaceholder(&g),
				   tgetimgdiacriticcount(&g), argv0);
	}
}

void
togglegrdebug(const Arg *arg)
{
	graphics_debug_mode = (graphics_debug_mode + 1) % 3;
	redraw();
}

void
dumpgrstate(const Arg *arg)
{
	gr_dump_state();
}

void
unloadimages(const Arg *arg)
{
	gr_unload_images_to_reduce_ram();
}

void
toggleimages(const Arg *arg)
{
	graphics_display_images = !graphics_display_images;
	redraw();
}

int
evcol(XEvent *e)
{
	int x = e->xbutton.x - win.hborderpx;
	LIMIT(x, 0, win.tw - 1);
	return x / win.cw;
}

int
evrow(XEvent *e)
{
	int y = e->xbutton.y - win.vborderpx;
	LIMIT(y, 0, win.th - 1);
	return y / win.ch;
}

void
mousesel(XEvent *e, int done)
{
	int seltype = SEL_REGULAR;
	uint state = e->xbutton.state & ~Button1Mask, mask = selmasks[SEL_RECTANGULAR];

	/* (the keys that lead past a program may be the same) */
	if (mask && (match(mask, state) || match(mask, unforced(state))))
		seltype = SEL_RECTANGULAR;
	selextend(evcol(e), evrow(e), seltype, done);
	if (done)
		setsel(getsel(), e->xbutton.time);
}

void
mousereport(XEvent *e)
{
	int len, btn, code;
	int x = evcol(e), y = evrow(e);
	int state = e->xbutton.state;
	char buf[40];
	static int ox, oy;

	if (e->type == MotionNotify) {
		if (x == ox && y == oy)
			return;
		if (!IS_SET(MODE_MOUSEMOTION) && !IS_SET(MODE_MOUSEMANY))
			return;
		/* MODE_MOUSEMOTION: no reporting if no button is pressed */
		if (IS_SET(MODE_MOUSEMOTION) && buttons == 0)
			return;
		/* Set btn to lowest-numbered pressed button, or 12 if no
		 * buttons are pressed. */
		for (btn = 1; btn <= 11 && !(buttons & (1<<(btn-1))); btn++)
			;
		code = 32;
	} else {
		btn = e->xbutton.button;
		/* Only buttons 1 through 11 can be encoded */
		if (btn < 1 || btn > 11)
			return;
		if (e->type == ButtonRelease) {
			/* MODE_MOUSEX10: no button release reporting */
			if (IS_SET(MODE_MOUSEX10))
				return;
			/* Don't send release events for the scroll wheel */
			if (btn == 4 || btn == 5)
				return;
		}
		code = 0;
	}

	ox = x;
	oy = y;

	/* Encode btn into code. If no button is pressed for a motion event in
	 * MODE_MOUSEMANY, then encode it as a release. */
	if ((!IS_SET(MODE_MOUSESGR) && e->type == ButtonRelease) || btn == 12)
		code += 3;
	else if (btn >= 8)
		code += 128 + btn - 8;
	else if (btn >= 4)
		code += 64 + btn - 4;
	else
		code += btn - 1;

	if (!IS_SET(MODE_MOUSEX10)) {
		code += ((state & ShiftMask  ) ?  4 : 0)
		      + ((state & Mod1Mask   ) ?  8 : 0) /* meta key: alt */
		      + ((state & ControlMask) ? 16 : 0);
	}

	if (IS_SET(MODE_MOUSESGR)) {
		len = snprintf(buf, sizeof(buf), "\033[<%d;%d;%d%c",
				code, x+1, y+1,
				e->type == ButtonRelease ? 'm' : 'M');
	} else if (x < 223 && y < 223) {
		len = snprintf(buf, sizeof(buf), "\033[M%c%c%c",
				32+code, 32+x+1, 32+y+1);
	} else {
		return;
	}

	ttywrite(buf, len, 0);
}

uint
buttonmask(uint button)
{
	return button == Button1 ? Button1Mask
	     : button == Button2 ? Button2Mask
	     : button == Button3 ? Button3Mask
	     : button == Button4 ? Button4Mask
	     : button == Button5 ? Button5Mask
	     : 0;
}

int
mouseaction(XEvent *e, uint release)
{
	/* ignore Button<N>mask for Button<N> - it's set on release */
	uint state = e->xbutton.state & ~buttonmask(e->xbutton.button);

	mouse_col = evcol(e);
	mouse_row = evrow(e);

	return buttonshortcut(e->xbutton.button, state, release);
}

/*
 * The scroll bar at the window's right edge: beside the text if the padding
 * has room for it, else over the last column. It is there while the view is
 * scrolled back and while the pointer is at that edge (under X only the
 * first). Dragged, the view goes with it; once it was clicked the arrow keys,
 * Page Up and Down, Home and End move the view too, until another key.
 */
static struct {
	int drag, grab;    /* held, so many pixels under its top */
	int hover;
	int keys;
	int on, y, h, hot; /* as it was drawn last */
} bar;

/* Where it is, 0 for nowhere: x and w, and of the part to drag y and h. */
static int
bargeom(int *x, int *w, int *y, int *h)
{
	int back, n = scrollbar ? tscrollback(&back) : 0;
	int gap = MAX(win.cw / 6, 1), all = win.h - 2 * gap;

	*x = *w = *y = *h = 0;
	if (n <= 0 || all < 2 * win.ch)
		return 0;
	*w = MAX(win.cw / 2, 4);
	*x = win.w - gap - *w;
	*h = MAX((double)all * win.th / win.ch / (n + win.th / win.ch),
	         MIN(2 * win.ch, all / 2));
	*y = gap + (double)(all - *h) * (n - back) / n + 0.5;
	return 1;
}

/* Whether that is the place to take hold of it. */
static int
barat(int px)
{
	int x, w, y, h, back = 0;

	if (!bargeom(&x, &w, &y, &h))
		return 0;
	tscrollback(&back);
	/* (over the text only while it is there to be seen) */
	return px >= (back || bar.drag ? MIN(x, win.hborderpx + win.tw)
	                               : win.hborderpx + win.tw);
}

static void
barmove(int py)
{
	int x, w, y, h, back, n, gap = MAX(win.cw / 6, 1), room;

	if (!bargeom(&x, &w, &y, &h))
		return;
	n = tscrollback(&back);
	room = MAX(win.h - 2 * gap - h, 1);
	y = py - bar.grab - gap;
	LIMIT(y, 0, room);
	tscrollto(n - (int)((double)y * n / room + 0.5));
}

/* A press of the left button there: beside the part to drag, that part comes
 * to the pointer first. */
static int
barpress(XEvent *e)
{
	int x, w, y, h, back;

	bar.keys = 0;
	if (e->xbutton.button != Button1 || !barat(e->xbutton.x))
		return 0;
	tscrollback(&back);
	tscrollto(back); /* (all rows are counted from now on) */
	if (!bargeom(&x, &w, &y, &h))
		return 0;
	bar.drag = bar.keys = 1;
	bar.grab = e->xbutton.y - y;
	if (!BETWEEN(bar.grab, 0, h - 1)) {
		bar.grab = h / 2;
		barmove(e->xbutton.y);
	}
	return 1;
}

/* The pointer is there, or not any more: 1 if that changes how it looks.
 * (Only the Wayland program is told where the pointer is all the time.) */
int
barhover(int px)
{
	int was = bar.hover;

	bar.hover = px >= 0 && barat(px);
	return bar.hover != was;
}

/* A key after a click on it: 1 if it moved the view. */
static int
barkey(KeySym k, uint state)
{
	static struct timespec last;
	struct timespec now;
	int back = 0, n, by;

	if (!bar.keys || BETWEEN(k, XK_Shift_L, XK_Hyper_R))
		return 0;
	n = tscrollback(&back);
	by = k == XK_Up ? 1 : k == XK_Down ? -1 :
	     k == XK_Prior ? tpagerows() : k == XK_Next ? -tpagerows() :
	     k == XK_Home ? n : k == XK_End ? -back : 0;
	clock_gettime(CLOCK_MONOTONIC, &now);
	/* at the bottom they are the program's again, but not those of a key
	 * that is still held */
	if (!n || (state & (ShiftMask | ControlMask | Mod1Mask | Mod4Mask)) ||
	    (!by && k != XK_End) || (!back && TIMEDIFF(now, last) > 300)) {
		bar.keys = 0;
		return 0;
	}
	last = now;
	if (k == XK_Home)
		tscrollto(INT_MAX / 2);
	else
		kscroll(by);
	return 1;
}

/*
 * A selection dragged past the first or the last row: the view scrolls for as
 * long as the pointer is there, faster further out and after a while.
 */
static struct {
	int dir;           /* 1 back, -1 forward */
	struct timespec since, next;
	XEvent e;          /* where the pointer is */
} dragscroll;

static void
dragscrollat(XEvent *e)
{
	int y = e->xbutton.y, dir;

	dir = y < win.vborderpx || y <= 0 ? 1 :
	      y >= win.vborderpx + win.th || y >= win.h - 1 ? -1 : 0;
	if (dir != dragscroll.dir) {
		clock_gettime(CLOCK_MONOTONIC, &dragscroll.since);
		dragscroll.next = dragscroll.since;
		dragscroll.next.tv_nsec += 120 * 1000000L; /* not when just touched */
		dragscroll.next.tv_sec += dragscroll.next.tv_nsec / 1000000000L;
		dragscroll.next.tv_nsec %= 1000000000L;
	}
	dragscroll.dir = dir;
	dragscroll.e = *e;
}

/* Scrolls if it is time to; *timeout becomes the time to the next step. */
static void
dragscrolltick(double *timeout)
{
	struct timespec now;
	double left;
	int back = 0, n, y = dragscroll.e.xbutton.y, out;

	if (!dragscroll.dir)
		return;
	n = tscrollback(&back);
	if (!(buttons & 1) || (dragscroll.dir > 0 ? back >= n : !back))
		return;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if ((left = TIMEDIFF(dragscroll.next, now)) <= 0) {
		out = dragscroll.dir > 0 ? win.vborderpx - y :
		                           y - win.vborderpx - win.th;
		n = (1 + MAX(out, 0) / win.ch) *
		    (1 + TIMEDIFF(now, dragscroll.since) / 1000);
		kscroll(dragscroll.dir * MIN(n, tpagerows()));
		mousesel(&dragscroll.e, 0);
		left = 30;
		dragscroll.next = now;
		dragscroll.next.tv_nsec += 30 * 1000000L;
		dragscroll.next.tv_sec += dragscroll.next.tv_nsec / 1000000000L;
		dragscroll.next.tv_nsec %= 1000000000L;
	}
	*timeout = *timeout < 0 ? left : MIN(*timeout, left);
}

/*
 * What the clicks of the left button at one place come to: SNAP_WORD for the
 * second and SNAP_LINE for the third. They are timed by when they were made,
 * not by when a busy machine came to them.
 */
static int
clicksnap(XEvent *e)
{
	static Time t1, t2;
	static int n, col, row;
	struct timespec now;
	Time t = e->xbutton.time;
	int c = evcol(e), r = evrow(e), snap = 0;

	if (!t) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		t = (Time)now.tv_sec * 1000 + now.tv_nsec / 1000000;
	}
	if (n && (r != row || !BETWEEN(c - col, -1, 1)))
		n = 0;
	if (n > 1 && (uint32_t)(t - t2) <= tripleclicktimeout)
		snap = SNAP_LINE;
	else if (n && (uint32_t)(t - t1) <= doubleclicktimeout)
		snap = SNAP_WORD;
	n = MIN(n + 1, 2);
	t2 = t1;
	t1 = t;
	col = c;
	row = r;
	return snap;
}

/* The selection goes to the clipboard, unless a double click found only
 * blanks, or in a program that takes the clicks itself no word: a button of
 * it that is clicked quickly does not take the place of what was copied. */
static void
copysel(int snap, int clicks)
{
	char *s = getsel(), *p;
	Rune r;
	size_t l;
	int word = 0, any = 0;

	if (!s)
		return;
	for (p = s; *p && (l = utf8decode(p, &r, strlen(p))); p += l) {
		any |= r != ' ' && r != '\n';
		word |= r < 0x80 ? isalnum(r) != 0 :
		        r > 0xbf && !BETWEEN(r, 0x2000, 0x2bff) &&
		        !BETWEEN(r, 0xe000, 0xf8ff) && r < 0xf0000;
	}
	free(s);
	if (!snap || (clicks ? word : any))
		xclipcopy();
}

/* Whether a character is drawn to be a scroll bar or a border. */
static int
isframe(Rune u)
{
	return BETWEEN(u, 0x2500, 0x259f) || BETWEEN(u, 0x1fb00, 0x1fbaf);
}

/*
 * In mouse mode a left click still starts a selection, but one that ends
 * where it began (a click or a touchpad tap, no drag) goes to the
 * application instead: clicks work in TUIs, drags still select. Two clicks
 * do both, the word is copied as well. A drag that starts on a line or a
 * block is the application's, if it asked for drags: its scroll bar, or the
 * border between two parts of it.
 */
static XEvent b1press;
static int b1click, b1app, b1snap;

void
bpress(XEvent *e)
{
	int btn = e->xbutton.button;

	if (1 <= btn && btn <= 11)
		buttons |= 1 << (btn-1);
	if (barpress(e))
		return;
	if (IS_SET(MODE_MOUSE))
		tleftmodes();

	/* Ctrl+click on a link opens it, whatever the program asked for */
	if (btn == Button1 && (e->xbutton.state & ControlMask) &&
	    !(e->xbutton.state & ShiftMask) && xlinkclick(evcol(e), evrow(e))) {
		linkclick = 1;
		return;
	}

	/* left button always selects, even when the application grabs the mouse */
	if (IS_SET(MODE_MOUSE) && btn != Button1 && !forced(e->xbutton.state)) {
		mousereport(e);
		return;
	}

	if (mouseaction(e, 0))
		return;

	if (btn == Button1) {
		b1click = IS_SET(MODE_MOUSE) && !forced(e->xbutton.state);
		if (b1click)
			b1press = *e;
		dragscroll.dir = 0;
		b1snap = clicksnap(e);
		if (b1click && (IS_SET(MODE_MOUSEMOTION) || IS_SET(MODE_MOUSEMANY)) &&
		    isframe(getglyphat(evcol(e), evrow(e)).u)) {
			b1click = 0;
			b1app = 1;
			selclear();
			mousereport(e);
			return;
		}
		selstart(evcol(e), evrow(e), b1snap);
	}
}

/* A dropped file list (text/uri-list) as shell words: a file:// address
 * becomes its path, quoted where the shell would split or expand it.
 * out has room for 6 * len + 8 bytes. */
static size_t
droppaths(const char *in, size_t len, char *out)
{
	const char *p = in, *end = in + len, *nl, *a, *b;
	char *w, *dec = xmalloc(len + 1);
	size_t n = 0, m, k;
	int quote;

	for (; p < end; p = nl + 1) {
		if (!(nl = memchr(p, '\n', end - p)))
			nl = end;
		a = p, b = nl;
		while (b > a && (b[-1] == '\r' || b[-1] == ' '))
			b--;
		if (a == b || *a == '#')
			continue;
		if (b - a > 7 && !strncmp(a, "file://", 7)) {
			a += 7;
			while (a < b && *a != '/')	/* the host, if any */
				a++;
			/* with %XX decoded */
			w = dec;
			for (m = 0; a < b; a++) {
				int c = 0;

				if (*a == '%' && b - a > 2 && isxdigit((uchar)a[1]) &&
				    isxdigit((uchar)a[2])) {
					char hex[3] = { a[1], a[2], 0 };
					c = strtol(hex, NULL, 16);
				}
				if (c) {	/* %00 is kept as it is */
					w[m++] = c;
					a += 2;
				} else {
					w[m++] = *a;
				}
			}
		} else {
			w = (char *)a, m = b - a;
		}
		if (!m)
			continue;
		quote = 0;
		for (k = 0; k < m; k++)
			if (!w[k] || !strchr("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
			                     "0123456789/._-+,:@%=", w[k]))
				quote = 1;
		if (n)
			out[n++] = ' ';
		if (quote)
			out[n++] = '\'';
		for (k = 0; k < m; k++) {
			if (w[k] == '\'') {
				memcpy(out + n, "'\\''", 4);
				n += 4;
			} else {
				out[n++] = w[k];
			}
		}
		if (quote)
			out[n++] = '\'';
	}
	if (n)
		out[n++] = ' ';
	free(dec);
	return n;
}

/* What was dropped on the window goes to the program as a paste: files as
 * their paths, text as it is. */
static void
dropped(const char *data, size_t len, int uris)
{
	char *buf;
	size_t n;

	if (!len)
		return;
	buf = xmalloc(6 * len + 8);
	if (uris) {
		n = droppaths(data, len, buf);
	} else {
		memcpy(buf, data, len);
		n = len;
	}
	if (n)
		ttypaste(buf, n, 1, 1);
	free(buf);
}

void
propnotify(XEvent *e)
{
	XPropertyEvent *xpev;
	Atom clipboard = XInternAtom(xw.dpy, "CLIPBOARD", 0);

	xpev = &e->xproperty;
	if (xpev->state == PropertyNewValue &&
			(xpev->atom == XA_PRIMARY ||
			 xpev->atom == clipboard)) {
		selnotify(e);
	}
}

/* ---- drag and drop, XDND ---- */

static void
xdndsend(Atom type, long l1, long l2, long l4)
{
	XEvent ev = { .xclient = {
		.type = ClientMessage, .display = xw.dpy, .window = xw.xdndsrc,
		.message_type = type, .format = 32,
		.data.l = { xw.win, l1, l2, 0, l4 },
	} };

	XSendEvent(xw.dpy, xw.xdndsrc, False, NoEventMask, &ev);
	XFlush(xw.dpy);
}

/* The best of the offered types: files, then text. */
static void
xdndpick(Atom t)
{
	if (t == xw.xdnduris)
		xw.xdndtype = t;
	else if (xw.xdndtype != xw.xdnduris &&
	         (t == xsel.xtarget || t == xw.xdndtext ||
	          (t == XA_STRING && xw.xdndtype == None)))
		xw.xdndtype = t;
}

void
xdndmessage(XClientMessageEvent *m)
{
	Atom type, *list;
	int format;
	ulong n, rem, i;

	if (m->message_type == xw.xdndenter) {
		xw.xdndsrc = m->data.l[0];
		xw.xdndver = (ulong)m->data.l[1] >> 24;
		xw.xdndtype = None;
		if (m->data.l[1] & 1) {
			if (XGetWindowProperty(xw.dpy, xw.xdndsrc, xw.xdndtypelist,
			                       0, 64, False, XA_ATOM, &type, &format,
			                       &n, &rem, (uchar **)&list) == Success) {
				if (type == XA_ATOM && format == 32)
					for (i = 0; i < n; i++)
						xdndpick(list[i]);
				XFree(list);
			}
		} else {
			for (i = 2; i < 5; i++)
				xdndpick(m->data.l[i]);
		}
	} else if (m->message_type == xw.xdndposition) {
		if (m->data.l[0] != xw.xdndsrc)
			return;
		xdndsend(xw.xdndstatus, xw.xdndtype != None, 0,
		         xw.xdndtype != None ? xw.xdndcopy : None);
	} else if (m->message_type == xw.xdndleave) {
		xw.xdndsrc = None;
		xw.xdndtype = None;
	} else if (m->message_type == xw.xdnddrop) {
		if (m->data.l[0] != xw.xdndsrc)
			return;
		if (xw.xdndtype == None) {
			xdndsend(xw.xdndfinished, 0, None, 0);
			return;
		}
		XConvertSelection(xw.dpy, xw.xdndselection, xw.xdndtype,
		                  xw.xdndselection, xw.win,
		                  xw.xdndver >= 1 ? m->data.l[2] : CurrentTime);
	}
}

void
xdndreceive(Atom property)
{
	Atom type;
	int format;
	ulong n, rem;
	uchar *data;

	if (property != None &&
	    XGetWindowProperty(xw.dpy, xw.win, property, 0, 0x1000000, True,
	                       AnyPropertyType, &type, &format, &n, &rem,
	                       &data) == Success) {
		dropped((char *)data, n * format / 8, type == xw.xdnduris);
		XFree(data);
	}
	if (xw.xdndver >= 2)
		xdndsend(xw.xdndfinished, property != None, property != None ?
		         xw.xdndcopy : None, 0);
	else
		xdndsend(xw.xdndfinished, 0, 0, 0);
	xw.xdndsrc = None;
	xw.xdndtype = None;
}

void
selnotify(XEvent *e)
{
	ulong nitems, ofs, rem;
	int format;
	uchar *data;
	Atom type, incratom, property = None;
	static int incr; /* a paste in parts: 1 none came yet, 2 some did */

	incratom = XInternAtom(xw.dpy, "INCR", 0);

	ofs = 0;
	if (e->type == SelectionNotify &&
	    e->xselection.selection == xw.xdndselection) {
		xdndreceive(e->xselection.property);
		return;
	}
	if (e->type == SelectionNotify && e->xselection.target ==
	    XInternAtom(xw.dpy, "TARGETS", 0)) {
		int picture = 0, text = 0;
		ulong i;
		char *name;

		data = NULL;
		if (e->xselection.property != None &&
		    !XGetWindowProperty(xw.dpy, xw.win, e->xselection.property,
					0, 1024, True, XA_ATOM, &type, &format,
					&nitems, &rem, &data) &&
		    type == XA_ATOM && format == 32) {
			for (i = 0; i < nitems; i++) {
				Atom a = ((Atom *)data)[i];

				if (a == xsel.xtarget || a == XA_STRING)
					text = 1;
				else if ((name = XGetAtomName(xw.dpy, a))) {
					picture |= !strncmp(name, "image/", 6);
					XFree(name);
				}
			}
		}
		if (data)
			XFree(data);
		if (picture && !text)
			/* the program inside may know what to do with it */
			ttywrite("\026", 1, 1);
		else
			XConvertSelection(xw.dpy, e->xselection.selection,
					xsel.xtarget, e->xselection.selection,
					xw.win, CurrentTime);
		return;
	}
	if (e->type == SelectionNotify)
		property = e->xselection.property;
	else if (e->type == PropertyNotify)
		property = e->xproperty.atom;

	if (property == None)
		return;

	do {
		if (XGetWindowProperty(xw.dpy, xw.win, property, ofs,
					BUFSIZ/4, False, AnyPropertyType,
					&type, &format, &nitems, &rem,
					&data)) {
			fprintf(stderr, "Clipboard allocation failed\n");
			return;
		}

		if (e->type == PropertyNotify && nitems == 0 && rem == 0) {
			/*
			 * If there is some PropertyNotify with no data, then
			 * this is the signal of the selection owner that all
			 * data has been transferred. We won't need to receive
			 * PropertyNotify events anymore.
			 */
			MODBIT(xw.attrs.event_mask, 0, PropertyChangeMask);
			XChangeWindowAttributes(xw.dpy, xw.win, CWEventMask,
					&xw.attrs);
			if (incr == 2)
				ttypaste((char *)data, 0, 0, 1);
			incr = 0;
			XFree(data);
			break;
		}

		if (type == incratom) {
			/*
			 * Activate the PropertyNotify events so we receive
			 * when the selection owner does send us the next
			 * chunk of data.
			 */
			MODBIT(xw.attrs.event_mask, 1, PropertyChangeMask);
			XChangeWindowAttributes(xw.dpy, xw.win, CWEventMask,
					&xw.attrs);

			/*
			 * Deleting the property is the transfer start signal.
			 */
			XDeleteProperty(xw.dpy, xw.win, (int)property);
			XFree(data);
			incr = 1;
			return;
		}

		if (e->type == SelectionNotify)
			incr = 0;
		if (nitems)
			ttypaste((char *)data, nitems * format / 8,
			         incr ? incr == 1 : ofs == 0, !incr && rem == 0);
		if (incr)
			incr = 2;
		XFree(data);
		/* number of 32-bit chunks returned */
		ofs += nitems * format / 32;
	} while (rem > 0);

	/*
	 * Deleting the property again tells the selection owner to send the
	 * next data chunk in the property.
	 */
	XDeleteProperty(xw.dpy, xw.win, (int)property);
}

void
xclipcopy(void)
{
	clipcopy(NULL);
}

void
selclear_(XEvent *e)
{
	selclear();
}

void
selrequest(XEvent *e)
{
	XSelectionRequestEvent *xsre;
	XSelectionEvent xev;
	Atom xa_targets, string, clipboard;
	char *seltext;

	xsre = (XSelectionRequestEvent *) e;
	xev.type = SelectionNotify;
	xev.requestor = xsre->requestor;
	xev.selection = xsre->selection;
	xev.target = xsre->target;
	xev.time = xsre->time;
	if (xsre->property == None)
		xsre->property = xsre->target;

	/* reject */
	xev.property = None;

	xa_targets = XInternAtom(xw.dpy, "TARGETS", 0);
	if (xsre->target == xa_targets) {
		/* respond with the supported type */
		string = xsel.xtarget;
		XChangeProperty(xsre->display, xsre->requestor, xsre->property,
				XA_ATOM, 32, PropModeReplace,
				(uchar *) &string, 1);
		xev.property = xsre->property;
	} else if (xsre->target == xsel.xtarget || xsre->target == XA_STRING) {
		/*
		 * xith XA_STRING non ascii characters may be incorrect in the
		 * requestor. It is not our problem, use utf8.
		 */
		clipboard = XInternAtom(xw.dpy, "CLIPBOARD", 0);
		if (xsre->selection == XA_PRIMARY) {
			seltext = xsel.primary;
		} else if (xsre->selection == clipboard) {
			seltext = xsel.clipboard;
		} else {
			fprintf(stderr,
				"Unhandled clipboard selection 0x%lx\n",
				xsre->selection);
			return;
		}
		if (seltext != NULL) {
			XChangeProperty(xsre->display, xsre->requestor,
					xsre->property, xsre->target,
					8, PropModeReplace,
					(uchar *)seltext, strlen(seltext));
			xev.property = xsre->property;
		}
	}

	/* all done, send a notification to the listener */
	if (!XSendEvent(xsre->display, xsre->requestor, 1, 0, (XEvent *) &xev))
		fprintf(stderr, "Error sending SelectionNotify event\n");
}

void
setsel(char *str, Time t)
{
	if (!str)
		return;

	free(xsel.primary);
	xsel.primary = str;

	XSetSelectionOwner(xw.dpy, XA_PRIMARY, xw.win, t);
	if (XGetSelectionOwner(xw.dpy, XA_PRIMARY) != xw.win)
		selclear();
}

void
xsetsel(char *str)
{
	setsel(str, CurrentTime);
}

void
brelease(XEvent *e)
{
	int btn = e->xbutton.button;

	if (1 <= btn && btn <= 11)
		buttons &= ~(1 << (btn-1));

	if (btn == Button1) {
		dragscroll.dir = 0;
		if (bar.drag) {
			bar.drag = 0;
			return;
		}
		if (linkclick) {
			linkclick = 0;
			return;
		}
		if (b1app) {
			b1app = 0;
			if (IS_SET(MODE_MOUSE))
				mousereport(e);
			return;
		}
	}

	if (IS_SET(MODE_MOUSE) && btn != Button1 && !forced(e->xbutton.state)) {
		mousereport(e);
		return;
	}

	if (mouseaction(e, 1))
		return;
	if (btn == Button1 && b1click) {
		b1click = 0;
		if (IS_SET(MODE_MOUSE)) {
			if (b1snap) {
				mousesel(e, 1);
				copysel(b1snap, 1);
			} else {
				selclear();
			}
			mousereport(&b1press);
			mousereport(e);
			return;
		}
	}
	if (btn == Button1) {
		mousesel(e, 1);
		/* a finished selection also goes to the clipboard (Ctrl+V pastes
		 * it); a click that selected nothing leaves it as it was */
		copysel(b1snap, 0);
	}
}

void
bmotion(XEvent *e)
{
	if (bar.drag) {
		barmove(e->xbutton.y);
		return;
	}
	if (IS_SET(MODE_MOUSE))
		tleftmodes();
	if (IS_SET(MODE_MOUSE) && (b1app ||
	    (!(buttons & 1) && !forced(e->xbutton.state)))) {
		mousereport(e);
		return;
	}
	if (b1app)
		return;

	/* moved off the cell it was pressed in: a selection, not a click */
	if (b1click && (evcol(e) != evcol(&b1press) || evrow(e) != evrow(&b1press)))
		b1click = 0;
	mousesel(e, 0);
	if (buttons & 1 && !b1click)
		dragscrollat(e);
}

void
cresize(int width, int height)
{
	int col, row;

	if (width != 0)
		win.w = width;
	if (height != 0)
		win.h = height;

	col = (win.w - 2 * MAX(borderpx, padx)) / win.cw;
	row = (win.h - 2 * MAX(borderpx, pady)) / win.ch;
	col = MAX(1, col);
	row = MAX(1, row);

	win.hborderpx = padx + (win.w - 2 * padx - col * win.cw) * anysize_halign / 100;
	win.vborderpx = pady + (win.h - 2 * pady - row * win.ch) * anysize_valign / 100;

	tresize(col, row);
	xresize(col, row);
	ttyresize(win.tw, win.th);
}

void
xresize(int col, int row)
{
	win.tw = col * win.cw;
	win.th = row * win.ch;

	XFreePixmap(xw.dpy, xw.buf);
	xw.buf = XCreatePixmap(xw.dpy, xw.win, win.w, win.h,
			DefaultDepth(xw.dpy, xw.scr));
	XftDrawChange(xw.draw, xw.buf);
	xclear(0, 0, win.w, win.h);

	/* resize to new width */
	xw.specbuf = xrealloc(xw.specbuf, col * sizeof(GlyphFontSpec));
}

ushort
sixd_to_16bit(int x)
{
	return x == 0 ? 0 : 0x3737 + 0x2828 * x;
}

int
xloadcolor(int i, const char *name, Color *ncolor)
{
	XRenderColor color = { .alpha = 0xffff };

	if (!name) {
		if (BETWEEN(i, 16, 255) && !usercol[i]) { /* 256 color */
			if (i < 6*6*6+16) { /* same colors as xterm */
				color.red   = sixd_to_16bit( ((i-16)/36)%6 );
				color.green = sixd_to_16bit( ((i-16)/6) %6 );
				color.blue  = sixd_to_16bit( ((i-16)/1) %6 );
			} else { /* greyscale */
				color.red = 0x0808 + 0x0a0a * (i - (6*6*6+16));
				color.green = color.blue = color.red;
			}
			return XftColorAllocValue(xw.dpy, xw.vis,
			                          xw.cmap, &color, ncolor);
		} else
			name = usercol[i] ? usercol[i] : colorname[i];
	}

	return XftColorAllocName(xw.dpy, xw.vis, xw.cmap, name, ncolor);
}

void
xloadcols(void)
{
	int i;
	static int loaded;
	Color *cp;

	if (loaded) {
		for (cp = dc.col; cp < &dc.col[dc.collen]; ++cp)
			XftColorFree(xw.dpy, xw.vis, xw.cmap, cp);
	} else {
		dc.collen = MAX(LEN(colorname), 256);
		dc.col = xmalloc(dc.collen * sizeof(Color));
	}

	for (i = 0; i < dc.collen; i++)
		if (!xloadcolor(i, NULL, &dc.col[i])) {
			if (colorname[i])
				die("could not allocate color '%s'\n", colorname[i]);
			else
				die("could not allocate color %d\n", i);
		}
	loaded = 1;
}

int
xgetcolor(int x, unsigned char *r, unsigned char *g, unsigned char *b)
{
	if (!BETWEEN(x, 0, dc.collen - 1))
		return 1;

	*r = dc.col[x].color.red >> 8;
	*g = dc.col[x].color.green >> 8;
	*b = dc.col[x].color.blue >> 8;

	return 0;
}

int
xsetcolorname(int x, const char *name)
{
	Color ncolor;

	if (!BETWEEN(x, 0, dc.collen - 1))
		return 1;

	if (!xloadcolor(x, name, &ncolor))
		return 1;

	XftColorFree(xw.dpy, xw.vis, xw.cmap, &dc.col[x]);
	dc.col[x] = ncolor;

	return 0;
}

/*
 * Absolute coordinates.
 */
#ifndef WAYLAND
/*
 * What of the buffer differs from the window: only that is copied, so that
 * the X server and the compositor have less to do and are done sooner.
 */
static struct { int x1, y1, x2, y2; } stale = { 0, 0, INT_MAX, INT_MAX };

static void
xstale(int x1, int y1, int x2, int y2)
{
	stale.x1 = MIN(stale.x1, x1);
	stale.y1 = MIN(stale.y1, y1);
	stale.x2 = MAX(stale.x2, x2);
	stale.y2 = MAX(stale.y2, y2);
}
#else
#define xstale(x1, y1, x2, y2) ((void)0)
#endif

void
xclear(int x1, int y1, int x2, int y2)
{
	xstale(x1, y1, x2, y2);
	XftDrawRect(xw.draw,
			&dc.col[IS_SET(MODE_REVERSE)? defaultfg : defaultbg],
			x1, y1, x2-x1, y2-y1);
}

void
xhints(void)
{
	static char *name; /* the window keeps it if the setting changes */
	if (!name)
		name = xstrdup(termname);
	XClassHint class = {opt_name ? opt_name : name,
	                    opt_class ? opt_class : name};
	XWMHints wm = {.flags = InputHint, .input = 1};
	XSizeHints *sizeh;

	sizeh = XAllocSizeHints();

	sizeh->flags = PSize | PResizeInc | PBaseSize | PMinSize;
	sizeh->height = win.h;
	sizeh->width = win.w;
	sizeh->height_inc = 1;
	sizeh->width_inc = 1;
	sizeh->base_height = 2 * borderpx;
	sizeh->base_width = 2 * borderpx;
	sizeh->min_height = win.ch + 2 * borderpx;
	sizeh->min_width = win.cw + 2 * borderpx;
	if (xw.isfixed) {
		sizeh->flags |= PMaxSize;
		sizeh->min_width = sizeh->max_width = win.w;
		sizeh->min_height = sizeh->max_height = win.h;
	}
	if (xw.gm & (XValue|YValue)) {
		sizeh->flags |= USPosition | PWinGravity;
		sizeh->x = xw.l;
		sizeh->y = xw.t;
		sizeh->win_gravity = xgeommasktogravity(xw.gm);
	}

	XSetWMProperties(xw.dpy, xw.win, NULL, NULL, NULL, 0, sizeh, &wm,
			&class);
	XFree(sizeh);
}

int
xgeommasktogravity(int mask)
{
	switch (mask & (XNegative|YNegative)) {
	case 0:
		return NorthWestGravity;
	case XNegative:
		return NorthEastGravity;
	case YNegative:
		return SouthWestGravity;
	}

	return SouthEastGravity;
}

#ifndef FONTCACHE
/* (wl-port/fonts.c keeps what fontconfig answered) */
#define fontsask()
#define fontknown(pattern, rune, want) NULL
#define fonttell(pattern, rune, want, answer)
#endif

/* The pattern with what the configuration of fontconfig adds to it. */
static FcPattern *
xconfigured(FcPattern *pattern)
{
	FcPattern *configured;

	fontsask();
	if ((configured = FcPatternDuplicate(pattern))) {
		FcConfigSubstitute(NULL, configured, FcMatchPattern);
		XftDefaultSubstitute(xw.dpy, xw.scr, configured);
	}
	return configured;
}

int
xloadfont(Font *f, FcPattern *pattern)
{
	FcPattern *configured;
	FcPattern *match;
	FcResult result;
	XGlyphInfo extents;
	int wantattr, haveattr;

	/*
	 * Manually configure instead of calling XftMatchFont
	 * so that we can use the configured pattern for
	 * "missing glyph" lookups.
	 */
	if ((f->match = fontknown(pattern, 0, 0))) {
		configured = NULL; /* made when one is needed (xfallbackfont) */
	} else {
		if (!(configured = xconfigured(pattern)))
			return 1;
		match = FcFontMatch(NULL, configured, &result);
		if (!match) {
			FcPatternDestroy(configured);
			return 1;
		}
		fonttell(pattern, 0, 0, match);
		if (!(f->match = XftFontOpenPattern(xw.dpy, match))) {
			FcPatternDestroy(configured);
			FcPatternDestroy(match);
			return 1;
		}
	}

	if ((XftPatternGetInteger(pattern, "slant", 0, &wantattr) ==
	    XftResultMatch)) {
		/*
		 * Check if xft was unable to find a font with the appropriate
		 * slant but gave us one anyway. Try to mitigate.
		 */
		if ((XftPatternGetInteger(f->match->pattern, "slant", 0,
		    &haveattr) != XftResultMatch) || haveattr < wantattr) {
			f->badslant = 1;
			fputs("font slant does not match\n", stderr);
		}
	}

	if ((XftPatternGetInteger(pattern, "weight", 0, &wantattr) ==
	    XftResultMatch)) {
		if ((XftPatternGetInteger(f->match->pattern, "weight", 0,
		    &haveattr) != XftResultMatch) || haveattr != wantattr) {
			f->badweight = 1;
			fputs("font weight does not match\n", stderr);
		}
	}

	XftTextExtentsUtf8(xw.dpy, f->match,
		(const FcChar8 *) ascii_printable,
		strlen(ascii_printable), &extents);

	f->set = NULL;
	f->asked = FcPatternDuplicate(pattern);
	f->pattern = configured;

	f->ascent = f->match->ascent;
	f->descent = f->match->descent;
	f->lbearing = 0;
	f->rbearing = f->match->max_advance_width;

	f->height = f->ascent + f->descent;
	f->width = DIVCEIL(extents.xOff, strlen(ascii_printable));

	return 0;
}

/* Whether the font so named can be opened: a window is not to end over it. */
int
xfontopens(const char *name)
{
	FcPattern *pattern = name[0] == '-' ? XftXlfdParse(name, False, False)
	                                    : FcNameParse((const FcChar8 *)name);
	Font f = { 0 };
	int ok;

	if (!pattern)
		return 0;
	if ((ok = !xloadfont(&f, pattern)))
		xunloadfont(&f);
	FcPatternDestroy(pattern);
	return ok;
}

/*
 * Glyph indexes of the ASCII characters in the four main fonts, looked up
 * once: XftCharIndex for every cell of every drawn row otherwise. Stored
 * plus one (0: not looked up yet); emptied when the fonts are loaded again.
 */
static struct {
	XftFont *font;
	FT_UInt idx[128];
} asciicache[4];

static FcPattern *stylepattern; /* what the bold and italic fonts are found by */

void
xloadfonts(const char *fontstr, double fontsize)
{
	FcPattern *pattern;
	double fontval;

	memset(asciicache, 0, sizeof(asciicache));

	if (fontstr[0] == '-')
		pattern = XftXlfdParse(fontstr, False, False);
	else
		pattern = FcNameParse((const FcChar8 *)fontstr);

	if (!pattern)
		die("can't open font %s\n", fontstr);

	if (fontsize > 1) {
		FcPatternDel(pattern, FC_PIXEL_SIZE);
		FcPatternDel(pattern, FC_SIZE);
		FcPatternAddDouble(pattern, FC_PIXEL_SIZE, (double)fontsize);
		usedfontsize = fontsize;
	} else {
		if (FcPatternGetDouble(pattern, FC_PIXEL_SIZE, 0, &fontval) ==
				FcResultMatch) {
			usedfontsize = fontval;
		} else if (FcPatternGetDouble(pattern, FC_SIZE, 0, &fontval) ==
				FcResultMatch) {
			usedfontsize = -1;
		} else {
			/*
			 * Default font size is 12, if none given. This is to
			 * have a known usedfontsize value.
			 */
			FcPatternAddDouble(pattern, FC_PIXEL_SIZE, 12);
			usedfontsize = 12;
		}
		if (defaultfontsize <= 0)
			defaultfontsize = usedfontsize;
	}

	if (xloadfont(&dc.font, pattern))
		die("can't open font %s\n", fontstr);

	if (usedfontsize < 0) {
		FcPatternGetDouble(dc.font.match->pattern,
		                   FC_PIXEL_SIZE, 0, &fontval);
		usedfontsize = fontval;
		if (defaultfontsize <= 0 && fontsize == 0)
			defaultfontsize = fontval;
	}

	/* Setting character width and height. */
	win.cw = ceilf(dc.font.width * cwscale);
	win.ch = ceilf(dc.font.height * chscale);

	/* bold and italic: when something is (xstyledfont) */
	stylepattern = pattern;
}

/*
 * The font for bold, italic or both, loaded when it is asked for the first
 * time: finding and opening the three takes as long as the rest of the start.
 */
Font *
xstyledfont(int mode)
{
	Font *f = !(mode & ATTR_BOLD) ? &dc.ifont :
	          mode & ATTR_ITALIC ? &dc.ibfont : &dc.bfont;
	FcPattern *p;

	if (f->match)
		return f;
	if (!(p = FcPatternDuplicate(stylepattern)))
		die("out of memory for a font\n");
	FcPatternDel(p, FC_SLANT);
	FcPatternAddInteger(p, FC_SLANT, mode & ATTR_ITALIC ?
			FC_SLANT_ITALIC : FC_SLANT_ROMAN);
	if (mode & ATTR_BOLD) {
		FcPatternDel(p, FC_WEIGHT);
		FcPatternAddInteger(p, FC_WEIGHT, FC_WEIGHT_BOLD);
	}
	/* (a font file gone since the start: the plain one instead) */
	if (xloadfont(f, p) && xloadfont(f, stylepattern))
		die("can't open font %s\n", usedfont);
	FcPatternDestroy(p);
	return f;
}

void
xunloadfont(Font *f)
{
	if (!f->match)
		return;
	XftFontClose(xw.dpy, f->match);
	FcPatternDestroy(f->asked);
	if (f->pattern)
		FcPatternDestroy(f->pattern);
	if (f->set)
		FcFontSetDestroy(f->set);
	memset(f, 0, sizeof(*f));
}

void
xunloadfonts(void)
{
	hbunloadfonts();
	/* Free the loaded fonts in the font cache.  */
	while (frclen > 0)
		XftFontClose(xw.dpy, frc[--frclen].font);

	xunloadfont(&dc.font);
	xunloadfont(&dc.bfont);
	xunloadfont(&dc.ifont);
	xunloadfont(&dc.ibfont);
	FcPatternDestroy(stylepattern);
	stylepattern = NULL;
}

int
ximopen(Display *dpy)
{
	XIMCallback imdestroy = { .client_data = NULL, .callback = ximdestroy };
	XICCallback icdestroy = { .client_data = NULL, .callback = xicdestroy };

	xw.ime.xim = XOpenIM(xw.dpy, NULL, NULL, NULL);
	if (xw.ime.xim == NULL)
		return 0;

	if (XSetIMValues(xw.ime.xim, XNDestroyCallback, &imdestroy, NULL))
		fprintf(stderr, "XSetIMValues: "
		                "Could not set XNDestroyCallback.\n");

	xw.ime.spotlist = XVaCreateNestedList(0, XNSpotLocation, &xw.ime.spot,
	                                      NULL);

	if (xw.ime.xic == NULL) {
		xw.ime.xic = XCreateIC(xw.ime.xim, XNInputStyle,
		                       XIMPreeditNothing | XIMStatusNothing,
		                       XNClientWindow, xw.win,
		                       XNDestroyCallback, &icdestroy,
		                       NULL);
	}
	if (xw.ime.xic == NULL)
		fprintf(stderr, "XCreateIC: Could not create input context.\n");

	return 1;
}

void
ximinstantiate(Display *dpy, XPointer client, XPointer call)
{
	if (ximopen(dpy))
		XUnregisterIMInstantiateCallback(xw.dpy, NULL, NULL, NULL,
		                                 ximinstantiate, NULL);
}

void
ximdestroy(XIM xim, XPointer client, XPointer call)
{
	xw.ime.xim = NULL;
	XRegisterIMInstantiateCallback(xw.dpy, NULL, NULL, NULL,
	                               ximinstantiate, NULL);
	XFree(xw.ime.spotlist);
}

int
xicdestroy(XIC xim, XPointer client, XPointer call)
{
	xw.ime.xic = NULL;
	return 1;
}

void
xinit(int cols, int rows)
{
	XGCValues gcvalues;
	Cursor cursor;
	Window parent, root;
	pid_t thispid = getpid();
	XColor xmousefg, xmousebg;

	if (!(xw.dpy = XOpenDisplay(NULL)))
		die("can't open display\n");
	xw.scr = XDefaultScreen(xw.dpy);
	xw.vis = XDefaultVisual(xw.dpy, xw.scr);

	/* font */
	padx = padx0;
	pady = pady0;
	cursorthickness = cursorthick0;
	usedfont = (opt_font == NULL)? font : opt_font;
	xloadfonts(usedfont, 0);

	/* colors */
	xw.cmap = XDefaultColormap(xw.dpy, xw.scr);
	loadusercolors();
	xloadcols();
	watchuserfiles();

	/* adjust fixed window geometry */
	win.w = 2 * win.hborderpx + 2 * MAX(borderpx, padx) + cols * win.cw;
	win.h = 2 * win.vborderpx + 2 * MAX(borderpx, pady) + rows * win.ch;
	if (xw.gm & XNegative)
		xw.l += DisplayWidth(xw.dpy, xw.scr) - win.w - 2;
	if (xw.gm & YNegative)
		xw.t += DisplayHeight(xw.dpy, xw.scr) - win.h - 2;

	/* Events */
	xw.attrs.background_pixel = dc.col[defaultbg].pixel;
	xw.attrs.border_pixel = dc.col[defaultbg].pixel;
	xw.attrs.bit_gravity = NorthWestGravity;
	xw.attrs.event_mask = FocusChangeMask | KeyPressMask | KeyReleaseMask
		| ExposureMask | VisibilityChangeMask | StructureNotifyMask
		| ButtonMotionMask | ButtonPressMask | ButtonReleaseMask;
	xw.attrs.colormap = xw.cmap;

	root = XRootWindow(xw.dpy, xw.scr);
	if (!(opt_embed && (parent = strtol(opt_embed, NULL, 0))))
		parent = root;
	xw.win = XCreateWindow(xw.dpy, root, xw.l, xw.t,
			win.w, win.h, 0, XDefaultDepth(xw.dpy, xw.scr), InputOutput,
			xw.vis, CWBackPixel | CWBorderPixel | CWBitGravity
			| CWEventMask | CWColormap, &xw.attrs);
	if (parent != root)
		XReparentWindow(xw.dpy, xw.win, parent, xw.l, xw.t);

	memset(&gcvalues, 0, sizeof(gcvalues));
	gcvalues.graphics_exposures = False;
	dc.gc = XCreateGC(xw.dpy, xw.win, GCGraphicsExposures,
			&gcvalues);
	xw.buf = XCreatePixmap(xw.dpy, xw.win, win.w, win.h,
			DefaultDepth(xw.dpy, xw.scr));
	XSetForeground(xw.dpy, dc.gc, dc.col[defaultbg].pixel);
	XFillRectangle(xw.dpy, xw.buf, dc.gc, 0, 0, win.w, win.h);

	/* font spec buffer */
	xw.specbuf = xmalloc(cols * sizeof(GlyphFontSpec));

	/* Xft rendering context */
	xw.draw = XftDrawCreate(xw.dpy, xw.buf, xw.vis, xw.cmap);

	/* input methods */
	if (!ximopen(xw.dpy)) {
		XRegisterIMInstantiateCallback(xw.dpy, NULL, NULL, NULL,
	                                       ximinstantiate, NULL);
	}

	/* white cursor, black outline */
	cursor = XCreateFontCursor(xw.dpy, mouseshape);
	XDefineCursor(xw.dpy, xw.win, cursor);

	if (XParseColor(xw.dpy, xw.cmap, colorname[mousefg], &xmousefg) == 0) {
		xmousefg.red   = 0xffff;
		xmousefg.green = 0xffff;
		xmousefg.blue  = 0xffff;
	}

	if (XParseColor(xw.dpy, xw.cmap, colorname[mousebg], &xmousebg) == 0) {
		xmousebg.red   = 0x0000;
		xmousebg.green = 0x0000;
		xmousebg.blue  = 0x0000;
	}

	XRecolorCursor(xw.dpy, cursor, &xmousefg, &xmousebg);

	xw.xembed = XInternAtom(xw.dpy, "_XEMBED", False);
	xw.wmdeletewin = XInternAtom(xw.dpy, "WM_DELETE_WINDOW", False);
	xw.netwmname = XInternAtom(xw.dpy, "_NET_WM_NAME", False);
	xw.netwmiconname = XInternAtom(xw.dpy, "_NET_WM_ICON_NAME", False);
	XSetWMProtocols(xw.dpy, xw.win, &xw.wmdeletewin, 1);
	/* a held key repeats as presses alone, with one release at the end */
	XkbSetDetectableAutoRepeat(xw.dpy, True, NULL);

	{
		static const char *names[] = { "XdndAware", "XdndEnter",
			"XdndPosition", "XdndStatus", "XdndLeave", "XdndDrop",
			"XdndFinished", "XdndSelection", "XdndActionCopy",
			"XdndTypeList", "text/uri-list", "text/plain;charset=utf-8" };
		Atom a[LEN(names)];
		long version = 5;

		XInternAtoms(xw.dpy, (char **)names, LEN(names), False, a);
		xw.xdndaware = a[0], xw.xdndenter = a[1], xw.xdndposition = a[2];
		xw.xdndstatus = a[3], xw.xdndleave = a[4], xw.xdnddrop = a[5];
		xw.xdndfinished = a[6], xw.xdndselection = a[7], xw.xdndcopy = a[8];
		xw.xdndtypelist = a[9], xw.xdnduris = a[10], xw.xdndtext = a[11];
		XChangeProperty(xw.dpy, xw.win, xw.xdndaware, XA_ATOM, 32,
		                PropModeReplace, (uchar *)&version, 1);
	}

	xw.netwmpid = XInternAtom(xw.dpy, "_NET_WM_PID", False);
	XChangeProperty(xw.dpy, xw.win, xw.netwmpid, XA_CARDINAL, 32,
			PropModeReplace, (uchar *)&thispid, 1);

	win.mode = MODE_NUMLOCK;
	resettitle();
	xhints();
	XMapWindow(xw.dpy, xw.win);
	XSync(xw.dpy, False);

	xsel.primary = NULL;
	xsel.clipboard = NULL;
	xsel.xtarget = XInternAtom(xw.dpy, "UTF8_STRING", 0);
	if (xsel.xtarget == None)
		xsel.xtarget = XA_STRING;

	// Initialize the graphics (image display) module.
	gr_init(xw.dpy, xw.vis, xw.cmap);
}

static FT_UInt
charindex(XftFont *f, Rune rune)
{
	int i;

	if (rune >= 128)
		return XftCharIndex(xw.dpy, f, rune);
	for (i = 0; i < LEN(asciicache); i++) {
		if (asciicache[i].font == f)
			break;
		if (!asciicache[i].font) {
			asciicache[i].font = f;
			break;
		}
	}
	if (i == LEN(asciicache))
		return XftCharIndex(xw.dpy, f, rune);
	if (!asciicache[i].idx[rune])
		asciicache[i].idx[rune] = XftCharIndex(xw.dpy, f, rune) + 1;
	return asciicache[i].idx[rune] - 1;
}


/* ---- keys in the kitty keyboard protocol, for the programs that ask ---- */

static const struct { KeySym sym; unsigned int code; char final; } kittyfn[] = {
	{ XK_Escape, 27, 'u' }, { XK_Return, 13, 'u' }, { XK_Tab, 9, 'u' },
	{ XK_ISO_Left_Tab, 9, 'u' }, { XK_BackSpace, 127, 'u' },
	{ XK_Insert, 2, '~' }, { XK_Delete, 3, '~' },
	{ XK_Left, 1, 'D' }, { XK_Right, 1, 'C' }, { XK_Up, 1, 'A' }, { XK_Down, 1, 'B' },
	{ XK_Prior, 5, '~' }, { XK_Next, 6, '~' }, { XK_Home, 1, 'H' }, { XK_End, 1, 'F' },
	{ XK_Caps_Lock, 57358, 'u' }, { XK_Scroll_Lock, 57359, 'u' },
	{ XK_Num_Lock, 57360, 'u' }, { XK_Print, 57361, 'u' }, { XK_Pause, 57362, 'u' },
	{ XK_Menu, 57363, 'u' },
	{ XK_F1, 1, 'P' }, { XK_F2, 1, 'Q' }, { XK_F3, 13, '~' }, { XK_F4, 1, 'S' },
	{ XK_F5, 15, '~' }, { XK_F6, 17, '~' }, { XK_F7, 18, '~' }, { XK_F8, 19, '~' },
	{ XK_F9, 20, '~' }, { XK_F10, 21, '~' }, { XK_F11, 23, '~' }, { XK_F12, 24, '~' },
	{ XK_KP_0, 57399, 'u' }, { XK_KP_1, 57400, 'u' }, { XK_KP_2, 57401, 'u' },
	{ XK_KP_3, 57402, 'u' }, { XK_KP_4, 57403, 'u' }, { XK_KP_5, 57404, 'u' },
	{ XK_KP_6, 57405, 'u' }, { XK_KP_7, 57406, 'u' }, { XK_KP_8, 57407, 'u' },
	{ XK_KP_9, 57408, 'u' }, { XK_KP_Decimal, 57409, 'u' }, { XK_KP_Divide, 57410, 'u' },
	{ XK_KP_Multiply, 57411, 'u' }, { XK_KP_Subtract, 57412, 'u' },
	{ XK_KP_Add, 57413, 'u' }, { XK_KP_Enter, 57414, 'u' }, { XK_KP_Equal, 57415, 'u' },
	{ XK_KP_Separator, 57416, 'u' }, { XK_KP_Left, 57417, 'u' },
	{ XK_KP_Right, 57418, 'u' }, { XK_KP_Up, 57419, 'u' }, { XK_KP_Down, 57420, 'u' },
	{ XK_KP_Prior, 57421, 'u' }, { XK_KP_Next, 57422, 'u' }, { XK_KP_Home, 57423, 'u' },
	{ XK_KP_End, 57424, 'u' }, { XK_KP_Insert, 57425, 'u' }, { XK_KP_Delete, 57426, 'u' },
	{ XK_KP_Begin, 1, 'E' },
	{ XK_Shift_L, 57441, 'u' }, { XK_Control_L, 57442, 'u' }, { XK_Alt_L, 57443, 'u' },
	{ XK_Super_L, 57444, 'u' }, { XK_Hyper_L, 57445, 'u' }, { XK_Meta_L, 57446, 'u' },
	{ XK_Shift_R, 57447, 'u' }, { XK_Control_R, 57448, 'u' }, { XK_Alt_R, 57449, 'u' },
	{ XK_Super_R, 57450, 'u' }, { XK_Hyper_R, 57451, 'u' }, { XK_Meta_R, 57452, 'u' },
	{ XK_ISO_Level3_Shift, 57453, 'u' }, { XK_ISO_Level5_Shift, 57454, 'u' },
};

/* The character a key symbol stands for; 0 for one that is none. */
static uint32_t
ksymchar(KeySym k)
{
#ifdef WAYLAND
	return xkb_keysym_to_utf32(k);
#else
	if ((k >= 0x20 && k <= 0x7e) || (k >= 0xa0 && k <= 0xff))
		return k;
	if ((k & 0xff000000) == 0x01000000)
		return k & 0xffffff;
	return 0;
#endif
}

/*
 * A key, as the kitty keyboard protocol has it, when the program in the
 * window asked for the protocol: true when that was sent (or the key is
 * to send nothing), false when it goes the usual way. sym is the key as
 * typed, unshifted the same key without Shift, base the key in the first
 * layout; text is what it types; type 1 a press, 2 a repeat, 3 a release.
 */
static int
kittykey(KeySym sym, KeySym unshifted, KeySym base, uint state,
         const char *text, int len, int type)
{
	int f = tkbdflags(), i, n, fi = -1, textkey, enterlike, ismod;
	uint m = 0, mm;
	uint32_t key, shifted = 0, basech = 0, cp[16];
	char buf[256], *p = buf, *e = buf + sizeof(buf);
	const char *s;
	Rune r;
	size_t k;

	if (!f)
		return 0;
	if (state & ShiftMask)
		m |= 1;
	if (state & Mod1Mask)
		m |= 2;
	if (state & ControlMask)
		m |= 4;
	if (state & Mod4Mask)
		m |= 8;
	if (state & LockMask)
		m |= 64;
	if (state & Mod2Mask)
		m |= 128;
	for (i = 0; i < LEN(kittyfn); i++) {
		if (kittyfn[i].sym == sym) {
			fi = i;
			break;
		}
	}
	ismod = fi >= 0 && kittyfn[fi].code >= 57441;
	if (ismod || (fi >= 0 && kittyfn[fi].code >= 57358 && kittyfn[fi].code <= 57360)) {
		/* modifier and lock keys: only when all keys are asked for, with
		 * the modifiers as they are after the key */
		if (!(f & 8))
			return 1;
		if (ismod) {
			uint bit = sym == XK_Shift_L || sym == XK_Shift_R ? 1
			         : sym == XK_Control_L || sym == XK_Control_R ? 4
			         : sym == XK_Alt_L || sym == XK_Alt_R ||
			           sym == XK_Meta_L || sym == XK_Meta_R ? 2
			         : sym == XK_Super_L || sym == XK_Super_R ? 8 : 0;
			m = type == 3 ? m & ~bit : m | bit;
		}
	}
	if (type == 2 && !(f & 2))
		type = 1;

	/* what it types, as characters (none for control ones) */
	for (n = 0, k = 0; k < (size_t)len && n < (int)LEN(cp); ) {
		size_t l = utf8decode(text + k, &r, len - k);

		if (!l)
			break;
		k += l;
		if (r < 0x20 || (r >= 0x7f && r <= 0x9f)) {
			n = 0;
			break;
		}
		cp[n++] = r;
	}
	textkey = fi < 0 || (kittyfn[fi].code >= 57399 && kittyfn[fi].code <= 57416 && n > 0);
	enterlike = fi >= 0 && (kittyfn[fi].code == 13 || kittyfn[fi].code == 9 ||
	            kittyfn[fi].code == 127);
	if (fi >= 0 && !textkey) {
		key = kittyfn[fi].code;
	} else if (fi >= 0) {
		key = kittyfn[fi].code;
	} else {
		key = ksymchar(unshifted);
		if (!key && n == 1)
			key = towlower(cp[0]);
		if (!key)
			return type == 3;
	}
	mm = m & ~(64 | 128);

	if (type == 3) {
		if (!(f & 2))
			return 1;
		if ((textkey || enterlike) && !(f & 8))
			return 1;
	}
	if (!(f & 8)) {
		/* text, Enter, Tab, Backspace and keys without a number of their
		 * own (arrows, F keys) unmodified are as they always were */
		if (textkey && !(mm & ~1u))
			return 0;
		if (enterlike && !mm)
			return 0;
		if (fi >= 0 && kittyfn[fi].final != 'u' && !mm && type == 1)
			return 0;
		if (textkey)
			m = mm;	/* no lock keys with text */
	}

	p += snprintf(p, e - p, "\033[");
	if (fi < 0 || kittyfn[fi].final == 'u' || kittyfn[fi].code != 1 || m || type != 1)
		p += snprintf(p, e - p, "%u", key);
	if (textkey && fi < 0 && (f & 4)) {
		if ((m & 1) && (shifted = ksymchar(sym)) == key)
			shifted = 0;
		if ((basech = ksymchar(base)) == key)
			basech = 0;
		if (shifted || basech) {
			p += snprintf(p, e - p, ":");
			if (shifted)
				p += snprintf(p, e - p, "%u", shifted);
			if (basech)
				p += snprintf(p, e - p, ":%u", basech);
		}
	}
	s = (f & 8) && (f & 16) && type != 3 && n > 0 ? "" : NULL;
	if (m || type != 1 || s) {
		p += snprintf(p, e - p, ";%u", m + 1);
		if (type != 1)
			p += snprintf(p, e - p, ":%d", type);
	}
	if (s) {
		for (i = 0; i < n; i++)
			p += snprintf(p, e - p, "%c%u", i ? ':' : ';', cp[i]);
	}
	p += snprintf(p, e - p, "%c", fi >= 0 ? kittyfn[fi].final : 'u');
	ttywrite(buf, p - buf, 1);
	return 1;
}

/* ---- links: Ctrl+click opens one, Ctrl over one underlines it ---- */

/* the link the pointer is over while Ctrl is held: its first and last cell */
static struct { int on, x1, y1, x2, y2; } hover;

/* An address to open: of the kinds a browser or mailer takes, and a
 * file:// one only of this machine. */
static int
linkok(const char *url)
{
	static const char *ok[] = { "https://", "http://", "ftp://", "mailto:" };
	char host[256];
	const char *h, *e;
	int i;

	for (i = 0; i < LEN(ok); i++)
		if (!strncasecmp(url, ok[i], strlen(ok[i])))
			return 1;
	if (strncasecmp(url, "file://", 7))
		return 0;
	h = url + 7;
	if (!(e = strchr(h, '/')))
		return 0;
	if (e == h || (e - h == 9 && !strncasecmp(h, "localhost", 9)))
		return 1;
	return gethostname(host, sizeof(host)) == 0 &&
	       strlen(host) == (size_t)(e - h) && !strncasecmp(h, host, e - h);
}

/* The link opened by its own program, apart from us (no zombie is left). */
static void
xopenurl(const char *url)
{
	pid_t pid;

	if (!linkok(url) || !linkopen || !*linkopen)
		return;
	if ((pid = fork()) == 0) {
		setsid();
		if (fork() == 0) {
			int fd = open("/dev/null", O_RDWR);

			if (fd >= 0) {
				dup2(fd, 0);
				dup2(fd, 1);
				dup2(fd, 2);
			}
			execlp(linkopen, linkopen, url, (char *)NULL);
			_exit(127);
		}
		_exit(0);
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
}

/* Ctrl+click: the link under the pointer, if any, is opened. */
static int
xlinkclick(int col, int row)
{
	int x1, y1, x2, y2;
	char *url = tlinkat(col, row, &x1, &y1, &x2, &y2);

	if (!url)
		return 0;
	xopenurl(url);
	free(url);
	return 1;
}

/* Where the pointer is, with Ctrl held or not: the link under it is
 * underlined. True when that changed (the window is to be drawn). */
static int
xlinkhover(int col, int row, int ctrl)
{
	int x1, y1, x2, y2, on = 0;
	char *url = ctrl ? tlinkat(col, row, &x1, &y1, &x2, &y2) : NULL;

	if (url) {
		free(url);
		on = 1;
	}
	if (on == hover.on && (!on || (x1 == hover.x1 && y1 == hover.y1 &&
	    x2 == hover.x2 && y2 == hover.y2)))
		return 0;
	if (hover.on)
		tdirtrows(hover.y1, hover.y2);
	hover.on = on;
	if (on) {
		hover.x1 = x1, hover.y1 = y1, hover.x2 = x2, hover.y2 = y2;
		tdirtrows(y1, y2);
	}
	return 1;
}

/* The line under the link the pointer is over, after the text is drawn. */
static void
xdrawhover(void)
{
	int y, a, b, cols = win.tw / win.cw;
	int thick = MAX(1, (int)roundf(dc.font.height / 18.0));
	Color *fg = &dc.col[defaultfg];

	if (!hover.on)
		return;
	for (y = hover.y1; y <= hover.y2; y++) {
		a = y == hover.y1 ? hover.x1 : 0;
		b = y == hover.y2 ? hover.x2 : cols - 1;
		XftDrawRect(xw.draw, fg, win.hborderpx + a * win.cw,
		            win.vborderpx + y * win.ch + dc.font.ascent +
		            MAX(1, (int)roundf(dc.font.height / 9.0)),
		            (b - a + 1) * win.cw, thick);
	}
}

/* ---- a notice in the window's corner, for a moment ---- */

static char toast[200];
static struct timespec toastend;

void
xnotice(const char *msg, int ms)
{
	snprintf(toast, sizeof(toast), " %s ", msg);
	clock_gettime(CLOCK_MONOTONIC, &toastend);
	toastend.tv_nsec += ms % 1000 * 1000000L;
	toastend.tv_sec += ms / 1000 + toastend.tv_nsec / 1000000000L;
	toastend.tv_nsec %= 1000000000L;
#ifdef WAYLAND
	xw.need = 1;
#endif
}

/* This notice, if it is still there, goes. */
void
xunnotice(const char *msg)
{
	size_t n = strlen(msg);

	if (toast[0] && !strncmp(toast + 1, msg, n) && !strcmp(toast + 1 + n, " "))
		clock_gettime(CLOCK_MONOTONIC, &toastend);
}

/* Text went to the clipboard: say so (if the user's file does not say no). */
static void
xcopied(const char *s)
{
	char msg[48];
	size_t n = 0;

	if (!copynotice || !s)
		return;
	for (; *s; s++)
		n += ((uchar)*s & 0xc0) != 0x80;
	snprintf(msg, sizeof(msg), "Copied %zu character%s", n, n == 1 ? "" : "s");
	xnotice(msg, 1400);
}

/* True when the notice is gone now (all is drawn again); otherwise
 * *timeout is no later than when it goes. */
static int
toasttick(const struct timespec *now, double *timeout)
{
	double left;

	dragscrolltick(timeout);
	if (!toast[0])
		return 0;
	left = TIMEDIFF(toastend, (*now));
	if (left <= 0) {
		toast[0] = '\0';
		return 1;
	}
	*timeout = *timeout < 0 ? left : MIN(*timeout, left);
	return 0;
}

/* Whether something is drawn over the text at the bottom right. */
int
xtoasted(void)
{
	return toast[0] || tfinding();
}

/* Whether anything at all is drawn over the text. */
int
xoverlaid(void)
{
#ifdef WAYLAND
	if (xw.preedit && *xw.preedit)
		return 1;
#endif
	return xtoasted() || hover.on;
}

#ifndef WAYLAND
/* Whether the compositor puts this picture in the window: on X it does not. */
int
xlayer(uint32_t image_id, uint32_t placement_id, int x, int y, int cols,
		int rows, int fresh)
{
	return 0;
}
#endif

/* The search or the notice, over the bottom right of the text, in reversed
 * colours. */
void
xdrawtoast(void)
{
	char bar[320];
	Glyph g[sizeof(bar) + 1]; /* (no character has more cells than bytes) */
	XftGlyphFontSpec specs[LEN(g)];
	const char *s = toast;
	int n = 0, i = 0, cols = win.tw / win.cw, rows = win.th / win.ch;
	int x, y = rows - 1, num, w, len;
	size_t l, left;
	Rune r;

	xdrawhover();
#ifdef WAYLAND
	wldrawpreedit();
#endif
	if (tfinding()) {
		y = MIN(tfindbar(bar, sizeof(bar)), y);
		s = bar;
	}
	for (left = strlen(s); left && n < (int)LEN(g) - 1; s += l, left -= l) {
		if (!(l = utf8decode(s, &r, left)))
			break;
		w = wcwidth(r) == 2 ? 2 : 1;
		g[n++] = (Glyph){ .u = r, .mode = ATTR_REVERSE | ATTR_BOLD | (w == 2 ? ATTR_WIDE : 0),
		                  .fg = defaultfg, .bg = defaultbg };
		if (w == 2)
			g[n++] = (Glyph){ .mode = ATTR_WDUMMY };
	}
	if (!n || rows < 1)
		return;
	if (cols < n + 1) {
		/* of the search the end is shown, of a notice the beginning */
		if (cols < (tfinding() ? 2 : 10))
			return;
		if (tfinding()) {
			i = n + 1 - cols;
			i += g[i].mode & ATTR_WDUMMY && i + 1 < n;
		} else {
			n = cols - 1;
			if (g[n-1].mode & ATTR_WDUMMY) /* half of one */
				n--;
			g[n-1] = g[0]; /* a blank, made "..." */
			g[n-1].u = 0x2026;
		}
	}
	/* wide characters and others are drawn apart */
	for (x = cols - (n - i) - 1; i < n; i += len, x += len) {
		w = g[i].mode & ATTR_WIDE;
		for (len = 1; i + len < n && !(g[i+len].mode & (w ? 0 : ATTR_WIDE)) &&
				(!w || g[i+len].mode & (ATTR_WIDE | ATTR_WDUMMY)); len++)
			;
		num = xmakeglyphfontspecs(specs, g + i, len, x, y);
		xdrawglyphfontspecs(specs, g[i], num, x, y);
	}
}

static void
barcolor(XftColor *c, double part)
{
	Color *fg = &dc.col[IS_SET(MODE_REVERSE) ? defaultbg : defaultfg];
	Color *bg = &dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg];
	XRenderColor r = { .alpha = 0xffff };

	r.red = bg->color.red + (fg->color.red - bg->color.red) * part;
	r.green = bg->color.green + (fg->color.green - bg->color.green) * part;
	r.blue = bg->color.blue + (fg->color.blue - bg->color.blue) * part;
	XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &r, c);
}

/* How it is to be drawn now: 1 if that is not how it is on the screen. */
static int
barnow(int *x, int *w, int *y, int *h, int *on, int *hot)
{
	int back = 0;

	*on = bargeom(x, w, y, h) &&
	      ((tscrollback(&back) && back) || bar.hover || bar.drag);
	*hot = bar.hover || bar.drag;
	return *on != bar.on || (*on && (*y != bar.y || *h != bar.h || *hot != bar.hot));
}

/* The columns at the end of each row that have to be drawn again because it
 * was over them. */
int
xbarcells(int moved)
{
	int x, w, y, h, on, hot, end = win.hborderpx + win.tw;

	if (!bar.on || (!barnow(&x, &w, &y, &h, &on, &hot) && !moved))
		return 0;
	x = win.w - MAX(win.cw / 6, 1) - MAX(win.cw / 2, 4);
	return x < end ? (end - x + win.cw - 1) / win.cw : 0;
}

/* After the rows y1 to y2 were drawn (moved: and others moved). */
void
xdrawbar(int y1, int y2, int moved)
{
	int x, w, y, h, on, hot, change, a, b, gap = MAX(win.cw / 6, 1);
	XftColor c;

	change = barnow(&x, &w, &y, &h, &on, &hot);
	if (!on && !bar.on)
		return;
	w = MAX(win.cw / 2, 4);
	x = win.w - gap - w;
	a = y1 <= 0 || change || moved ? 0 : win.vborderpx + y1 * win.ch;
	b = y2 >= win.th / win.ch - 1 || change || moved ? win.h :
	    win.vborderpx + (y2 + 1) * win.ch;
	if (a < b && x >= win.hborderpx + win.tw)
		xclear(x, a, x + w, b);
	if (on) {
		a = MAX(a, y);
		b = MIN(b, y + h);
		if (a < b) {
			barcolor(&c, hot ? 0.7 : 0.45);
			xstale(x, a, x + w, b);
			XftDrawRect(xw.draw, &c, x, a, w, b - a);
		}
	}
	bar.on = on;
	bar.y = y;
	bar.h = h;
	bar.hot = hot;
}

/* ---- ligatures: the text of a run shaped by HarfBuzz ---- */

static struct { XftFont *xfont; hb_font_t *hb; } hbfonts[8];
static int nhbfonts;

static hb_font_t *
hbfont(XftFont *f)
{
	FT_Face face;
	int i;

	for (i = 0; i < nhbfonts; i++)
		if (hbfonts[i].xfont == f)
			return hbfonts[i].hb;
	if (nhbfonts == LEN(hbfonts) || !(face = XftLockFace(f)))
		return NULL;
	hbfonts[nhbfonts].xfont = f;
	hbfonts[nhbfonts].hb = hb_ft_font_create_referenced(face);
	return hbfonts[nhbfonts++].hb;
}

void
hbunloadfonts(void)
{
	while (nhbfonts > 0) {
		nhbfonts--;
		hb_font_destroy(hbfonts[nhbfonts].hb);
		XftUnlockFace(hbfonts[nhbfonts].xfont);
	}
}

static int
ligchar(Rune r)
{
	return r < 128 && r > ' ' && strchr("!#$%&*+-./:;<=>?@\\^_|~[](){}'\"`,", r);
}

/* The glyphs of cells [0, n) of one font and look, as the font joins them. */
static void
hbshaperun(XftGlyphFontSpec *specs, const Rune *runes, int n)
{
	static hb_buffer_t *buf;
	static const hb_feature_t nokern = { HB_TAG('k','e','r','n'), 0, 0, (unsigned)-1 };
	static FT_UInt *got;
	static int gotcap;
	hb_glyph_info_t *info;
	hb_font_t *font;
	unsigned int i, ng;
	FT_UInt space;
	int join = 0;

	for (i = 0; i + 1 < (unsigned)n && !join; i++)
		join = ligchar(runes[i]) && ligchar(runes[i + 1]);
	if (!join || !(font = hbfont(specs[0].font)))
		return;
	if (!buf)
		buf = hb_buffer_create();
	hb_buffer_clear_contents(buf);
	hb_buffer_add_utf32(buf, runes, n, 0, n);
	hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
	hb_buffer_guess_segment_properties(buf);
	hb_shape(font, buf, &nokern, 1);
	info = hb_buffer_get_glyph_infos(buf, &ng);
	if (n > gotcap) {
		gotcap = n;
		got = xrealloc(got, gotcap * sizeof(*got));
	}
	memset(got, 0, n * sizeof(*got));
	for (i = 0; i < ng; i++) {
		if (!info[i].codepoint || info[i].cluster >= (unsigned)n)
			return;	/* the font lacks something: as it was */
		if (!got[info[i].cluster])
			got[info[i].cluster] = info[i].codepoint;
	}
	/* cells joined into the glyph of one before them show nothing */
	space = charindex(specs[0].font, ' ');
	for (i = 0; i < (unsigned)n; i++)
		specs[i].glyph = got[i] ? got[i] : space;
}

/* Runs of one font and look in the specs of a row segment, shaped. */
static void
hbligatures(XftGlyphFontSpec *specs, const Rune *runes, const Glyph **cells,
            int n)
{
	int i, j;

	for (i = 0; i < n; i = j) {
		for (j = i + 1; j < n && specs[j].font && specs[j].font == specs[i].font &&
		     !ATTRCMP(*cells[j], *cells[i]) &&
		     !(cells[j]->mode & (ATTR_WIDE | ATTR_IMAGE)); j++)
			;
		if (specs[i].font && j - i >= 2 &&
		    (specs[i].font == dc.font.match || specs[i].font == dc.bfont.match ||
		     specs[i].font == dc.ifont.match || specs[i].font == dc.ibfont.match) &&
		    !(cells[i]->mode & (ATTR_WIDE | ATTR_IMAGE)))
			hbshaperun(specs + i, runes + i, j - i);
	}
}

/* Fontconfig's font for a character that the terminal's own (one of its
 * styles) lacks. */
static XftFont *
xfallbackfont(Font *font, Rune rune, int want)
{
	FcResult fcres;
	FcPattern *fcpattern, *fontpattern;
	FcFontSet *fcsets[] = { NULL };
	FcCharSet *fccharset;
	XftFont *found;
	int emoji = want & FRC_COLOR;

	if ((found = fontknown(font->asked, rune, want)))
		return found;
	if (!font->pattern && !(font->pattern = xconfigured(font->asked)))
		die("out of memory for a font\n");
	if (!font->set)
		font->set = FcFontSort(0, font->pattern, 1, 0, &fcres);
	fcsets[0] = font->set;

	/*
	 * Nothing was found in the cache. Now use some dozen of Fontconfig
	 * calls to get the font for one single character.
	 *
	 * Xft and fontconfig are design failures.
	 */
	fcpattern = FcPatternDuplicate(font->pattern);
	fccharset = FcCharSetCreate();

	FcCharSetAddChar(fccharset, rune);
	FcPatternAddCharSet(fcpattern, FC_CHARSET, fccharset);
	FcPatternAddBool(fcpattern, FC_SCALABLE, 1);
	if (emoji)
		FcPatternAddBool(fcpattern, FC_COLOR, FcTrue);

	FcConfigSubstitute(0, fcpattern, FcMatchPattern);
	FcDefaultSubstitute(fcpattern);

	/* The sorted set is trimmed: a colour font covering the same
	 * characters as an earlier one is not in it. */
	fontpattern = emoji ? FcFontMatch(0, fcpattern, &fcres)
	                    : FcFontSetMatch(0, fcsets, 1, fcpattern, &fcres);
	fonttell(font->asked, rune, want, fontpattern);
	if (!(found = XftFontOpenPattern(xw.dpy, fontpattern)))
		die("XftFontOpenPattern failed seeking fallback font: %s\n",
			strerror(errno));

	FcPatternDestroy(fcpattern);
	FcCharSetDestroy(fccharset);
	return found;
}


int
xmakeglyphfontspecs(XftGlyphFontSpec *specs, const Glyph *glyphs, int len, int x, int y)
{
	float winx = win.hborderpx + x * win.cw, winy = win.vborderpx + y * win.ch, xp, yp;
	ushort mode, prevmode = USHRT_MAX;
	Font *font = &dc.font;
	int frcflags = FRC_NORMAL, want, emoji;
	float runewidth = win.cw;
	Rune rune;
	FT_UInt glyphidx;
	int i, f, numspecs = 0;
	static Rune *runes;
	static const Glyph **cells;
	static int cap;

	if (len > cap) {
		cap = len;
		runes = xrealloc(runes, cap * sizeof(*runes));
		cells = xrealloc(cells, cap * sizeof(*cells));
	}

	for (i = 0, xp = winx, yp = winy + font->ascent; i < len; ++i) {
		/* Fetch rune and mode for current glyph. */
		rune = glyphs[i].u;
		mode = glyphs[i].mode;

		/* Skip dummy wide-character spacing: the second half of the
		 * letter before. One that lost its letter (the core leaves
		 * such a cell now and then) is drawn as a blank, not left
		 * with whatever was there. */
		if (mode == ATTR_WDUMMY &&
		    (i == 0 || (glyphs[i-1].mode & ATTR_WIDE)))
			continue;
		if (mode == ATTR_WDUMMY)
			rune = ' ';

		/* Draw spaces for image placeholders (images will be drawn
		 * separately). */
		if (mode & ATTR_IMAGE)
			rune = ' ';

		/* Braille is drawn by us (xdrawbraille): no font, the rune
		 * for a glyph, the top of the cell for a baseline */
		if (NATIVE_BRAILLE && rune >= 0x2800 && rune <= 0x28ff) {
			specs[numspecs].font = NULL;
			specs[numspecs].glyph = rune;
			specs[numspecs].x = (short)xp;
			specs[numspecs].y = (short)winy;
			xp += win.cw * ((mode & ATTR_WIDE) ? 2.0f : 1.0f);
			runes[numspecs] = rune;
			cells[numspecs] = &glyphs[i];
			numspecs++;
			continue;
		}

		/* Determine font for glyph if different from previous glyph. */
		if (prevmode != mode) {
			prevmode = mode;
			font = &dc.font;
			frcflags = FRC_NORMAL;
			runewidth = win.cw * ((mode & ATTR_WIDE) ? 2.0f : 1.0f);
			if ((mode & ATTR_ITALIC) && (mode & ATTR_BOLD)) {
				font = xstyledfont(mode);
				frcflags = FRC_ITALICBOLD;
			} else if (mode & ATTR_ITALIC) {
				font = xstyledfont(mode);
				frcflags = FRC_ITALIC;
			} else if (mode & ATTR_BOLD) {
				font = xstyledfont(mode);
				frcflags = FRC_BOLD;
			}
			yp = winy + font->ascent;
		}

		/* Lookup character index with default font. */
		glyphidx = charindex(font->match, rune);
		if (glyphidx) {
			specs[numspecs].font = font->match;
			specs[numspecs].glyph = glyphidx;
			specs[numspecs].x = (short)xp;
			specs[numspecs].y = (short)yp;
			xp += runewidth;
			runes[numspecs] = rune;
			cells[numspecs] = &glyphs[i];
			numspecs++;
			continue;
		}

		/*
		 * A two-cell emoji is drawn from a colour font. Fontconfig's
		 * plain match can give a black-and-white one first (Noto
		 * Emoji), and the font cache must not hand an emoji the text
		 * font that drew the same character as text.
		 */
		emoji = (mode & ATTR_WIDE) &&
		        ((rune >= 0x2190 && rune <= 0x2bff) ||
		         (rune >= 0x1f000 && rune <= 0x1faff));
		want = frcflags | (emoji ? FRC_COLOR : 0);

		/* Fallback on font cache, search the font cache for match. */
		for (f = 0; f < frclen; f++) {
			glyphidx = XftCharIndex(xw.dpy, frc[f].font, rune);
			/* Everything correct. */
			if (glyphidx && frc[f].flags == want)
				break;
			/* We got a default font for a not found glyph. */
			if (!glyphidx && frc[f].flags == want
					&& frc[f].unicodep == rune) {
				break;
			}
		}

		/* Nothing was found. Use fontconfig to find matching font. */
		if (f >= frclen) {
			/* Allocate memory for the new cache entry. */
			if (frclen >= frccap) {
				frccap += 16;
				frc = xrealloc(frc, frccap * sizeof(Fontcache));
			}
			frc[frclen].font = xfallbackfont(font, rune, want);
			frc[frclen].flags = want;
			frc[frclen].unicodep = rune;

			glyphidx = XftCharIndex(xw.dpy, frc[frclen].font, rune);

			f = frclen;
			frclen++;
		}

		specs[numspecs].font = frc[f].font;
		specs[numspecs].glyph = glyphidx;
		specs[numspecs].x = (short)xp;
		specs[numspecs].y = (short)yp;
		xp += runewidth;
		runes[numspecs] = rune;
		cells[numspecs] = &glyphs[i];
		numspecs++;
	}

	if (ligatures && numspecs > 1)
		hbligatures(specs, runes, cells, numspecs);
	return numspecs;
}

/*
 * A Braille pattern as eight places for dots, two across and four down the
 * cell, the same in every cell: pictures made of them (logos, graphs) come
 * out even, which the dots of a font do not.
 */
static void
xdrawbraille(Color *fg, Rune rune, int x, int y)
{
	static const uchar bit[4][2] = {
		{ 0x01, 0x08 }, { 0x02, 0x10 }, { 0x04, 0x20 }, { 0x40, 0x80 },
	};
	float sw = win.cw / 2.0f, sh = win.ch / 4.0f;
	int d = MAX(1, (int)(MIN(sw, sh) * brailledot + 0.5f));
	int r, c;

	for (r = 0; r < 4; r++) {
		for (c = 0; c < 2; c++) {
			if (rune & bit[r][c])
				XftDrawRect(xw.draw, fg,
						x + (int)(c * sw + (sw - d) / 2 + 0.5f),
						y + (int)(r * sh + (sh - d) / 2 + 0.5f),
						d, d);
		}
	}
}

/* The glyphs of a run: those of fonts by Xft, the others by us. */
static void
xdrawspecs(Color *fg, const XftGlyphFontSpec *specs, int len)
{
	int i, start = 0;

	for (i = 0; i < len; i++) {
		if (specs[i].font)
			continue;
		if (i > start)
			XftDrawGlyphFontSpec(xw.draw, fg, specs + start, i - start);
		xdrawbraille(fg, specs[i].glyph, specs[i].x, specs[i].y);
		start = i + 1;
	}
	if (len > start)
		XftDrawGlyphFontSpec(xw.draw, fg, specs + start, len - start);
}

/* Draws a horizontal dashed line of length `w` starting at `(x, y)`. `wavelen`
 * is the length of the dash plus the length of the gap. `fraction` is the
 * fraction of the dash length compared to `wavelen`. */
static void
xdrawunderdashed(Draw draw, Color *color, int x, int y, int w,
		 int wavelen, float fraction, int thick)
{
	int dashw = MAX(1, fraction * wavelen);
	for (int i = x - x % wavelen; i < x + w; i += wavelen) {
		int startx = MAX(i, x);
		int endx = MIN(i + dashw, x + w);
		if (startx < endx)
			XftDrawRect(xw.draw, color, startx, y, endx - startx,
				    thick);
	}
}

/* Draws an undercurl. `h` is the total height, including line thickness. */
static void
xdrawundercurl(Draw draw, Color *color, int x, int y, int w, int h, int thick)
{
	XGCValues gcvals = {.foreground = color->pixel,
			    .line_width = thick,
			    .line_style = LineSolid,
			    .cap_style = CapRound};
	GC gc = XCreateGC(xw.dpy, XftDrawDrawable(xw.draw),
			  GCForeground | GCLineWidth | GCLineStyle | GCCapStyle,
			  &gcvals);

	XRectangle clip = {.x = x, .y = y, .width = w, .height = h};
	XSetClipRectangles(xw.dpy, gc, 0, 0, &clip, 1, Unsorted);

	int yoffset = thick / 2;
	int segh = MAX(1, h - thick);
	/* Make sure every segment is at a 45 degree angle, otherwise it doesn't
	 * look good without antialiasing. */
	int segw = segh;
	int wavelen = MAX(1, segw * 2);

	for (int i = x - (x % wavelen); i < x + w; i += wavelen) {
		XPoint points[3] = {{.x = i, .y = y + yoffset},
				    {.x = i + segw, .y = y + yoffset + segh},
				    {.x = i + wavelen, .y = y + yoffset}};
		XDrawLines(xw.dpy, XftDrawDrawable(xw.draw), gc, points, 3,
			   CoordModeOrigin);
	}

	XFreeGC(xw.dpy, gc);
}

void
xdrawglyphfontspecs(const XftGlyphFontSpec *specs, Glyph base, int len, int x, int y)
{
	int charlen = len * ((base.mode & ATTR_WIDE) ? 2 : 1);
	int winx = win.hborderpx + x * win.cw, winy = win.vborderpx + y * win.ch,
	    width = charlen * win.cw;
	Color *fg, *bg, *temp, revfg, revbg, truefg, truebg;
	XRenderColor colfg, colbg;
	XRectangle r;

	/* Fallback on color display for attributes not supported by the font */
	if (base.mode & (ATTR_ITALIC | ATTR_BOLD)) {
		const Font *f = xstyledfont(base.mode);

		if ((base.mode & ATTR_ITALIC && f->badslant) ||
		    (base.mode & ATTR_BOLD && f->badweight))
			base.fg = defaultattr;
	}

	if (IS_TRUECOL(base.fg)) {
		colfg.alpha = 0xffff;
		colfg.red = TRUERED(base.fg);
		colfg.green = TRUEGREEN(base.fg);
		colfg.blue = TRUEBLUE(base.fg);
		XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &colfg, &truefg);
		fg = &truefg;
	} else {
		fg = &dc.col[base.fg];
	}

	if (IS_TRUECOL(base.bg)) {
		colbg.alpha = 0xffff;
		colbg.green = TRUEGREEN(base.bg);
		colbg.red = TRUERED(base.bg);
		colbg.blue = TRUEBLUE(base.bg);
		XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &colbg, &truebg);
		bg = &truebg;
	} else {
		bg = &dc.col[base.bg];
	}

	/* Change basic system colors [0-7] to bright system colors [8-15] */
	if (boldbright && (base.mode & ATTR_BOLD_FAINT) == ATTR_BOLD &&
	    BETWEEN(base.fg, 0, 7))
		fg = &dc.col[base.fg + 8];

	if (IS_SET(MODE_REVERSE)) {
		if (fg == &dc.col[defaultfg]) {
			fg = &dc.col[defaultbg];
		} else {
			colfg.red = ~fg->color.red;
			colfg.green = ~fg->color.green;
			colfg.blue = ~fg->color.blue;
			colfg.alpha = fg->color.alpha;
			XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &colfg,
					&revfg);
			fg = &revfg;
		}

		if (bg == &dc.col[defaultbg]) {
			bg = &dc.col[defaultfg];
		} else {
			colbg.red = ~bg->color.red;
			colbg.green = ~bg->color.green;
			colbg.blue = ~bg->color.blue;
			colbg.alpha = bg->color.alpha;
			XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &colbg,
					&revbg);
			bg = &revbg;
		}
	}

	if ((base.mode & ATTR_BOLD_FAINT) == ATTR_FAINT) {
		if (faintblend) {
			/* half way to the background, the colour kept */
			colfg.red = (fg->color.red + bg->color.red) / 2;
			colfg.green = (fg->color.green + bg->color.green) / 2;
			colfg.blue = (fg->color.blue + bg->color.blue) / 2;
		} else {
			colfg.red = fg->color.red / 2;
			colfg.green = fg->color.green / 2;
			colfg.blue = fg->color.blue / 2;
		}
		colfg.alpha = fg->color.alpha;
		XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &colfg, &revfg);
		fg = &revfg;
	}

	if (base.mode & ATTR_REVERSE) {
		temp = fg;
		fg = bg;
		bg = temp;
	}

	if (base.mode & ATTR_BLINK && win.mode & MODE_BLINK)
		fg = bg;

	if (base.mode & ATTR_INVISIBLE)
		fg = bg;

	if (drawpass == 2)
		goto text;

#ifdef WAYLAND
	if (drawpass == 1) {
		/* A picture comes over it: see wmaterial. The borders too, and
		 * from left to right, so that a row stays one span. */
		int top = y == 0 ? 0 : winy;
		int end = winy + win.ch >= win.vborderpx + win.th ? win.h : winy + win.ch;
		Color *border = &dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg];

		if (x == 0)
			wdeferrect(border, 0, top, win.hborderpx, end - top);
		if (y == 0)
			wdeferrect(border, winx, 0, width, win.vborderpx);
		wdeferrect(bg, winx, winy, width, win.ch);
		if (end > winy + win.ch)
			wdeferrect(border, winx, winy + win.ch, width, end - winy - win.ch);
		if (winx + width >= win.hborderpx + win.tw && win.w > winx + width)
			wdeferrect(border, winx + width, top, win.w - winx - width, end - top);
		return;
	}
#endif
	/* Intelligent cleaning up of the borders. */
	if (x == 0) {
		xclear(0, (y == 0)? 0 : winy, win.hborderpx,
			winy + win.ch +
			((winy + win.ch >= win.vborderpx + win.th)? win.h : 0));
	}
	if (winx + width >= win.hborderpx + win.tw) {
		xclear(winx + width, (y == 0)? 0 : winy, win.w,
			((winy + win.ch >= win.vborderpx + win.th)? win.h : (winy + win.ch)));
	}
	if (y == 0)
		xclear(winx, 0, winx + width, win.vborderpx);
	if (winy + win.ch >= win.vborderpx + win.th)
		xclear(winx, winy + win.ch, winx + width, win.h);

	/* Clean up the region we want to draw to. */
	xstale(winx, winy, winx + width, winy + win.ch);
	XftDrawRect(xw.draw, bg, winx, winy, width, win.ch);
	if (drawpass == 1)
		return;
text:

	/* Set the clip region because Xft is sometimes dirty. */
	r.x = 0;
	r.y = 0;
	r.height = win.ch;
	r.width = width;
	XftDrawSetClipRectangles(xw.draw, winx, winy, &r, 1);

	/* Decoration color. */
	Color decor;
	uint32_t decorcolor = tgetdecorcolor(&base);
	if (decorcolor == DECOR_DEFAULT_COLOR) {
		decor = *fg;
	} else if (IS_TRUECOL(decorcolor)) {
		colfg.alpha = 0xffff;
		colfg.red = TRUERED(decorcolor);
		colfg.green = TRUEGREEN(decorcolor);
		colfg.blue = TRUEBLUE(decorcolor);
		XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &colfg, &decor);
	} else {
		decor = dc.col[decorcolor];
	}
	decor.color.alpha = 0xffff;
	decor.pixel |= 0xffu << 24;

	/* Float thickness, used as a base to compute other values. */
	float fthick = dc.font.height / 18.0;
	/* Integer thickness in pixels. Must not be 0. */
	int thick = MAX(1, roundf(fthick));
	/* The default gap between the baseline and a single underline. */
	int gap = roundf(fthick * 2);
	/* The total thickness of a double underline. */
	int doubleh = thick * 2 + ceilf(fthick * 0.5);
	/* The total thickness of an undercurl. */
	int curlh = thick * 2 + roundf(fthick * 0.75);

	/* Render the underline before the glyphs. */
	if (base.mode & ATTR_UNDERLINE) {
		uint32_t style = tgetdecorstyle(&base);
		int liney = winy + dc.font.ascent + gap;
		/* Adjust liney to guarantee that a single underline fits. */
		liney -= MAX(0, liney + thick - (winy + win.ch));
		if (style == UNDERLINE_DOUBLE) {
			liney -= MAX(0, liney + doubleh - (winy + win.ch));
			XftDrawRect(xw.draw, &decor, winx, liney, width, thick);
			XftDrawRect(xw.draw, &decor, winx,
				    liney + doubleh - thick, width, thick);
		} else if (style == UNDERLINE_DOTTED) {
			xdrawunderdashed(xw.draw, &decor, winx, liney, width,
					 thick * 2, 0.5, thick);
		} else if (style == UNDERLINE_DASHED) {
			int wavelen = MAX(2, win.cw * 0.9);
			xdrawunderdashed(xw.draw, &decor, winx, liney, width,
					 wavelen, 0.65, thick);
		} else if (style == UNDERLINE_CURLY) {
			liney -= MAX(0, liney + curlh - (winy + win.ch));
			xdrawundercurl(xw.draw, &decor, winx, liney, width,
				       curlh, thick);
		} else {
			XftDrawRect(xw.draw, &decor, winx, liney, width, thick);
		}
	}

	/* Render the glyphs. */
	xdrawspecs(fg, specs, len);

	/* Render strikethrough. Alway use the fg color. */
	if (base.mode & ATTR_STRUCK) {
		XftDrawRect(xw.draw, fg, winx, winy + 2 * dc.font.ascent / 3,
			    width, thick);
	}

	/* Reset clip to none. */
	XftDrawSetClip(xw.draw, 0);
}

void
xdrawglyph(Glyph g, int x, int y)
{
	int numspecs;
	XftGlyphFontSpec spec;

	numspecs = xmakeglyphfontspecs(&spec, &g, 1, x, y);
	if (tunderline(y)[x].mode & ATTR_IMAGE) {
		drawpass = 1;
		xdrawglyphfontspecs(&spec, g, numspecs, x, y);
		drawpass = 0;
		gr_start_drawing(xw.buf, win.cw, win.ch);
		gr_drawing_under = 1;
		xdrawoneimagecell(tunderline(y)[x], x, y);
		gr_flush_rects(xw.buf);
		gr_drawing_under = 0;
		gr_finish_drawing(xw.buf);
		drawpass = 2;
		xdrawglyphfontspecs(&spec, g, numspecs, x, y);
		drawpass = 0;
	} else {
		xdrawglyphfontspecs(&spec, g, numspecs, x, y);
	}
	if (g.mode & ATTR_IMAGE) {
		gr_start_drawing(xw.buf, win.cw, win.ch);
		xdrawoneimagecell(g, x, y);
		gr_finish_drawing(xw.buf);
	}
}

void
xdrawcursor(int cx, int cy, Glyph g, int ox, int oy, Glyph og)
{
	Color drawcol;

	/* remove the old cursor (ox < 0: it is not there any more) */
	if (ox >= 0) {
		if (selected(ox, oy))
			og.mode ^= ATTR_REVERSE;
		xdrawglyph(og, ox, oy);
	}

	if (IS_SET(MODE_HIDE))
		return;

	// If it's an image, just draw a ballot box for simplicity.
	if (g.mode & ATTR_IMAGE)
		g.u = 0x2610;

	/*
	 * Select the right color for the right mode.
	 */
	g.mode &= ATTR_BOLD|ATTR_ITALIC|ATTR_UNDERLINE|ATTR_STRUCK|ATTR_WIDE;

	if (IS_SET(MODE_REVERSE)) {
		g.mode |= ATTR_REVERSE;
		g.bg = defaultfg;
		if (selected(cx, cy)) {
			drawcol = dc.col[defaultcs];
			g.fg = defaultrcs;
		} else {
			drawcol = dc.col[defaultrcs];
			g.fg = defaultcs;
		}
	} else {
		if (selected(cx, cy)) {
			g.fg = defaultfg;
			g.bg = defaultrcs;
		} else {
			g.fg = defaultbg;
			g.bg = defaultcs;
		}
		drawcol = dc.col[g.bg];
	}

	/* draw the new one */
	xstale(win.hborderpx + cx * win.cw, win.vborderpx + cy * win.ch,
	       win.hborderpx + (cx + 1) * win.cw, win.vborderpx + (cy + 1) * win.ch);
	if (IS_SET(MODE_FOCUSED)) {
		switch (win.cursor) {
		case 7: /* st extension */
			g.u = 0x2603; /* snowman (U+2603) */
			/* FALLTHROUGH */
		case 0: /* Blinking Block */
		case 1: /* Blinking Block (Default) */
		case 2: /* Steady Block */
			xdrawglyph(g, cx, cy);
			break;
		case 3: /* Blinking Underline */
		case 4: /* Steady Underline */
			XftDrawRect(xw.draw, &drawcol,
					win.hborderpx + cx * win.cw,
					win.vborderpx + (cy + 1) * win.ch - \
						MIN((int)cursorthickness, win.ch),
					win.cw, MIN((int)cursorthickness, win.ch));
			break;
		case 5: /* Blinking bar */
		case 6: /* Steady bar */
			XftDrawRect(xw.draw, &drawcol,
					win.hborderpx + cx * win.cw,
					win.vborderpx + cy * win.ch,
					MIN((int)cursorthickness, win.cw), win.ch);
			break;
		}
	} else {
		XftDrawRect(xw.draw, &drawcol,
				win.hborderpx + cx * win.cw,
				win.vborderpx + cy * win.ch,
				win.cw - 1, 1);
		XftDrawRect(xw.draw, &drawcol,
				win.hborderpx + cx * win.cw,
				win.vborderpx + cy * win.ch,
				1, win.ch - 1);
		XftDrawRect(xw.draw, &drawcol,
				win.hborderpx + (cx + 1) * win.cw - 1,
				win.vborderpx + cy * win.ch,
				1, win.ch - 1);
		XftDrawRect(xw.draw, &drawcol,
				win.hborderpx + cx * win.cw,
				win.vborderpx + (cy + 1) * win.ch - 1,
				win.cw, 1);
	}
}

/* Draw (or queue for drawing) image cells between columns x1 and x2 assuming
 * that they have the same attributes (and thus the same lower 24 bits of the
 * image ID and the same placement ID). */
void
xdrawimages(Glyph base, Line line, int x1, int y1, int x2) {
	int y_pix = win.vborderpx + y1 * win.ch;
	uint32_t image_id_24bits = base.fg & 0xFFFFFF;
	uint32_t placement_id = tgetimgplacementid(&base);
	// Columns and rows are 1-based, 0 means unspecified.
	int last_col = 0;
	int last_row = 0;
	int last_start_col = 0;
	int last_start_x = x1;
	// The most significant byte is also 1-base, subtract 1 before use.
	uint32_t last_id_4thbyteplus1 = 0;
	// We may need to inherit row/column/4th byte from the previous cell.
	Glyph *prev = &line[x1 - 1];
	if (x1 > 0 && (prev->mode & ATTR_IMAGE) &&
	    (prev->fg & 0xFFFFFF) == image_id_24bits &&
	    prev->decor == base.decor) {
		last_row = tgetimgrow(prev);
		last_col = tgetimgcol(prev);
		last_id_4thbyteplus1 = tgetimgid4thbyteplus1(prev);
		last_start_col = last_col + 1;
	}
	for (int x = x1; x < x2; ++x) {
		Glyph *g = &line[x];
		uint32_t cur_row = tgetimgrow(g);
		uint32_t cur_col = tgetimgcol(g);
		uint32_t cur_id_4thbyteplus1 = tgetimgid4thbyteplus1(g);
		uint32_t num_diacritics = tgetimgdiacriticcount(g);
		// If the row is not specified, assume it's the same as the row
		// of the previous cell. Note that `cur_row` may contain a
		// value imputed earlier, which will be preserved if `last_row`
		// is zero (i.e. we don't know the row of the previous cell).
		if (last_row && (num_diacritics == 0 || !cur_row))
			cur_row = last_row;
		// If the column is not specified and the row is the same as the
		// row of the previous cell, then assume that the column is the
		// next one.
		if (last_col && (num_diacritics <= 1 || !cur_col) &&
		    cur_row == last_row)
			cur_col = last_col + 1;
		// If the additional id byte is not specified and the
		// coordinates are consecutive, assume the byte is also the
		// same.
		if (last_id_4thbyteplus1 &&
		    (num_diacritics <= 2 || !cur_id_4thbyteplus1) &&
		    cur_row == last_row && cur_col == last_col + 1)
			cur_id_4thbyteplus1 = last_id_4thbyteplus1;
		// If we couldn't infer row and column, start from the top left
		// corner.
		if (cur_row == 0)
			cur_row = 1;
		if (cur_col == 0)
			cur_col = 1;
		// If this cell breaks a contiguous stripe of image cells, draw
		// that line and start a new one.
		if (cur_col != last_col + 1 || cur_row != last_row ||
		    cur_id_4thbyteplus1 != last_id_4thbyteplus1) {
			uint32_t image_id = image_id_24bits;
			if (last_id_4thbyteplus1)
				image_id |= (last_id_4thbyteplus1 - 1) << 24;
			if (last_row != 0) {
				int x_pix =
					win.hborderpx + last_start_x * win.cw;
				gr_append_imagerect(
					xw.buf, image_id, placement_id,
					last_start_col - 1, last_col,
					last_row - 1, last_row, last_start_x,
					y1, x_pix, y_pix, win.cw, win.ch,
					base.mode & ATTR_REVERSE);
			}
			last_start_col = cur_col;
			last_start_x = x;
		}
		last_row = cur_row;
		last_col = cur_col;
		last_id_4thbyteplus1 = cur_id_4thbyteplus1;
		// Populate the missing glyph data to enable inheritance between
		// runs and support the naive implementation of tgetimgid.
		if (!tgetimgrow(g))
			tsetimgrow(g, cur_row);
		// We cannot save this information if there are > 511 cols.
		if (!tgetimgcol(g) && (cur_col & ~0x1ff) == 0)
			tsetimgcol(g, cur_col);
		if (!tgetimgid4thbyteplus1(g))
			tsetimg4thbyteplus1(g, cur_id_4thbyteplus1);
	}
	uint32_t image_id = image_id_24bits;
	if (last_id_4thbyteplus1)
		image_id |= (last_id_4thbyteplus1 - 1) << 24;
	// Draw the last contiguous stripe.
	if (last_row != 0) {
		int x_pix = win.hborderpx + last_start_x * win.cw;
		gr_append_imagerect(xw.buf, image_id, placement_id,
				    last_start_col - 1, last_col, last_row - 1,
				    last_row, last_start_x, y1, x_pix, y_pix,
				    win.cw, win.ch, base.mode & ATTR_REVERSE);
	}
}

/* Draw just one image cell without inheriting attributes from the left. */
void xdrawoneimagecell(Glyph g, int x, int y) {
	if (!(g.mode & ATTR_IMAGE))
		return;
	int x_pix = win.hborderpx + x * win.cw;
	int y_pix = win.vborderpx + y * win.ch;
	uint32_t row = tgetimgrow(&g) - 1;
	uint32_t col = tgetimgcol(&g) - 1;
	uint32_t placement_id = tgetimgplacementid(&g);
	uint32_t image_id = tgetimgid(&g);
	gr_append_imagerect(xw.buf, image_id, placement_id, col, col + 1, row,
			    row + 1, x, y, x_pix, y_pix, win.cw, win.ch,
			    g.mode & ATTR_REVERSE);
}

/* Prepare for image drawing. */
void xstartimagedraw(int *dirty, int rows) {
	gr_start_drawing(xw.buf, win.cw, win.ch);
	gr_mark_dirty_animations(dirty, rows);
}

/* Draw all queued image cells. */
void xfinishimagedraw() {
	gr_finish_drawing(xw.buf);
}

void
xsetenv(void)
{
	char buf[sizeof(long) * 8 + 1];

	snprintf(buf, sizeof(buf), "%lu", xw.win);
	setenv("WINDOWID", buf, 1);
}

void
xseticontitle(char *p)
{
	XTextProperty prop;
	DEFAULT(p, opt_title);

	if (p[0] == '\0')
		p = opt_title;

	if (Xutf8TextListToTextProperty(xw.dpy, &p, 1, XUTF8StringStyle,
	                                &prop) != Success)
		return;
	XSetWMIconName(xw.dpy, xw.win, &prop);
	XSetTextProperty(xw.dpy, xw.win, &prop, xw.netwmiconname);
	XFree(prop.value);
}

void
xsettitle(char *p)
{
	XTextProperty prop;
	DEFAULT(p, opt_title);

	if (p[0] == '\0')
		p = opt_title;

	if (Xutf8TextListToTextProperty(xw.dpy, &p, 1, XUTF8StringStyle,
	                                &prop) != Success)
		return;
	XSetWMName(xw.dpy, xw.win, &prop);
	XSetTextProperty(xw.dpy, xw.win, &prop, xw.netwmname);
	XFree(prop.value);
}

int
xstartdraw(void)
{
	return IS_SET(MODE_VISIBLE);
}

/* Draw the runs of cells of one row, and the images in their cells. */
static void
xdrawruns(Line line, int x1, int y1, int x2, XftGlyphFontSpec *specs,
	  int numspecs, int images)
{
	int i, x, ox;
	Glyph base, new;

	i = ox = 0;
	for (x = x1; x < x2 && i < numspecs; x++) {
		new = line[x];
		/* as xmakeglyphfontspecs skips them */
		if (new.mode == ATTR_WDUMMY &&
		    (x == x1 || (line[x-1].mode & ATTR_WIDE)))
			continue;
		if (selected(x, y1))
			new.mode ^= ATTR_REVERSE;
		if (i > 0 && ATTRCMP(base, new)) {
			xdrawglyphfontspecs(specs, base, i, ox, y1);
			if (images && base.mode & ATTR_IMAGE)
				xdrawimages(base, line, ox, y1, x);
			specs += i;
			numspecs -= i;
			i = 0;
		}
		if (i == 0) {
			ox = x;
			base = new;
		}
		i++;
	}
	if (i > 0)
		xdrawglyphfontspecs(specs, base, i, ox, y1);
	if (images && i > 0 && base.mode & ATTR_IMAGE)
		xdrawimages(base, line, ox, y1, x);
}

/* Draw the images under the text (z < 0) of one row. */
static void
xdrawunderwalk(Line under, int x1, int y1, int x2)
{
	int x, ox = x1, run = 0;
	Glyph base;

	for (x = x1; x < x2; x++) {
		Glyph g = under[x];
		if (run && (!(g.mode & ATTR_IMAGE) || ATTRCMP(base, g))) {
			xdrawimages(base, under, ox, y1, x);
			run = 0;
		}
		if (!run && (g.mode & ATTR_IMAGE)) {
			base = g;
			ox = x;
			run = 1;
		}
	}
	if (run)
		xdrawimages(base, under, ox, y1, x);
}

/*
 * The pictures under the text in columns [x1, x2) of row y1. A row of the
 * last placement (as tcreateunderplaceholder wrote it, a video's every row)
 * is one stripe, put as xdrawimages would without reading its cells; the
 * cells around it are read as before.
 */
static void
xdrawunder(Line under, int x1, int y1, int x2)
{
	int s0, s1, row;
	uint32_t image_id, placement_id;

	if (!tunderspan(y1, &s0, &s1, &image_id, &placement_id, &row) ||
	    s0 < x1 || s1 > x2 || s0 >= s1 ||
	    (s0 > 0 && (under[s0-1].mode & ATTR_IMAGE)) ||
	    (s1 < x2 && (under[s1].mode & ATTR_IMAGE))) {
		xdrawunderwalk(under, x1, y1, x2);
		return;
	}
	xdrawunderwalk(under, x1, y1, s0);
	gr_append_imagerect(xw.buf, image_id, placement_id, 0, s1 - s0,
			    row - 1, row, s0, y1, win.hborderpx + s0 * win.cw,
			    win.vborderpx + y1 * win.ch, win.cw, win.ch, 0);
	xdrawunderwalk(under, s1, y1, x2);
}

/*
 * Rows are drawn in two passes (xdrawline_back for every row, then
 * xflushunder, then xdrawline_front), so a picture under the text goes to X
 * as one piece, not one per row: backgrounds, then the pictures under the
 * text, then the text. Each row's drawing is clipped to the row, so this
 * gives the same pixels as drawing the rows one after another.
 */

/* the glyph specs of the rows between the passes: row y at y * specstride */
static XftGlyphFontSpec *rowspecs;
static size_t rowspecscap;
static int specstride;
static int *rownumspecs;
static int rownumcap;

static int
hasunder(Line under, int x1, int x2)
{
	int x;

	for (x = x1; x < x2; x++)
		if (under[x].mode & ATTR_IMAGE)
			return 1;
	return 0;
}

/*
 * A row of plain spaces (no attributes, one colour pair, nothing selected),
 * as under a video: drawn as one run, and its text pass draws nothing.
 */
static int
blankrow(Line line, int x1, int y1, int x2)
{
	int x, sel = selectedrow(y1);

	for (x = x1; x < x2; x++) {
		if (line[x].u != ' ' || line[x].mode || ATTRCMP(line[x1], line[x])
		    || (sel && selected(x, y1)))
			return 0;
	}
	return x2 > x1;
}

/*
 * The first pass of a row: all of a row without pictures under its text;
 * for one with them its backgrounds, and its pictures queued.
 */
void
xdrawline_back(Line line, int x1, int y1, int x2)
{
	int numspecs;
	XftGlyphFontSpec *specs = xw.specbuf;
	Line under = tunderline(y1);

	if (!hasunder(under, x1, x2)) {
		numspecs = xmakeglyphfontspecs(specs, &line[x1], x2 - x1, x1, y1);
		xdrawruns(line, x1, y1, x2, specs, numspecs, 1);
		return;
	}
	if ((size_t)(y1 + 1) * x2 > rowspecscap) {
		rowspecscap = (size_t)(y1 + 1) * x2;
		rowspecs = xrealloc(rowspecs, rowspecscap * sizeof(*rowspecs));
	}
	if (y1 >= rownumcap) {
		rownumcap = y1 + 1;
		rownumspecs = xrealloc(rownumspecs, rownumcap * sizeof(*rownumspecs));
	}
	specstride = x2;
	if (blankrow(line, x1, y1, x2)) {
		/* the background as xdrawruns draws it, without the glyph
		 * lookups (its specs are not read in this pass) */
		rownumspecs[y1] = -1;
		drawpass = 1;
		xdrawglyphfontspecs(xw.specbuf, line[x1], x2 - x1, x1, y1);
		drawpass = 0;
		gr_drawing_under = 1;
		xdrawunder(under, x1, y1, x2);
		gr_drawing_under = 0;
		return;
	}
	specs = rowspecs + (size_t)y1 * x2;
	numspecs = xmakeglyphfontspecs(specs, &line[x1], x2 - x1, x1, y1);
	rownumspecs[y1] = numspecs;
#ifdef WAYLAND
	grwl_textover = 1;
#endif
	drawpass = 1;
	xdrawruns(line, x1, y1, x2, specs, numspecs, 0);
	drawpass = 0;
	gr_drawing_under = 1;
	xdrawunder(under, x1, y1, x2);
	gr_drawing_under = 0;
}

/* Draw the queued pictures under the text (rows of one picture as one). */
void
xflushunder(void)
{
	gr_flush_rects(xw.buf);
#ifdef WAYLAND
	grwl_textover = 0;
	wmaterial(0, win.h);
#endif
}

/* The second pass of a row: the text over its pictures, if it has them. */
void
xdrawline_front(Line line, int x1, int y1, int x2)
{
	if (!hasunder(tunderline(y1), x1, x2) || x2 != specstride ||
	    rownumspecs[y1] < 0)
		return;
	drawpass = 2;
	xdrawruns(line, x1, y1, x2, rowspecs + (size_t)y1 * x2,
		  rownumspecs[y1], 1);
	drawpass = 0;
}

/*
 * Rows top to bot of the buffer move up n rows (down for n < 0): what was
 * drawn there is the same text one or more rows away. The rows moved out
 * of are drawn again by the caller.
 */
void
xscroll(int top, int bot, int n)
{
	int h = (bot - top + 1 - abs(n)) * win.ch;
	int y = win.vborderpx + top * win.ch;

	if (h <= 0)
		return;
	xstale(0, win.vborderpx + top * win.ch, win.w,
	       win.vborderpx + (bot + 1) * win.ch);
	if (n > 0)
		XCopyArea(xw.dpy, xw.buf, xw.buf, dc.gc, 0, y + n * win.ch,
				win.w, h, 0, y);
	else
		XCopyArea(xw.dpy, xw.buf, xw.buf, dc.gc, 0, y,
				win.w, h, 0, y - n * win.ch);
}

void
xfinishdraw(void)
{
	int x, y, w, h;

	/* pictures and what lies over the text are not kept track of */
	if (gr_image_count() || xoverlaid() || graphics_debug_mode)
		xstale(0, 0, win.w, win.h);
	x = MAX(stale.x1, 0);
	y = MAX(stale.y1, 0);
	w = MIN(stale.x2, win.w) - x;
	h = MIN(stale.y2, win.h) - y;
	if (w > 0 && h > 0)
		XCopyArea(xw.dpy, xw.buf, xw.win, dc.gc, x, y, w, h, x, y);
	stale.x1 = stale.y1 = INT_MAX;
	stale.x2 = stale.y2 = 0;
	XSetForeground(xw.dpy, dc.gc,
			dc.col[IS_SET(MODE_REVERSE)?
				defaultfg : defaultbg].pixel);
}

void
xximspot(int x, int y)
{
	if (xw.ime.xic == NULL)
		return;

	xw.ime.spot.x = borderpx + x * win.cw;
	xw.ime.spot.y = borderpx + (y + 1) * win.ch;

	XSetICValues(xw.ime.xic, XNPreeditAttributes, xw.ime.spotlist, NULL);
}

void
expose(XEvent *ev)
{
	xstale(0, 0, win.w, win.h);
	redraw();
}

void
visibility(XEvent *ev)
{
	XVisibilityEvent *e = &ev->xvisibility;

	MODBIT(win.mode, e->state != VisibilityFullyObscured, MODE_VISIBLE);
}

void
unmap(XEvent *ev)
{
	win.mode &= ~MODE_VISIBLE;
}

void
xsetpointermotion(int set)
{
	MODBIT(xw.attrs.event_mask, set, PointerMotionMask);
	XChangeWindowAttributes(xw.dpy, xw.win, CWEventMask, &xw.attrs);
}

void
xsetmode(int set, unsigned int flags)
{
	int mode = win.mode;
	MODBIT(win.mode, set, flags);
	if ((win.mode & MODE_REVERSE) != (mode & MODE_REVERSE))
		redraw();
}

/* Whether any of these modes is on. */
int
xmodeset(unsigned int flags)
{
	return (win.mode & flags) != 0;
}

static int ownshape; /* the shape is the program's, not that of the settings */

int
xsetcursor(int cursor)
{
	if (!BETWEEN(cursor, 0, 7)) /* 7: st extension */
		return 1;
	ownshape = cursor != 0;
	win.cursor = cursor ? cursor : cursorshape;
	return 0;
}

/* The settings were read again. */
static void
xresetcursor(void)
{
	if (!ownshape)
		win.cursor = cursorshape;
}

void
xseturgency(int add)
{
	XWMHints *h = XGetWMHints(xw.dpy, xw.win);

	MODBIT(h->flags, add, XUrgencyHint);
	XSetWMHints(xw.dpy, xw.win, h);
	XFree(h);
}

void
xbell(void)
{
	if (!(IS_SET(MODE_FOCUSED)))
		xseturgency(1);
	if (bellvolume)
		XkbBell(xw.dpy, xw.win, bellvolume, (Atom)NULL);
}

void
focus(XEvent *ev)
{
	XFocusChangeEvent *e = &ev->xfocus;

	if (e->mode == NotifyGrab)
		return;
	if (IS_SET(MODE_FOCUS))
		tleftmodes();

	if (ev->type == FocusIn) {
		if (xw.ime.xic)
			XSetICFocus(xw.ime.xic);
		win.mode |= MODE_FOCUSED;
		xseturgency(0);
		if (IS_SET(MODE_FOCUS))
			ttywrite("\033[I", 3, 0);
	} else {
		if (xw.ime.xic)
			XUnsetICFocus(xw.ime.xic);
		win.mode &= ~MODE_FOCUSED;
		if (IS_SET(MODE_FOCUS))
			ttywrite("\033[O", 3, 0);
	}
}

int
match(uint mask, uint state)
{
	return mask == XK_ANY_MOD || mask == (state & ~ignoremod);
}

char*
kmap(KeySym k, uint state)
{
	Key *kp;
	int i;

	/* Check for mapped keys out of X11 function keys. */
	for (i = 0; i < LEN(mappedkeys); i++) {
		if (mappedkeys[i] == k)
			break;
	}
	if (i == LEN(mappedkeys)) {
		if ((k & 0xFFFF) < 0xFD00)
			return NULL;
	}

	for (kp = key; kp < key + LEN(key); kp++) {
		if (kp->k != k)
			continue;

		if (!match(kp->mask, state))
			continue;

		if (IS_SET(MODE_APPKEYPAD) ? kp->appkey < 0 : kp->appkey > 0)
			continue;
		if (IS_SET(MODE_NUMLOCK) && kp->appkey == 2)
			continue;

		if (IS_SET(MODE_APPCURSOR) ? kp->appcursor < 0 : kp->appcursor > 0)
			continue;

		return kp->s;
	}

	return NULL;
}

static struct timespec keyat;  /* the last key pressed */

void
kpress(XEvent *ev)
{
	XKeyEvent *e = &ev->xkey;
	KeySym ksym = NoSymbol;
	char buf[64], *customkey;
	int len;
	Rune c;
	Status status;
	KeySym plain, latin = 0;
	int find, g, i;

	clock_gettime(CLOCK_MONOTONIC, &keyat);
	if (IS_SET(MODE_KBDLOCK))
		return;

	if (xw.ime.xic) {
		len = XmbLookupString(xw.ime.xic, e, buf, sizeof buf, &ksym, &status);
		if (status == XBufferOverflow)
			return;
	} else {
		len = XLookupString(e, buf, sizeof buf, &ksym, NULL);
	}
	if ((find = searchkey(ksym, e->state, buf, len)) == 1)
		return;
	if (barkey(ksym, e->state))
		return;

	/* 1. shortcuts */
	g = XkbGroupForCoreState(e->state);
	plain = XkbKeycodeToKeysym(xw.dpy, e->keycode, g, 0);
	for (i = 0; i < 4 && !BETWEEN(latin, '!', '~'); i++)
		latin = XkbKeycodeToKeysym(xw.dpy, e->keycode, i, 0);
	/* (Tab and the like are only in the first layout) */
	if (keyshortcut(ksym, plain ? plain : XkbKeycodeToKeysym(xw.dpy, e->keycode, 0, 0),
	                latin, e->state))
		return;

	if (find)
		return;

	/* 2. the kitty keyboard protocol, for a program that asked */
	if (tkbdflags()) {
		int type = e->keycode == heldkey ? 2 : 1;

		heldkey = e->keycode;
		if (kittykey(ksym, plain,
		             XkbKeycodeToKeysym(xw.dpy, e->keycode, 0, 0), e->state,
		             buf, len, type))
			return;
	}

	/* 2. custom keys from config.h */
	if ((customkey = kmap(ksym, e->state))) {
		ttywrite(customkey, strlen(customkey), 1);
		return;
	}

	/* 3. composed string from input method */
	if (len == 0)
		return;
	if (len == 1 && e->state & Mod1Mask) {
		if (IS_SET(MODE_8BIT)) {
			if (*buf < 0177) {
				c = *buf | 0x80;
				len = utf8encode(c, buf);
			}
		} else {
			buf[1] = buf[0];
			buf[0] = '\033';
			len = 2;
		}
	}
	ttywrite(buf, len, 1);
}

/* A key let go: told only to a program that asked for releases. */
void
krelease(XEvent *ev)
{
	XKeyEvent *e = &ev->xkey;
	KeySym ksym = XLookupKeysym(e, 0);
	int g = XkbGroupForCoreState(e->state);
	char buf[64];
	int len;

	if (e->keycode == heldkey)
		heldkey = 0;
	if (!(tkbdflags() & 2) || IS_SET(MODE_KBDLOCK) || tfinding())
		return;
	len = XLookupString(e, buf, sizeof buf, &ksym, NULL);
	kittykey(ksym, XkbKeycodeToKeysym(xw.dpy, e->keycode, g, 0),
	         XkbKeycodeToKeysym(xw.dpy, e->keycode, 0, 0), e->state, buf, len, 3);
}

void
cmessage(XEvent *e)
{
	/*
	 * See xembed specs
	 *  http://standards.freedesktop.org/xembed-spec/xembed-spec-latest.html
	 */
	if (e->xclient.message_type == xw.xembed && e->xclient.format == 32) {
		if (e->xclient.data.l[1] == XEMBED_FOCUS_IN) {
			win.mode |= MODE_FOCUSED;
			xseturgency(0);
		} else if (e->xclient.data.l[1] == XEMBED_FOCUS_OUT) {
			win.mode &= ~MODE_FOCUSED;
		}
	} else if (e->xclient.message_type == xw.xdndenter ||
	           e->xclient.message_type == xw.xdndposition ||
	           e->xclient.message_type == xw.xdndleave ||
	           e->xclient.message_type == xw.xdnddrop) {
		xdndmessage(&e->xclient);
	} else if (e->xclient.data.l[0] == xw.wmdeletewin) {
		ttyhangup();
		gr_deinit();
		exit(0);
	}
}

void
resize(XEvent *e)
{
	if (e->xconfigure.width == win.w && e->xconfigure.height == win.h)
		return;

	cresize(e->xconfigure.width, e->xconfigure.height);
}

/* The user's files changed: what they set now shows. */
void
xuserfiles(void)
{
	int what = userfileschanged();

	if (!what)
		return;
	reloaduserfiles(what);
	if (what & 2) {
		padx = padx0;
		pady = pady0;
		cursorthickness = cursorthick0;
		xresetcursor();
		if (!blinktimeout) /* text it had just hidden is seen again */
			win.mode &= ~MODE_BLINK;
		cresize(0, 0);
		xhints();
	}
	if (what & 1)
		xloadcols();
	redraw();
}

/* the first step of rest() comes after so many ms of quiet, then the second */
#ifndef QUIETMS
#define QUIETMS 2000
#endif
#ifndef RESTMS
#define RESTMS 20000
#endif

/*
 * What a window does not need at the moment goes back to the system: decoded
 * pictures, pictures long out of sight, and the freed memory malloc keeps (of
 * a long scrollback, of a large picture). Step 1 is after a moment of quiet,
 * 2 after a longer one; 0 is now and then while things move, where only much
 * is worth the work.
 */
static void
rest(int step)
{
	struct timespec a, b;

	if (step)
		trest();
	/* a window that is never quiet has it done bit by bit (restpack) */
	for (clock_gettime(CLOCK_MONOTONIC, &a), b = a;
			!step && TIMEDIFF(b, a) < 3 && (twrapsome(1000) || tpack()); )
		clock_gettime(CLOCK_MONOTONIC, &b);
	gr_rest(RESTMS, step == 1 ? LONG_MAX : 4 << 20);
#ifdef __GLIBC__
#if __GLIBC_PREREQ(2, 33)
	if (step || mallinfo2().fordblks > 8 << 20)
#else
	if (step)
#endif
		malloc_trim(0);
#endif
}

/* With nothing to do, what a resize left of the scrollback is wrapped, and
 * then all of it deflated, piece by piece: 1 while there is more. Then what
 * that has freed goes back to the system. */
static int
restpack(void)
{
	static int some;

	if (twrapsome(1000) || tpack())
		return some = 1;
	if (some)
		rest(1);
	return some = 0;
}

void
run(void)
{
	XEvent ev;
	int w = win.w, h = win.h;
	fd_set rfd, wset;
	int xfd = XConnectionNumber(xw.dpy), ttyfd, xev;
	size_t got;
	struct timespec seltv, *tv, now, after, lastblink;
	double timeout;
	unsigned long flushed = 0;
	int n, trim, quiet = 0;  /* steps of rest() made since the last drawing */
	int packing = 0;         /* restpack() has more to do */
	struct timespec rested = {0};

	/* Waiting for window mapping */
	do {
		XNextEvent(xw.dpy, &ev);
		/*
		 * This XFilterEvent call is required because of XOpenIM. It
		 * does filter out the key event and some client message for
		 * the input method too.
		 */
		if (XFilterEvent(&ev, None))
			continue;
		if (ev.type == ConfigureNotify) {
			w = ev.xconfigure.width;
			h = ev.xconfigure.height;
		}
	} while (ev.type != MapNotify);

	ttyfd = ttynew(opt_line, shell, opt_io, opt_cmd);
	cresize(w, h);

	for (timeout = -1, lastblink = (struct timespec){0};;) {
		FD_ZERO(&rfd);
		FD_SET(ttyfd, &rfd);
		FD_SET(xfd, &rfd);
		if (userwatch >= 0)
			FD_SET(userwatch, &rfd);
		FD_ZERO(&wset);
		if (ttywaiting())
			FD_SET(ttyfd, &wset);

		/*
		 * Requests out before sleeping, when any were made since the
		 * last time (XFlush with nothing to send still asks the socket
		 * for events, twice); events Xlib has already read
		 * might not set xfd. (XPending here would also try to read the
		 * socket on every wakeup: it is read below when select says
		 * there is something.)
		 */
		if (NextRequest(xw.dpy) != flushed) {
			XFlush(xw.dpy);
			flushed = NextRequest(xw.dpy);
		}
		if (XEventsQueued(xw.dpy, QueuedAlready))
			timeout = 0;

		/* Decrease the timeout if there are active animations. */
		if (graphics_next_redraw_delay != INT_MAX &&
		    IS_SET(MODE_VISIBLE))
			timeout = timeout < 0 ? graphics_next_redraw_delay
					      : MIN(timeout,
						    graphics_next_redraw_delay);

		trim = timeout >= 0 ? 0 : packing || tfindcold() ? 3 :
		       quiet < 2 ? quiet + 1 : 0;
		if (trim)
			timeout = trim == 3 ? 0 : trim == 1 ? QUIETMS : RESTMS;

		seltv.tv_sec = timeout / 1E3;
		seltv.tv_nsec = 1E6 * (timeout - 1E3 * seltv.tv_sec);
		tv = timeout >= 0 ? &seltv : NULL;

		n = pselect(MAX(MAX(xfd, ttyfd), userwatch)+1, &rfd, &wset, NULL, tv, NULL);
		if (trim)
			timeout = -1;
		if (n < 0) {
			if (errno == EINTR)
				continue;
			die("select failed: %s\n", strerror(errno));
		}
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (trim == 3 && n == 0) {
			packing = restpack();
			continue;
		}
		if (trim && n == 0) {
			rest(quiet = trim);
			packing = 1;
			rested = now;
			continue;
		}

		if (FD_ISSET(ttyfd, &wset))
			ttyflush();
		got = 0;
		if (FD_ISSET(ttyfd, &rfd))
			got = ttyread();
		if (userwatch >= 0 && FD_ISSET(userwatch, &rfd))
			xuserfiles();

		xev = 0;
		while (FD_ISSET(xfd, &rfd) ? XPending(xw.dpy)
		                           : XEventsQueued(xw.dpy, QueuedAlready)) {
			XNextEvent(xw.dpy, &ev);
			/* a key let go changes nothing that is drawn */
			xev = ev.type == ConfigureNotify ? 2 : MAX(xev, ev.type != KeyRelease);
			if (XFilterEvent(&ev, None))
				continue;
			if (handler[ev.type])
				(handler[ev.type])(&ev);
		}

		/*
		 * To reduce flicker and tearing, when new content or event
		 * triggers drawing, we first wait a bit to ensure we got
		 * everything, and if nothing new arrives - we draw: see
		 * settle. Output without a pause is drawn every maxlatency
		 * ms. Something else that woke us up does not end the wait.
		 */
		if (FD_ISSET(ttyfd, &rfd) || xev || (n > 0 && upd.drawing)) {
			clock_gettime(CLOCK_MONOTONIC, &after);
			timeout = settle(TIMEMS(now), TIMEMS(after), got,
					got ? tsyncstate() : 0, xev,
					TIMEDIFF(now, keyat) < 50);
			if (timeout > 0)
				continue;  /* we have time, try to find idle */
		}

		/* an update the application has not finished is not drawn */
		if (tsyncwait(&now, &timeout))
			continue;

		/* idle detected or maxlatency exhausted -> draw */
		timeout = -1;
		if (blinktimeout && tattrset(ATTR_BLINK)) {
			timeout = blinktimeout - TIMEDIFF(now, lastblink);
			if (timeout <= 0) {
				if (-timeout > blinktimeout) /* start visible */
					win.mode |= MODE_BLINK;
				win.mode ^= MODE_BLINK;
				tsetdirtattr(ATTR_BLINK);
				lastblink = now;
				timeout = blinktimeout;
			}
		}

		if (toasttick(&now, &timeout))
			redraw();
		else
			draw();
		XFlush(xw.dpy);
		settled();
		quiet = packing = 0;
		if (TIMEDIFF(now, rested) > 30000) {
			rest(0);
			rested = now;
		}
	}
}

void
usage(void)
{
	die("usage: %s [-aiv] [-c class] [-f font] [-g geometry]"
	    " [-n name] [-o file]\n"
	    "          [-T title] [-t title] [-w windowid]"
	    " [[-e] command [args ...]]\n"
	    "       %s [-aiv] [-c class] [-f font] [-g geometry]"
	    " [-n name] [-o file]\n"
	    "          [-T title] [-t title] [-w windowid] -l line"
	    " [stty_args ...]\n", argv0, argv0);
}

int
main(int argc, char *argv[])
{
	/* the name in process lists: short, so it is not cut off */
	prctl(PR_SET_NAME, "undtrm");
	xw.l = xw.t = 0;
	xw.isfixed = False;

	ARGBEGIN {
	case 'a':
		allowaltscreen = 0;
		break;
	case 'c':
		opt_class = EARGF(usage());
		break;
	case 'e':
		if (argc > 0)
			--argc, ++argv;
		goto run;
	case 'f':
		opt_font = EARGF(usage());
		break;
	case 'g':
		opt_geom = EARGF(usage());
		break;
	case 'i':
		xw.isfixed = 1;
		break;
	case 'o':
		opt_io = EARGF(usage());
		break;
	case 'l':
		opt_line = EARGF(usage());
		break;
	case 'n':
		opt_name = EARGF(usage());
		break;
	case 't':
	case 'T':
		opt_title = EARGF(usage());
		break;
	case 'w':
		opt_embed = EARGF(usage());
		break;
	case 'v':
		die("%s " VERSION "\n", argv0);
		break;
	default:
		usage();
	} ARGEND;

run:
	if (argc > 0) /* eat all remaining arguments */
		opt_cmd = argv;

	if (!opt_title)
		opt_title = (opt_line || !opt_cmd) ? "st" : opt_cmd[0];

	setlocale(LC_CTYPE, "");
	XSetLocaleModifiers("");
	if (!FcInit())
		die("could not init fontconfig.\n");
	loaduserconfig();
	xsetcursor(0);
	if (usershell)
		setenv("SHELL", usershell, 1);
	if (opt_geom)
		xw.gm = XParseGeometry(opt_geom, &xw.l, &xw.t, &cols, &rows);
	cols = MAX(cols, 1);
	rows = MAX(rows, 1);
	tnew(cols, rows);
	xinit(cols, rows);
	xsetenv();
	selinit();
	run();

	return 0;
}
