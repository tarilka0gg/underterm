/* ---- the title bar ---- */

/*
 * Most desktops put a title bar around the window, or none on purpose, and
 * say so (xdg-decoration). GNOME does not have that: there the window makes
 * its own, in a layer above it, with the buttons, a place to move it by, and
 * around all an unseen layer to resize it by. Nothing of this exists where
 * the desktop has the protocol, and the pictures are not kept once shown.
 */
#define TBH     32      /* its height, in units of the compositor: whole
                         * pixels at every quarter of a scale */
#define TBBTN   36      /* the width of a button */
#define TBEDGE  8       /* what is around the window to resize it by */
#define TBCORN  20      /* this near a corner it is both sides */

enum { TB_WINDOW, TB_BAR, TB_EDGE };              /* where the pointer is */
enum { TB_NONE, TB_MIN, TB_MAX, TB_CLOSE, TB_MOVE }; /* and on what of the bar */

typedef struct {
	int on, w, scale, max, focus, hot, held, caps;
	uint32_t bg, fg;
	uint title;
	void *font;
} TbLook;

typedef struct TbBuf TbBuf;
struct TbBuf {
	struct wl_buffer *buf;
	TbBuf *next;
};

static struct {
	int can;                /* the desktop leaves it to us */
	int layers;             /* there are or were some, which do not count */
	int full, max;          /* the window has all of the screen; is maximized */
	int caps;               /* what the desktop can do, a bit each */
	int at, hot, held;      /* the pointer: TB_BAR.., TB_MIN.. */
	double x, y, hx, hy;    /* ... in the layer it is in; when it was pressed */
	uint32_t serial, clicked;
	char *title;
	uint ntitle, told;      /* counts the titles; the one the desktop has */
	TbLook look;            /* as it is on the screen */
	struct wl_surface *bar, *edge;
	struct wl_subsurface *barsub, *edgesub;
	struct wp_viewport *barport, *edgeport;
	struct wl_buffer *clear; /* a pixel of nothing */
	struct TbBuf *bufs;
} tb = { .caps = ~0 };

static void tlclose(void *, struct xdg_toplevel *);

/* The height of the bar there is now. */
static int
tbheight(void)
{
	return tb.can && titlebar && !tb.full ? TBH : 0;
}

/* What of our surfaces is the window: not the unseen edge. */
static void
wgeometry(void)
{
	int h = tbheight();

	if (xw.laysurface || tb.can || tb.layers)
		xdg_surface_set_window_geometry(xw.xsurface, 0, -h, xw.lw, xw.lh + h);
}

/* The desktop is told the title: the latest, once for each time that is
 * drawn. A program can set thousands in a second, and GNOME was busy with
 * nothing else then. */
static void
tbtell(void)
{
	if (tb.told == tb.ntitle || !xw.toplevel)
		return;
	xdg_toplevel_set_title(xw.toplevel, tb.title);
	tb.told = tb.ntitle;
}

static void
tbtitle(const char *s)
{
	if (tb.title && !strcmp(tb.title, s))
		return;
	free(tb.title);
	tb.title = xstrdup(s);
	tb.ntitle++;
}

/* The button at x of the bar. */
static int
tbbutton(double x)
{
	static const int which[] = { TB_CLOSE, TB_MAX, TB_MIN };
	int i, end = xw.lw;

	for (i = 0; i < (int)LEN(which); i++) {
		if (!(tb.caps & 1 << which[i]))
			continue;
		if (x < end && x >= end - TBBTN)
			return which[i];
		end -= TBBTN;
	}
	return TB_MOVE;
}

/* The sides the window is resized at from there in the unseen edge. */
static uint32_t
tbside(void)
{
	double w = xw.lw + 2 * TBEDGE, h = xw.lh + tbheight() + 2 * TBEDGE;
	int l = tb.x < TBEDGE, r = tb.x >= w - TBEDGE;
	int t = tb.y < TBEDGE, b = tb.y >= h - TBEDGE;

	if (t || b) {
		l = l || tb.x < TBCORN;
		r = !l && (r || tb.x >= w - TBCORN);
	}
	if (l || r) {
		t = t || tb.y < TBCORN;
		b = !t && (b || tb.y >= h - TBCORN);
	}
	return (t ? XDG_TOPLEVEL_RESIZE_EDGE_TOP : b ? XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM : 0) |
	       (l ? XDG_TOPLEVEL_RESIZE_EDGE_LEFT : r ? XDG_TOPLEVEL_RESIZE_EDGE_RIGHT : 0);
}

/* The pointer there: its shape, and its names in a theme of pointers. */
static uint32_t
tbcursor(const char **name, const char **old)
{
	static const struct { uint32_t shape; const char *name, *old; } at[11] = {
		[0] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT, "default", "left_ptr" },
		[1] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_N_RESIZE, "n-resize", "top_side" },
		[2] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_S_RESIZE, "s-resize", "bottom_side" },
		[4] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_W_RESIZE, "w-resize", "left_side" },
		[5] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NW_RESIZE, "nw-resize", "top_left_corner" },
		[6] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SW_RESIZE, "sw-resize", "bottom_left_corner" },
		[8] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_E_RESIZE, "e-resize", "right_side" },
		[9] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_NE_RESIZE, "ne-resize", "top_right_corner" },
		[10] = { WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_SE_RESIZE, "se-resize", "bottom_right_corner" },
	};
	uint32_t i = tb.at == TB_EDGE ? tbside() : 0;

	*name = at[i].name;
	*old = at[i].old;
	return at[i].shape;
}

/* The pointer moved there. */
static void
tbmotion(double x, double y)
{
	int was = tb.hot;

	tb.x = x;
	tb.y = y;
	tb.hot = tb.at == TB_BAR ? tbbutton(x) : TB_NONE;
	if (tb.held == TB_MOVE && hypot(x - tb.hx, y - tb.hy) > 3) {
		tb.held = TB_NONE;
		tb.clicked = 0;
		xdg_toplevel_move(xw.toplevel, xw.seat, tb.serial);
	}
	if (tb.hot != was)
		xw.need = 1;
}

static void
tbclick(uint32_t serial, uint32_t time, uint32_t button, int down)
{
	int held = tb.held;

	xw.need = 1;
	if (button == BTN_RIGHT && down && tb.at == TB_BAR) {
		xdg_toplevel_show_window_menu(xw.toplevel, xw.seat, serial,
				tb.x, tb.y - TBH);
		return;
	}
	if (button != BTN_LEFT)
		return;
	if (tb.at == TB_EDGE) {
		if (down)
			xdg_toplevel_resize(xw.toplevel, xw.seat, serial, tbside());
		return;
	}
	if (down) {
		tb.held = tb.hot;
		tb.serial = serial;
		tb.hx = tb.x;
		tb.hy = tb.y;
		if (tb.hot != TB_MOVE) {
			tb.clicked = 0;
			return;
		}
		if (!tb.clicked || time - tb.clicked > doubleclicktimeout) {
			tb.clicked = time ? time : 1;
			return;
		}
		/* the second click in the bar is as one on the button */
		tb.clicked = 0;
		tb.held = TB_NONE;
		held = tb.caps & 1 << TB_MAX ? TB_MAX : TB_NONE;
	} else {
		tb.held = TB_NONE;
		if (held != tb.hot)
			return;
	}
	if (held == TB_CLOSE)
		tlclose(NULL, xw.toplevel);
	else if (held == TB_MIN)
		xdg_toplevel_set_minimized(xw.toplevel);
	else if (held == TB_MAX && tb.max)
		xdg_toplevel_unset_maximized(xw.toplevel);
	else if (held == TB_MAX)
		xdg_toplevel_set_maximized(xw.toplevel);
}

static void
tbenter(int at, double x, double y)
{
	tb.at = at;
	tb.held = TB_NONE;
	tbmotion(x, y);
}

static void
tbleave(void)
{
	tb.at = TB_WINDOW;
	tb.hot = tb.held = TB_NONE;
	xw.need = 1;
}

/* A line from a to b, 1.2 units thick, with round ends. */
static void
tbline(uint32_t *px, int w, int h, uint32_t c, double ax, double ay,
		double bx, double by)
{
	double s = xw.scale / 120.0, r = MAX(0.6 * s, 0.5), dx, dy, t, d;
	int x, y;

	ax *= s, ay *= s, bx *= s, by *= s;
	dx = bx - ax;
	dy = by - ay;
	for (y = MAX(MIN(ay, by) - r - 1, 0); y < MIN(MAX(ay, by) + r + 1, h); y++) {
		for (x = MAX(MIN(ax, bx) - r - 1, 0); x < MIN(MAX(ax, bx) + r + 1, w); x++) {
			t = ((x + 0.5 - ax) * dx + (y + 0.5 - ay) * dy) / (dx * dx + dy * dy);
			LIMIT(t, 0, 1);
			d = r + 0.5 - hypot(x + 0.5 - ax - t * dx, y + 0.5 - ay - t * dy);
			if (d > 0)
				px[y * w + x] = wblend(c, px[y * w + x], MIN(d, 1) * 255);
		}
	}
}

/* The font of the text, at a size that is always the same. */
static XftFont *
tbfont(void)
{
	FcPattern *p = FcPatternDuplicate(dc.font.match->pattern);
	double was = textpx;
	XftFont *f;

	FcPatternDel(p, FC_PIXEL_SIZE);
	FcPatternAddDouble(p, FC_PIXEL_SIZE, 13 * xw.scale / 120.0);
	f = XftFontOpenPattern(xw.dpy, p);
	textpx = was;
	if (!f)
		FcPatternDestroy(p);
	return f;
}

/* A character with its foot at x, y; what is beyond `room` is cut off. */
static void
tbglyph(uint32_t *px, int w, int h, int room, const WGlyph *g, int x, int y,
		uint32_t c)
{
	const uchar *m;
	int i, j, stride;

	if (!g->img || g->color)
		return;
	x += g->left;
	y -= g->top;
	m = (const uchar *)pixman_image_get_data(g->img);
	stride = pixman_image_get_stride(g->img);
	for (j = MAX(-y, 0); j < g->h && y + j < h; j++) {
		for (i = MAX(-x, 0); i < g->w && x + i < room; i++) {
			uint32_t *d = &px[(y + j) * w + x + i];
			*d = wblend(c, *d, m[j * stride + i]);
		}
	}
}

/* The title, in the middle of the first `room` pixels, cut where it does not
 * fit. */
static void
tbtext(uint32_t *px, int w, int h, int room, uint32_t c)
{
	XftFont *f;
	Rune r;
	double s = xw.scale / 120.0;
	const char *t = tb.title;
	size_t left = t ? strlen(t) : 0, len;
	int pad = 12 * s, n = 0, i, at = 0, fits = 0, dots;
	FT_UInt idx[512];

	if (!left || room <= 2 * pad || !(f = tbfont()))
		return;
	for (; left && n < (int)LEN(idx) - 1; t += len, left -= len) {
		if (!(len = utf8decode(t, &r, left)))
			break;
		if (r >= ' ')
			idx[n++] = XftCharIndex(xw.dpy, f, r);
	}
	dots = XftCharIndex(xw.dpy, f, 0x2026);
	for (i = 0; i < n && at + wglyph(f, idx[i])->adv <= room - 2 * pad; i++) {
		at += wglyph(f, idx[i])->adv;
		if (at + wglyph(f, dots)->adv <= room - 2 * pad)
			fits = i + 1;
	}
	if (i < n) {
		n = fits;
		idx[n++] = dots;
	}
	for (at = i = 0; i < n; i++)
		at += wglyph(f, idx[i])->adv;
	/* in the middle of the bar, or of what the buttons leave */
	at = MAX(MIN((w - at) / 2, room - pad - at), pad);
	for (i = 0; i < n; at += wglyph(f, idx[i])->adv, i++)
		tbglyph(px, w, h, room, wglyph(f, idx[i]), at,
				lround((h + 9 * s) / 2), c); /* (capitals) */
	XftFontClose(xw.dpy, f);
}

static void
tbpaint(uint32_t *px, int w, int h, const TbLook *l)
{
	double s = xw.scale / 120.0, r = 10 * s, d, cx, cy = TBH / 2.0, k = 4.5;
	uint32_t bg = wblend(l->fg, l->bg, 22);
	uint32_t fg = wblend(l->fg, bg, l->focus ? 230 : 120), b, c;
	int x, y, x0, x1, i, a, end = xw.lw;
	static const int which[] = { TB_CLOSE, TB_MAX, TB_MIN };

	for (i = 0; i < w * h; i++)
		px[i] = bg;
	for (i = 0; i < (int)LEN(which); i++) {
		if (!(l->caps & 1 << which[i]))
			continue;
		cx = end - TBBTN / 2.0;
		c = fg;
		if (l->hot == which[i]) {
			b = which[i] == TB_CLOSE ? 0xffd32f2f : wblend(l->fg, l->bg, 55);
			if (l->held == which[i])
				b = wblend(0xff000000, b, 50);
			x0 = MAX(lround((end - TBBTN) * s), 0);
			x1 = MIN(lround(end * s), w);
			for (y = 0; y < h; y++)
				for (x = x0; x < x1; x++)
					px[y * w + x] = b;
			c = which[i] == TB_CLOSE ? 0xffffffff : wblend(l->fg, b, 240);
		}
		if (which[i] == TB_CLOSE) {
			tbline(px, w, h, c, cx - k, cy - k, cx + k, cy + k);
			tbline(px, w, h, c, cx - k, cy + k, cx + k, cy - k);
		} else if (which[i] == TB_MIN) {
			tbline(px, w, h, c, cx - k, cy + k, cx + k, cy + k);
		} else {
			/* the window's outline: a smaller one to have it back */
			a = l->max ? 1 : 0;
			tbline(px, w, h, c, cx - k, cy - k + 2 * a, cx + k - 2 * a, cy - k + 2 * a);
			tbline(px, w, h, c, cx + k - 2 * a, cy - k + 2 * a, cx + k - 2 * a, cy + k);
			tbline(px, w, h, c, cx + k - 2 * a, cy + k, cx - k, cy + k);
			tbline(px, w, h, c, cx - k, cy + k, cx - k, cy - k + 2 * a);
			if (a) {
				tbline(px, w, h, c, cx - k + 2, cy - k, cx + k, cy - k);
				tbline(px, w, h, c, cx + k, cy - k, cx + k, cy + k - 2);
			}
		}
		end -= TBBTN;
	}
	tbtext(px, w, h, MAX(end, 0) * s, fg);
	/* round at the top, as the windows beside it */
	for (y = 0; !l->max && y < r && y < h; y++) {
		for (x = 0; x < r && x < w / 2; x++) {
			d = r + 0.5 - hypot(r - x - 0.5, r - y - 0.5);
			if (d >= 1)
				continue;
			a = MAX(d, 0) * 255;
			for (i = 0; i < 2; i++) {
				uint32_t *p = &px[y * w + (i ? w - 1 - x : x)];
				b = wblend(*p, 0, a) & 0xffffff;
				*p = (uint32_t)a << 24 | b;
			}
		}
	}
}

static void
tbreleased(void *data, struct wl_buffer *b)
{
	TbBuf *n = data;

	if (n) {
		TbBuf **p = &tb.bufs;

		while (*p && *p != n)
			p = &(*p)->next;
		if (*p)
			*p = n->next;
		free(n);
	}
	wl_buffer_destroy(b);
}

static const struct wl_buffer_listener tbbuflistener = { .release = tbreleased };

/* A buffer to paint in: *px is to be unmapped after that. */
static struct wl_buffer *
tbbuffer(int w, int h, uint32_t **px)
{
	struct wl_shm_pool *pool;
	struct wl_buffer *b;
	size_t size = (size_t)w * h * 4;
	int fd;

	if ((fd = memfd_create("underterm-bar", MFD_CLOEXEC)) < 0)
		return NULL;
	if (ftruncate(fd, size) < 0 || (*px = mmap(NULL, size,
			PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
		close(fd);
		return NULL;
	}
	pool = wl_shm_create_pool(xw.shm, fd, size);
	b = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return b;
}

static void
tblayer(struct wl_surface **s, struct wl_subsurface **sub, struct wp_viewport **port)
{
	*s = wl_compositor_create_surface(xw.compositor);
	*sub = wl_subcompositor_get_subsurface(xw.subcompositor, *s, xw.surface);
	*port = wp_viewporter_get_viewport(xw.viewporter, *s);
}

/* It is to look otherwise than it does: how goes to *l. */
static int
tbstale(TbLook *l)
{
	Color *fg = &dc.col[IS_SET(MODE_REVERSE) ? defaultbg : defaultfg], *bg;

	memset(l, 0, sizeof(*l));
	if (!tb.can)
		return 0;
	l->on = tbheight() > 0;
	if (l->on) {
		l->w = xw.lw;
		l->scale = xw.scale;
		l->max = tb.max;
		l->focus = IS_SET(MODE_FOCUSED) != 0;
		l->hot = tb.hot == TB_MOVE ? TB_NONE : tb.hot;
		l->held = tb.held == TB_MOVE ? TB_NONE : tb.held;
		l->caps = tb.caps;
		bg = &dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg];
		l->bg = bg->pixel | 0xff000000;
		l->fg = 0xff000000 | (fg->color.red >> 8) << 16 |
		        (fg->color.green >> 8) << 8 | fg->color.blue >> 8;
		l->title = tb.ntitle;
		l->font = dc.font.match;
	}
	return memcmp(l, &tb.look, sizeof(*l)) != 0;
}

/* It is made as it is to look: shown with the window's next commit. */
static void
tbupdate(void)
{
	static int edgeh;
	struct wl_buffer *b;
	uint32_t *px;
	TbLook l;
	int w, h, stale = tbstale(&l), eh = l.on && !l.max ? xw.lh : 0;

	if (!tb.can || (!stale && eh == edgeh))
		return;
	if (l.on && !tb.bar) {
		tblayer(&tb.bar, &tb.barsub, &tb.barport);
		wl_subsurface_set_position(tb.barsub, 0, -TBH);
		tblayer(&tb.edge, &tb.edgesub, &tb.edgeport);
		wl_subsurface_place_below(tb.edgesub, xw.surface);
		wl_subsurface_set_position(tb.edgesub, -TBEDGE, -TBH - TBEDGE);
	}
	if (!tb.bar)
		return;
	wgeometry();
	if (stale && l.on) {
		w = MAX((l.w * l.scale + 60) / 120, 1);
		h = (TBH * l.scale + 60) / 120;
		if (!(b = tbbuffer(w, h, &px)))
			return;
		tbpaint(px, w, h, &l);
		munmap(px, (size_t)w * h * 4);
		TbBuf *n = xmalloc(sizeof(*n));
		n->buf = b;
		n->next = tb.bufs;
		tb.bufs = n;
		wl_buffer_add_listener(b, &tbbuflistener, n);
		wl_surface_attach(tb.bar, b, 0, 0);
		wl_surface_damage_buffer(tb.bar, 0, 0, w, h);
		wp_viewport_set_destination(tb.barport, l.w, TBH);
	} else if (stale) {
		wl_surface_attach(tb.bar, NULL, 0, 0);
	}
	if (stale)
		wl_surface_commit(tb.bar);
	if (eh && !tb.clear && (tb.clear = tbbuffer(1, 1, &px)))
		munmap(px, 4);
	wl_surface_attach(tb.edge, eh ? tb.clear : NULL, 0, 0);
	if (eh)
		wp_viewport_set_destination(tb.edgeport, xw.lw + 2 * TBEDGE,
				xw.lh + TBH + 2 * TBEDGE);
	wl_surface_damage_buffer(tb.edge, 0, 0, 1, 1);
	wl_surface_commit(tb.edge);
	tb.look = l;
	edgeh = eh;
}


static void
tbfree(void)
{
	TbBuf *n;

	while (tb.bufs) {
		n = tb.bufs;
		tb.bufs = n->next;
		if (n->buf)
			wl_buffer_destroy(n->buf);
		free(n);
	}
	if (tb.barport)
		wp_viewport_destroy(tb.barport);
	if (tb.edgeport)
		wp_viewport_destroy(tb.edgeport);
	if (tb.barsub)
		wl_subsurface_destroy(tb.barsub);
	if (tb.edgesub)
		wl_subsurface_destroy(tb.edgesub);
	if (tb.bar)
		wl_surface_destroy(tb.bar);
	if (tb.edge)
		wl_surface_destroy(tb.edge);
	if (tb.clear)
		wl_buffer_destroy(tb.clear);
	free(tb.title);
	tb.title = NULL;
	tb.bar = tb.edge = NULL;
	tb.barsub = tb.edgesub = NULL;
	tb.barport = tb.edgeport = NULL;
	tb.clear = NULL;
	tb.ntitle = tb.told = 0;
}
