/* See LICENSE for license details. */
/* what the builds share: drawing, keys, mouse and fonts */
static int linkclick; /* the press opened a link: its release does nothing */
static uint heldkey; /* the key last pressed, while it is held (X11) */

#include "settings.h"
#include "settle.h"

/* the shown column of a logical one, and back (bidi.h) */
static int xshowncol(int, int);
static int xlogicalcol(int, int);
#include "bidi.h"


/* Ctrl+C: copy if text is selected, else send ^C (interrupt) */
void
copyorint(const Arg *dummy)
{
	char *sel = getsel();

	if (sel != NULL && *sel != '\0') {
		setsel(sel, CurrentTime);
		clipcopy(NULL);
		selclear();
	} else {
		free(sel);
		if (!kittykey('c', 'c', 'c', ControlMask, "\003", 1, 1))
			ttywrite("\003", 1, 1);
	}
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
		gr_preview_image(image_id, arg->s);
	}
}

void
showimageinfo(const Arg *arg)
{
	Glyph g = getglyphat(mouse_col, mouse_row);
	if (g.mode & ATTR_IMAGE) {
		uint32_t image_id = tgetimgid(&g);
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

/*
 * Where column x and row y begin. With `stretch` the room that is too small
 * for one more of them is shared out: some are a pixel larger than the others
 * (win.cw, win.ch), always the same ones.
 */
static int
xcol(int x)
{
	return win.hborderpx + x * win.cw + (win.ex ? x * win.ex / win.nx : 0);
}

static int
yrow(int y)
{
	return win.vborderpx + y * win.ch + (win.ey ? y * win.ey / win.ny : 0);
}

/* The column and the row a pixel is in. */
static int
colat(int px)
{
	int x = (px - win.hborderpx) / win.cw;

	while (win.ex && x > 0 && xcol(x) > px)
		x--;
	return x;
}

static int
rowat(int py)
{
	int y = (py - win.vborderpx) / win.ch;

	while (win.ey && y > 0 && yrow(y) > py)
		y--;
	return y;
}

/* How high row y is. */
int
xrowh(int y)
{
	return win.ey ? yrow(y + 1) - yrow(y) : win.ch;
}

int
evcol(XEvent *e)
{
	int x = e->xbutton.x - win.hborderpx;
	LIMIT(x, 0, win.tw - 1);
	return colat(x + win.hborderpx);
}

int
evrow(XEvent *e)
{
	int y = e->xbutton.y - win.vborderpx;
	LIMIT(y, 0, win.th - 1);
	return rowat(y + win.vborderpx);
}

void
mousesel(XEvent *e, int done)
{
	int seltype = SEL_REGULAR;
	uint state = e->xbutton.state & ~Button1Mask, mask = selmasks[SEL_RECTANGULAR];

	/* (the keys that lead past a program may be the same) */
	if (mask && (match(mask, state) || match(mask, unforced(state))))
		seltype = SEL_RECTANGULAR;
	selextend(seltype == SEL_RECTANGULAR ? evcol(e) :
	          xlogicalcol(evcol(e), evrow(e)), evrow(e), seltype, done);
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

	mouse_col = xlogicalcol(evcol(e), evrow(e));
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
 * long as the pointer is there, faster further out and after a while. On the
 * alternate screen the program is asked to scroll, as by the wheel, where the
 * button was pressed; what it does then is followed (selshift).
 */
static struct {
	int dir;           /* 1 back, -1 forward */
	struct timespec since, next;
	XEvent e;          /* where the pointer is */
	XEvent from;       /* where it was pressed */
	int app;           /* it is the program that scrolls */
	struct timespec at; /* when it was asked last */
	int asked;         /* so many turns of the wheel are not answered yet */
	int vain;          /* and so many times nothing came of it */
	int lines;         /* what one of them scrolls by */
} dragscroll;

static void
msafter(struct timespec *t, const struct timespec *now, int ms)
{
	*t = *now;
	t->tv_nsec += ms * 1000000L;
	t->tv_sec += t->tv_nsec / 1000000000L;
	t->tv_nsec %= 1000000000L;
}

static void
dragscrollat(XEvent *e)
{
	int y = e->xbutton.y, dir;

	dir = y < win.vborderpx || y <= 0 ? 1 :
	      y >= win.vborderpx + win.th || y >= win.h - 1 ? -1 : 0;
	if (dir != dragscroll.dir) {
		clock_gettime(CLOCK_MONOTONIC, &dragscroll.since);
		/* not when just touched */
		msafter(&dragscroll.next, &dragscroll.since, 120);
		dragscroll.asked = dragscroll.vain = 0;
	}
	dragscroll.dir = dir;
	dragscroll.e = *e;
	if (dir && !dragscroll.app)
		dragscroll.app = selfollow();
}

/* The button is let go, or pressed anew. */
static void
dragscrollend(void)
{
	dragscroll.dir = dragscroll.app = dragscroll.lines = 0;
	selfollowed();
}

/* The button is held on a program that scrolls by itself: what it scrolled
 * by is followed, and it is asked for more. */
static void
dragscrollapp(double *timeout)
{
	struct timespec now;
	XEvent e = dragscroll.from;
	int n = selshift(), out, y = dragscroll.e.xbutton.y, i;
	double left;

	clock_gettime(CLOCK_MONOTONIC, &now);
	if (n) {
		if (dragscroll.asked) {
			dragscroll.lines = MAX(dragscroll.lines,
			                       abs(n) / dragscroll.asked);
			msafter(&dragscroll.next, &dragscroll.at, 40);
		}
		dragscroll.asked = dragscroll.vain = 0;
		mousesel(&dragscroll.e, 0);
	}
	if (!dragscroll.dir || !(buttons & 1))
		return;
	if ((left = TIMEDIFF(dragscroll.next, now)) <= 0) {
		/* at the end of its text nothing comes any more */
		if (dragscroll.asked && ++dragscroll.vain > 3)
			return;
		/* no more at once than leaves some of the text to be seen: by
		 * that it is known how far it went */
		out = dragscroll.dir > 0 ? win.vborderpx - y :
		                           y - win.vborderpx - win.th;
		n = !dragscroll.lines ? 1 : MIN((1 + MAX(out, 0) / win.ch) *
				(1 + TIMEDIFF(now, dragscroll.since) / 1000),
				win.th / win.ch / 4 / dragscroll.lines);
		dragscroll.asked = MAX(n, 1);
		e.type = ButtonPress;
		e.xbutton.state = 0;
		e.xbutton.button = dragscroll.dir > 0 ? Button4 : Button5;
		for (i = 0; i < dragscroll.asked; i++) {
			if (IS_SET(MODE_MOUSE))
				mousereport(&e);
			else
				ttywrite(dragscroll.dir > 0 ? "\031" : "\005", 1, 1);
		}
		dragscroll.at = now;
		left = 250;
		msafter(&dragscroll.next, &now, left);
	}
	*timeout = *timeout < 0 ? left : MIN(*timeout, left);
}

/* Scrolls if it is time to; *timeout becomes the time to the next step. */
static void
dragscrolltick(double *timeout)
{
	struct timespec now;
	double left;
	int back = 0, n, y = dragscroll.e.xbutton.y, out;

	if (dragscroll.app) {
		dragscrollapp(timeout);
		return;
	}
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
		msafter(&dragscroll.next, &now, left);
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
	size_t l, left;
	int word = 0, any = 0;

	if (!s || !*s) {
		free(s);
		return;
	}
	left = strlen(s);
	for (p = s; snap && left && (l = utf8decode(p, &r, left)); p += l) {
		left -= l;
		any |= r != ' ' && r != '\n';
		word |= r < 0x80 ? isalnum(r) != 0 :
		        r > 0xbf && !BETWEEN(r, 0x2000, 0x2bff) &&
		        !BETWEEN(r, 0xe000, 0xf8ff) && r < 0xf0000;
		if (clicks ? word : any)
			break;
	}
	free(s);
	if (copyonselect && (!snap || (clicks ? word : any)))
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

	if (menubutton(e, 1))
		return;
	if (1 <= btn && btn <= 11)
		buttons |= 1 << (btn-1);
	if (barpress(e))
		return;
	if (IS_SET(MODE_MOUSE))
		tleftmodes();

	/* Ctrl+click on a link opens it, whatever the program asked for */
	if (btn == Button1 && (e->xbutton.state & ControlMask) &&
	    !(e->xbutton.state & ShiftMask) && xlinkclick(xlogicalcol(evcol(e), evrow(e)), evrow(e))) {
		linkclick = 1;
		return;
	}

	/* the wheel is turned while a selection is dragged: it goes on over
	 * what the program scrolls to */
	if (BETWEEN(btn, 4, 5) && buttons & 1 && !b1app && !b1click &&
	    !dragscroll.app)
		dragscroll.app = selfollow();

	/* left button always selects, even when the application grabs the mouse */
	if (IS_SET(MODE_MOUSE) && btn != Button1 && !forced(e->xbutton.state)) {
		mousereport(e);
		return;
	}

	if (mouseaction(e, 0)) {
		/* (the wheel, while a selection is dragged) */
		if (buttons & 1 && !b1app && !b1click && !dragscroll.app)
			mousesel(e, 0);
		return;
	}

	if (btn == Button1) {
		b1click = IS_SET(MODE_MOUSE) && !forced(e->xbutton.state);
		if (b1click)
			b1press = *e;
		dragscrollend();
		dragscroll.from = dragscroll.e = *e;
		b1snap = clicksnap(e);
		if (b1click && (IS_SET(MODE_MOUSEMOTION) || IS_SET(MODE_MOUSEMANY)) &&
		    isframe(getglyphat(xlogicalcol(evcol(e), evrow(e)), evrow(e)).u)) {
			b1click = 0;
			b1app = 1;
			selclear();
			mousereport(e);
			return;
		}
		selstart(xlogicalcol(evcol(e), evrow(e)), evrow(e), b1snap);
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


/* ---- drag and drop, XDND ---- */











void
brelease(XEvent *e)
{
	int btn = e->xbutton.button;

	if (1 <= btn && btn <= 11)
		buttons &= ~(1 << (btn-1));
	if (menubutton(e, 0))
		return;

	if (btn == Button1) {
		if (dragscroll.app) { /* what has scrolled until now */
			selshift();
			dragscroll.dir = 0;
		}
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
		dragscrollend();
		/* a finished selection also goes to the clipboard (Ctrl+V pastes
		 * it); a click that selected nothing leaves it as it was */
		copysel(b1snap, 0);
	}
}

void
bmotion(XEvent *e)
{
	if (menumotion(e))
		return;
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
	int col, row, bx = MAX(borderpx, padx), by = MAX(borderpx, pady);

	menuhide();
	held.on = termpartly = 0;
	if (width != 0)
		win.w = width;
	if (height != 0)
		win.h = height;

	if (stretch)
		bx = padx, by = pady;
	col = (win.w - 2 * bx) / win.cw;
	row = (win.h - 2 * by) / win.ch;
	col = MAX(1, col);
	row = MAX(1, row);

	win.hborderpx = padx + (win.w - 2 * padx - col * win.cw) * anysize_halign / 100;
	win.vborderpx = pady + (win.h - 2 * pady - row * win.ch) * anysize_valign / 100;
	win.nx = col;
	win.ny = row;
	win.ex = win.ey = 0;
#ifndef __ANDROID__
	if (stretch) {
		win.ex = win.w - 2 * bx - col * win.cw;
		win.ey = win.h - 2 * by - row * win.ch;
		LIMIT(win.ex, 0, col);
		LIMIT(win.ey, 0, row);
		win.hborderpx = (win.w - col * win.cw - win.ex) / 2;
		win.vborderpx = (win.h - row * win.ch - win.ey) / 2;
	}
#endif

#ifndef __ANDROID__
	/* one that goes on for another program (hot.h) has its screen */
	if (!hotscreen || !tsized(col, row))
#endif
	tresize(col, row);
	xresize(col, row);
	ttyresize(col * win.cw, row * win.ch);
}

#ifndef __ANDROID__
/*
 * The window has another size and more are to come: only its picture gets it.
 * The columns and rows, and where they begin, are fitted once it stays (held):
 * at every step the text would jump by a row, or be wrapped anew.
 */
static void
cresizelater(int width, int height)
{
	menuhide();
	win.w = width;
	win.h = height;
	held.on = termpartly = 1;
	clock_gettime(CLOCK_MONOTONIC, &held.at);
	xresize(win.tw / win.cw, win.th / win.ch);
	tfulldirt();
}

/* The text is fitted if it is time, or the timeout is until then. */
static int
heldtick(const struct timespec *now, double *timeout)
{
	double left;

	if (!held.on)
		return 0;
	left = resizedelay - TIMEDIFF((*now), held.at);
	if (left > 0) {
		*timeout = *timeout < 0 ? left : MIN(*timeout, left);
		return 0;
	}
	cresize(0, 0);
	return 1;
}
#endif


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
	if (x1 >= x2 || y1 >= y2)
		return;
	xstale(x1, y1, x2, y2);
	XftDrawBackground(xw.draw,
			&dc.col[IS_SET(MODE_REVERSE)? defaultfg : defaultbg],
			x1, y1, x2-x1, y2-y1);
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
#if defined(WAYLAND) && !defined(__ANDROID__)
		/* the font is opened in pixels of the scaled window */
		fontval /= xw.scale / 120.0;
#endif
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
	if (stylepattern) {
		FcPatternDestroy(stylepattern);
		stylepattern = NULL;
	}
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

#ifndef __ANDROID__
/* True in a new process, for a program apart from us (no zombie is left). */
static int
apart(void)
{
	pid_t pid;
	int fd;

	if ((pid = fork()) == 0) {
		setsid();
		if (fork() != 0)
			_exit(0);
		if ((fd = open("/dev/null", O_RDWR)) >= 0) {
			dup2(fd, 0);
			dup2(fd, 1);
			dup2(fd, 2);
		}
		signal(SIGPIPE, SIG_DFL);
		signal(SIGUSR1, SIG_DFL);
		return 1;
	}
	if (pid > 0)
		waitpid(pid, NULL, 0);
	return 0;
}

/* The link opened by its own program. */
static void
xopenurl(const char *url)
{
	if (linkok(url) && linkopen && *linkopen && apart()) {
		execlp(linkopen, linkopen, url, (char *)NULL);
		_exit(127);
	}
}
#endif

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

static void xseams(void);
#ifndef __ANDROID__
static void xcopypix(int, int, int, int, int, int);
#else
#define xcopypix(x, y, w, h, tox, toy) ((void)0) /* (no stretch there) */
#endif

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
		XftDrawRect(xw.draw, fg, xcol(a), yrow(y) + dc.font.ascent +
		            MAX(1, (int)roundf(dc.font.height / 9.0)),
		            xcol(b + 1) - xcol(a), thick);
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
		w = wcwidth(r) == 2 || isemojipresentation(r) ? 2 : 1;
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
	a = y1 <= 0 || change || moved ? 0 : yrow(y1);
	b = y2 >= win.th / win.ch - 1 || change || moved ? win.h :
	    yrow(y2 + 1);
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

static struct { XftFont *xfont; hb_font_t *hb; } hbfonts[16];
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

/*
 * ---- lines, blocks and shades: drawn by us, not from a font ----
 *
 * What one cell of these has must go on in the next, to the pixel, or a frame
 * has gaps and a bar a grid in it; the glyphs of a font are as large as its
 * maker had them. Each is worked out once as the part of every pixel of a cell
 * that it covers.
 */
#define BOXES 220

static int
boxindex(Rune r)
{
	if (!ownboxes)
		return -1;
	return BETWEEN(r, 0x2500, 0x259f) ? (int)(r - 0x2500) :
	       BETWEEN(r, 0x1fb00, 0x1fb3b) ? (int)(r - 0x1fb00) + 160 : -1;
}

static struct {
	uchar *a;       /* what is covered, 0 to 255 */
	int w, h;
	int t, heavy;   /* a thin line and a thick one */
} box;

static void
boxfill(int x1, int y1, int x2, int y2, int v)
{
	int y;

	x1 = MAX(x1, 0);
	x2 = MIN(x2, box.w);
	for (y = MAX(y1, 0); y < MIN(y2, box.h) && x1 < x2; y++)
		memset(box.a + y * box.w + x1, v, x2 - x1);
}

/*
 * The two arms of a line along one axis, each from the edge of the cell to its
 * middle: 0 none, 1 thin, 2 thick, 3 double. across are the arms of the line
 * that crosses it: they decide where these end.
 */
static void
boxarms(int upright, const int arm[2], const int across[2])
{
	int t = box.t, len = upright ? box.h : box.w, wide = upright ? box.w : box.h;
	int mid = (len - t) / 2, at = (wide - t) / 2;
	/* how far from the middle a double line's two are, either way */
	int off = t + (t == 1 && len > 6), offat = t + (t == 1 && wide > 6);
	int side, line, end, from, th, other, thick = t;

	if (across[0] == 2 || across[1] == 2)
		thick = box.heavy;
	for (side = 0; side < 2; side++) {
		other = arm[!side];
		for (line = 0; line < (arm[side] == 3 ? 2 : arm[side] > 0); line++) {
			end = mid - (thick - t) / 2 + (side ? 0 : thick);
			if (arm[side] == 3) {
				th = t;
				from = at + (line ? offat : -offat);
				if (across[line] == 3)
					end = side ? mid + off : mid - off + t;
				else if (across[!line] == 3 && !other)
					end = side ? mid - off : mid + off + t;
			} else {
				th = arm[side] == 2 ? box.heavy : t;
				from = at - (th - t) / 2;
				if (across[0] == 3 && across[1] == 3 && !other)
					end = side ? mid + off : mid - off + t;
				else if ((across[0] == 3 || across[1] == 3) && !other)
					end = side ? mid - off : mid + off + t;
			}
			if (upright)
				boxfill(from, side ? end : 0, from + th, side ? len : end, 255);
			else
				boxfill(side ? end : 0, from, side ? len : end, from + th, 255);
		}
	}
}

/* Round corners and diagonals: the part of each pixel near enough to them. */
static void
boxcurve(Rune r)
{
	double X = (box.w - box.t) / 2 + box.t / 2.0;
	double Y = (box.h - box.t) / 2 + box.t / 2.0, half = box.t / 2.0;
	double u, v, R, d, slope = hypot(box.w, box.h);
	int sx = r == 0x256d || r == 0x2570 ? 1 : -1;
	int sy = r == 0x256d || r == 0x256e ? 1 : -1;
	int x, y, i, n, on;

	/* (the last pixel is straight: the next cell goes on from it) */
	R = MAX(MIN(sx > 0 ? box.w - X : X, sy > 0 ? box.h - Y : Y) - 1, half);
	for (y = 0; y < box.h; y++) {
		for (x = 0; x < box.w; x++) {
			for (i = n = 0; i < 64; i++) {
				u = x + (i % 8 + 0.5) / 8;
				v = y + (i / 8 + 0.5) / 8;
				if (r <= 0x2570) {
					u = (u - X) * sx;
					v = (v - Y) * sy;
					on = v > R ? fabs(u) <= half :
					     u > R ? fabs(v) <= half :
					     fabs(hypot(u - R, v - R) - R) <= half;
				} else {
					d = fabs(u * box.h - v * box.w) / slope;
					on = r != 0x2571 && d <= half;
					d = fabs((box.w - u) * box.h - v * box.w) / slope;
					on |= r != 0x2572 && d <= half;
				}
				n += on;
			}
			box.a[y * box.w + x] = (n * 255 + 32) / 64;
		}
	}
}

/* U+2500 and on: two bits an arm, up, right, down and left */
static const uchar boxarmsof[128] = {
	0x44, 0x88, 0x11, 0x22, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0x18, 0x24, 0x28,
	0x50, 0x90, 0x60, 0xa0, 0x05, 0x09, 0x06, 0x0a, 0x41, 0x81, 0x42, 0x82, 0x15, 0x19, 0x16, 0x25,
	0x26, 0x1a, 0x29, 0x2a, 0x51, 0x91, 0x52, 0x61, 0x62, 0x92, 0xa1, 0xa2, 0x54, 0x94, 0x58, 0x98,
	0x64, 0xa4, 0x68, 0xa8, 0x45, 0x85, 0x49, 0x89, 0x46, 0x86, 0x4a, 0x8a, 0x55, 0x95, 0x59, 0x99,
	0x56, 0x65, 0x66, 0x96, 0x5a, 0xa5, 0x69, 0x9a, 0xa9, 0xa6, 0x6a, 0xaa, 0x00, 0x00, 0x00, 0x00,
	0xcc, 0x33, 0x1c, 0x34, 0x3c, 0xd0, 0x70, 0xf0, 0x0d, 0x07, 0x0f, 0xc1, 0x43, 0xc3, 0x1d, 0x37,
	0x3f, 0xd1, 0x73, 0xf3, 0xdc, 0x74, 0xfc, 0xcd, 0x47, 0xcf, 0xdd, 0x77, 0xff, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x40, 0x01, 0x04, 0x10, 0x80, 0x02, 0x08, 0x20, 0x48, 0x21, 0x84, 0x12,
};
/* What character r covers of a cell of w by h, into a. */
static void
boxdraw(Rune r, uchar *a, int w, int h)
{
	/* the quarters U+2596 and on have: upper left, right, lower left, right */
	static const uchar quarter[10] = { 4, 8, 1, 13, 9, 7, 11, 2, 6, 14 };
#define EIGHTH(size, n) (((size) * (n) + 4) / 8)
	int i, n, th, a0, len, v = r < 0x2580 ? boxarmsof[r - 0x2500] : 0;

	box.a = a;
	box.w = w;
	box.h = h;
	/* (a double line has to fit in a narrow cell, with room at its sides) */
	box.t = MAX(1, MIN((int)roundf(dc.font.height / 13.5), (w - 2) / 3));
	box.heavy = MAX(box.t + 1, roundf(dc.font.height / 6.5));
	memset(a, 0, (size_t)w * h);
	if (v) {
		int up[2] = { v & 3, v >> 4 & 3 }, along[2] = { v >> 6, v >> 2 & 3 };

		boxarms(1, up, along);
		boxarms(0, along, up);
	} else if (BETWEEN(r, 0x256d, 0x2573)) {
		boxcurve(r);
	} else if (r < 0x2580) {
		/* dashes: as many in a cell, half a gap at each end */
		n = r >= 0x254c ? 2 : r >= 0x2508 ? 4 : 3;
		th = r & 1 ? box.heavy : box.t;
		len = r & 2 ? h : w;
		a0 = ((r & 2 ? w : h) - box.t) / 2 - (th - box.t) / 2;
		for (i = 0; i < n; i++) {
			int p = len * i / n, q = len * (i + 1) / n;
			int gap = MAX(1, (q - p) / 4);

			if (r & 2)
				boxfill(a0, p + gap / 2, a0 + th, q - (gap - gap / 2), 255);
			else
				boxfill(p + gap / 2, a0, q - (gap - gap / 2), a0 + th, 255);
		}
	} else if (r == 0x2580) {
		boxfill(0, 0, w, EIGHTH(h, 4), 255);
	} else if (r <= 0x2588) {
		boxfill(0, MIN(EIGHTH(h, 0x2588 - r), h - 1), w, h, 255);
	} else if (r <= 0x258f) {
		boxfill(0, 0, MAX(EIGHTH(w, 0x2590 - r), 1), h, 255);
	} else if (r == 0x2590) {
		boxfill(EIGHTH(w, 4), 0, w, h, 255);
	} else if (r <= 0x2593) {
		boxfill(0, 0, w, h, (r - 0x2590) * 64);
	} else if (r == 0x2594) {
		boxfill(0, 0, w, MAX(EIGHTH(h, 1), 1), 255);
	} else if (r == 0x2595) {
		boxfill(MIN(EIGHTH(w, 7), w - 1), 0, w, h, 255);
	} else if (r <= 0x259f) {
		for (i = 0; i < 4; i++) {
			if (quarter[r - 0x2596] >> i & 1)
				boxfill(i & 1 ? EIGHTH(w, 4) : 0, i & 2 ? EIGHTH(h, 4) : 0,
				        i & 1 ? w : EIGHTH(w, 4), i & 2 ? h : EIGHTH(h, 4), 255);
		}
	} else {
		/* sixths; those that are a half or all of the cell are not here */
		v = r - 0x1fb00 + 1;
		v += v >= 0x15;
		v += v >= 0x2a;
		for (i = 0; i < 6; i++) {
			if (v >> i & 1)
				boxfill(i & 1 ? EIGHTH(w, 4) : 0, (h * (i / 2) + 1) / 3,
				        i & 1 ? w : EIGHTH(w, 4), (h * (i / 2 + 1) + 1) / 3, 255);
		}
	}
}

#if defined(WAYLAND) || defined(__ANDROID__)
/* They are the glyphs of a font of their own. */
static WGlyph *boxglyphs[4 * BOXES]; /* (cells of four sizes: stretch) */
static XftFont boxfont = { .glyphs = boxglyphs, .nglyphs = 4 * BOXES, .scale = 1 };

static void
boxunload(void)
{
	int i;

	for (i = 0; i < 4 * BOXES; i++) {
		if (boxglyphs[i] && boxglyphs[i]->img)
			pixman_image_unref(boxglyphs[i]->img);
		free(boxglyphs[i]);
		boxglyphs[i] = NULL;
	}
}

static void
boxspec(XftGlyphFontSpec *spec, Rune r, int i, int w, int h)
{
	int y, stride;
	uchar *a, *to;
	WGlyph *g;

	i += BOXES * ((w > win.cw) + 2 * (h > win.ch));
	spec->font = &boxfont;
	spec->glyph = i;
	if (boxglyphs[i])
		return;
	g = boxglyphs[i] = xmalloc(sizeof(*g));
	memset(g, 0, sizeof(*g));
	if (!(g->img = pixman_image_create_bits(PIXMAN_a8, w, h, NULL, 0)))
		return;
	a = xmalloc((size_t)w * h);
	boxdraw(r, a, w, h);
	to = (uchar *)pixman_image_get_data(g->img);
	stride = pixman_image_get_stride(g->img);
	for (y = 0; y < h; y++)
		memcpy(to + y * stride, a + y * w, w);
	free(a);
	g->w = w;
	g->h = h;
	g->adv = w;
}
#else
/* On X they are rectangles, as few as will do. */
#define BOXGLYPH (1u << 27)
static struct { uchar *a; Rune r; } boxglyphs[4 * BOXES];

static void
boxunload(void)
{
	int i;

	for (i = 0; i < 4 * BOXES; i++) {
		free(boxglyphs[i].a);
		boxglyphs[i].a = NULL;
	}
}

static void
boxspec(XftGlyphFontSpec *spec, Rune r, int i, int w, int h)
{
	i += BOXES * ((w > win.cw) + 2 * (h > win.ch));
	spec->font = NULL;
	spec->glyph = BOXGLYPH | i;
	if (boxglyphs[i].a)
		return;
	boxglyphs[i].a = xmalloc((size_t)w * h);
	boxdraw(r, boxglyphs[i].a, w, h);
}

static void
xdrawbox(Color *fg, int i, int x0, int y0)
{
	const uchar *a = boxglyphs[i].a, *l;
	int x, x1, y, y1, w = win.cw + i / BOXES % 2, h = win.ch + i / BOXES / 2;
	Color c = *fg;

	for (y = 0; y < h; y = y1) {
		l = a + y * w;
		for (y1 = y + 1; y1 < h && !memcmp(l, a + y1 * w, w); y1++)
			;
		for (x = 0; x < w; x = x1) {
			for (x1 = x + 1; x1 < w && l[x1] == l[x]; x1++)
				;
			if (!l[x])
				continue;
			c.color.red = fg->color.red * l[x] / 255;
			c.color.green = fg->color.green * l[x] / 255;
			c.color.blue = fg->color.blue * l[x] / 255;
			c.color.alpha = fg->color.alpha * l[x] / 255;
			/* (XftDrawRect does not blend, it replaces) */
			XRenderFillRectangle(xw.dpy, PictOpOver,
					XftDrawPicture(xw.draw), &c.color,
					x0 + x, y0 + y, x1 - x, y1 - y);
		}
	}
}
#endif

/*
 * Glyphs that are drawn together in one cell: those of characters that share
 * it (term.h), as the font puts them. Each such set is kept once; a cell's
 * spec has no font then, and in place of a glyph SETGLYPH and its number.
 */
#define SETGLYPH (1u << 28)
#define SETMOST  8

typedef struct {
	int n, next;
	struct { XftFont *font; FT_UInt glyph; int dx, dy; } g[SETMOST];
} CellGlyphs;

static struct {
	CellGlyphs *set;
	int n, cap;
	/* the set of a cell's characters in a look: what is known */
	struct { Rune u; uint look; FT_UInt glyph; int next; } *of;
	int nof, ofcap;
	/* where to look for either, the number + 1 (0: nowhere) */
	int setat[256], ofat[256];
} sets;

static FT_UInt
keepset(const CellGlyphs *s)
{
	uint h = s->n;
	int i, k;

	for (k = 0; k < s->n; k++)
		h = (h ^ s->g[k].glyph ^ (uint)s->g[k].dx << 16 ^
		     (uint)s->g[k].dy << 24) * 0x9e3779b1u;
	h >>= 24;
	for (i = sets.setat[h] - 1; i >= 0; i = sets.set[i].next - 1) {
		if (sets.set[i].n != s->n)
			continue;
		for (k = 0; k < s->n && sets.set[i].g[k].font == s->g[k].font &&
		     sets.set[i].g[k].glyph == s->g[k].glyph &&
		     sets.set[i].g[k].dx == s->g[k].dx &&
		     sets.set[i].g[k].dy == s->g[k].dy; k++)
			;
		if (k == s->n)
			return SETGLYPH | i;
	}
	if (sets.n == sets.cap) {
		sets.cap += 32;
		sets.set = xrealloc(sets.set, sets.cap * sizeof(*sets.set));
	}
	sets.set[sets.n] = *s;
	sets.set[sets.n].next = sets.setat[h];
	sets.setat[h] = sets.n + 1;
	return SETGLYPH | sets.n++;
}

/*
 * A font again, wider: for a glyph that stands for the letters of several
 * cells. (They are few: لا is nearly the only one.)
 */
static struct { XftFont *from, *font; int width; } wides[8];
static int nwides;

static XftFont *
xwidefont(XftFont *f, double times)
{
	int i, width = lround(times * 64);
	FcMatrix m = { 1, 0, 0, 1 }, *had;
	FcPattern *p;
	XftFont *wide;

	for (i = 0; i < nwides; i++)
		if (wides[i].from == f && wides[i].width == width)
			return wides[i].font;
	if (nwides == LEN(wides) || !(p = FcPatternDuplicate(f->pattern)))
		return f;
	if (FcPatternGetMatrix(p, FC_MATRIX, 0, &had) == FcResultMatch)
		m = *had;
	m.xx *= width / 64.0;
	m.xy *= width / 64.0;
	FcPatternDel(p, FC_MATRIX);
	FcPatternAddMatrix(p, FC_MATRIX, &m);
	if (!(wide = XftFontOpenPattern(xw.dpy, p))) {
		FcPatternDestroy(p);
		wide = f;
	}
	wides[nwides].from = f;
	wides[nwides].width = width;
	return wides[nwides++].font = wide;
}

void
hbunloadfonts(void)
{
	boxunload();
	while (nwides > 0) {
		nwides--;
		if (wides[nwides].font != wides[nwides].from)
			XftFontClose(xw.dpy, wides[nwides].font);
	}
	if (sets.n) {
		sets.n = sets.nof = 0;
		memset(sets.setat, 0, sizeof(sets.setat));
		memset(sets.ofat, 0, sizeof(sets.ofat));
	}
	while (nhbfonts > 0) {
		nhbfonts--;
		hb_font_destroy(hbfonts[nhbfonts].hb);
		XftUnlockFace(hbfonts[nhbfonts].xfont);
	}
}

/* How much of a font's own size its glyphs are drawn at. */
static double
fontscale(const XftFont *f)
{
#if defined(WAYLAND) || defined(__ANDROID__)
	return f->scale;
#else
	return 1;
#endif
}

static hb_buffer_t *cellshapebuf;

/* The characters of one cell shaped with a font into a set; 0: it lacks one. */
static int
shapecell(XftFont *f, const Rune *r, int n, CellGlyphs *s)
{
	hb_buffer_t *buf = cellshapebuf;
	hb_glyph_info_t *info;
	hb_glyph_position_t *pos;
	hb_font_t *font = hbfont(f);
	unsigned int i, ng;
	double scale = fontscale(f);
	long x = 0;

	if (!font)
		return 0;
	if (!buf)
		buf = cellshapebuf = hb_buffer_create();
	hb_buffer_clear_contents(buf);
	hb_buffer_add_utf32(buf, r, n, 0, n);
	hb_buffer_set_direction(buf, HB_DIRECTION_LTR);
	hb_buffer_guess_segment_properties(buf);
	hb_shape(font, buf, NULL, 0);
	info = hb_buffer_get_glyph_infos(buf, &ng);
	pos = hb_buffer_get_glyph_positions(buf, &ng);
	s->n = 0;
	for (i = 0; i < ng; i++) {
		if (!info[i].codepoint)
			return 0;
		if (s->n < SETMOST) {
			s->g[s->n].font = f;
			s->g[s->n].glyph = info[i].codepoint;
			s->g[s->n].dx = lround((x + pos[i].x_offset) * scale / 64);
			s->g[s->n].dy = -lround(pos[i].y_offset * scale / 64);
			s->n++;
		}
		x += pos[i].x_advance;
	}
	return s->n;
}

static int
ligchar(Rune r)
{
	return r < 128 && r > ' ' && strchr("!#$%&*+-./:;<=>?@\\^_|~[](){}'\"`,", r);
}

/* The glyphs of cells [0, n) of one font and look, as the font joins them. */
static hb_buffer_t *ligbuf;
static FT_UInt *liggot;
static int liggotcap;

static void
hbshaperun(XftGlyphFontSpec *specs, const Rune *runes, const Glyph **cells,
           int n, hb_direction_t dir)
{
	hb_buffer_t *buf = ligbuf;
	FT_UInt *got = liggot;
	int gotcap = liggotcap;
	static const hb_feature_t nokern = { HB_TAG('k','e','r','n'), 0, 0, (unsigned)-1 };
	hb_glyph_info_t *info;
	hb_glyph_position_t *pos;
	hb_font_t *font;
	unsigned int i, k, ng;
	FT_UInt space;
	Rune all[JOINMOST];
	int join = 0, marks = 0, shared = 0, m, len, room;

	for (i = 0; i + 1 < (unsigned)n && !join; i++)
		join = ligchar(runes[i]) && ligchar(runes[i + 1]);
	if ((!join && dir == HB_DIRECTION_LTR) ||
	    !(font = hbfont(specs[0].font)))
		return;
	if (!buf)
		buf = ligbuf = hb_buffer_create();
	hb_buffer_clear_contents(buf);
	hb_buffer_set_content_type(buf, HB_BUFFER_CONTENT_TYPE_UNICODE);
	for (i = 0; i < (unsigned)n; i++) {
		len = dir == HB_DIRECTION_RTL ? tjoined(cells[i]->u, all) : 1;
		marks |= len > 1;
		hb_buffer_add(buf, runes[i], i);
		for (m = 1; m < len; m++)
			hb_buffer_add(buf, all[m], i);
	}
	hb_buffer_set_direction(buf, dir);
	hb_buffer_guess_segment_properties(buf);
	hb_shape(font, buf, &nokern, 1);
	info = hb_buffer_get_glyph_infos(buf, &ng);
	if (n > gotcap) {
		gotcap = liggotcap = n;
		got = liggot = xrealloc(got, gotcap * sizeof(*got));
	}
	memset(got, 0, n * sizeof(*got));
	for (i = 0; i < ng; i++) {
		if (!info[i].codepoint || info[i].cluster >= (unsigned)n)
			return;	/* the font lacks something: as it was */
		/* (in text written to the left the marks come first) */
		if (!got[info[i].cluster] || marks)
			got[info[i].cluster] = info[i].codepoint;
	}
	/* cells joined into the glyph of one before them show nothing */
	space = charindex(specs[0].font, ' ');
	for (i = 0; i < (unsigned)n; i++) {
		specs[i].glyph = got[i] ? got[i] : space;
		shared |= !got[i];
	}
	if (!marks && !(shared && dir == HB_DIRECTION_RTL))
		return;
	/* a letter and its marks, which are where the font has them from it;
	 * and one glyph for the letters of several cells is as wide as these */
	pos = hb_buffer_get_glyph_positions(buf, &ng);
	for (i = 0; i < ng; i = k) {
		CellGlyphs s = { 0 };
		double scale = fontscale(specs[0].font), times = 1;
		XftFont *font = specs[0].font;
		long x = 0, base = 0;

		for (k = i; k < ng && info[k].cluster == info[i].cluster; k++) {
			if (info[k].codepoint == got[info[i].cluster])
				base = x + pos[k].x_offset;
			x += pos[k].x_advance;
		}
		for (room = 1; dir == HB_DIRECTION_RTL &&
		     info[i].cluster + room < (unsigned)n &&
		     !got[info[i].cluster + room]; room++)
			;
		if ((k - i < 2 && room < 2) || k - i > SETMOST)
			continue;
		if (room > 1 && x > 0)
			times = room * win.cw / (x * scale / 64);
		if (times > 1.02)
			font = xwidefont(font, times);
		if (font == specs[0].font)
			times = 1;
		for (x = 0; s.n < (int)(k - i); s.n++) {
			hb_glyph_position_t *p = &pos[i + s.n];

			s.g[s.n].font = font;
			s.g[s.n].glyph = info[i + s.n].codepoint;
			s.g[s.n].dx = lround((x + p->x_offset - base) * scale *
					times / 64) - (room - 1) * win.cw;
			s.g[s.n].dy = -lround(p->y_offset * scale / 64);
			x += p->x_advance;
		}
		specs[info[i].cluster].font = NULL;
		specs[info[i].cluster].glyph = keepset(&s);
	}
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
			hbshaperun(specs + i, runes + i, cells + i, j - i,
			           HB_DIRECTION_LTR);
	}
}

/*
 * Right-to-left text in a row segment: its runs are shaped as they
 * are written (so Arabic letters join), and every glyph is put in
 * the column it is shown in (bidi.h). The cells, and so copying and
 * the cursor, stay in the order the program wrote them.
 */
static int bidirow; /* the row being drawn has right-to-left text */
static int inruns;  /* ... which is known: it is drawn by xdrawruns */

static struct {
	int *type, *level, *visual;
	int cap;
} bidiwork;

static void
hbbidi(XftGlyphFontSpec *specs, const Rune *runes, const Glyph **cells,
       int n)
{
	int *type = bidiwork.type, *level = bidiwork.level;
	int *visual = bidiwork.visual, cap = bidiwork.cap;
	int i, j, x;

	for (i = 0; i < n; i++)
		if (isrtl(runes[i]))
			break;
	if (i == n)
		return;
	if (n > cap) {
		cap = bidiwork.cap = n;
		type = bidiwork.type = xrealloc(type, cap * sizeof(*type));
		level = bidiwork.level = xrealloc(level, cap * sizeof(*level));
		visual = bidiwork.visual = xrealloc(visual, cap * sizeof(*visual));
	}
	if (!bidivisual(runes, n, type, level, visual))
		return;
	/* runs written right to left, of one font and look, shaped */
	for (i = 0; i < n; i = j) {
		for (j = i + 1; j < n && level[j] % 2 == level[i] % 2 &&
		     specs[j].font == specs[i].font &&
		     !ATTRCMP(*cells[j], *cells[i]) &&
		     !(cells[j]->mode & (ATTR_WIDE | ATTR_IMAGE)); j++)
			;
		if (level[i] % 2 && specs[i].font &&
		    !(cells[i]->mode & (ATTR_WIDE | ATTR_IMAGE)))
			hbshaperun(specs + i, runes + i, cells + i, j - i,
			           HB_DIRECTION_RTL);
	}
	/* each glyph in the column it is shown in */
	for (i = 0, x = colat(specs[0].x); i < n; i++) {
		specs[visual[i]].x = xcol(x);
		x += cells[visual[i]]->mode & ATTR_WIDE ? 2 : 1;
	}
}

/* Whether a row segment has right-to-left text in it. */
static int
xhasrtl(Line line, int x1, int x2)
{
	int x;

	if (!bidi)
		return 0;
	for (x = x1; x < x2; x++)
		if (!(line[x].mode & ATTR_IMAGE) && isrtl(tfirst(line[x].u)))
			return 1;
	return 0;
}

/*
 * The shown column of logical column x of row y, and the logical
 * column of the cell shown in column x: the cursor and a click are
 * on the glyph they are on, inside a right-to-left word too.
 */
static struct {
	Rune *runes;
	int *width, *type, *level, *visual;
	int cap;
} mapwork;

static int
xmapcol(int x, int y, int shown)
{
	Rune *runes = mapwork.runes;
	int *width = mapwork.width, *type = mapwork.type, *level = mapwork.level;
	int *visual = mapwork.visual, cap = mapwork.cap;
	int cols = win.cw ? win.tw / win.cw : 0, i;
	Glyph g;

	if (!bidi || cols < 1 || x < 0 || x >= cols)
		return x;
	for (i = 0; i < cols && !isrtl(tfirst(getglyphat(i, y).u)); i++)
		;
	if (i == cols)
		return x;
	if (cols > cap) {
		cap = mapwork.cap = cols;
		runes = mapwork.runes = xrealloc(runes, cap * sizeof(*runes));
		width = mapwork.width = xrealloc(width, cap * sizeof(*width));
		type = mapwork.type = xrealloc(type, cap * sizeof(*type));
		level = mapwork.level = xrealloc(level, cap * sizeof(*level));
		visual = mapwork.visual = xrealloc(visual, cap * sizeof(*visual));
	}
	for (i = 0; i < cols; i++) {
		g = getglyphat(i, y);
		runes[i] = g.mode & (ATTR_WDUMMY | ATTR_IMAGE) ? ' ' : tfirst(g.u);
		width[i] = g.mode & ATTR_WDUMMY ? 0 :
		           g.mode & ATTR_WIDE ? 2 : 1;
	}
	return shown ? bidishowncol(runes, width, cols, x, type, level, visual)
	             : bidilogicalcol(runes, width, cols, x, type, level, visual);
}

static int
xshowncol(int x, int y)
{
	return xmapcol(x, y, 1);
}

static int
xlogicalcol(int x, int y)
{
	return xmapcol(x, y, 0);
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


/*
 * The icons of patched fonts (Nerd Fonts) are up to two cells wide, in one: a
 * blank after one is room for the rest of it, whatever the colour of its text
 * is. Without that, it is made smaller (Wayland). Not so the pieces that bars
 * are put together from (U+E0B0 and on): these are as wide as they should be.
 */
static int
isicon(Rune r)
{
	return (BETWEEN(r, 0xe000, 0xf8ff) && !BETWEEN(r, 0xe0b0, 0xe0d7)) ||
	       BETWEEN(r, 0xf0000, 0x10fffd);
}

/* Whether what is in cell a may go on into b, right of it. */
static int
goeson(const Glyph *a, const Glyph *b)
{
	const ushort seen = ATTR_IMAGE | ATTR_WIDE | ATTR_WDUMMY | ATTR_REVERSE |
	                    ATTR_UNDERLINE | ATTR_STRUCK;

	return b->u == ' ' && (!ATTRCMP(*a, *b) || (a->bg == b->bg &&
	       !(a->mode & seen) && !(b->mode & seen)));
}

/* The font for a character that the terminal's own lacks, and its glyph (0:
 * there is none anywhere). */
static XftFont *
xfontwith(Font *font, Rune rune, int want, FT_UInt *glyph)
{
	int f;

	/* Fallback on font cache, search the font cache for match. */
	for (f = 0; f < frclen; f++) {
		*glyph = XftCharIndex(xw.dpy, frc[f].font, rune);
		/* Everything correct. */
		if (*glyph && frc[f].flags == want)
			return frc[f].font;
		/* We got a default font for a not found glyph. */
		if (!*glyph && frc[f].flags == want && frc[f].unicodep == rune)
			return frc[f].font;
	}

	/* Nothing was found. Use fontconfig to find matching font. */
	if (frclen >= frccap) {
		frccap += 16;
		frc = xrealloc(frc, frccap * sizeof(Fontcache));
	}
	frc[frclen].font = xfallbackfont(font, rune, want);
	frc[frclen].flags = want;
	frc[frclen].unicodep = rune;
	*glyph = XftCharIndex(xw.dpy, frc[frclen].font, rune);
	return frc[frclen++].font;
}

/*
 * The glyphs of characters that share a cell: from the terminal's own font
 * if it has them all, else from one that does, else the first of them and
 * what goes with it. Worked out once for each.
 */
static FT_UInt
xjoinedset(Font *font, Rune u, int wide, int frcflags)
{
	Rune all[JOINMOST];
	CellGlyphs s = { 0 };
	XftFont *f;
	FT_UInt idx;
	uint look = frcflags | wide << 8, h = (u ^ look << 5) & 255;
	int i, k, n, ok = 0, emoji;

	for (i = sets.ofat[h] - 1; i >= 0; i = sets.of[i].next - 1) {
		if (sets.of[i].u == u && sets.of[i].look == look)
			return sets.of[i].glyph;
	}
	n = tjoined(u, all);
	/* a digit with a key around it (U+20E3) is one, too */
	emoji = wide && (isemojibase(all[0]) || all[n-1] == 0x20e3);
	if (emoji) {
		f = xfontwith(font, all[0] < 128 ? 0x20e3 : all[0],
				frcflags | FRC_COLOR, &idx);
		ok = idx && shapecell(f, all, n, &s);
		/* the font has no such one: what it begins with */
		if (ok && s.n > 1)
			s.n = 1;
	}
	if (!ok) {
		for (i = k = 0; i < n; i++) {
			if (!BETWEEN(all[i], 0xfe00, 0xfe0f) && all[i] != 0x20e3)
				all[k++] = all[i];
		}
		n = k ? k : 1;
		ok = shapecell(font->match, all, n, &s);
	}
	for (i = n - 1; !ok && i >= 0; i--) {
		if (charindex(font->match, all[i]))
			continue;
		f = xfontwith(font, all[i], frcflags, &idx);
		ok = idx && shapecell(f, all, n, &s);
	}
	/* one after another given up */
	for (i = n - 1; !ok && i > 0; i--)
		ok = shapecell(font->match, all, i, &s);
	if (!ok) {
		s.n = 1;
		s.g[0].dx = s.g[0].dy = 0;
		s.g[0].font = font->match;
		if (!(s.g[0].glyph = charindex(font->match, all[0])))
			s.g[0].font = xfontwith(font, all[0], frcflags, &s.g[0].glyph);
	}
	if (sets.nof == sets.ofcap) {
		sets.ofcap += 32;
		sets.of = xrealloc(sets.of, sets.ofcap * sizeof(*sets.of));
	}
	idx = keepset(&s);
	sets.of[sets.nof].u = u;
	sets.of[sets.nof].look = look;
	sets.of[sets.nof].glyph = idx;
	sets.of[sets.nof].next = sets.ofat[h];
	sets.ofat[h] = ++sets.nof;
	return idx;
}

static struct {
	Rune *runes;
	const Glyph **cells;
	int cap;
} specwork;

int
xmakeglyphfontspecs(XftGlyphFontSpec *specs, const Glyph *glyphs, int len, int x, int y)
{
	Rune *runes = specwork.runes;
	const Glyph **cells = specwork.cells;
	int cap = specwork.cap;
	float winx = xcol(x), winy = yrow(y), xp, yp;
	ushort mode, prevmode = USHRT_MAX;
	Font *font = &dc.font;
	int frcflags = FRC_NORMAL, want, emoji;
	float runewidth = win.cw;
	Rune rune;
	FT_UInt glyphidx;
	XftFont *specfont;
	int i, b, numspecs = 0;

	if (len > cap) {
		cap = specwork.cap = len;
		runes = specwork.runes = xrealloc(runes, cap * sizeof(*runes));
		cells = specwork.cells = xrealloc(cells, cap * sizeof(*cells));
	}

	for (i = 0, xp = winx, yp = winy + font->ascent; i < len; ++i) {
		/* Fetch rune and mode for current glyph. */
		rune = glyphs[i].u;
		mode = glyphs[i].mode;
		if (win.ex)
			xp = xcol(x + i);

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

		/* so are lines and blocks */
		if ((b = boxindex(rune)) >= 0) {
			boxspec(&specs[numspecs], rune, b,
					xcol(x + i + 1) - xcol(x + i), xrowh(y));
			specs[numspecs].x = (short)xp;
			specs[numspecs].y = (short)winy;
			xp += win.cw * ((mode & ATTR_WIDE) ? 2.0f : 1.0f);
			runes[numspecs] = rune;
			cells[numspecs] = &glyphs[i];
			numspecs++;
			continue;
		}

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

		/* several characters: glyphs of their own; in text that goes
		 * right to left the first, and the rest when it is shaped */
		if (ISJOINED(rune)) {
			Rune first = tfirst(rune);

			if (!bidi || !isrtl(first)) {
				specs[numspecs].font = NULL;
				specs[numspecs].glyph = xjoinedset(font, rune,
						(mode & ATTR_WIDE) != 0, frcflags);
				specs[numspecs].x = (short)xp;
				specs[numspecs].y = (short)yp;
				xp += runewidth;
				runes[numspecs] = first;
				cells[numspecs] = &glyphs[i];
				numspecs++;
				continue;
			}
			rune = first;
		}

		/*
		 * A two-cell emoji is drawn from a colour font, even when
		 * the text font has a black-and-white glyph for it (🌑 in
		 * DejaVu Sans, say): taken from there it would never reach
		 * the colour fallback below.
		 */
		emoji = (mode & ATTR_WIDE) && isemojibase(rune);

		/* Lookup character index with default font. */
		glyphidx = emoji ? 0 : charindex(font->match, rune);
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
		 * Fontconfig's plain match can give a black-and-white emoji
		 * font first (Noto Emoji), and the font cache must not hand
		 * an emoji the text font that drew the same character as
		 * text.
		 */
		want = frcflags | (emoji ? FRC_COLOR : 0);

		specfont = xfontwith(font, rune, want, &glyphidx);
		if (emoji && !glyphidx) {
			/* (☰ is as wide as one, and is none) */
			if ((glyphidx = charindex(font->match, rune)))
				specfont = font->match;
			else
				specfont = xfontwith(font, rune, frcflags, &glyphidx);
		}

		specs[numspecs].font = specfont;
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
	if (bidi && numspecs > 1)
		hbbidi(specs, runes, cells, numspecs);
	for (i = 0; i < numspecs; i++) {
		if (isicon(runes[i]) && specs[i].font &&
		    !(cells[i]->mode & (ATTR_WIDE | ATTR_IMAGE)))
			specs[i].glyph |= i + 1 < numspecs &&
				goeson(cells[i], cells[i+1]) ? FIT_TWO : FIT_ONE;
	}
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

/* The glyphs of characters that share a cell, one over the other. */
static void
xdrawset(Color *fg, const CellGlyphs *s, int x, int y)
{
	XftGlyphFontSpec spec;
	int i;

	for (i = 0; i < s->n; i++) {
		spec.font = s->g[i].font;
		spec.glyph = s->g[i].glyph;
		spec.x = x + s->g[i].dx;
		spec.y = y + s->g[i].dy;
		XftDrawGlyphFontSpec(xw.draw, fg, &spec, 1);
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
#if !defined(WAYLAND) && !defined(__ANDROID__)
		if (specs[i].glyph & BOXGLYPH)
			xdrawbox(fg, specs[i].glyph & ~BOXGLYPH, specs[i].x, specs[i].y);
		else
#endif
		if (specs[i].glyph & SETGLYPH)
			xdrawset(fg, &sets.set[specs[i].glyph & ~SETGLYPH],
					specs[i].x, specs[i].y);
		else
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

#ifdef WAYLAND
#include "wl-port/curl.c"
#else
static void xdrawundercurl(Draw, Color *, int, int, int, int, int);
#endif

/* The colour of the room beside column x of row y, as it is shown. */
static Color *
xedgecolor(int x, int y, Color *made)
{
	XRenderColor c = { .alpha = 0xffff };
	uint32_t i;
	Glyph g;

	if (IS_SET(MODE_REVERSE))
		return &dc.col[defaultfg];
	/* (dim and the other way round: a colour that is only made for it) */
	if (!inruns || bidirow)
		x = xlogicalcol(x, y);
	if (!padextend || !tbacked(x, y, &g) ||
	    (g.mode & (ATTR_REVERSE | ATTR_BOLD_FAINT)) == (ATTR_REVERSE | ATTR_FAINT))
		return &dc.col[defaultbg];
	i = g.mode & ATTR_REVERSE ? g.fg : g.bg;
	if (IS_TRUECOL(i)) {
		c.red = TRUERED(i);
		c.green = TRUEGREEN(i);
		c.blue = TRUEBLUE(i);
		XftColorAllocValue(xw.dpy, xw.vis, xw.cmap, &c, made);
		return made;
	}
	if (g.mode & ATTR_REVERSE && g.mode & ATTR_BOLD && boldbright && i < 8)
		i += 8;
	return &dc.col[i];
}

/* Some of the room around the text, from x0, y0 to x1, y1. */
static void
xborder(const Color *c, int x0, int y0, int x1, int y1)
{
	if (x0 >= x1 || y0 >= y1)
		return;
#ifdef WAYLAND
	if (drawpass == 1) {
		wdeferrect(c, x0, y0, x1 - x0, y1 - y0);
		return;
	}
#endif
	xstale(x0, y0, x1, y1);
	XftDrawBackground(xw.draw, c, x0, y0, x1 - x0, y1 - y0);
}

/* What is above or below the columns x to x + n of the first or last row, from
 * y0 to y1. */
static void
xborderrow(int x, int n, int y, int y0, int y1)
{
	Color made[2], *c, *d;
	int i, from = x, k = 0;

	if (y0 >= y1)
		return;
	if (!tedgerow(y)) {
		from = x + n;
		xborder(&dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg],
				xcol(x), y0, xcol(from), y1);
		return;
	}
	c = xedgecolor(x, y, &made[k]);
	for (i = x + 1; i <= x + n; i++) {
		d = i < x + n ? xedgecolor(i, y, &made[!k]) : NULL;
		if (d && d->pixel == c->pixel)
			continue;
		xborder(c, xcol(from), y0, xcol(i), y1);
		from = i;
		c = d;
		k = !k;
	}
}

/* What is left or right (from x0 to x1) of column x of a row that is at y0 to
 * y1, the corners with it. */
static void
xborderside(int x, int y, int x0, int x1, int y0, int y1)
{
	Color made, *c, *d = &dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg];
	int top = y == 0 ? 0 : y0;
	int end = y1 >= win.vborderpx + win.th ? win.h : y1;

	if (x0 >= x1)
		return;
	c = xedgecolor(x, y, &made);
	if (c->pixel != d->pixel && !tedgerow(y)) {
		xborder(d, x0, top, x1, y0);
		xborder(c, x0, y0, x1, y1);
		xborder(d, x0, y1, x1, end);
	} else {
		xborder(c, x0, top, x1, end);
	}
}

void
xdrawglyphfontspecs(const XftGlyphFontSpec *specs, Glyph base, int len, int x, int y)
{
	int charlen = len * ((base.mode & ATTR_WIDE) ? 2 : 1);
	int winx = xcol(x), winy = yrow(y), width = xcol(x + charlen) - winx,
	    height = xrowh(y);
	Color *fg, *bg, *temp, revfg, revbg, truefg, truebg;
	XRenderColor colfg, colbg;
	XRectangle r;

	if (winy >= win.h || winx >= win.w)
		return; /* outside of the window (held) */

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
		if (x == 0)
			xborderside(0, y, 0, win.hborderpx, winy, winy + height);
		if (y == 0)
			xborderrow(x, charlen, y, 0, win.vborderpx);
		wdeferrect(bg, winx, winy, width, height);
		if (winy + height >= win.vborderpx + win.th)
			xborderrow(x, charlen, y, winy + height, win.h);
		if (winx + width >= win.hborderpx + win.tw)
			xborderside(x + charlen - 1, y, winx + width, win.w,
					winy, winy + height);
		return;
	}
#endif
	/* The borders beside it. */
	if (x == 0)
		xborderside(0, y, 0, win.hborderpx, winy, winy + height);
	if (winx + width >= win.hborderpx + win.tw)
		xborderside(x + charlen - 1, y, winx + width, win.w,
				winy, winy + height);
	if (y == 0)
		xborderrow(x, charlen, y, 0, win.vborderpx);
	if (winy + height >= win.vborderpx + win.th)
		xborderrow(x, charlen, y, winy + height, win.h);

	/* Clean up the region we want to draw to. */
	xstale(winx, winy, winx + width, winy + height);
	XftDrawBackground(xw.draw, bg, winx, winy, width, height);
	if (drawpass == 1)
		return;
text:

	/* Set the clip region because Xft is sometimes dirty. In a row
	 * with right-to-left text a glyph may be shown outside the run
	 * of cells it was written in, so the whole row is its room. */
	r.x = 0;
	r.y = 0;
	r.height = height;
	r.width = bidirow ? win.tw : width;
	XftDrawSetClipRectangles(xw.draw, bidirow ? win.hborderpx : winx,
	                         winy, &r, 1);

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

	/* Render the underline before the glyphs. (What is hidden has the colour
	 * of the background, and would be seen on one that is not opaque.) */
	if (base.mode & ATTR_UNDERLINE && (fg != bg || decorcolor != DECOR_DEFAULT_COLOR)) {
		uint32_t style = tgetdecorstyle(&base);
		int liney = winy + dc.font.ascent + gap;
		/* Adjust liney to guarantee that a single underline fits. */
		liney -= MAX(0, liney + thick - (winy + height));
		if (style == UNDERLINE_DOUBLE) {
			liney -= MAX(0, liney + doubleh - (winy + height));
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
			liney -= MAX(0, liney + curlh - (winy + height));
			xdrawundercurl(xw.draw, &decor, winx, liney, width,
				       curlh, thick);
		} else {
			XftDrawRect(xw.draw, &decor, winx, liney, width, thick);
		}
	}

	/* Render the glyphs. */
	if (fg != bg)
		xdrawspecs(fg, specs, len);

	/* Render strikethrough. Alway use the fg color. */
	if (base.mode & ATTR_STRUCK && fg != bg) {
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
	/* (the part of an icon that is in this cell) */
	if (spec.glyph & FIT_ONE && tcellgoeson(x, y, goeson))
		spec.glyph ^= FIT_ONE | FIT_TWO;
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
		xseams();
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
		xseams();
	}
}

/* ---- a cursor that blinks, and the trail of one that jumps ---- */

static struct {
	int x, y, focus;        /* the cell it was drawn in last */
	struct timespec since;  /* it has been there from then on */
	int off;                /* not seen at the moment */
	int on, known;          /* the trail moves; cx to cy are set */
	struct timespec at;     /* when it moved last */
	float cx[4], cy[4];     /* its corners, clockwise from the top left */
	short *x1, *x2;         /* its columns in each row, as drawn (x1 <= x2) */
	int rows;
} caret = { .x = -1 };

/* A program that asked for a steady cursor has one. */
static int
caretblinks(void)
{
	return cursorblink && cursorblinktime && IS_SET(MODE_FOCUSED) &&
	       !IS_SET(MODE_HIDE) && (!ownshape || win.cursor % 2 || win.cursor == 0);
}

/* The cells of the cursor's shape, in pixels. */
static void
caretbox(int cx, int cy, float *x, float *y, float *w, float *h)
{
	int thick = cursorthickness;

	*x = xcol(cx);
	*y = yrow(cy);
	*w = xcol(cx + 1) - xcol(cx);
	*h = xrowh(cy);
	if (win.cursor == 3 || win.cursor == 4) {
		*y += *h;
		*h = MIN(thick, win.ch);
		*y -= *h;
	} else if (win.cursor == 5 || win.cursor == 6) {
		*w = MIN(thick, win.cw);
	}
}

/* The columns of row y that the trail was drawn over: they are to be drawn
 * again. 0 when there are none. */
int
xtrailcells(int y, int *x1, int *x2)
{
	if (y >= caret.rows || caret.x1[y] > caret.x2[y])
		return 0;
	*x1 = caret.x1[y];
	*x2 = caret.x2[y];
	caret.x1[y] = 1;
	caret.x2[y] = 0;
	return 1;
}

/*
 * Each corner goes to its place in the cursor, the ones in front faster than
 * those behind: what is between them is the trail. 1 while it is on its way.
 */
static int
trailstep(int cx, int cy, double ms)
{
	float x, y, w, h, tx[4], ty[4], d[4], lo = 0, hi = 0, len, sec, part;
	int i, going = 0;

	caretbox(cx, cy, &x, &y, &w, &h);
	tx[0] = tx[3] = x, tx[1] = tx[2] = x + w;
	ty[0] = ty[1] = y, ty[2] = ty[3] = y + h;
	for (i = 0; i < 4 && caret.on; i++) {
		x = tx[i] - caret.cx[i];
		y = ty[i] - caret.cy[i];
		going |= fabsf(x) > 0.5f || fabsf(y) > 0.5f;
		/* how far this corner is in front, seen the way it goes */
		len = hypotf(x, y);
		d[i] = len > 0 ? (x * (i == 1 || i == 2 ? w : -w) +
		                  y * (i >= 2 ? h : -h)) / len : 0;
		lo = i ? MIN(lo, d[i]) : d[i];
		hi = i ? MAX(hi, d[i]) : d[i];
	}
	if (!going) {
		memcpy(caret.cx, tx, sizeof(tx));
		memcpy(caret.cy, ty, sizeof(ty));
		return 0;
	}
	for (i = 0; i < 4; i++) {
		part = hi > lo ? (d[i] - lo) / (hi - lo) : 1;
		sec = trailslow + (trailfast - trailslow) * part;
		/* all but a thousandth of the way in that time */
		part = sec > 0 ? 1 - exp2f(-10 * ms / 1000 / sec) : 1;
		caret.cx[i] += (tx[i] - caret.cx[i]) * part;
		caret.cy[i] += (ty[i] - caret.cy[i]) * part;
	}
	return 1;
}

/* The part of the pixel row y between the outermost sides of it there. */
static int
trailspan(int y, int *x1, int *x2)
{
	float at = y + 0.5f, x, lo = 1e9f, hi = -1e9f;
	int i, j;

	for (i = 0; i < 4; i++) {
		j = (i + 1) % 4;
		if ((caret.cy[i] <= at) == (caret.cy[j] <= at))
			continue;
		x = caret.cx[i] + (caret.cx[j] - caret.cx[i]) *
		    (at - caret.cy[i]) / (caret.cy[j] - caret.cy[i]);
		lo = MIN(lo, x);
		hi = MAX(hi, x);
	}
	*x1 = MAX((int)(lo + 0.5f), win.hborderpx);
	*x2 = MIN((int)(hi + 0.5f), win.hborderpx + win.tw);
	return hi >= lo && *x1 < *x2;
}

/* Over the text and under the cursor, which is to be at cx, cy (cx < 0: there
 * is none in the view). */
void
xdrawtrail(int cx, int cy)
{
	if (cx >= 0)
		cx = xshowncol(cx, cy);
	struct timespec now;
	Color *c = &dc.col[IS_SET(MODE_REVERSE) ? defaultrcs : defaultcs];
	int moved = cx != caret.x || cy != caret.y, focus = IS_SET(MODE_FOCUSED) != 0;
	int i, y, y1, x1, x2, px1 = 0, px2 = 0, py = 0, top, bot, rows = win.th / win.ch;
	double ms;

	if (cx < 0 || (!cursorblink && !cursortrail)) {
		caret.on = caret.known = caret.off = 0;
		caret.x = -1;
		return;
	}
	if (IS_SET(MODE_HIDE)) { /* (often only while a program draws) */
		caret.on = 0;
		return;
	}
	clock_gettime(CLOCK_MONOTONIC, &now);
	ms = TIMEDIFF(now, caret.since);
	if (moved || focus != caret.focus)
		caret.since = now;
	caret.focus = focus;
	if (caretblinks() && !moved) {
		ms = TIMEDIFF(now, caret.since);
		caret.off = (!cursorblinkstop || ms < cursorblinkstop * 1000.) &&
		            (long)(ms / cursorblinktime) % 2;
	} else {
		caret.off = 0;
	}

	if (!cursortrail || !focus) {
		caret.on = caret.known = 0;
	} else {
		if (moved && caret.known && !caret.on && ms >= cursortrail &&
		    abs(cx - caret.x) + abs(cy - caret.y) > (int)traildist) {
			caret.on = 1;
			msafter(&caret.at, &now, 0);
			ms = 8; /* (it is seen to go at once) */
		} else {
			ms = MIN(TIMEDIFF(now, caret.at), 50);
		}
		caret.at = now;
		caret.on = trailstep(cx, cy, ms);
		caret.known = 1;
	}
	caret.x = cx;
	caret.y = cy;
	if (!caret.on)
		return;

	if (caret.rows != rows) {
		caret.x1 = xrealloc(caret.x1, rows * sizeof(short));
		caret.x2 = xrealloc(caret.x2, rows * sizeof(short));
		caret.rows = rows;
		for (i = 0; i < rows; i++)
			caret.x1[i] = 1, caret.x2[i] = 0;
	}
	top = win.vborderpx + win.th;
	bot = win.vborderpx;
	for (i = 0; i < 4; i++) {
		top = MIN(top, (int)caret.cy[i]);
		bot = MAX(bot, (int)caret.cy[i] + 1);
	}
	LIMIT(top, win.vborderpx, win.vborderpx + win.th);
	LIMIT(bot, win.vborderpx, win.vborderpx + win.th);
	for (y = y1 = top; y <= bot; y++) {
		if (y == bot || !trailspan(y, &x1, &x2))
			x1 = x2 = 0;
		if (y > y1 && x1 == px1 && x2 == px2)
			continue;
		if (px1 < px2) { /* rows of one length in one go */
			xstale(px1, py, px2, y);
			XftDrawRect(xw.draw, c, px1, py, px2 - px1, y - py);
		}
		px1 = x1, px2 = x2, py = y;
	}
	for (y = top; y < bot; y++) {
		if (!trailspan(y, &x1, &x2))
			continue;
		i = rowat(y);
		x1 = colat(x1);
		x2 = colat(x2 - 1);
		if (caret.x1[i] > caret.x2[i])
			caret.x1[i] = x1, caret.x2[i] = x2;
		caret.x1[i] = MIN(caret.x1[i], x1);
		caret.x2[i] = MAX(caret.x2[i], x2);
	}
}

/* When it is to be drawn next: *timeout is no later. */
static void
carettick(double *timeout)
{
	struct timespec now;
	double ms, left = -1;

	if (caret.x < 0 || !IS_SET(MODE_VISIBLE))
		return;
	if (caret.on) {
#if defined(WAYLAND) && !defined(__ANDROID__)
		/* with the next frame of the screen */
		if (xw.framecb) {
			xw.wantdraw = 1;
			return;
		}
#endif
		left = 8;
	} else if (caretblinks()) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		ms = TIMEDIFF(now, caret.since);
		if (!cursorblinkstop || ms < cursorblinkstop * 1000. || caret.off)
			left = cursorblinktime - fmod(ms, cursorblinktime) + 0.5;
	}
	if (left >= 0)
		*timeout = *timeout < 0 ? left : MIN(*timeout, left);
}

void
xdrawcursor(int cx, int cy, Glyph g, int ox, int oy, Glyph og)
{
	Color drawcol;
	int sx = xshowncol(cx, cy), sox = ox >= 0 ? xshowncol(ox, oy) : -1;
	int x0 = xcol(sx), x1 = xcol(sx + 1), y0 = yrow(cy), y1 = yrow(cy + 1);

	/* remove the old cursor (ox < 0: it is not there any more) */
	if (ox >= 0) {
		if (selected(ox, oy))
			xselected(&og);
		xdrawglyph(og, sox, oy);
	}

	if (IS_SET(MODE_HIDE) || caret.off)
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
	xstale(x0, y0, x1, y1);
	if (IS_SET(MODE_FOCUSED)) {
		switch (win.cursor) {
		case 7: /* st extension */
			g.u = 0x2603; /* snowman (U+2603) */
			/* FALLTHROUGH */
		case 0: /* Blinking Block */
		case 1: /* Blinking Block (Default) */
		case 2: /* Steady Block */
			xdrawglyph(g, sx, cy);
			break;
		case 3: /* Blinking Underline */
		case 4: /* Steady Underline */
			XftDrawRect(xw.draw, &drawcol,
					x0,
					y1 - \
						MIN((int)cursorthickness, win.ch),
					x1 - x0, MIN((int)cursorthickness, win.ch));
			break;
		case 5: /* Blinking bar */
		case 6: /* Steady bar */
			XftDrawRect(xw.draw, &drawcol,
					x0,
					y0,
					MIN((int)cursorthickness, win.cw), y1 - y0);
			break;
		}
	} else {
		XftDrawRect(xw.draw, &drawcol,
				x0,
				y0,
				x1 - x0 - 1, 1);
		XftDrawRect(xw.draw, &drawcol,
				x0,
				y0,
				1, y1 - y0 - 1);
		XftDrawRect(xw.draw, &drawcol,
				x1 - 1,
				y0,
				1, y1 - y0 - 1);
		XftDrawRect(xw.draw, &drawcol,
				x0,
				y1 - 1,
				x1 - x0, 1);
	}
}

/*
 * Where cells are larger than the piece of a picture in them (stretch), its
 * last pixels are there twice: these rows of cells, once it is drawn.
 */
static struct { int x1, x2, y; } *seams;
static int nseams, seamcap;

static void
xseams(void)
{
	int i, x, y0, y1, px;

	for (i = 0; i < nseams; i++) {
		y0 = yrow(seams[i].y);
		y1 = MIN(y0 + win.ch, win.h);
		for (x = seams[i].x1; x < seams[i].x2; x++) {
			px = xcol(x + 1) - 1;
			if (px - xcol(x) == win.cw && px < win.w && y0 < y1)
				xcopypix(px - 1, y0, 1, y1 - y0, px, y0);
		}
		px = xcol(seams[i].x1);
		if (xrowh(seams[i].y) > win.ch && y1 < win.h && px < win.w)
			xcopypix(px, y1 - 1, MIN(xcol(seams[i].x2), win.w) - px, 1,
					px, y1);
	}
	nseams = 0;
}

/* The columns c1 to c2 of row `row` of a picture, in the cells from x, y on. */
static void
ximagerect(uint32_t image_id, uint32_t placement_id, int c1, int c2, int row,
		int x, int y, int reverse)
{
	int n, i;

	if (win.ex || win.ey) {
		if (nseams == seamcap) {
			seamcap += 64;
			seams = xrealloc(seams, seamcap * sizeof(*seams));
		}
		seams[nseams].x1 = x;
		seams[nseams].x2 = x + c2 - c1;
		seams[nseams++].y = y;
	}
	/* as many cells at a time as have nothing between them */
	for (; c1 < c2; c1 += n, x += n) {
		n = c2 - c1;
		for (i = 1; win.ex && i < n; i++)
			if (xcol(x + i) - xcol(x) > i * win.cw)
				n = i;
		gr_append_imagerect(xw.buf, image_id, placement_id, c1, c1 + n,
				row, row + 1, x, y, xcol(x), yrow(y),
				win.cw, win.ch, reverse);
	}
}

/* Draw (or queue for drawing) image cells between columns x1 and x2 assuming
 * that they have the same attributes (and thus the same lower 24 bits of the
 * image ID and the same placement ID). */
void
xdrawimages(Glyph base, Line line, int x1, int y1, int x2) {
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
			if (last_row != 0)
				ximagerect(image_id, placement_id,
						last_start_col - 1, last_col,
						last_row - 1, last_start_x, y1,
						base.mode & ATTR_REVERSE);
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
	if (last_row != 0)
		ximagerect(image_id, placement_id, last_start_col - 1, last_col,
				last_row - 1, last_start_x, y1,
				base.mode & ATTR_REVERSE);
}

/* Draw just one image cell without inheriting attributes from the left. */
void xdrawoneimagecell(Glyph g, int x, int y) {
	if (!(g.mode & ATTR_IMAGE))
		return;
	uint32_t row = tgetimgrow(&g) - 1;
	uint32_t col = tgetimgcol(&g) - 1;
	uint32_t placement_id = tgetimgplacementid(&g);
	uint32_t image_id = tgetimgid(&g);
	ximagerect(image_id, placement_id, col, col + 1, row, x, y,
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
	xseams();
}





/* A selected cell's looks: the theme's selection colours, else reversed. */
static void
xselected(Glyph *g)
{
	uint32_t fg;

	if (!selbg && !selfg) {
		g->mode ^= ATTR_REVERSE;
		return;
	}
	/* a reversed cell shows its colours swapped: what the theme leaves
	 * out stays as seen */
	if (g->mode & ATTR_REVERSE) {
		fg = g->fg;
		g->fg = g->bg;
		g->bg = fg;
		g->mode &= ~ATTR_REVERSE;
	}
	if (selbg)
		g->bg = selbg;
	if (selfg)
		g->fg = selfg;
}

/* Draw the runs of cells of one row, and the images in their cells. */
static void
xdrawruns(Line line, int x1, int y1, int x2, XftGlyphFontSpec *specs,
	  int numspecs, int images)
{
	int i, x, ox, wasbidi = bidirow;
	Glyph base, new;

	bidirow = xhasrtl(line, x1, x2);
	inruns = 1;
	i = ox = 0;
	for (x = x1; x < x2 && i < numspecs; x++) {
		new = line[x];
		/* as xmakeglyphfontspecs skips them */
		if (new.mode == ATTR_WDUMMY &&
		    (x == x1 || (line[x-1].mode & ATTR_WIDE)))
			continue;
		if (selected(x, y1))
			xselected(&new);
		if (bidirow && !(new.mode & ATTR_IMAGE)) {
			/* its background (a selection, say) goes with the
			 * glyph to the column it is shown in */
			int vx;
			if (i > 0) {
				xdrawglyphfontspecs(specs, base, i, ox, y1);
				if (images && base.mode & ATTR_IMAGE)
					xdrawimages(base, line, ox, y1, x);
				specs += i;
				numspecs -= i;
				i = 0;
			}
			vx = colat(specs[0].x);
			xdrawglyphfontspecs(specs, new, 1, vx, y1);
			specs++;
			numspecs--;
			continue;
		}
		if (i > 0 && ATTRCMP(base, new) &&
		    !(isicon(line[x-1].u) && goeson(&base, &new))) {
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
	bidirow = wasbidi;
	inruns = 0;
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
	ximagerect(image_id, placement_id, 0, s1 - s0, row - 1, s0, y1, 0);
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
static void
xdrawline_cells(Line line, int x1, int y1, int x2)
{
	int numspecs;
	XftGlyphFontSpec *specs = xw.specbuf;
	Line under = tunderline(y1);

	if (!hasunder(under, x1, x2)) {
		numspecs = xmakeglyphfontspecs(specs, &line[x1], x2 - x1, x1, y1);
		if (xhasrtl(line, x1, x2)) {
			/* backgrounds first, then the text: a glyph
			 * shown in another run's columns is not painted
			 * over by that run's background */
			drawpass = 1;
			xdrawruns(line, x1, y1, x2, specs, numspecs, 0);
			drawpass = 2;
			xdrawruns(line, x1, y1, x2, specs, numspecs, 1);
			drawpass = 0;
		} else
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
	xseams();
}

/* The second pass of a row: the text over its pictures, if it has them. */
void
xdrawline_front(Line line, int x1, int y1, int x2)
{
	if (yrow(y1) >= win.h || /* (held) */
	    !hasunder(tunderline(y1), x1, x2) || x2 != specstride ||
	    rownumspecs[y1] < 0)
		return;
	drawpass = 2;
	xdrawruns(line, x1, y1, x2, rowspecs + (size_t)y1 * x2,
		  rownumspecs[y1], 1);
	drawpass = 0;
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


static void
xunloadfront(void)
{
	xunloadfonts();
	if (cellshapebuf) {
		hb_buffer_destroy(cellshapebuf);
		cellshapebuf = NULL;
	}
	if (ligbuf) {
		hb_buffer_destroy(ligbuf);
		ligbuf = NULL;
	}
	free(liggot);
	liggot = NULL;
	liggotcap = 0;
	free(bidiwork.type);
	free(bidiwork.level);
	free(bidiwork.visual);
	memset(&bidiwork, 0, sizeof(bidiwork));
	free(mapwork.runes);
	free(mapwork.width);
	free(mapwork.type);
	free(mapwork.level);
	free(mapwork.visual);
	memset(&mapwork, 0, sizeof(mapwork));
	free(specwork.runes);
	free(specwork.cells);
	memset(&specwork, 0, sizeof(specwork));
	free(frc);
	frc = NULL;
	frclen = frccap = 0;
	free(sets.set);
	free(sets.of);
	sets.set = NULL;
	sets.of = NULL;
	sets.n = sets.cap = sets.nof = sets.ofcap = 0;
	free(seams);
	seams = NULL;
	nseams = seamcap = 0;
	free(rowspecs);
	rowspecs = NULL;
	rowspecscap = 0;
	free(rownumspecs);
	rownumspecs = NULL;
	rownumcap = 0;
	free(caret.x1);
	free(caret.x2);
	caret.x1 = caret.x2 = NULL;
	caret.rows = 0;
	free(dc.col);
	dc.col = NULL;
	dc.collen = 0;
#ifdef FONTCACHE
	fontsforget();
#endif
#ifdef WAYLAND
	xunloadshim();
#endif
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
	    " [stty_args ...]\n"
#ifdef WAYLAND
	    "       underterm --update\n"
	    "       underterm --server[=socket]\n"
#endif
	    "       %s --upgrade\n"
	    , argv0, argv0, argv0);
}
