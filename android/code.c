/*
 * The window and the input, by the Android app (see android.h).
 *
 * The picture of the window is one buffer in memory (xw.px). What is drawn
 * goes in it, and xfinishdraw hands the rows that changed to the app,
 * which copies them to its surface. Nothing here waits on anything: the
 * host's thread reads the tty and calls ut_service when it has something,
 * and the app's input comes as calls too.
 */
static UtCallbacks cb;
static int bufw, bufh; /* the size xw.px was made at */
static int ttyover;    /* the tty has ended: nothing more to read */
static int ttyfd = -1;

/* The end of the tty does not end the app: the terminal is marked. */
void
ttygone(void)
{
	ttyover = 1;
}

void
ut_setcallbacks(const UtCallbacks *c)
{
	cb = *c;
}

/* ---- copy and paste ---- */

/* Text from elsewhere goes to the program as if typed. */
static void
paste(char *data, size_t len)
{
	if (len)
		ttypaste(data, len, 1, 1);
}

static void
pastestr(const char *s)
{
	char *copy;

	if (!s)
		return;
	copy = xstrdup(s);
	paste(copy, strlen(copy));
	free(copy);
}

void
clipcopy(const Arg *dummy)
{
	free(xsel.clipboard);
	xsel.clipboard = NULL;
	if (xsel.primary == NULL)
		return;
	xsel.clipboard = xstrdup(xsel.primary);
	xcopied(xsel.clipboard);
	if (cb.copy)
		cb.copy(xsel.clipboard);
}

void
clippaste(const Arg *dummy)
{
	char *s = cb.clipboard ? cb.clipboard() : NULL;

	if (s) {
		paste(s, strlen(s));
		free(s);
	}
}

void
selpaste(const Arg *dummy)
{
	pastestr(xsel.primary);
}

void
xclipcopy(void)
{
	clipcopy(NULL);
}

void
setsel(char *str, Time t)
{
	if (!str)
		return;
	free(xsel.primary);
	xsel.primary = str;
}

void
xsetsel(char *str)
{
	setsel(str, CurrentTime);
}

void
ut_paste(const char *s)
{
	if (!tfinding())
		kscroll(-HISTSIZE); /* what is typed is seen where it goes */
	pastestr(s);
	xw.need = 1;
}

/* ---- the picture of the window ---- */

/* Nobody but us draws in the app's surface: a picture has no layer of its own. */
int
xlayer(uint32_t image_id, uint32_t placement_id, int x, int y, int cols,
		int rows, int fresh)
{
	return 0;
}

/* One buffer, always the latest picture: only what was put off is due. */
static void
wsync(int y0, int y1)
{
	if (pendany && !pendkeep)
		wmaterial(y0, y1);
}

/* For the pictures (grwl.h): rows they draw in, wherever the text is. */
void
grwl_touch(int y0, int y1)
{
	y0 = MAX(y0, 0);
	y1 = MIN(y1, win.h);
	if (y0 >= y1)
		return;
	wsync(y0, y1);
	wdamage(y0, y1);
}

/* The same for a picture that takes what was put off there (grwl_pending). */
void
grwl_touch_keep(int y0, int y1)
{
	pendkeep = 1;
	grwl_touch(y0, y1);
	pendkeep = 0;
}

void
xdrawline_back(Line line, int x1, int y1, int x2)
{
	xdrawline_back_(line, x1, y1, x2);
}

void
xresize(int col, int row)
{
	win.tw = col * win.cw;
	win.th = row * win.ch;
	xw.cols = col;
	xw.rows = row;

	if (!xw.px || bufw != win.w || bufh != win.h) {
		if (xw.buf)
			pixman_image_unref(xw.buf);
		free(xw.px);
		xw.px = xmalloc((size_t)win.w * win.h * 4);
		xw.buf = pixman_image_create_bits_no_clear(PIXMAN_x8r8g8b8,
				win.w, win.h, xw.px, win.w * 4);
		bufw = win.w;
		bufh = win.h;
		xw.dmg = xrealloc(xw.dmg, win.h);
		pendx1 = xrealloc(pendx1, win.h * sizeof(*pendx1));
		pendx2 = xrealloc(pendx2, win.h * sizeof(*pendx2));
		pendc = xrealloc(pendc, win.h * sizeof(*pendc));
	}
	memset(xw.dmg, 0, win.h);
	memset(pendx1, 0, win.h * sizeof(*pendx1));
	memset(pendx2, 0, win.h * sizeof(*pendx2));
	pendany = 0;
	clipped = 0;
	pixman_image_set_clip_region32(xw.buf, NULL);
	xclear(0, 0, win.w, win.h);
	wdamage(0, win.h);

	/* resize to new width */
	xw.specbuf = xrealloc(xw.specbuf, col * sizeof(GlyphFontSpec));
}

/* Nothing is drawn while the app shows no surface for it: the rows stay
 * to draw, and all is drawn when it shows one again. */
int
xstartdraw(void)
{
	return xw.shown && xw.buf && IS_SET(MODE_VISIBLE);
}

/*
 * Rows top to bot of the picture move up n rows (down for n < 0): what was
 * drawn there is the same text one or more rows away. The rows moved out
 * of are drawn again by the caller.
 */
void
xscroll(int top, int bot, int n)
{
	int h = (bot - top + 1 - abs(n)) * win.ch;
	int y = win.vborderpx + top * win.ch, d = n * win.ch;

	if (h <= 0)
		return;
	if (n > 0) {
		memmove(xw.px + (size_t)y * win.w, xw.px + (size_t)(y + d) * win.w,
				(size_t)h * win.w * 4);
		wdamage(y, y + h);
	} else {
		memmove(xw.px + (size_t)(y - d) * win.w, xw.px + (size_t)y * win.w,
				(size_t)h * win.w * 4);
		wdamage(y - d, y - d + h);
	}
}

/* What was drawn goes to the app, with the rows that changed. */
void
xfinishdraw(void)
{
	wmaterial(0, win.h);
	if (!xw.dmgany)
		return;
	if (cb.present)
		cb.present(xw.px, win.w, win.h, xw.dmg);
	memset(xw.dmg, 0, win.h);
	xw.dmgany = 0;
}

void
xhints(void)
{
}

void
xsetenv(void)
{
}

void
xseticontitle(char *p)
{
}

void
xsettitle(char *p)
{
	DEFAULT(p, opt_title);
	if (cb.title && p)
		cb.title(p);
}

void
xximspot(int x, int y)
{
	xw.spotx = x;
	xw.spoty = y;
}

/* What the keyboard is composing, at the cursor, underlined. */
static void
wldrawpreedit(void)
{
	Glyph g[256];
	XftGlyphFontSpec specs[256];
	const char *s;
	int n = 0, x = xw.spotx, y = xw.spoty, cols = win.tw / win.cw, num, w;
	size_t l;
	Rune r;

	if (!xw.preedit || !*xw.preedit)
		return;
	for (s = xw.preedit; *s && n < (int)LEN(g) - 1; s += l) {
		if (!(l = utf8decode(s, &r, strlen(s))))
			break;
		w = wcwidth(r) == 2 ? 2 : 1;
		if (x + n + w > cols)
			break;
		g[n++] = (Glyph){ .u = r, .mode = ATTR_UNDERLINE | (w == 2 ? ATTR_WIDE : 0),
		                  .fg = defaultfg, .bg = defaultbg,
		                  .decor = DECOR_DEFAULT_COLOR };
		if (w == 2)
			g[n++] = (Glyph){ .mode = ATTR_WDUMMY };
	}
	if (!n)
		return;
	num = xmakeglyphfontspecs(specs, g, n, x, y);
	xdrawglyphfontspecs(specs, g[0], num, x, y);
}

void
ut_preedit(const char *s)
{
	if (xw.preedit)
		tdirtrows(xw.prerow, xw.prerow);
	free(xw.preedit);
	xw.preedit = s && *s ? xstrdup(s) : NULL;
	xw.prerow = xw.spoty;
	if (xw.preedit)
		tdirtrows(xw.prerow, xw.prerow);
	xw.need = 1;
}

void
xsetpointermotion(int set)
{
	xw.ptrmotion = set;
}

void
xseturgency(int add)
{
}

void
xbell(void)
{
	if (cb.bell)
		cb.bell();
}

/* A link to open goes to the app, which knows how. */
static void
xopenurl(const char *url)
{
	if (linkok(url) && cb.open)
		cb.open(url);
}

/* ---- the keyboard ---- */

void
kpress(KeySym ksym, uint state, char *buf, int len)
{
	char *customkey;
	Rune c;
	Shortcut *bp;
	int find;

	if (IS_SET(MODE_KBDLOCK))
		return;

	if ((find = searchkey(ksym, state, buf, len)) == 1)
		return;

	/* 1. shortcuts */
	for (bp = shortcuts; bp < shortcuts + LEN(shortcuts); bp++) {
		if (ksym == bp->keysym && match(bp->mod, state)) {
			bp->func(&(bp->arg));
			return;
		}
	}

	if (find)
		return;

	/* 2. the kitty keyboard protocol, for a program that asked */
	if (kittykey(ksym, xw.kunshifted, xw.kbase, state, buf, len, xw.ktype))
		return;

	/* 3. custom keys from config.h */
	if ((customkey = kmap(ksym, state))) {
		ttywrite(customkey, strlen(customkey), 1);
		return;
	}

	/* 4. the text of the key */
	if (len == 0)
		return;
	if (len == 1 && state & Mod1Mask) {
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

/* The key symbol of a character, as X names it. */
static KeySym
runesym(Rune r)
{
	return r < 0x100 ? r : 0x01000000 | r;
}

/*
 * Typed text. Without modifiers it goes as it is, unless the program asked
 * to hear of every key (kitty flag 8); with them, character by character as
 * keys, so Ctrl and Alt do what they do on a keyboard.
 */
void
ut_text(const char *s, unsigned mods)
{
	char buf[8];
	size_t l, n = strlen(s);
	Rune r;
	int len;

	xw.need = 1;
	if (!n)
		return;
	if (tfinding() && !(mods & (ControlMask | Mod1Mask | Mod4Mask))) {
		tfindtext(s, n);
		return;
	}
	kscroll(-HISTSIZE); /* what is typed is seen where it goes */
	if (!(mods & (ControlMask | Mod1Mask | Mod4Mask)) && !(tkbdflags() & 8)) {
		ttywrite(s, n, 1);
		return;
	}
	for (; *s; s += l) {
		if (!(l = utf8decode(s, &r, strlen(s))))
			break;
		len = utf8encode(r, buf);
		if (mods & ControlMask) {
			if ((r >= '@' && r <= '_') || (r >= 'a' && r <= 'z'))
				buf[0] = r & 0x1f, len = 1;
			else if (r == ' ' || r == '2')
				buf[0] = 0, len = 1;
			else if (r == '?' || r == '8')
				buf[0] = 0x7f, len = 1;
		}
		xw.kunshifted = xw.kbase = runesym(r < 0x80 ? (Rune)tolower(r) : r);
		xw.ktype = 1;
		kpress(runesym(r), mods, buf, len);
	}
}

/* A key that is not a character (arrows, Enter, F1...), by X key symbol. */
void
ut_key(uint32_t ksym, unsigned mods)
{
	char buf[8];
	int len = 0;

	switch (ksym) {
	case XK_BackSpace: buf[0] = '\b'; len = 1; break;
	case XK_Tab: buf[0] = '\t'; len = 1; break;
	case XK_Return: case XK_KP_Enter: buf[0] = '\r'; len = 1; break;
	case XK_Escape: buf[0] = '\033'; len = 1; break;
	case XK_Delete: buf[0] = 0x7f; len = 1; break;
	}
	xw.kunshifted = xw.kbase = ksym;
	xw.ktype = 1;
	/* Shift+PageUp and the like move the view themselves */
	if (!(mods & ShiftMask) && !tfinding())
		kscroll(-HISTSIZE);
	kpress(ksym, mods, buf, len);
	xw.need = 1;
}

/* ---- touch ---- */

static XEvent
at(int type, int x, int y, uint button)
{
	return (XEvent){ .type = type, .xbutton = { .x = x, .y = y,
		.state = xw.mods, .button = button } };
}

/* A tap: a link there is opened; a program that takes the mouse gets a
 * click. True when it was a link. */
int
ut_tap(int x, int y)
{
	XEvent e = at(ButtonPress, x, y, Button1);
	int x1, y1, x2, y2;
	char *url = tlinkat(evcol(&e), evrow(&e), &x1, &y1, &x2, &y2);

	xw.need = 1;
	if (url) {
		xopenurl(url);
		free(url);
		return 1;
	}
	if (IS_SET(MODE_MOUSE)) {
		bpress(&e);
		e.type = ButtonRelease;
		brelease(&e);
	}
	return 0;
}

/*
 * A finger dragged dy pixels (down > 0): the view follows it through the
 * scrollback row by row; where there is none (the alternate screen) or a
 * program takes the mouse, each row is a turn of the wheel.
 */
void
ut_drag(double dy, int x, int y)
{
	XEvent e;
	int n, i;

	xw.scrolled += dy;
	n = (int)(xw.scrolled / win.ch);
	if (!n)
		return;
	xw.scrolled -= n * win.ch;
	xw.need = 1;
	/* kscroll does nothing on the alternate screen */
	if (!IS_SET(MODE_MOUSE) && kscroll(n))
		return;
	for (i = 0; i < abs(n); i++) {
		e = at(ButtonPress, x, y, n > 0 ? Button4 : Button5);
		bpress(&e);
		e.type = ButtonRelease;
		brelease(&e);
	}
}

void
ut_selstart(int x, int y)
{
	XEvent e = at(ButtonPress, x, y, Button1);

	selstart(evcol(&e), evrow(&e), 0);
	selextend(evcol(&e), evrow(&e), SEL_REGULAR, 0);
	xw.need = 1;
}

void
ut_selmove(int x, int y)
{
	XEvent e = at(MotionNotify, x, y, 0);

	selextend(evcol(&e), evrow(&e), SEL_REGULAR, 0);
	xw.need = 1;
}

char *
ut_seltext(void)
{
	return getsel();
}

void
ut_selclear(void)
{
	selclear();
	xw.need = 1;
}

char *
ut_alltext(void)
{
	return tgetall();
}

void
ut_scrollbottom(void)
{
	kscroll(-HISTSIZE);
	xw.need = 1;
}

/* The scrollback goes, and the shell is asked to clear the screen. */
void
ut_clear(void)
{
	tclearhist();
	ttywrite("\014", 1, 0);
	xw.need = 1;
}

/* ---- the terminal and its window ---- */

void
ut_init(int tty, int cols, int rows, const char *cachedir)
{
	snprintf(graphics_cache_dir_template, sizeof(graphics_cache_dir_template),
			"%s/st-images-XXXXXX", cachedir);
	xw.scale = 120;
	xw.ktype = 1;
	opt_title = "underterm";
	loaduserconfig();
	padx = padx0;
	pady = pady0;
	xsetcursor(cursorshape);
	cols = MAX(cols, 1);
	rows = MAX(rows, 1);
	xw.cols = cols;
	xw.rows = rows;
	tnew(cols, rows);

	if (!FcInit())
		die("could not init fontconfig.\n");
	usedfont = font;
	xloadfonts(usedfont, 0);
	loadusercolors();
	xloadcols();

	win.w = 2 * borderpx + cols * win.cw;
	win.h = 2 * borderpx + rows * win.ch;
	win.hborderpx = padx;
	win.vborderpx = pady;
	win.mode = MODE_NUMLOCK | MODE_VISIBLE | MODE_FOCUSED;

	clock_gettime(CLOCK_MONOTONIC, &xsel.tclick1);
	clock_gettime(CLOCK_MONOTONIC, &xsel.tclick2);
	xsel.primary = NULL;
	xsel.clipboard = NULL;
	selinit();
	ttyuse(ttyfd = tty);
	gr_init(xw.dpy, xw.vis, xw.cmap);
	xresize(cols, rows);
}

void
ut_capacity(int w, int h, int *cols, int *rows)
{
	*cols = MAX(1, (w - 2 * MAX(borderpx, padx)) / win.cw);
	*rows = MAX(1, (h - 2 * MAX(borderpx, pady)) / win.ch);
}

void
ut_surface(int w, int h, int shown)
{
	xw.shown = shown;
	if (w > 0 && h > 0 && (w != win.w || h != win.h)) {
		win.w = w;
		win.h = h;
		win.hborderpx = padx;
		win.vborderpx = pady;
		xresize(xw.cols, xw.rows);
	}
	if (shown)
		redraw();
}

/* When a program of ours is on the other side of the tty (a client of a
 * session kept elsewhere) it hears of the size as programs do; a socket has none. */
static void
tellsize(void)
{
	if (isatty(ttyfd))
		ttyresize(win.tw, win.th);
}

void
ut_setsize(int cols, int rows)
{
	cols = MAX(cols, 1);
	rows = MAX(rows, 1);
	if (cols == xw.cols && rows == xw.rows)
		return;
	tresize(cols, rows);
	xresize(cols, rows);
	tellsize();
	redraw();
}

void
ut_fontsize(double px)
{
	xunloadfonts();
	xloadfonts(usedfont, px);
	xresize(xw.cols, xw.rows);
	tellsize();
	redraw();
}

double
ut_getfontsize(void)
{
	return usedfontsize;
}

void
ut_redraw(void)
{
	redraw();
}

/*
 * What run() does on each turn of its loop, for the host's loop: the tty is
 * read, and the window drawn once things have settled (see run in x.c for
 * minlatency and maxlatency) and the program is not in the middle of an
 * update. Returns how long to wait before the next turn, -1 for no limit,
 * -2 when the tty has ended (it is not to be waited on any more).
 */
int
ut_service(int ready)
{
	static int drawing;
	static struct timespec trigger, lastblink;
	struct timespec now;
	double timeout;
	int xev;

	if (ready && !ttyover)
		ttyread();
	if (!ttyover)
		ttyflush();
	if (ttyover && !xw.need)
		return -2;
	xev = xw.need;
	xw.need = 0;
	clock_gettime(CLOCK_MONOTONIC, &now);

	if (ready || xev) {
		if (!drawing) {
			trigger = now;
			drawing = 1;
		}
		timeout = (maxlatency - TIMEDIFF(now, trigger))
		          / maxlatency * minlatency;
		if (timeout > 0)
			return (int)ceil(timeout);
	}

	/* an update the application has not finished is not drawn */
	if (tsyncwait(&now, &timeout))
		return (int)ceil(timeout);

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
	drawing = 0;

	if (graphics_next_redraw_delay != INT_MAX && xw.shown)
		timeout = timeout < 0 ? graphics_next_redraw_delay
		                      : MIN(timeout, graphics_next_redraw_delay);
	/* the host waits for the tty to be read only */
	if (ttywaiting() && !ttyover)
		timeout = timeout < 0 ? 5 : MIN(timeout, 5);
	return timeout < 0 ? -1 : (int)ceil(timeout);
}
