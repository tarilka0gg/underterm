/*
 * The window and the input, by Wayland.
 */
static int borderpx0;
static const char *textmimes[] = {
	"text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING",
};

/* ---- copy and paste ---- */

static void
writeall(int fd, const char *s)
{
	size_t len = s ? strlen(s) : 0;
	ssize_t n;
	void (*old)(int) = signal(SIGPIPE, SIG_IGN);

	while (len > 0) {
		n = write(fd, s, len);
		if (n < 0 && errno == EAGAIN) {
			fd_set wd;
			struct timespec ts = { 1, 0 };
			int r;

			FD_ZERO(&wd);
			FD_SET(fd, &wd);
			r = server_pselect(fd + 1, NULL, &wd, &ts);
			if (r < 0 && errno == EINTR)
				continue;
			if (r > 0 && FD_ISSET(fd, &wd))
				continue;
			break;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		s += n;
		len -= n;
	}
	close(fd);
	signal(SIGPIPE, old);
}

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

/* All that the owner of a selection writes to the pipe. */
static char *
readfd(int fd, size_t *lenp)
{
	char *data = NULL;
	size_t len = 0, cap = 0;
	ssize_t n;
	struct pollfd pfd = { .fd = fd, .events = POLLIN };

	wl_display_flush(xw.dpy);
	for (;;) {
		if (server_active) {
			fd_set rd;
			struct timespec ts = { 2, 0 };
			int r;

			FD_ZERO(&rd);
			FD_SET(fd, &rd);
			r = server_pselect(fd + 1, &rd, NULL, &ts);
			if (r < 0 && errno == EINTR)
				continue;
			if (r <= 0 || !FD_ISSET(fd, &rd))
				break;
		} else if (poll(&pfd, 1, 2000) <= 0) {
			break;
		}
		if (len + 4096 > cap) {
			cap = cap ? cap * 2 : 8192;
			data = xrealloc(data, cap);
		}
		n = read(fd, data + len, cap - len);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		len += n;
	}
	close(fd);
	*lenp = len;
	return data;
}

static void
pastefd(int fd)
{
	size_t len;
	char *data = readfd(fd, &len);

	paste(data, len);
	free(data);
}

/* The best kind of text an offer has: an index into textmimes plus one,
 * and OFFERURIS when it also carries a file list (drag and drop). */
#define OFFERURIS 0x100

static void
offerrank(void *proxy, const char *mime)
{
	intptr_t i, have = (intptr_t)wl_proxy_get_user_data(proxy);
	intptr_t rank = have & 0xff;

	if (!strcmp(mime, "text/uri-list"))
		wl_proxy_set_user_data(proxy, (void *)(have | OFFERURIS));
	for (i = 0; i < LEN(textmimes); i++) {
		if (!strcmp(mime, textmimes[i]) && (!rank || i + 1 < rank))
			wl_proxy_set_user_data(proxy, (void *)((have & OFFERURIS) | (i + 1)));
	}
}

static const char *
offermime(void *proxy)
{
	intptr_t have = proxy ? (intptr_t)wl_proxy_get_user_data(proxy) & 0xff : 0;

	return have ? textmimes[have - 1] : NULL;
}

/* What a drop is taken as: files first, then text. */
static const char *
dropmime(struct wl_data_offer *o)
{
	if (o && ((intptr_t)wl_proxy_get_user_data((struct wl_proxy *)o) & OFFERURIS))
		return "text/uri-list";
	return offermime(o);
}

static void
offeroffer(void *data, struct wl_data_offer *o, const char *mime)
{
	offerrank(o, mime);
}

static void
offeractions(void *data, struct wl_data_offer *o, uint32_t actions)
{
}

static void
offeraction(void *data, struct wl_data_offer *o, uint32_t action)
{
}

static const struct wl_data_offer_listener offerlistener = {
	.offer = offeroffer,
	.source_actions = offeractions,
	.action = offeraction,
};

static void
ddoffer(void *data, struct wl_data_device *dd, struct wl_data_offer *o)
{
	wl_data_offer_add_listener(o, &offerlistener, NULL);
	hotwin.server = MAX(hotwin.server, wl_proxy_get_id((struct wl_proxy *)o));
}

static void
ddenter(void *data, struct wl_data_device *dd, uint32_t serial,
		struct wl_surface *s, wl_fixed_t x, wl_fixed_t y,
		struct wl_data_offer *o)
{
	if (xw.dndoffer && xw.dndoffer != o)
		wl_data_offer_destroy(xw.dndoffer);
	xw.dndoffer = o;
	if (!o)
		return;
	wl_data_offer_accept(o, serial, dropmime(o));
	if (wl_data_offer_get_version(o) >= 3)
		wl_data_offer_set_actions(o, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY,
		                          WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
}

static void
ddleave(void *data, struct wl_data_device *dd)
{
	if (xw.dndoffer)
		wl_data_offer_destroy(xw.dndoffer);
	xw.dndoffer = NULL;
}

static void
ddmotion(void *data, struct wl_data_device *dd, uint32_t time, wl_fixed_t x,
		wl_fixed_t y)
{
}

static void
dddrop(void *data, struct wl_data_device *dd)
{
	struct wl_data_offer *o = xw.dndoffer;
	const char *mime = dropmime(o);
	int fds[2];
	size_t len;
	char *got;

	if (!o || !mime || pipe2(fds, O_CLOEXEC) < 0)
		return;
	wl_data_offer_receive(o, mime, fds[1]);
	close(fds[1]);
	got = readfd(fds[0], &len);
	dropped(got, len, !strcmp(mime, "text/uri-list"));
	free(got);
	if (wl_data_offer_get_version(o) >= 3)
		wl_data_offer_finish(o);
	wl_data_offer_destroy(o);
	xw.dndoffer = NULL;
}

static void
ddselection(void *data, struct wl_data_device *dd, struct wl_data_offer *o)
{
	if (xw.seloffer && xw.seloffer != o)
		wl_data_offer_destroy(xw.seloffer);
	xw.seloffer = o;
}

static const struct wl_data_device_listener ddlistener = {
	.data_offer = ddoffer,
	.enter = ddenter,
	.leave = ddleave,
	.motion = ddmotion,
	.drop = dddrop,
	.selection = ddselection,
};

static void
srctarget(void *data, struct wl_data_source *src, const char *mime)
{
}

static void
srcsend(void *data, struct wl_data_source *src, const char *mime, int32_t fd)
{
	writeall(fd, xsel.clipboard);
}

static void
srccancelled(void *data, struct wl_data_source *src)
{
	if (xw.clipsrc == src)
		xw.clipsrc = NULL;
	wl_data_source_destroy(src);
}

static const struct wl_data_source_listener srclistener = {
	.target = srctarget,
	.send = srcsend,
	.cancelled = srccancelled,
};

static void
prioffermime(void *data, struct zwp_primary_selection_offer_v1 *o,
		const char *mime)
{
	offerrank(o, mime);
}

static const struct zwp_primary_selection_offer_v1_listener priofferlistener = {
	.offer = prioffermime,
};

static void
psdoffer(void *data, struct zwp_primary_selection_device_v1 *d,
		struct zwp_primary_selection_offer_v1 *o)
{
	zwp_primary_selection_offer_v1_add_listener(o, &priofferlistener, NULL);
	hotwin.server = MAX(hotwin.server, wl_proxy_get_id((struct wl_proxy *)o));
}

static void
psdselection(void *data, struct zwp_primary_selection_device_v1 *d,
		struct zwp_primary_selection_offer_v1 *o)
{
	if (xw.prioffer && xw.prioffer != o)
		zwp_primary_selection_offer_v1_destroy(xw.prioffer);
	xw.prioffer = o;
}

static const struct zwp_primary_selection_device_v1_listener psdlistener = {
	.data_offer = psdoffer,
	.selection = psdselection,
};

static void
prisrcsend(void *data, struct zwp_primary_selection_source_v1 *src,
		const char *mime, int32_t fd)
{
	writeall(fd, xsel.primary);
}

static void
prisrccancelled(void *data, struct zwp_primary_selection_source_v1 *src)
{
	if (xw.prisrc == src)
		xw.prisrc = NULL;
	zwp_primary_selection_source_v1_destroy(src);
}

static const struct zwp_primary_selection_source_v1_listener prisrclistener = {
	.send = prisrcsend,
	.cancelled = prisrccancelled,
};

void
clipcopy(const Arg *dummy)
{
	int i;

	free(xsel.clipboard);
	xsel.clipboard = NULL;
	if (xsel.primary == NULL)
		return;
	xsel.clipboard = xstrdup(xsel.primary);
	xcopied(xsel.clipboard);
	if (!xw.ddm || !xw.dd)
		return;
	if (xw.clipsrc) {
		wl_data_source_destroy(xw.clipsrc);
		xw.clipsrc = NULL;
	}
	xw.clipsrc = wl_data_device_manager_create_data_source(xw.ddm);
	wl_data_source_add_listener(xw.clipsrc, &srclistener, NULL);
	for (i = 0; i < LEN(textmimes); i++)
		wl_data_source_offer(xw.clipsrc, textmimes[i]);
	/* the source that held the clipboard is told it no longer does */
	wl_data_device_set_selection(xw.dd, xw.clipsrc, xw.serial);
}

void
clippaste(const Arg *dummy)
{
	const char *mime;
	int fds[2];

	if (xw.clipsrc) {
		/* our own: asking the compositor for it would wait on ourselves */
		pastestr(xsel.clipboard);
		return;
	}
	mime = offermime(xw.seloffer);
	if (xw.seloffer && !mime) {
		/* a picture: the program inside may know what to do with it */
		ttywrite("\026", 1, 1);
		return;
	}
	if (!mime || pipe2(fds, O_CLOEXEC) < 0)
		return;
	wl_data_offer_receive(xw.seloffer, mime, fds[1]);
	close(fds[1]);
	pastefd(fds[0]);
}

void
selpaste(const Arg *dummy)
{
	const char *mime;
	int fds[2];

	if (xw.prisrc || !xw.psd) {
		pastestr(xsel.primary);
		return;
	}
	if (!(mime = offermime(xw.prioffer)) || pipe2(fds, O_CLOEXEC) < 0)
		return;
	zwp_primary_selection_offer_v1_receive(xw.prioffer, mime, fds[1]);
	close(fds[1]);
	pastefd(fds[0]);
}

void
xclipcopy(void)
{
	clipcopy(NULL);
}

void
setsel(char *str, Time t)
{
	int i;

	if (!str)
		return;

	free(xsel.primary);
	xsel.primary = str;
	if (!xw.psm || !xw.psd)
		return;
	if (xw.prisrc) {
		zwp_primary_selection_source_v1_destroy(xw.prisrc);
		xw.prisrc = NULL;
	}
	xw.prisrc = zwp_primary_selection_device_manager_v1_create_source(xw.psm);
	zwp_primary_selection_source_v1_add_listener(xw.prisrc, &prisrclistener, NULL);
	for (i = 0; i < LEN(textmimes); i++)
		zwp_primary_selection_source_v1_offer(xw.prisrc, textmimes[i]);
	zwp_primary_selection_device_v1_set_selection(xw.psd, xw.prisrc, xw.serial);
}

void
xsetsel(char *str)
{
	setsel(str, CurrentTime);
}

/* ---- the picture of the window and the buffers it is shown from ---- */

/*
 * The window is drawn in the buffers the compositor shows it from, in turn:
 * the one it has (front) holds the latest picture, the next frame is drawn
 * in another (back). A row of back that is older than front's is brought
 * over when something is about to be drawn in it (wsync), without the part
 * of it that is drawn anew (wfresh), and not at all when it comes from a
 * scroll (xscroll): what is drawn again or scrolled is not copied first. Nor
 * are the blank ends of rows that end the same way there (plainx).
 */
static int plainkeep; /* what is drawn now is told to plainx after */

/* Pixel row yd of b becomes what row ys of f is, but for the part from x0 to
 * x1, which is about to be drawn all over. */
static void
wcopyrow(WBuf *b, int yd, const WBuf *f, int ys, int x0, int x1)
{
	uint32_t *d = b->data + (size_t)yd * win.w;
	const uint32_t *s = f->data + (size_t)ys * win.w;
	int n = b->plainc[yd] != f->plainc[ys] ? win.w :
	        MAX(b->plainx[yd], f->plainx[ys]);

	b->plainx[yd] = f->plainx[ys];
	b->plainc[yd] = f->plainc[ys];
	if (x0 < x1) {
		memcpy(d, s, (size_t)MIN(x0, n) * 4);
		d += x1;
		s += x1;
		n -= x1;
	}
	if (n > 0)
		memcpy(d, s, (size_t)n * 4);
}

/* What a picture of all of the window takes, in whole pages. */
static size_t
wbytes(void)
{
	size_t page = sysconf(_SC_PAGESIZE);

	return ((size_t)win.w * win.h * 4 + page - 1) & ~(page - 1);
}

/* The buffer's first h pixel rows are about to be drawn in: memory for them
 * at once, not page by page. */
static void
wmemory(WBuf *b, int h)
{
#ifdef MADV_POPULATE_WRITE
	size_t page = sysconf(_SC_PAGESIZE);
	size_t from = (size_t)b->have * win.w * 4 & ~(page - 1);
	size_t to = MIN(((size_t)h * win.w * 4 + page - 1) & ~(page - 1), b->size);

	if (h > b->have && to > from)
		madvise((char *)b->data + from, to - from, MADV_POPULATE_WRITE);
#endif
	b->have = MAX(b->have, h);
}

/* What pixels make a whole number of the compositor's units: that many. */
static int
wunit(void)
{
	int a = xw.scale, b = 120, t;

	while (b)
		t = a % b, a = b, b = t;
	return xw.scale / a;
}

/* UNDERTERM_BAND=0: all of the window is one surface with one buffer, for a
 * compositor that makes each surface see-through or blurred by itself. */
static int
wwhole(void)
{
	static int whole = -1;
	const char *s;

	if (whole < 0)
		whole = (s = getenv("UNDERTERM_BAND")) && !strcmp(s, "0");
	return whole;
}

/* Something goes in the pixel rows before y1: the band gets that high, first
 * a sixteenth of the window, then so many eighths, and all of it for the last
 * two. */
static void
wneed(int y1)
{
	WBuf *b = xw.back, *o;
	int h, y, t = wunit(), step = (win.h / 8 / t + 1) * t;

	if (y1 <= xw.band || !b || !b->data)
		return;
	h = (win.h / 16 / t + 1) * t;
	if (h < y1)
		h = (y1 + step - 1) / step * step;
	if (wwhole() || h > win.h - step || !xw.subcompositor || !xw.viewport)
		h = win.h;
	wmemory(b, h);
	pixman_fill(b->data, win.w, 32, 0, xw.band, win.w, h - xw.band, xw.blank);
	for (y = xw.band; y < h; y++) {
		b->plainx[y] = 0;
		b->plainc[y] = xw.blank;
	}
	for (o = xw.bufs; o < xw.bufs + LEN(xw.bufs); o++) {
		for (y = xw.band; o->data && o != b && y < h; y++) {
			o->nstale += !o->stale[y];
			o->stale[y] = 1;
		}
	}
	y = xw.band;
	xw.band = h;
	wdamage(y, h);
}

/* The colour of the window's dot when the background is in that (tinted). */
static uint32_t
wtint(void)
{
	return wglass(dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg].pixel);
}

/* Nothing of the picture is kept: all of the window is blank, and drawn
 * after this. */
static void
wblank(uint32_t color)
{
	WBuf *b;

	for (b = xw.bufs; b < xw.bufs + LEN(xw.bufs); b++) {
		if (!b->data)
			continue;
		memset(b->stale, 0, win.h);
		b->nstale = 0;
	}
	xw.band = 0;
	xw.blank = color;
	xw.tint = wtint();
	wneed(1);
	wdamage(0, win.h);
}

static uint32_t
wbackground(void)
{
	return wpixel(&dc.col[IS_SET(MODE_REVERSE) ? defaultfg : defaultbg]);
}

/* Pixel rows y0 to y1 of back show the latest picture. */
static void
wupdate(int y0, int y1)
{
	WBuf *b = xw.back, *f = xw.front;
	int y;

	if (!b || !b->nstale)
		return;
	for (y = y0; y < y1; y++) {
		if (!b->stale[y])
			continue;
		b->stale[y] = 0;
		b->nstale--;
		if (f && f != b)
			wcopyrow(b, y, f, y, 0, 0);
	}
}

/* Something is about to be drawn in them. */
static void
wsync(int y0, int y1)
{
	int y;

	wneed(MIN(y1, win.h));
	if (pendany && !pendkeep)
		wmaterial(y0, y1);
	y0 = MAX(y0, 0);
	y1 = MIN(y1, win.h);
	wupdate(y0, y1);
	if (!xw.back || !xw.back->plainx || plainkeep)
		return;
	for (y = y0; y < y1; y++)
		xw.back->plainx[y] = win.w;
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

/* This part of back is about to be drawn all over: of its pixel rows only
 * what is beside it is brought up to date. */
static void
wfresh(int x0, int y0, int x1, int y1)
{
	WBuf *b = xw.back, *f = xw.front;
	int y;

	if (!b->nstale)
		return;
	for (y = y0; y < y1; y++) {
		if (!b->stale[y])
			continue;
		b->stale[y] = 0;
		b->nstale--;
		if (f && f != b)
			wcopyrow(b, y, f, y, x0, x1);
	}
}

/*
 * The cells x1 to x2 of a row of the terminal are drawn, with their part of
 * the borders (see xdrawglyphfontspecs): nothing of what their pixels held
 * is kept. But a row that ends blank and did so before is only drawn as far
 * as one of the two has something: painting the background of a whole window
 * is more work than its text.
 */
void
xdrawline_back(Line line, int x1, int y1, int x2)
{
	WBuf *b = xw.back;
	int y = yrow(y1), end = yrow(y1 + 1), x, px, plain, i;
	int to = x2, had = win.w;
	int px1 = x1 == 0 ? 0 : MIN(xcol(x1), win.w);
	int px2 = x2 == xw.cols ? win.w : MIN(xcol(x2), win.w);
	uint32_t bg = wbackground();

	end = MIN(end >= win.vborderpx + win.th ? win.h : end, win.h);
	y = y1 == 0 ? 0 : MIN(y, end);
	if (y >= end)
		return; /* below the window's edge (held) */

	plain = !selectedrow(y1) && !hasunder(tunderline(y1), 0, xw.cols);
	/* the last cell that is not blank, and the one a glyph may reach in */
	for (x = x2; plain && x > x1 && line[x-1].u == ' ' && !line[x-1].mode &&
	     line[x-1].bg == defaultbg; x--)
		;
	if (plain && x == x1 && (end = MIN(end, xw.band)) <= y)
		return; /* a blank row under the band is there already */
	plainkeep = plain;
	wneed(end);
	if (plain && x2 == xw.cols) {
		/* how far the row had something in this buffer */
		for (had = 0, i = y; i < end; i++)
			had = MAX(had, b->plainc[i] == bg ? b->plainx[i] : win.w);
		to = had > win.hborderpx ? colat(had - 1) + 1 : 0;
		to = MIN(MAX(to, x + 1), x2);
	}
	wfresh(px1, y, px2, end);
	if (plain && x == x1) {
		wsync(y, end);
		wdamage(y, end);
		if (px1 < MIN(had, px2))
			XftDrawBackground(xw.draw, &dc.col[IS_SET(MODE_REVERSE) ?
					defaultfg : defaultbg], px1, y,
					MIN(had, px2) - px1, end - y);
	} else {
		xdrawline_cells(line, x1, y1, to);
	}
	plainkeep = 0;
	if (!plain)
		return;
	/* (beside the last cell may be its colour) */
	px = x == xw.cols ? win.w : MIN(xcol(x + 1), win.w);
	for (; y < end; y++) {
		if (x2 == xw.cols) {
			b->plainx[y] = px;
			b->plainc[y] = bg;
		} else if (b->plainx[y] < win.w && b->plainc[y] == bg) {
			/* what is beside them is as it was */
			b->plainx[y] = MAX(b->plainx[y], px);
		} else {
			b->plainx[y] = win.w;
		}
	}
}

/*
 * The answer to a request for a buffer is not wanted any more. The request
 * is only gone when it has come (dmacreated): the buffer in it has a number
 * the compositor chose, and once one of those is missed the next one ends
 * the connection, and the window with it.
 */
static void
wdmaforget(WBuf *b)
{
	if (b->dmareq)
		zwp_linux_buffer_params_v1_set_user_data(b->dmareq, NULL);
	b->dmareq = NULL;
}

static void
wbuffree(WBuf *b)
{
	if (b->img)
		pixman_image_unref(b->img);
	if (b->buf)
		wl_buffer_destroy(b->buf);
	wdmaforget(b);
	if (b->dma)
		wl_buffer_destroy(b->dma);
	if (b->data) {
		munmap(b->data, b->size);
		close(b->fd);
		if (b->dmafd >= 0)
			close(b->dmafd);
	}
	free(b->stale);
	free(b->plainx);
	free(b->plainc);
	memset(b, 0, sizeof(*b));
}

/* The memory is let go. */
static void
wmemfree(WMem *m)
{
	if (m->buf)
		wl_buffer_destroy(m->buf);
	if (m->data) {
		munmap(m->data, m->size);
		close(m->fd);
	}
	*m = (WMem){0};
}

/*
 * A buffer of the size the window had: its memory is kept for one of the
 * new size, once the compositor is done with it. While an edge is dragged
 * the window goes from one such memory to the other, and none is taken from
 * the system and cleared for each step (3 ms of 4 for a large window).
 */
static void
wbufold(WBuf *b)
{
	WMem *m = xw.mem, *o = xw.mem + 1;

	/* a free place, or that of one which is ready later */
	if (m->data && (!o->data || o->busy > m->busy))
		m = o;
	if (b->data && !b->dma && !b->dmareq && b->dmafd < 0 &&
	    (!m->data || m->busy > b->busy)) {
		wmemfree(m);
		*m = (WMem){ .data = b->data, .size = b->size, .fd = b->fd,
				.had = (size_t)b->have * xw.memw * 4 };
		if (b->busy) {
			m->buf = b->buf;
			m->busy = 1;
			b->buf = NULL;
		}
		b->data = NULL;
	}
	wbuffree(b);
}

static void
wbufrelease(void *data, struct wl_buffer *buf)
{
	WBuf *b;
	WMem *m;

	for (b = xw.bufs; b < xw.bufs + LEN(xw.bufs); b++) {
		if (b->buf == buf || b->dma == buf)
			b->busy = 0;
	}
	for (m = xw.mem; m < xw.mem + LEN(xw.mem); m++) {
		if (m->buf == buf && m->busy) {
			wl_buffer_destroy(m->buf);
			m->buf = NULL;
			m->busy = 0;
		}
	}
	if (xw.wantdraw && !xw.framecb) {
		xw.wantdraw = 0;
		xw.need = 1;
	}
}

static const struct wl_buffer_listener wbuflistener = { .release = wbufrelease };

static int wlgive(int do_it);

/*
 * The compositor copies what is in shared memory to its GPU, for a video as
 * large as the screen as much work as drawing it was here. An Intel GPU
 * reads the processor's memory, caches and all: while large frames follow
 * each other it is given the same memory as a dma-buf instead, and nothing
 * is copied. It keeps such a buffer until the next frame, so for a change
 * now and then (typing) the copy is less work than going from buffer to
 * buffer. Not for a window that covers the screen: that one may be shown
 * by the display hardware itself, which does not look in the caches.
 */
static void
dmacreated(void *data, struct zwp_linux_buffer_params_v1 *p, struct wl_buffer *buf)
{
	WBuf *b = data;

	zwp_linux_buffer_params_v1_destroy(p);
	if (!b) {
		wl_buffer_destroy(buf); /* (wdmaforget) */
		return;
	}
	b->dmareq = NULL;
	b->dma = buf;
	wl_buffer_add_listener(buf, &wbuflistener, NULL);
	if (xw.giving)
		wlgive(1);
}

static void
dmafailed(void *data, struct zwp_linux_buffer_params_v1 *p)
{
	WBuf *b = data;

	zwp_linux_buffer_params_v1_destroy(p);
	xw.direct = 0;
	if (b)
		b->dmareq = NULL;
}

static const struct zwp_linux_buffer_params_v1_listener dmalistener = {
	.created = dmacreated,
	.failed = dmafailed,
};

static void
fbdone(void *data, struct zwp_linux_dmabuf_feedback_v1 *f)
{
	if (xw.dmafb == f)
		xw.dmafb = NULL;
	zwp_linux_dmabuf_feedback_v1_destroy(f);
	if (xw.direct < 0)
		xw.direct = 0;
	if (xw.giving)
		wlgive(1);
}

static void
fbtable(void *data, struct zwp_linux_dmabuf_feedback_v1 *f, int32_t fd, uint32_t size)
{
	close(fd);
}

/* the GPU the compositor draws with */
static void
fbmain(void *data, struct zwp_linux_dmabuf_feedback_v1 *f, struct wl_array *a)
{
	char path[64], link[PATH_MAX], *drv;
	dev_t dev;
	ssize_t n;

	xw.direct = 0;
	if (a->size != sizeof(dev))
		return;
	memcpy(&dev, a->data, sizeof(dev));
	snprintf(path, sizeof(path), "/sys/dev/char/%u:%u/device/driver", major(dev), minor(dev));
	if ((n = readlink(path, link, sizeof(link) - 1)) < 0)
		return;
	link[n] = '\0';
	drv = strrchr(link, '/');
	xw.direct = drv && (!strcmp(drv, "/xe") || !strcmp(drv, "/i915"));
}

static void fbtranche(void *data, struct zwp_linux_dmabuf_feedback_v1 *f) {}
static void fbarray(void *data, struct zwp_linux_dmabuf_feedback_v1 *f, struct wl_array *a) {}
static void fbflags(void *data, struct zwp_linux_dmabuf_feedback_v1 *f, uint32_t flags) {}

static const struct zwp_linux_dmabuf_feedback_v1_listener fblistener = {
	.done = fbdone,
	.format_table = fbtable,
	.main_device = fbmain,
	.tranche_done = fbtranche,
	.tranche_target_device = fbarray,
	.tranche_formats = fbarray,
	.tranche_flags = fbflags,
};

/* Whether the compositor can be given memory in place (0 while that is not
 * known: it is asked for once, at the first video, and known a frame later). */
static int
wdirectok(void)
{
	static int asked;

	if (!xw.dmabuf)
		return 0;
	if (xw.direct < 0 && !asked) {
		asked = 1;
		xw.dmafb = zwp_linux_dmabuf_v1_get_default_feedback(xw.dmabuf);
		zwp_linux_dmabuf_feedback_v1_add_listener(
				xw.dmafb, &fblistener, NULL);
	}
	return xw.direct > 0;
}

/* The memory of a memfd as a dma-buf: -1 when that is not to be had. */
static int
wudmabuf(int memfd, size_t size)
{
	struct udmabuf_create c = { .memfd = memfd, .flags = UDMABUF_FLAGS_CLOEXEC, .size = size };
	int dev, fd;

	if ((dev = open("/dev/udmabuf", O_RDWR | O_CLOEXEC)) < 0)
		return -1;
	fd = ioctl(dev, UDMABUF_CREATE, &c);
	close(dev);
	return fd;
}

/* Ask for a buffer of the same memory that the compositor reads in place:
 * dmacreated has it. */
static int
wdmaask(WBuf *b, int h)
{
	struct zwp_linux_buffer_params_v1 *p;

	if (b->dmafd >= 0 && b->dmah != h) {
		/* asked for when the picture was of another height */
		wdmaforget(b);
		if (b->dma)
			wl_buffer_destroy(b->dma);
		close(b->dmafd);
		b->dma = NULL;
		b->dmafd = -1;
	}
	if (b->dmareq || b->dmafd >= 0)
		return 0;
	b->dmah = h;
	/* (not all of a memory that was for a larger window) */
	if ((b->dmafd = wudmabuf(b->fd, wbytes())) < 0) {
		xw.direct = 0;
		return 0;
	}
	p = b->dmareq = zwp_linux_dmabuf_v1_create_params(xw.dmabuf);
	zwp_linux_buffer_params_v1_add_listener(p, &dmalistener, b);
	zwp_linux_buffer_params_v1_add(p, b->dmafd, 0, 0, win.w * 4, 0, 0);
	/* DRM_FORMAT_XRGB8888 or ARGB8888 */
	zwp_linux_buffer_params_v1_create(p, win.w, h,
			solid ? 0x34325258 : 0x34325241, 0);
	return 1;
}

/* Whether this frame, of `rows` changed pixel rows, goes out in place. */
static int
wdirect(WBuf *b, int rows)
{
	struct timespec ts;
	double t;

	if (!xw.direct || !xw.dmabuf)
		return 0;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	t = ts.tv_sec + ts.tv_nsec / 1e9;
	xw.stream = rows >= win.h / 4 && t - xw.streamt < 0.1 ? xw.stream + 1 : 0;
	xw.streamt = t;
	if (xw.stream < 8 || xw.covers || !wdirectok())
		return 0;
	if (b->dma && b->dmah == win.h)
		return 1;
	wdmaask(b, win.h);
	return 0;
}

/*
 * A video whose pictures a GPU draws (yt) needs nothing of us but its place:
 * the program's own memory goes to the compositor as a second surface over
 * the window, and the picture is put in the window by the compositor's GPU.
 * Text could not be seen over it, so that is only done while there is none
 * (tlay in term.c); otherwise the picture is drawn into the window as any
 * other. Both surfaces change in the same frame.
 *
 * A surface starts and ends on whole units of the compositor, at a scale of
 * 1.25 every fifth pixel. A layer larger than the picture is shown, with some
 * of the blank margin the program left around it, or it would be resampled.
 */
static void
lbufrelease(void *data, struct wl_buffer *buf)
{
	LBuf *l = data;

	l->busy = 0;
	if (!xw.lay) {
		wl_buffer_destroy(l->buf);
		memset(l, 0, sizeof(*l));
	}
}

static const struct wl_buffer_listener lbuflistener = { .release = lbufrelease };

static void
lbufcreated(void *data, struct zwp_linux_buffer_params_v1 *p, struct wl_buffer *buf)
{
	LBuf *l = data;

	zwp_linux_buffer_params_v1_destroy(p);
	l->req = NULL;
	l->buf = buf;
	wl_buffer_add_listener(buf, &lbuflistener, l);
}

static void
lbuffailed(void *data, struct zwp_linux_buffer_params_v1 *p)
{
	LBuf *l = data;

	zwp_linux_buffer_params_v1_destroy(p);
	memset(l, 0, sizeof(*l));
	xw.direct = 0;
}

static const struct zwp_linux_buffer_params_v1_listener lbufparams = {
	.created = lbufcreated,
	.failed = lbuffailed,
};

/* Let go of those not used since `before`, but for what is still with the
 * compositor (that one goes when it comes back, or later). */
static void
lbufexpire(double before)
{
	LBuf *l;

	for (l = xw.lbufs; l < xw.lbufs + LEN(xw.lbufs); l++) {
		if (!l->buf || l->busy || l == xw.lay || l->used >= before)
			continue;
		wl_buffer_destroy(l->buf);
		memset(l, 0, sizeof(*l));
	}
}

/* That memory for the compositor; NULL while it is not ready. */
static LBuf *
lbufget(const GrApart *a, int rows, double now)
{
	struct zwp_linux_buffer_params_v1 *p;
	struct stat st;
	LBuf *l, *new = NULL;
	int fd;

	if (fstat(a->fd, &st) < 0 || (int64_t)rows * a->stride * 4 > st.st_size)
		return NULL;
	for (l = xw.lbufs; l < xw.lbufs + LEN(xw.lbufs); l++) {
		if (!l->buf && !l->req) {
			new = new ? new : l;
		} else if (l->ino == st.st_ino && l->dev == st.st_dev &&
		           l->w == a->stride && l->h == rows) {
			l->used = now;
			return l->buf ? l : NULL;
		}
	}
	if (!(l = new))
		return NULL;
	if ((fd = wudmabuf(a->fd, st.st_size)) < 0) {
		xw.direct = 0;
		return NULL;
	}
	l->dev = st.st_dev;
	l->ino = st.st_ino;
	l->w = a->stride;
	l->h = rows;
	l->used = now;
	p = l->req = zwp_linux_dmabuf_v1_create_params(xw.dmabuf);
	zwp_linux_buffer_params_v1_add_listener(p, &lbufparams, l);
	zwp_linux_buffer_params_v1_add(p, fd, 0, 0, a->stride * 4, 0, 0);
	close(fd);
	/* DRM_FORMAT_ARGB8888 */
	zwp_linux_buffer_params_v1_create(p, l->w, l->h, 0x34325241, 0);
	return NULL;
}

/* The pixels from..to as whole units of the compositor: where they start and
 * how many (*from and *to become the pixels those are). */
static void
wunits(int *from, int *to, int *at, int *len)
{
	int t = wunit(), a = xw.scale / t;

	/* t pixels are 120 / a units */
	*from = *from / t * t;
	*to = (*to + t - 1) / t * t;
	*at = *from / t * (120 / a);
	*len = (*to - *from) / t * (120 / a);
}

/* A layer over the window, for pictures only: the pointer is the window's. */
static void
wlayer(struct wl_surface **s, struct wl_subsurface **sub, struct wp_viewport **port)
{
	struct wl_region *none;

	*s = wl_compositor_create_surface(xw.compositor);
	*sub = wl_subcompositor_get_subsurface(xw.subcompositor, *s, xw.surface);
	*port = wp_viewporter_get_viewport(xw.viewporter, *s);
	none = wl_compositor_create_region(xw.compositor);
	wl_surface_set_input_region(*s, none);
	wl_region_destroy(none);
}

/*
 * Have the compositor show this picture, its first cell at column x and row
 * y, from the next frame on; fresh: it is another than in the last one.
 * Returns whether it will. With no picture (0) the layer is taken away.
 */
int
xlayer(uint32_t image_id, uint32_t placement_id, int x, int y, int cols,
		int rows, int fresh)
{
	static uint32_t shown, shownplace;
	struct timespec ts;
	GrApart a;
	LBuf *l;
	double now;
	int x0, y0, x1, y1, ex, ey, mx, my, wx, wy, ux, uy, uw, uh;

	gr_layered_image = 0;
	if (!image_id) {
		if (xw.lay) {
			xw.lay = NULL;
			xw.laychange = 1;
		}
		return 0;
	}
	if (!xw.subcompositor || !xw.viewport || !wdirectok() ||
	    !gr_apart(image_id, placement_id, cols, rows, win.cw, win.ch, &a))
		return 0;
	x0 = wx = xcol(x);
	y0 = wy = yrow(y);
	/* where some cells are a pixel larger the compositor makes it as large */
	ex = xcol(x + cols) - wx - cols * win.cw;
	ey = yrow(y + rows) - wy - rows * win.ch;
	x1 = x0 + a.w + ex;
	y1 = y0 + a.h + ey;
	wunits(&x0, &x1, &ux, &uw);
	wunits(&y0, &y1, &uy, &uh);
	x1 -= ex;
	y1 -= ey;
	mx = a.origin % a.stride;
	my = a.origin / a.stride;
	if (wx - x0 > mx || x1 - wx - a.w > MIN(mx, a.stride - mx - a.w) ||
	    wy - y0 > my || y1 - wy - a.h > my)
		return 0;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	now = ts.tv_sec + ts.tv_nsec / 1e9;
	lbufexpire(now - 1);
	if (!(l = lbufget(&a, a.h + 2 * my, now)))
		return 0;
	gr_layered_image = image_id;
	gr_layered_placement = placement_id;
	if (!fresh && l == xw.lay && shown == image_id && shownplace == placement_id)
		return 1;
	shown = image_id;
	shownplace = placement_id;

	if (!xw.laysurface) {
		wlayer(&xw.laysurface, &xw.laysub, &xw.layport);
	}
	/* (it may reach past the window by less than a unit) */
	wgeometry();
	wl_subsurface_set_position(xw.laysub, ux, uy);
	wp_viewport_set_source(xw.layport, wl_fixed_from_int(mx - (wx - x0)),
			wl_fixed_from_int(my - (wy - y0)),
			wl_fixed_from_int(x1 - x0), wl_fixed_from_int(y1 - y0));
	wp_viewport_set_destination(xw.layport, uw, uh);
	xw.lay = l;
	xw.laychange = 1;
	return 1;
}

/* What xlayer said goes along with the window's frame. */
static void
wlaycommit(void)
{
	xw.laychange = 0;
	if (!xw.laysurface)
		return;
	wl_surface_attach(xw.laysurface, xw.lay ? xw.lay->buf : NULL, 0, 0);
	if (xw.lay) {
		xw.lay->busy = 1;
		wl_surface_damage_buffer(xw.laysurface, 0, 0, xw.lay->w, xw.lay->h);
	}
	wl_surface_commit(xw.laysurface);
	if (!xw.lay)
		lbufexpire(1e300);
}

/*
 * Whether the surface is seen through is said with its opaque region and not
 * with the format of its buffers: niri keeps the texture of a surface for the
 * next buffer of that size, and with it whether it has an alpha byte. A window
 * that became see-through while it was open was black there.
 */
static void
wopaque(struct wl_surface *s)
{
	struct wl_region *all = NULL;

	if (solid) {
		all = wl_compositor_create_region(xw.compositor);
		wl_region_add(all, 0, 0, 1 << 20, 1 << 20);
	}
	wl_surface_set_opaque_region(s, all);
	if (all)
		wl_region_destroy(all);
}

/* What the compositor is to be given of it: its first h pixel rows. */
static void
wbufrows(WBuf *b, int h)
{
	struct wl_shm_pool *pool;

	if (b->buf && b->bufh == h)
		return;
	if (b->buf)
		wl_buffer_destroy(b->buf);
	pool = wl_shm_create_pool(xw.shm, b->fd, b->size);
	/* (with an alpha byte also when it is always full, see wopaque) */
	b->buf = wl_shm_pool_create_buffer(pool, 0, win.w, h, win.w * 4,
			WL_SHM_FORMAT_ARGB8888);
	b->bufh = h;
	wl_shm_pool_destroy(pool);
	wl_buffer_add_listener(b->buf, &wbuflistener, NULL);
}

/* A buffer of one colour. (Two pixels: versions before 1.6.0 had one without an
 * alpha byte, which niri would go on with after --update, see wopaque.) */
static struct wl_buffer *
wdotbuf(uint32_t color)
{
	struct wl_shm_pool *pool;
	struct wl_buffer *b;
	uint32_t two[2] = { color, color };
	int fd;

	if ((fd = memfd_create("underterm-dot", MFD_CLOEXEC)) < 0)
		return NULL;
	if (write(fd, two, sizeof(two)) != sizeof(two)) {
		close(fd);
		return NULL;
	}
	pool = wl_shm_create_pool(xw.shm, fd, sizeof(two));
	b = wl_shm_pool_create_buffer(pool, 0, 2, 1, 8, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	return b;
}

/*
 * The window itself is a dot of the blank colour, from its next frame on. When
 * it is seen through the dot is the background of all of it, and the picture
 * over it is clear where that shows (tinted). Not a layer for the rows under
 * the picture alone: while Hyprland animates a new size it stretches each layer
 * but leaves it where it is, so the two came apart or lay over each other.
 */
static int
wdot(void)
{
	struct wl_buffer *b;
	uint32_t color = tinted ? xw.tint : xw.blank;

	if (xw.doton && xw.dotcolor == color)
		return 1;
	if (!xw.dot || xw.dotcolor != color) {
		if (!(b = wdotbuf(color)))
			return 0;
		if (xw.dot)
			wl_buffer_destroy(xw.dot);
		xw.dot = b;
		xw.dotcolor = color;
	}
	wl_surface_attach(xw.surface, xw.dot, 0, 0);
	wl_surface_damage_buffer(xw.surface, 0, 0, 2, 1);
	xw.doton = 1;
	return 1;
}

/* The desktop is asked to blur what is behind the window, or no more to: once,
 * for all of it, whatever its size will be. Only while it says it can: the
 * capabilities come when the manager is bound and whenever they change, and
 * when blur goes away the desktop stops applying it even if it was set, so
 * when it comes back it is asked for again. */
static void
wblur(void)
{
	struct wl_region *all;
	int want = !solid && bgblur && xw.blurcap;

	if (!xw.blurmgr || !xw.surface || want == xw.blurred)
		return;
	xw.blurred = want;
	if (!want && !xw.blur)
		return; /* never asked for */
	if (!xw.blur)
		xw.blur = ext_background_effect_manager_v1_get_background_effect(
				xw.blurmgr, xw.surface);
	all = wl_compositor_create_region(xw.compositor);
	wl_region_add(all, 0, 0, 1 << 20, 1 << 20);
	ext_background_effect_surface_v1_set_blur_region(xw.blur, want ? all : NULL);
	wl_region_destroy(all);
	/* the region is double-buffered: it shows from the next commit, which
	 * a change of capability alone would otherwise wait for */
	if (xw.configured)
		wl_surface_commit(xw.surface);
}

static void
blurcaps(void *data, struct ext_background_effect_manager_v1 *mgr,
         uint32_t flags)
{
	int cap = !!(flags & EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR);

	if (cap == xw.blurcap)
		return;
	xw.blurcap = cap;
	xw.blurred = -1; /* asked for again, whichever way it went */
	wblur();
}

static const struct ext_background_effect_manager_v1_listener blurlistener = {
	.capabilities = blurcaps,
};

/*
 * The picture behind the text (background-image) is a layer under the window,
 * which is then seen through as much as background-tint leaves of it. The
 * compositor scales it to the window: nothing of it is drawn here, whatever
 * the text does, and a new size of the window is only told.
 */
static void
wallrelease(void *data, struct wl_buffer *buf)
{
	if (buf == wall.buf)
		wall.busy = 0;
	else /* another took its place meanwhile */
		wl_buffer_destroy(buf);
}

static const struct wl_buffer_listener walllistener = { .release = wallrelease };

/* A PNG file as a buffer, NULL if it is none. */
static struct wl_buffer *
wallload(const char *path, struct timespec *mtime)
{
	struct wl_shm_pool *pool;
	struct wl_buffer *b = NULL;
	struct stat st;
	png_image png;
	FILE *f = NULL;
	uchar *p = MAP_FAILED;
	size_t size = 0, i;
	int fd, mem = -1;

	memset(&png, 0, sizeof(png));
	png.version = PNG_IMAGE_VERSION;
	/* (O_NONBLOCK: a pipe of that name is not waited for) */
	if ((fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK)) < 0)
		return NULL;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || !(f = fdopen(fd, "r"))) {
		close(fd);
		return NULL;
	}
	if (!png_image_begin_read_from_stdio(&png, f) ||
	    png.width > 8192 || png.height > 8192)
		goto done;
	png.format = PNG_FORMAT_BGRA; /* the bytes of XRGB, little-endian */
	size = (size_t)png.width * png.height * 4;
	if ((mem = memfd_create("underterm-wall", MFD_CLOEXEC)) < 0 ||
	    ftruncate(mem, size) < 0 ||
	    (p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, mem, 0)) == MAP_FAILED ||
	    !png_image_finish_read(&png, NULL, p, 0, NULL))
		goto done;
	/* what is clear in it is black */
	for (i = 0; i < size; i += 4) {
		if (p[i+3] == 255)
			continue;
		p[i] = p[i] * p[i+3] / 255;
		p[i+1] = p[i+1] * p[i+3] / 255;
		p[i+2] = p[i+2] * p[i+3] / 255;
	}
	pool = wl_shm_create_pool(xw.shm, mem, size);
	b = wl_shm_pool_create_buffer(pool, 0, png.width, png.height,
			png.width * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	wl_buffer_add_listener(b, &walllistener, NULL);
	*mtime = st.st_mtim;
done:
	png_image_free(&png);
	if (p != MAP_FAILED)
		munmap(p, size);
	if (mem >= 0)
		close(mem);
	fclose(f);
	return b;
}

/*
 * The window has another size: seen with its next frame. The buffer is attached
 * anew though it is the same one: Hyprland (0.57) takes a new destination only
 * along with a buffer, and would leave the picture at the size it had.
 */
static void
wallsize(void)
{
	if (!wallon || xw.lw < 1 || xw.lh < 1)
		return;
	wp_viewport_set_destination(wall.port, xw.lw, xw.lh);
	wl_surface_attach(wall.s, wall.buf, 0, 0);
	wl_surface_damage_buffer(wall.s, 0, 0, INT32_MAX, INT32_MAX);
	wall.busy = 1;
	wl_surface_commit(wall.s);
}

/* The picture that is asked for is put there, or taken away. */
static void
wallpaper(void)
{
	const char *want, *home = getenv("HOME");
	char path[PATH_MAX];
	struct wl_buffer *b;
	struct timespec t;
	struct stat st;

	if (!bgchange) { /* (no more, maybe: the settings are read again) */
		free(wall.asked);
		wall.asked = NULL;
	}
	want = wall.asked ? wall.asked : bgimage;
	if (!strcmp(want, "none") || !xw.subcompositor || !xw.viewporter)
		path[0] = '\0';
	else if (!strncmp(want, "~/", 2) && home)
		snprintf(path, sizeof(path), "%s%s", home, want + 1);
	else
		snprintf(path, sizeof(path), "%s", want);
	if (path[0] && wallon && !strcmp(path, wall.shown) && !stat(path, &st) &&
	    !memcmp(&st.st_mtim, &wall.mtime, sizeof(t)))
		return;
	b = path[0] ? wallload(path, &t) : NULL;
	if (path[0] && !b) {
		badline("background-image", 0, "%.90s is not a PNG that can be shown", path);
		tellbadlines(2);
		if (wall.asked) { /* what there was stays */
			free(wall.asked);
			wall.asked = wallon && wall.byasked ? xstrdup(wall.shown) : NULL;
			if (wallon)
				return;
			wallpaper();
			return;
		}
	}
	if (!b && !wallon)
		return;
	if (!wall.s) {
		wlayer(&wall.s, &wall.sub, &wall.port);
		wl_subsurface_place_below(wall.sub, xw.surface);
	}
	if (wall.buf && !wall.busy)
		wl_buffer_destroy(wall.buf);
	wall.buf = b;
	wall.busy = 0;
	free(wall.shown);
	wall.shown = b ? xstrdup(path) : NULL;
	wall.byasked = b && wall.asked;
	if ((wallon = b != NULL)) {
		wall.mtime = t;
		wallsize();
	} else {
		wl_surface_attach(wall.s, NULL, 0, 0);
		wl_surface_commit(wall.s);
	}
}

/* A program asks for another picture; "" for that of the settings again. It is
 * put there once what the program wrote is read (run). */
void
xsetbackground(const char *path)
{
	if (!bgchange)
		return;
	free(wall.asked);
	wall.asked = path && *path ? xstrdup(path) : NULL;
	wall.change = 1;
}

/* The settings say how much is seen through the window: before its buffers
 * are made. */
static void
wopacity(void)
{
	wallpaper();
	solid = (wallon ? bgtint : bgopacity) < 1 ? 0 : 0xff000000;
	tinted = !solid && !wwhole() && xw.subcompositor && xw.viewporter;
	grwl_seethrough(!solid);
	wopaque(xw.surface);
	if (xw.topsurface)
		wopaque(xw.topsurface);
	wblur();
}

/* The layer shows the first h pixel rows of the window from this buffer. */
static void
wtop(struct wl_buffer *buf, int h)
{
	int from = 0, to = h, at, len;

	if (!xw.topsurface) {
		wlayer(&xw.topsurface, &xw.topsub, &xw.topport);
		if (xw.laysurface) /* a video stays over it */
			wl_subsurface_place_above(xw.laysub, xw.topsurface);
		wopaque(xw.topsurface);
	}
	wunits(&from, &to, &at, &len);
	wp_viewport_set_destination(xw.topport, xw.lw, h >= win.h ? xw.lh : len);
	wl_surface_attach(xw.topsurface, buf, 0, 0);
	xw.topon = 1;
}

/* The GPU is still reading it, though the compositor gave it back. */
static int
wreading(WBuf *b)
{
	struct pollfd p = { .fd = b->dmafd, .events = POLLOUT };

	return b->dma && poll(&p, 1, 0) == 0;
}

/* Memory the window had at another size, for a buffer of it now. */
static int
wbufagain(WBuf *b)
{
	WMem *m;
	void *p;

	for (m = xw.mem; m < xw.mem + LEN(xw.mem); m++) {
		if (!m->data || m->busy)
			continue;
		if (m->size < b->size) {
			if (ftruncate(m->fd, b->size) < 0 || (p = mremap(m->data,
					m->size, b->size, MREMAP_MAYMOVE)) == MAP_FAILED) {
				wmemfree(m);
				continue;
			}
			m->data = p;
			m->size = b->size;
		}
		if (m->had > b->size + b->size / 8 && !madvise((char *)m->data +
				b->size, m->size - b->size, MADV_REMOVE))
			m->had = b->size;  /* the window is much smaller */
		b->data = m->data;
		b->size = m->size;
		b->fd = m->fd;
		b->have = MIN(m->had / ((size_t)win.w * 4), win.h);
		*m = (WMem){0};
		return 1;
	}
	return 0;
}

static int
wbufnew(WBuf *b)
{
	int fd, y;

	b->size = wbytes();
	b->dmafd = -1;
	xw.memw = win.w;
	if (wbufagain(b))
		goto have;
	if ((fd = memfd_create("underterm", MFD_CLOEXEC | MFD_ALLOW_SEALING)) < 0)
		return 0;
	if (ftruncate(fd, b->size) < 0 || (b->data = mmap(NULL, b->size,
			PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
		close(fd);
		b->data = NULL;
		return 0;
	}
	/* (never made shorter: asked of a dma-buf) */
	fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK);
	b->fd = fd;
have:
	b->img = pixman_image_create_bits_no_clear(solid ? PIXMAN_x8r8g8b8 :
			PIXMAN_a8r8g8b8, win.w, win.h,
			b->data, win.w * 4);
	b->stale = xmalloc(win.h);
	memset(b->stale, 0, win.h);
	memset(b->stale, 1, xw.band);
	b->nstale = xw.band;
	b->plainx = xmalloc(win.h * sizeof(*b->plainx));
	b->plainc = xmalloc(win.h * sizeof(*b->plainc));
	for (y = 0; y < win.h; y++) {
		b->plainx[y] = win.w;
		b->plainc[y] = 0;
	}
	return 1;
}

/* Whether the picture is worth letting go, and drawing again later. */
static int
wlarge(void)
{
	return (size_t)xw.back->have * win.w * 4 > 1 << 20;
}

/*
 * A buffer the compositor has given back and that is not the one drawn in:
 * needed while frames follow each other, only memory when nothing moves
 * (as much as the whole window). With free set, they are let go; one is
 * made again at the next frame that needs it. That takes a large window 4 ms,
 * and the first key after a pause would wait for it: the window with the
 * focus keeps one if it is large after the first quiet moment (step 1).
 */
static int
wlspare(int step, int free_them)
{
	WBuf *b;
	WMem *m;
	LBuf *l;
	int n = 0, keep = step == 1 && IS_SET(MODE_FOCUSED) && wlarge();

	for (m = xw.mem; m < xw.mem + LEN(xw.mem); m++) {
		n += m->data != NULL;
		if (free_them)
			wmemfree(m);
	}
	for (b = xw.bufs; b < xw.bufs + LEN(xw.bufs); b++) {
		if (!b->data || b->busy || b == xw.back || b == xw.front)
			continue;
		if (keep-- > 0)
			continue;
		n++;
		if (free_them)
			wbuffree(b);
	}
	/* a paused video's other pictures */
	for (l = xw.lbufs; l < xw.lbufs + LEN(xw.lbufs); l++)
		n += l->buf && !l->busy && l != xw.lay;
	if (free_them)
		lbufexpire(1e300);
	return n;
}

/*
 * A window where nothing has changed for a while needs no picture of
 * itself: the compositor has its own once it gave the buffer
 * back, and what the window shows stays. The whole window is drawn again at
 * the next change (wlwake). Tells whether there is one to let go; with
 * free_it set, it goes.
 */
static int
wlrest(int free_it)
{
	WBuf *b = xw.back;

	if (!xw.buf || b != xw.front || b->busy || !wlarge() ||
	    b->nstale || xw.framecb || xw.dmgany || xw.lay || wreading(b))
		return 0;
	if (free_it) {
		wbuffree(b);
		xw.buf = NULL;
		xw.front = NULL;
		xw.resting = 1;
	}
	return 1;
}

/*
 * The same (wlrest) with a compositor that does not give the buffer back
 * before the next one: it has the picture there and once more on its GPU
 * (niri), and we have it too. If it can read our memory in place (wdirect),
 * that one is enough: a layer over the window shows it from there, and the
 * window itself, under it, gets a single pixel, or the compositor would
 * keep its copy. Then the memory is the compositor's alone, until the next
 * change. It is asked for some of that first: what it answers goes on here
 * (dmacreated, fbdone), unless something is drawn before.
 */
static int
wlgive(int do_it)
{
	WBuf *b = xw.back;
	struct wl_surface *s = NULL;
	struct wl_subsurface *sub = NULL;
	struct wp_viewport *port = NULL;

	if (!xw.buf || xw.gave || b != xw.front || !b->busy || b->nstale || !wlarge() ||
	    xw.framecb || xw.dmgany || xw.lay || xw.covers || !xw.direct ||
	    !xw.dmabuf || !xw.subcompositor || !xw.viewport || wwhole())
		return xw.giving = 0;
	if (!do_it)
		return !xw.giving;
	xw.giving = 1;
	if (!wdirectok())
		return xw.giving = xw.direct < 0;
	if (!b->dma || b->dmah != xw.band)
		return xw.giving = wdmaask(b, xw.band);
	xw.giving = 0;
	xw.blank = xw.band < win.h ? xw.blank : wbackground();
	if (!wdot())
		return 0;
	if (xw.topon) {
		/* that layer has its own copy: another one takes its place */
		s = xw.topsurface;
		sub = xw.topsub;
		port = xw.topport;
		xw.topsurface = NULL;
	}
	wtop(b->dma, xw.band);
	wl_surface_damage_buffer(xw.topsurface, 0, 0, win.w, xw.band);
	wl_surface_commit(xw.topsurface);
	wl_surface_commit(xw.surface);
	if (s) {
		wp_viewport_destroy(port);
		wl_subsurface_destroy(sub);
		wl_surface_destroy(s);
	}
	xw.sent = 0;
	xw.gave = b->dma;
	b->dma = NULL;
	wbuffree(b);
	xw.buf = NULL;
	xw.front = NULL;
	xw.resting = 1;
	return 1;
}

static int
wlwake(void)
{
	WBuf *b = xw.back;
	uchar *rows;
	int y, r;

	if (!wbufnew(b))
		return 0;
	/* the compositor still shows the rows that did not change, and has
	 * no need to copy them again (nor the borders, if any row is so) */
	rows = xmalloc(xw.rows);
	if (!xw.gave && tchangedrows(rows) && memchr(rows, 0, xw.rows)) {
		xw.same = xrealloc(xw.same, win.h);
		for (y = 0; y < win.h; y++) {
			r = rowat(y);
			LIMIT(r, 0, xw.rows - 1);
			xw.same[y] = !rows[r];
		}
	}
	free(rows);
	xw.buf = b->img;
	xw.resting = 0;
	clipped = 0;
	wblank(wbackground());
	tfulldirt();
	return 1;
}

void
xresize(int col, int row)
{
	WBuf *b;

	win.tw = col * win.cw + win.ex;
	win.th = row * win.ch + win.ey;
	xw.cols = col;
	xw.rows = row;

	for (b = xw.bufs; b < xw.bufs + LEN(xw.bufs); b++)
		wbufold(b);
	xw.front = NULL;
	xw.resting = 0;
	xw.back = &xw.bufs[0];
	xw.band = xw.sent = 0;
	if (!wbufnew(xw.back))
		die("can't make a buffer for the window: %s\n", strerror(errno));
	xw.buf = xw.back->img;
	xw.dmg = xrealloc(xw.dmg, win.h);
	memset(xw.dmg, 0, win.h);
	xw.unseen = xrealloc(xw.unseen, win.h);
	memset(xw.unseen, 0, win.h);
	pendx1 = xrealloc(pendx1, win.h * sizeof(*pendx1));
	pendx2 = xrealloc(pendx2, win.h * sizeof(*pendx2));
	pendc = xrealloc(pendc, win.h * sizeof(*pendc));
	memset(pendx2, 0, win.h * sizeof(*pendx2));
	memset(pendx1, 0, win.h * sizeof(*pendx1));
	pendany = 0;
	clipped = 0;
	wblank(wbackground());

	if (!xw.given)
		xw.lw = (win.w * 120 + xw.scale - 1) / xw.scale,
		xw.lh = (win.h * 120 + xw.scale - 1) / xw.scale;
	if (xw.viewport)
		wp_viewport_set_destination(xw.viewport, xw.lw, xw.lh);
	xw.doton = 0; /* (Hyprland takes a new size only along with a buffer) */
	wallsize();
	wgeometry();

	/* resize to new width */
	xw.specbuf = xrealloc(xw.specbuf, col * sizeof(GlyphFontSpec));
}

/*
 * The size the compositor gives (in its units; 0: ours to choose, which is
 * the size of the columns and rows we have).
 */
static void
wlsize(int lw, int lh, int force)
{
	int w, h;

	if (lw > 0 && lh > 0) {
		xw.lw = lw;
		xw.lwhole = lh;
		xw.given = 1;
	}
	if (xw.given) {
		/* (our title bar is part of what the compositor counts) */
		xw.lh = MAX(xw.lwhole - tbheight(), 1);
		w = (xw.lw * xw.scale + 60) / 120;
		h = (xw.lh * xw.scale + 60) / 120;
	} else {
		w = 2 * MAX(borderpx, padx) + xw.cols * win.cw;
		h = 2 * MAX(borderpx, pady) + xw.rows * win.ch;
	}
	if (!xw.ttyup) {
		/* run() sizes the terminal once there is one */
		win.w = w;
		win.h = h;
		return;
	}
	/* told again the size it has (the window got or lost the focus,
	 * say): nothing to do, and what is drawn stays */
	if (w == win.w && h == win.h && (xw.buf || xw.resting) && !force &&
	    (!held.on || xw.resizing))
		return;
	if (xw.resizing && resizedelay && !force)
		cresizelater(w, h);
	else
		cresize(w, h);
	xw.need = 2;
}

static void
framedone(void *data, struct wl_callback *cb, uint32_t time)
{
	wl_callback_destroy(cb);
	xw.framecb = NULL;
	if (xw.wantdraw) {
		xw.wantdraw = 0;
		xw.need = 1;
	}
}

static const struct wl_callback_listener framelistener = { .done = framedone };

/*
 * Nothing is drawn while the compositor still has a frame of ours to show:
 * what changes meanwhile is drawn in one go when it is ready, and nothing
 * at all while the window is not shown.
 */
int
xstartdraw(void)
{
	if (!IS_SET(MODE_VISIBLE) || (!xw.buf && !xw.resting))
		return 0;
	xw.giving = 0;
	if (xw.framecb) {
		xw.wantdraw = 1;
		return 0;
	}
	if (xw.resting && !wlwake())
		return 0;
	if (xw.back->busy) {
		/* the last frame went out in it: another to draw in */
		WBuf *b, *pick = NULL;

		for (b = xw.bufs; b < xw.bufs + LEN(xw.bufs) && !pick; b++) {
			if (b->data && !b->busy && !wreading(b))
				pick = b;
		}
		for (b = xw.bufs; b < xw.bufs + LEN(xw.bufs) && !pick; b++) {
			if (!b->data && wbufnew(b))
				pick = b;
		}
		for (b = xw.bufs; b < xw.bufs + LEN(xw.bufs) && !pick; b++) {
			if (b->data && !b->busy)
				pick = b;
		}
		if (!pick) {
			/* all with the compositor: back when one is released */
			xw.wantdraw = 1;
			return 0;
		}
		xw.back = pick;
		xw.buf = pick->img;
		clipped = 0;
		wmemory(pick, xw.band);
	}
	if (xw.blank != wbackground()) {
		/* another background: as a rule all is drawn again */
		if (talldirty())
			wblank(wbackground());
		else
			wneed(win.h);
		xw.blank = wbackground();
	}
	if (tinted && xw.tint != wtint()) {
		/* only the dot changes: there has to be a frame for it */
		xw.tint = wtint();
		wdamage(0, 1);
	}
	return 1;
}

/* Some of the picture is drawn once more, at tox, toy. */
static void
xcopypix(int x, int y, int w, int h, int tox, int toy)
{
	uint32_t *d = xw.back->data;
	int i;

	grwl_touch(MIN(y, toy), MAX(y, toy) + h);
	for (i = 0; i < h; i++)
		memmove(d + (size_t)(toy + i) * win.w + tox,
				d + (size_t)(y + i) * win.w + x, (size_t)w * 4);
}

/*
 * Rows top to bot of the picture move up n rows (down for n < 0): what was
 * drawn there is the same text one or more rows away. The rows moved out
 * of are drawn again by the caller.
 */
void
xscroll(int top, int bot, int n)
{
	WBuf *b = xw.back, *f = xw.front;
	int h = (bot - top + 1 - abs(n)) * win.ch;
	int y = win.vborderpx + top * win.ch, d = n * win.ch;
	int yd, ys, i, r;

	if (h <= 0)
		return;
	if (win.ey) {
		/* row by row: they are not all as high, and one that moves to a
		 * place of another height is drawn again (draw) */
		wneed(yrow(bot + 1));
		for (r = 0; r <= bot - top - abs(n); r++) {
			i = n > 0 ? top + r : bot - r;
			if (xrowh(i) != xrowh(i + n))
				continue;
			ys = yrow(i + n);
			for (yd = yrow(i); yd < yrow(i + 1); yd++, ys++) {
				wcopyrow(b, yd, b->stale[ys] && f && f != b ? f : b,
						ys, 0, 0);
				b->nstale -= b->stale[yd];
				b->stale[yd] = 0;
			}
		}
		wdamage(yrow(top), yrow(bot + 1));
		return;
	}
	wneed(y + h + abs(d));
	/*
	 * Row by row, from where the latest picture of the row is: this
	 * buffer, or the one the compositor has when this one is behind
	 * (after a scroll all of it is, and the rows come moved from there
	 * in the one pass). In the order that reads no row already written.
	 */
	for (i = 0; i < h; i++) {
		yd = n > 0 ? y + i : y - d + h - 1 - i;
		ys = yd + d;
		wcopyrow(b, yd, b->stale[ys] && f && f != b ? f : b, ys, 0, 0);
		b->nstale -= b->stale[yd];
		b->stale[yd] = 0;
	}
	if (n > 0)
		wdamage(y, y + h);
	else
		wdamage(y - d, y - d + h);
}

/* What was drawn goes to the compositor, with the rows that changed. */
void
xfinishdraw(void)
{
	WBuf *b = xw.back, *o;
	struct wl_surface *s;
	int y, y0, h, rows = 0, direct, layer;

	wmaterial(0, win.h);
	for (y = 0; xw.same && y < win.h; y++)
		xw.dmg[y] &= !xw.same[y];
	free(xw.same);
	xw.same = NULL;
	if ((!xw.dmgany && !xw.laychange) || !xw.configured || b->busy)
		return;
	tbupdate();
	/* (a video's layer is over a window with a picture of its own) */
	if (xw.lay)
		wneed(win.h);
	if (xw.laychange)
		wlaycommit();
	if (!xw.dmgany) {
		/* a new picture in the layer, and the window as it was */
		xw.framecb = wl_surface_frame(xw.surface);
		wl_callback_add_listener(xw.framecb, &framelistener, NULL);
		wl_surface_commit(xw.surface);
		return;
	}
	layer = (tinted || xw.band < win.h) && wdot();
	if (!layer)
		wneed(win.h);
	/* all of it is shown: what was not drawn is brought up to date */
	h = xw.band;
	wupdate(0, h);
	for (o = xw.bufs; o < xw.bufs + LEN(xw.bufs); o++) {
		if (!o->data || o == b)
			continue;
		for (y = 0; y < h; y++) {
			if (xw.dmg[y] && !o->stale[y]) {
				o->stale[y] = 1;
				o->nstale++;
			}
		}
	}
	for (y = 0; y < h; y++)
		rows += xw.dmg[y];
	/*
	 * A frame given in place is not in the copy the compositor keeps of
	 * those it copies: the next of these brings the rows it missed, or
	 * what the window showed before comes back in them. Nor is a copy of
	 * another height of use: then it gets every row.
	 */
	direct = h == win.h && wdirect(b, rows);
	for (y = 0; y < h; y++) {
		xw.dmg[y] |= h != xw.sent;
		if (direct)
			xw.unseen[y] |= xw.dmg[y];
		else
			xw.dmg[y] |= xw.unseen[y];
	}
	if (!direct) {
		memset(xw.unseen, 0, win.h);
		wbufrows(b, h);
	}
	s = xw.surface;
	if (layer) {
		wtop(direct ? b->dma : b->buf, h);
		s = xw.topsurface;
	} else {
		wl_surface_attach(s, direct ? b->dma : b->buf, 0, 0);
		xw.doton = 0;
	}
	for (y = 0; y < h; y++) {
		if (!xw.dmg[y])
			continue;
		for (y0 = y; y < h && xw.dmg[y]; y++)
			;
		wl_surface_damage_buffer(s, 0, y0, win.w, y - y0);
	}
	if (!layer && xw.topon) {
		/* the window has its picture itself again */
		wl_surface_attach(xw.topsurface, NULL, 0, 0);
		wl_surface_commit(xw.topsurface);
		xw.topon = 0;
	} else if (layer) {
		wl_surface_commit(xw.topsurface);
	}
	memset(xw.dmg, 0, win.h);
	xw.dmgany = 0;
	b->busy = 1;
	xw.front = b;
	xw.sent = h;
	xw.framecb = wl_surface_frame(xw.surface);
	wl_callback_add_listener(xw.framecb, &framelistener, NULL);
	hotfirst();
	wl_surface_commit(xw.surface);
	if (xw.gave)
		wl_buffer_destroy(xw.gave);
	xw.gave = NULL;
}

/* The title bar changed and the window under it did not. */
static void
tbshow(void)
{
	TbLook l;

	if (!tbstale(&l) || (!xw.sent && !xw.gave && !xw.front))
		return;
	if (xw.framecb) {
		xw.wantdraw = 1;
		return;
	}
	tbupdate();
	xw.framecb = wl_surface_frame(xw.surface);
	wl_callback_add_listener(xw.framecb, &framelistener, NULL);
	wl_surface_commit(xw.surface);
}

void
xhints(void)
{
}

void
xsetenv(void)
{
	if (!server_active)
		unsetenv("WINDOWID");
}

void
xseticontitle(char *p)
{
}

void
xsettitle(char *p)
{
	DEFAULT(p, opt_title);
	if (p[0] == '\0')
		p = opt_title;
	tbtitle(p);
	if (!xw.ttyup)
		tbtell();
}

/* The cursor is somewhere else: the input method shows its window there. */
static void
wlimspot(void)
{
	if (!xw.ti || !xw.tion)
		return;
	zwp_text_input_v3_set_cursor_rectangle(xw.ti,
			xcol(xw.spotx) * 120 / xw.scale,
			yrow(xw.spoty) * 120 / xw.scale,
			win.cw * 120 / xw.scale, win.ch * 120 / xw.scale);
	zwp_text_input_v3_commit(xw.ti);
}

void
xximspot(int x, int y)
{
	xw.spotx = x;
	xw.spoty = y;
	wlimspot();
}

/* What the input method is composing, at the cursor, underlined. */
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
		w = wcwidth(r) == 2 || isemojipresentation(r) ? 2 : 1;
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

static void
tienter(void *data, struct zwp_text_input_v3 *ti, struct wl_surface *s)
{
	zwp_text_input_v3_enable(ti);
	zwp_text_input_v3_set_content_type(ti,
			ZWP_TEXT_INPUT_V3_CONTENT_HINT_NONE,
			ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_TERMINAL);
	xw.tion = 1;
	wlimspot();	/* commits */
}

static void
tileave(void *data, struct zwp_text_input_v3 *ti, struct wl_surface *s)
{
	zwp_text_input_v3_disable(ti);
	zwp_text_input_v3_commit(ti);
	xw.tion = 0;
	if (xw.preedit) {
		free(xw.preedit);
		xw.preedit = NULL;
		tdirtrows(xw.prerow, xw.prerow);
		xw.need = 1;
	}
}

static void
tipreedit(void *data, struct zwp_text_input_v3 *ti, const char *text,
		int32_t begin, int32_t end)
{
	free(xw.nextpreedit);
	xw.nextpreedit = text ? xstrdup(text) : NULL;
}

static void
ticommit(void *data, struct zwp_text_input_v3 *ti, const char *text)
{
	free(xw.nextcommit);
	xw.nextcommit = text ? xstrdup(text) : NULL;
}

static void
tidelete(void *data, struct zwp_text_input_v3 *ti, uint32_t before,
		uint32_t after)
{
	/* a terminal has no text around the cursor to give */
}

static void
tidone(void *data, struct zwp_text_input_v3 *ti, uint32_t serial)
{
	if (xw.preedit)
		tdirtrows(xw.prerow, xw.prerow);
	free(xw.preedit);
	xw.preedit = xw.nextpreedit;
	xw.nextpreedit = NULL;
	xw.prerow = xw.spoty;
	if (xw.nextcommit) {
		if (tfinding())
			tfindtext(xw.nextcommit, strlen(xw.nextcommit));
		else
			ttywrite(xw.nextcommit, strlen(xw.nextcommit), 1);
		free(xw.nextcommit);
		xw.nextcommit = NULL;
	}
	if (xw.preedit)
		tdirtrows(xw.prerow, xw.prerow);
	xw.need = 1;
}

static const struct zwp_text_input_v3_listener tilistener = {
	.enter = tienter,
	.leave = tileave,
	.preedit_string = tipreedit,
	.commit_string = ticommit,
	.delete_surrounding_text = tidelete,
	.done = tidone,
};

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
}

/* ---- the keyboard ---- */

static void ptrcursor(void);
static int wlhover(void);

void
kpress(KeySym ksym, uint state, char *buf, int len)
{
	char *customkey;
	Rune c;
	int find;

	if (IS_SET(MODE_KBDLOCK))
		return;

	if (menukey(ksym, xw.keycode))
		return;
	if ((find = searchkey(ksym, state, buf, len)) == 1)
		return;
	if (barkey(ksym, state))
		return;

	/* 1. shortcuts */
	if (keyshortcut(ksym, xw.kunshifted, xw.klatin, state))
		return;

	if (find)
		return;

	/* 2. the kitty keyboard protocol, for a program that asked */
	if (kittykey(ksym, xw.kunshifted, xw.kbase, state, buf, len, xw.ktype))
		return;

	/* 2. custom keys from config.h */
	if ((customkey = kmap(ksym, state))) {
		ttywrite(customkey, strlen(customkey), 1);
		return;
	}

	/* 3. composed string from input method */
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

/*
 * The keymap the compositor gave and the table of the Compose key take a few
 * ms to make out. That is put off until a key or a modifier comes, or there
 * is nothing else to do, so that the program in a new window starts at once.
 */
static struct { char *map; size_t size; int composed; } kbnew;

static void
kbready(void)
{
	if (!kbnew.map)
		return;
	xkb_state_unref(xw.xstate);
	xkb_keymap_unref(xw.keymap);
	xw.keymap = xkb_keymap_new_from_string(xw.xkb, kbnew.map,
			XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(kbnew.map, kbnew.size);
	kbnew.map = NULL;
	kbnew.size = 0;
	xw.xstate = xw.keymap ? xkb_state_new(xw.keymap) : NULL;
}

static void
kbcompose(void)
{
	const char *locale = setlocale(LC_CTYPE, NULL);

	if (kbnew.composed)
		return;
	kbnew.composed = 1;
	xw.ctable = xkb_compose_table_new_from_locale(xw.xkb, locale ? locale : "C",
			XKB_COMPOSE_COMPILE_NO_FLAGS);
	if (xw.ctable)
		xw.cstate = xkb_compose_state_new(xw.ctable, XKB_COMPOSE_STATE_NO_FLAGS);
}

/* The key in its layout without Shift, in the first layout, and in the first
 * one that has a Latin character on it. */
static void
wlkeybase(xkb_keycode_t code)
{
	const xkb_keysym_t *syms;
	xkb_layout_index_t l = xkb_state_key_get_layout(xw.xstate, code), n;

	xw.kunshifted = xkb_keymap_key_get_syms_by_level(xw.keymap, code, l, 0,
			&syms) > 0 ? syms[0] : 0;
	xw.kbase = xkb_keymap_key_get_syms_by_level(xw.keymap, code, 0, 0,
			&syms) > 0 ? syms[0] : 0;
	xw.klatin = 0;
	n = xkb_keymap_num_layouts_for_key(xw.keymap, code);
	for (l = 0; l < n && !xw.klatin; l++) {
		if (xkb_keymap_key_get_syms_by_level(xw.keymap, code, l, 0,
				&syms) == 1 && syms[0] > 0x20 && syms[0] < 0x7f)
			xw.klatin = syms[0];
	}
}

/* A key let go: told only to a program that asked for releases. */
static void
wlkeyup(xkb_keycode_t code)
{
	char buf[64];
	int len;

	if (!(tkbdflags() & 2) || IS_SET(MODE_KBDLOCK))
		return;
	wlkeybase(code);
	len = xkb_state_key_get_utf8(xw.xstate, code, buf, sizeof(buf));
	if (len >= (int)sizeof(buf))
		len = 0;
	if (tfinding())
		return;
	kittykey(xkb_state_key_get_one_sym(xw.xstate, code), xw.kunshifted,
	         xw.kbase, xw.mods, buf, len, 3);
	xw.need = 1;
}

/* A key went down, or is held and repeats. */
static void
wlkey(xkb_keycode_t code)
{
	char buf[64];
	int len = -1;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(xw.xstate, code);

	kbcompose();
	wlkeybase(code);
	clock_gettime(CLOCK_MONOTONIC, &xw.keyat);

	if (xw.cstate && xkb_compose_state_feed(xw.cstate, sym) == XKB_COMPOSE_FEED_ACCEPTED) {
		switch (xkb_compose_state_get_status(xw.cstate)) {
		case XKB_COMPOSE_COMPOSING:
			return;
		case XKB_COMPOSE_COMPOSED:
			len = xkb_compose_state_get_utf8(xw.cstate, buf, sizeof(buf));
			sym = xkb_compose_state_get_one_sym(xw.cstate);
			xkb_compose_state_reset(xw.cstate);
			break;
		case XKB_COMPOSE_CANCELLED:
			xkb_compose_state_reset(xw.cstate);
			return;
		default:
			break;
		}
	}
	if (len < 0)
		len = xkb_state_key_get_utf8(xw.xstate, code, buf, sizeof(buf));
	if (len >= (int)sizeof(buf))
		return;
	/*
	 * Ctrl with a key that gives no Latin letter in this layout (Ctrl+C
	 * in a Cyrillic one): the shortcuts go by the letter the key has in
	 * another layout, as the character sent already does.
	 */
	if ((xw.mods & ControlMask) && ((sym >= 0x100 && sym < 0xfd00) ||
			sym >= 0x1000000) && xw.klatin) {
		sym = xw.klatin;
		if ((xw.mods & ShiftMask) && sym >= 'a' && sym <= 'z')
			sym -= 'a' - 'A';
	}
	kpress(sym, xw.mods, buf, len);
	xw.need = 1;
}

/*
 * The key held repeats, once the compositor has answered: when the machine
 * is so busy that it is late with everything, the key may have been let go
 * long ago, and would go on typing until we are told. An answer that took
 * long only says that it is awake again, what waited may come after it: it is
 * asked once more.
 */
static void repeatask(void);

static void
repeatdone(void *data, struct wl_callback *cb, uint32_t serial)
{
	struct timespec now;

	wl_callback_destroy(cb);
	xw.repcb = NULL;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (!xw.repagain && TIMEDIFF(now, xw.repasked) > 5) {
		repeatask();
		xw.repagain = 1;
		return;
	}
	xw.repagain = 0;
	if (!xw.repkey)
		return;
	kbready();
	xw.ktype = 2;
	if (xw.xstate)
		wlkey(xw.repkey);
	xw.ktype = 1;
}

static const struct wl_callback_listener repeatlistener = { .done = repeatdone };

static void
repeatask(void)
{
	clock_gettime(CLOCK_MONOTONIC, &xw.repasked);
	xw.repcb = wl_display_sync(xw.dpy);
	wl_callback_add_listener(xw.repcb, &repeatlistener, NULL);
}

static void
wlrepeat(xkb_keycode_t code)
{
	struct itimerspec its = { 0 };

	if (xw.repcb)
		wl_callback_destroy(xw.repcb);
	xw.repcb = NULL;
	xw.repagain = 0;
	xw.repkey = code;
	if (code && xw.rate > 0) {
		its.it_value.tv_sec = xw.delay / 1000;
		its.it_value.tv_nsec = xw.delay % 1000 * 1000000L;
		its.it_interval.tv_sec = xw.rate == 1;
		its.it_interval.tv_nsec = xw.rate == 1 ? 0 : 1000000000L / xw.rate;
	}
	timerfd_settime(xw.repfd, 0, &its, NULL);
}

static void
kbkeymap(void *data, struct wl_keyboard *k, uint32_t format, int32_t fd,
		uint32_t size)
{
	char *map;

	if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
		close(fd);
		return;
	}
	map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (map == MAP_FAILED)
		return;
	if (kbnew.map)
		munmap(kbnew.map, kbnew.size);
	kbnew.map = map;
	kbnew.size = size;
}

static void
kbenter(void *data, struct wl_keyboard *k, uint32_t serial,
		struct wl_surface *s, struct wl_array *keys)
{
	xw.serial = serial;
	win.mode |= MODE_FOCUSED;
	if (IS_SET(MODE_FOCUS))
		tleftmodes();
	if (IS_SET(MODE_FOCUS) && !hotfocus) /* (it knows) */
		ttywrite("\033[I", 3, 0);
	hotfocus = 0;
	xw.need = 1;
}

static void
kbleave(void *data, struct wl_keyboard *k, uint32_t serial,
		struct wl_surface *s)
{
	menuhide();
	menu.key = 0;
	wlrepeat(0);
	win.mode &= ~MODE_FOCUSED;
	if (IS_SET(MODE_FOCUS))
		tleftmodes();
	if (IS_SET(MODE_FOCUS))
		ttywrite("\033[O", 3, 0);
	xw.need = 1;
}

static void
kbkey(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t time,
		uint32_t key, uint32_t state)
{
	xkb_keycode_t code = key + 8;

	kbready();
	if (!xw.xstate)
		return;
	if (state != WL_KEYBOARD_KEY_STATE_PRESSED) {
		if (code == xw.repkey)
			wlrepeat(0);
		if (code == menu.key)
			menu.key = 0;
		else if (!menu.open)
			wlkeyup(code);
		return;
	}
	xw.serial = serial;
	xw.keycode = code;
	menu.key = 0;
	wlkey(code);
	if (menu.key)
		wlrepeat(0); /* (also of the one held before) */
	else if (xkb_keymap_key_repeats(xw.keymap, code))
		wlrepeat(code);
}

static void
kbmods(void *data, struct wl_keyboard *k, uint32_t serial, uint32_t depressed,
		uint32_t latched, uint32_t locked, uint32_t group)
{
	static const struct { const char *name; uint mask; } names[] = {
		{ XKB_MOD_NAME_SHIFT, ShiftMask }, { XKB_MOD_NAME_CAPS, LockMask },
		{ XKB_MOD_NAME_CTRL, ControlMask }, { XKB_MOD_NAME_ALT, Mod1Mask },
		{ XKB_MOD_NAME_NUM, Mod2Mask }, { "Mod3", Mod3Mask },
		{ XKB_MOD_NAME_LOGO, Mod4Mask }, { "Mod5", Mod5Mask },
	};
	int i;

	kbready();
	if (!xw.xstate)
		return;
	xkb_state_update_mask(xw.xstate, depressed, latched, locked, 0, 0, group);
	xw.mods = 0;
	for (i = 0; i < LEN(names); i++) {
		if (xkb_state_mod_name_is_active(xw.xstate, names[i].name,
				XKB_STATE_MODS_EFFECTIVE) > 0)
			xw.mods |= names[i].mask;
	}
	/* Ctrl pressed or let go over a link */
	if (wlhover())
		xw.need = 1;
}

static void
kbrepeat(void *data, struct wl_keyboard *k, int32_t rate, int32_t delay)
{
	xw.rate = rate;
	xw.delay = delay;
}

static const struct wl_keyboard_listener kblistener = {
	.keymap = kbkeymap,
	.enter = kbenter,
	.leave = kbleave,
	.key = kbkey,
	.modifiers = kbmods,
	.repeat_info = kbrepeat,
};

/* ---- the pointer ---- */

static void
ptrevent(int type, uint button, uint32_t time)
{
	XEvent e = { .type = type, .xbutton = { .x = xw.px, .y = xw.py,
		.state = xw.mods | xw.btnmask, .button = button, .time = time } };
	int edge = 0;

	if (type == MotionNotify && menumotion(&e))
		return;
	if (type == MotionNotify && !buttons && barhover(xw.px)) {
		ptrcursor();
		edge = 1;
	}
	if (type == ButtonPress) {
		bpress(&e);
		xw.btnmask |= buttonmask(button);
	} else if (type == ButtonRelease) {
		brelease(&e);
		xw.btnmask &= ~buttonmask(button);
	} else if (buttons || (xw.ptrmotion && IS_SET(MODE_MOUSE))) {
		/* as X sends motion: with a button held, or when asked for */
		bmotion(&e);
	} else if (!wlhover() && !edge) {
		return;
	}
	xw.need = 1;
}

/* The link under the pointer, with Ctrl held, is underlined and the
 * pointer is a hand over it. True when that changed. */
static int
wlhover(void)
{
	XEvent e = { .xbutton = { .x = xw.px, .y = xw.py } };
	int was = hover.on;

	if (!xw.inside || !xlinkhover(xlogicalcol(evcol(&e), evrow(&e)), evrow(&e), xw.mods & ControlMask))
		return 0;
	if (was != hover.on && xw.shapedev)
		ptrcursor();
	return 1;
}

static void
ptrcursor(void)
{
	struct wl_cursor *c;
	struct wl_cursor_image *img;
	int arrow = bar.hover || menu.open;
	const char *name = arrow ? "default" : "text";
	const char *old = arrow ? "left_ptr" : "xterm";
	uint32_t shape = 0;

	if (!xw.pointer)
		return;
	if (tb.at)
		shape = tbcursor(&name, &old);
	if (xw.shapedev) {
		wp_cursor_shape_device_v1_set_shape(xw.shapedev, xw.ptrserial,
				shape ? shape : arrow ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DEFAULT :
				hover.on ? WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_POINTER
				         : WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT);
		return;
	}
	if (!xw.cursortheme) {
		xw.cursortheme = wl_cursor_theme_load(NULL, 24, xw.shm);
		xw.cursorsurface = wl_compositor_create_surface(xw.compositor);
	}
	if (!xw.cursortheme)
		return;
	if (!(c = wl_cursor_theme_get_cursor(xw.cursortheme, name)) &&
	    !(c = wl_cursor_theme_get_cursor(xw.cursortheme, old)))
		return;
	img = c->images[0];
	wl_surface_attach(xw.cursorsurface, wl_cursor_image_get_buffer(img), 0, 0);
	wl_surface_damage(xw.cursorsurface, 0, 0, img->width, img->height);
	wl_surface_commit(xw.cursorsurface);
	wl_pointer_set_cursor(xw.pointer, xw.ptrserial, xw.cursorsurface,
			img->hotspot_x, img->hotspot_y);
}

static void
ptrenter(void *data, struct wl_pointer *p, uint32_t serial,
		struct wl_surface *s, wl_fixed_t x, wl_fixed_t y)
{
	xw.ptrserial = serial;
	if (s && (s == tb.bar || s == tb.edge)) {
		tbenter(s == tb.bar ? TB_BAR : TB_EDGE,
				wl_fixed_to_double(x), wl_fixed_to_double(y));
		ptrcursor();
		return;
	}
	tb.at = TB_WINDOW;
	xw.px = wl_fixed_to_double(x) * xw.scale / 120;
	xw.py = wl_fixed_to_double(y) * xw.scale / 120;
	xw.inside = 1;
	hover.on = 0;
	if (barhover(xw.px))
		xw.need = 1;
	ptrcursor();
}

static void
ptrleave(void *data, struct wl_pointer *p, uint32_t serial,
		struct wl_surface *s)
{
	if (tb.at) {
		tbleave();
		return;
	}
	if (hover.on) {
		xlinkhover(0, 0, 0);
		xw.need = 1;
	}
	if (barhover(-1))
		xw.need = 1;
	xw.inside = 0;
}

static void
ptrmotion(void *data, struct wl_pointer *p, uint32_t time, wl_fixed_t x,
		wl_fixed_t y)
{
	if (tb.at) {
		tbmotion(wl_fixed_to_double(x), wl_fixed_to_double(y));
		if (tb.at == TB_EDGE)
			ptrcursor();
		return;
	}
	xw.px = wl_fixed_to_double(x) * xw.scale / 120;
	xw.py = wl_fixed_to_double(y) * xw.scale / 120;
	ptrevent(MotionNotify, 0, time);
}

static void
ptrbutton(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time,
		uint32_t button, uint32_t state)
{
	uint b = button == BTN_LEFT ? Button1 : button == BTN_MIDDLE ? Button2
		: button == BTN_RIGHT ? Button3
		: button >= BTN_SIDE && button <= BTN_TASK ? 8 + button - BTN_SIDE : 0;

	if (tb.at) {
		menuhide();
		tbclick(serial, time, button, state == WL_POINTER_BUTTON_STATE_PRESSED);
		return;
	}
	if (!b)
		return;
	xw.serial = serial;
	ptrevent(state == WL_POINTER_BUTTON_STATE_PRESSED ? ButtonPress
			: ButtonRelease, b, time);
}

static void
ptraxis(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis,
		wl_fixed_t value)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		xw.axis += wl_fixed_to_double(value);
}

static void
ptraxissource(void *data, struct wl_pointer *p, uint32_t source)
{
}

static void
ptraxisstop(void *data, struct wl_pointer *p, uint32_t time, uint32_t axis)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		xw.smooth = 0;
}

static void
ptraxisdiscrete(void *data, struct wl_pointer *p, uint32_t axis, int32_t n)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		xw.axis120 += n * 120;
}

static void
ptraxis120(void *data, struct wl_pointer *p, uint32_t axis, int32_t v)
{
	if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
		xw.axis120 += v;
}

/*
 * Scrolling becomes the wheel buttons of X: a notch of a wheel one step,
 * a touchpad one step every 15 units.
 */
static void
ptrframe(void *data, struct wl_pointer *p)
{
	int steps;

	if (tb.at)
		xw.axis = xw.axis120 = 0;
	if (xw.axis120) {
		xw.wheel += xw.axis120;
		steps = xw.wheel / 120;
		xw.wheel -= steps * 120;
	} else {
		xw.smooth += xw.axis;
		steps = xw.smooth / 15;
		xw.smooth -= steps * 15;
	}
	xw.axis = 0;
	xw.axis120 = 0;
	for (; steps > 0; steps--) {
		ptrevent(ButtonPress, Button5, 0);
		ptrevent(ButtonRelease, Button5, 0);
	}
	for (; steps < 0; steps++) {
		ptrevent(ButtonPress, Button4, 0);
		ptrevent(ButtonRelease, Button4, 0);
	}
}

static const struct wl_pointer_listener ptrlistener = {
	.enter = ptrenter,
	.leave = ptrleave,
	.motion = ptrmotion,
	.button = ptrbutton,
	.axis = ptraxis,
	.frame = ptrframe,
	.axis_source = ptraxissource,
	.axis_stop = ptraxisstop,
	.axis_discrete = ptraxisdiscrete,
	.axis_value120 = ptraxis120,
};

static void
seatcaps(void *data, struct wl_seat *seat, uint32_t caps)
{
	/*
	 * The last keyboard or mouse is unplugged (or the machine sleeps):
	 * what was asked for is dead then, and is asked for again when there
	 * is one again.
	 */
	if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && xw.keyboard) {
		wlrepeat(0);
		xw.mods = 0;
		if (wl_keyboard_get_version(xw.keyboard) >= WL_KEYBOARD_RELEASE_SINCE_VERSION)
			wl_keyboard_release(xw.keyboard);
		else
			wl_keyboard_destroy(xw.keyboard);
		xw.keyboard = NULL;
	}
	if (!(caps & WL_SEAT_CAPABILITY_POINTER) && xw.pointer) {
		if (xw.shapedev)
			wp_cursor_shape_device_v1_destroy(xw.shapedev);
		xw.shapedev = NULL;
		if (wl_pointer_get_version(xw.pointer) >= WL_POINTER_RELEASE_SINCE_VERSION)
			wl_pointer_release(xw.pointer);
		else
			wl_pointer_destroy(xw.pointer);
		xw.pointer = NULL;
	}
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !xw.keyboard) {
		xw.keyboard = wl_seat_get_keyboard(seat);
		wl_keyboard_add_listener(xw.keyboard, &kblistener, NULL);
	}
	if ((caps & WL_SEAT_CAPABILITY_POINTER) && !xw.pointer) {
		xw.pointer = wl_seat_get_pointer(seat);
		wl_pointer_add_listener(xw.pointer, &ptrlistener, NULL);
		if (xw.shapemgr)
			xw.shapedev = wp_cursor_shape_manager_v1_get_pointer(
					xw.shapemgr, xw.pointer);
	}
}

static void
seatname(void *data, struct wl_seat *seat, const char *name)
{
}

static const struct wl_seat_listener seatlistener = {
	.capabilities = seatcaps,
	.name = seatname,
};

/* ---- the window ---- */

static void
wmping(void *data, struct xdg_wm_base *wm, uint32_t serial)
{
	xdg_wm_base_pong(wm, serial);
}

static const struct xdg_wm_base_listener wmlistener = { .ping = wmping };

static void
xsconfigure(void *data, struct xdg_surface *s, uint32_t serial)
{
	xdg_surface_ack_configure(s, serial);
	xw.configured = 1;
	wlsize(xw.pw, xw.ph, 0);
}

static const struct xdg_surface_listener xslistener = { .configure = xsconfigure };

static void
tlconfigure(void *data, struct xdg_toplevel *t, int32_t w, int32_t h,
		struct wl_array *states)
{
	uint32_t *s;

	xw.pw = w;
	xw.ph = h;
	xw.covers = tb.full = tb.max = xw.resizing = 0;
	wl_array_for_each(s, states) {
		tb.full |= *s == XDG_TOPLEVEL_STATE_FULLSCREEN;
		tb.max |= *s == XDG_TOPLEVEL_STATE_MAXIMIZED;
		xw.resizing |= *s == XDG_TOPLEVEL_STATE_RESIZING;
		if (*s == XDG_TOPLEVEL_STATE_FULLSCREEN || *s == XDG_TOPLEVEL_STATE_MAXIMIZED)
			xw.covers = 1;
	}
	xw.need = MAX(xw.need, 1);
}

static void
tlclose(void *data, struct xdg_toplevel *t)
{
	if (xw.ttyup)
		ttyhangup();
	if (server_active)
		server_term_exit(0);
	gr_deinit();
	exit(0);
}

static void
tlbounds(void *data, struct xdg_toplevel *t, int32_t w, int32_t h)
{
}

static void
tlcaps(void *data, struct xdg_toplevel *t, struct wl_array *caps)
{
	uint32_t *c;

	tb.caps = 1 << TB_CLOSE;
	wl_array_for_each(c, caps) {
		tb.caps |= *c == XDG_TOPLEVEL_WM_CAPABILITIES_MAXIMIZE ? 1 << TB_MAX :
		           *c == XDG_TOPLEVEL_WM_CAPABILITIES_MINIMIZE ? 1 << TB_MIN : 0;
	}
}

static const struct xdg_toplevel_listener tllistener = {
	.configure = tlconfigure,
	.close = tlclose,
	.configure_bounds = tlbounds,
	.wm_capabilities = tlcaps,
};

/* The lengths the settings have, in pixels of the scaled window. */
static void
wllengths(void)
{
	borderpx = MAX(borderpx0 ? 1 : 0, (borderpx0 * xw.scale + 60) / 120);
	padx = (padx0 * xw.scale + 60) / 120;
	pady = (pady0 * xw.scale + 60) / 120;
	cursorthickness = MAX(1, ((int)cursorthick0 * xw.scale + 60) / 120);
}

/* The compositor shows us at another scale: the same window, other pixels. */
static void
fracscale(void *data, struct wp_fractional_scale_v1 *f, uint32_t scale)
{
	if (scale == (uint32_t)xw.scale || scale < 30)
		return;
	xw.scale = scale;
	wllengths();
	xunloadfonts();
	xloadfonts(usedfont, usedfontsize);
	wlsize(0, 0, 1);
	if (xw.ttyup)
		redraw();
}

static const struct wp_fractional_scale_v1_listener fraclistener = {
	.preferred_scale = fracscale,
};

static void
regglobal(void *data, struct wl_registry *r, uint32_t name, const char *iface,
		uint32_t ver)
{
	if (!strcmp(iface, wl_compositor_interface.name))
		xw.compositor = wl_registry_bind(r, name, &wl_compositor_interface, MIN(ver, 4));
	else if (!strcmp(iface, wl_subcompositor_interface.name))
		xw.subcompositor = wl_registry_bind(r, name, &wl_subcompositor_interface, 1);
	else if (!strcmp(iface, wl_shm_interface.name))
		xw.shm = wl_registry_bind(r, name, &wl_shm_interface, 1);
	else if (!strcmp(iface, xdg_wm_base_interface.name) && !xw.wmbase)
		xw.wmbase = wl_registry_bind(r, name, &xdg_wm_base_interface, MIN(ver, 5));
	else if (!strcmp(iface, zwp_linux_dmabuf_v1_interface.name) && ver >= 4)
		xw.dmabuf = wl_registry_bind(r, name, &zwp_linux_dmabuf_v1_interface, 4);
	else if (!strcmp(iface, wl_seat_interface.name) && !xw.seat)
		xw.seat = wl_registry_bind(r, name, &wl_seat_interface, MIN(ver, 8));
	else if (!strcmp(iface, zxdg_decoration_manager_v1_interface.name))
		xw.decomgr = wl_registry_bind(r, name, &zxdg_decoration_manager_v1_interface, 1);
	else if (!strcmp(iface, ext_background_effect_manager_v1_interface.name)) {
		xw.blurmgr = wl_registry_bind(r, name, &ext_background_effect_manager_v1_interface, 1);
		ext_background_effect_manager_v1_add_listener(xw.blurmgr,
		                                              &blurlistener, NULL);
	}
	else if (!strcmp(iface, wp_viewporter_interface.name))
		xw.viewporter = wl_registry_bind(r, name, &wp_viewporter_interface, 1);
	else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
		xw.fracmgr = wl_registry_bind(r, name, &wp_fractional_scale_manager_v1_interface, 1);
	else if (!strcmp(iface, wl_data_device_manager_interface.name))
		xw.ddm = wl_registry_bind(r, name, &wl_data_device_manager_interface, MIN(ver, 3));
	else if (!strcmp(iface, zwp_primary_selection_device_manager_v1_interface.name))
		xw.psm = wl_registry_bind(r, name, &zwp_primary_selection_device_manager_v1_interface, 1);
	else if (!strcmp(iface, wp_cursor_shape_manager_v1_interface.name))
		xw.shapemgr = wl_registry_bind(r, name, &wp_cursor_shape_manager_v1_interface, 1);
	else if (!strcmp(iface, zwp_text_input_manager_v3_interface.name))
		xw.timgr = wl_registry_bind(r, name, &zwp_text_input_manager_v3_interface, 1);
}

static void
regremove(void *data, struct wl_registry *r, uint32_t name)
{
}

static const struct wl_registry_listener reglistener = {
	.global = regglobal,
	.global_remove = regremove,
};

/* The user's files changed: what they set now shows. */
static void
wluserfiles(void)
{
	int what = userfileschanged();

	if (!what)
		return;
	menuhide();
	what = reloaduserfiles(what);
	if (what & 2) {
		wopacity();
		wllengths();
		xresetcursor();
		if (!blinktimeout) /* text it had just hidden is seen again */
			win.mode &= ~MODE_BLINK;
		wlsize(0, 0, 1);
	}
	if (what & 1)
		xloadcols();
	redraw();
	xw.need = 1;
}

/* No Wayland here: where there is X11, underterm-x11 next to this file goes on
 * in this program's place, with the same arguments. */
static void
wx11(void)
{
	char path[PATH_MAX];
	struct stat own, other;
	ssize_t n;

	if (server_active)
		return;
	n = readlink("/proc/self/exe", path, sizeof(path) - sizeof("-x11"));
	if (!getenv("DISPLAY") || n < 1 || n >= (ssize_t)(sizeof(path) - sizeof("-x11")))
		return;
	path[n] = '\0';
	n = strrchr(path, '/') + 1 - path;
	snprintf(path + n, sizeof(path) - n, "underterm-x11");
	/* (a link of that name to this very file would go round for ever) */
	if (stat("/proc/self/exe", &own) || stat(path, &other) ||
	    (own.st_dev == other.st_dev && own.st_ino == other.st_ino))
		return;
	execv(path, hotargv);
}

void
xinit(int cols, int rows)
{
	xw.scale = 120;
	/* UNDERTERM_DIRECT=0: always by copy (see wdirect) */
	xw.direct = getenv("UNDERTERM_DIRECT") && !strcmp(getenv("UNDERTERM_DIRECT"), "0") ? 0 : -1;
	borderpx0 = borderpx;
	wllengths();
	xw.cols = cols;
	xw.rows = rows;

	if (hoton)
		hotconnect();
	else if (!(xw.dpy = wl_display_connect(NULL))) {
		wx11();
		die("no Wayland display (under X11 the program is underterm-x11)\n");
	}
	if (hoton) {
		hotload();
		wllengths(); /* (its scale may be another) */
	}
	xw.registry = wl_display_get_registry(xw.dpy);
	wl_registry_add_listener(xw.registry, &reglistener, NULL);
	wl_display_roundtrip(xw.dpy);
	if (!xw.compositor || !xw.shm || !xw.wmbase)
		die("the compositor lacks wl_compositor, wl_shm or xdg_wm_base\n");
	if (wl_compositor_get_version(xw.compositor) < 4)
		die("the compositor is too old (wl_compositor 4 is needed)\n");
	xdg_wm_base_add_listener(xw.wmbase, &wmlistener, NULL);

	/* font */
	usedfont = (opt_font == NULL)? font : opt_font;
	xloadfonts(usedfont, 0);
	if (hoton && hotwin.fontsize != hotwin.fontdefault) {
		xunloadfonts();
		xloadfonts(usedfont, hotwin.fontsize);
	}

	/* colors */
	loadusercolors();
	xloadcols();
	if (hoton)
		hotcolors();
	watchuserfiles();

	if (!hoton) {
		win.w = 2 * MAX(borderpx, padx) + cols * win.cw;
		win.h = 2 * MAX(borderpx, pady) + rows * win.ch;
	}

	/* the keyboard */
	xw.xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	xw.ktype = 1;
	xw.repfd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
	xw.rate = 25;
	xw.delay = 400;
	if (xw.seat) {
		wl_seat_add_listener(xw.seat, &seatlistener, NULL);
		if (xw.ddm) {
			xw.dd = wl_data_device_manager_get_data_device(xw.ddm, xw.seat);
			wl_data_device_add_listener(xw.dd, &ddlistener, NULL);
		}
		if (xw.psm) {
			xw.psd = zwp_primary_selection_device_manager_v1_get_device(
					xw.psm, xw.seat);
			zwp_primary_selection_device_v1_add_listener(xw.psd,
					&psdlistener, NULL);
		}
		if (xw.timgr) {
			xw.ti = zwp_text_input_manager_v3_get_text_input(xw.timgr, xw.seat);
			zwp_text_input_v3_add_listener(xw.ti, &tilistener, NULL);
		}
	}

	/* the window */
	if (!hoton) {
		xw.surface = wl_compositor_create_surface(xw.compositor);
		xw.xsurface = xdg_wm_base_get_xdg_surface(xw.wmbase, xw.surface);
		xw.toplevel = xdg_surface_get_toplevel(xw.xsurface);
	} else {
		if (xw.clipsrc)
			wl_data_source_add_listener(xw.clipsrc, &srclistener, NULL);
		if (xw.prisrc)
			zwp_primary_selection_source_v1_add_listener(xw.prisrc,
					&prisrclistener, NULL);
	}
	wopacity();
	xdg_surface_add_listener(xw.xsurface, &xslistener, NULL);
	xdg_toplevel_add_listener(xw.toplevel, &tllistener, NULL);
	if (!hoton)
		xdg_toplevel_set_app_id(xw.toplevel, opt_class ? opt_class
				: opt_name ? opt_name : "underterm");
	if (!hoton && xw.decomgr) {
		xw.deco = zxdg_decoration_manager_v1_get_toplevel_decoration(
				xw.decomgr, xw.toplevel);
		zxdg_toplevel_decoration_v1_set_mode(xw.deco,
			ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
	} else if (!hoton && xw.subcompositor && xw.viewporter) {
		tb.can = 1;
	}
	if (tb.can)
		xdg_toplevel_set_min_size(xw.toplevel, 4 * TBBTN, 3 * TBH);
	if (xw.fracmgr && xw.viewporter) {
		xw.fracscale = wp_fractional_scale_manager_v1_get_fractional_scale(
				xw.fracmgr, xw.surface);
		wp_fractional_scale_v1_add_listener(xw.fracscale, &fraclistener, NULL);
		xw.viewport = wp_viewporter_get_viewport(xw.viewporter, xw.surface);
	}

	if (hoton) {
		/* the keyboard, and then whether it is ours */
		wl_display_roundtrip(xw.dpy);
		wl_display_roundtrip(xw.dpy);
	} else {
		win.mode = MODE_NUMLOCK | MODE_VISIBLE;
		resettitle();
		wl_surface_commit(xw.surface);
	}
	while (!xw.configured) {
		if (wl_display_dispatch(xw.dpy) < 0)
			die("the connection to the compositor was lost\n");
	}

	// Initialize the graphics (image display) module.
	gr_init(xw.dpy, xw.vis, xw.cmap);
	if (hoton)
		gr_load();
	if (!server_active)
		hotlisten();
}

void
run(void)
{
	fd_set rfd, wset;
	int wfd = wl_display_get_fd(xw.dpy), ttyfd, xev, maxfd, n, trim,
	    infd, ttyin;
	int quiet = 0;  /* steps of rest() made since the last drawing */
	int packing = 0;  /* restpack() has more to do */
	size_t got;
	struct timespec seltv, *tv, now, after, lastblink, rested = {0};
	double timeout;
	uint64_t expired;

	ttyfd = hoton ? ttyresume() : ttynew(opt_line, shell, opt_io, opt_cmd);
	xw.ttyup = 1;
	hotscreen = hoton;
	cresize(win.w, win.h);
	hotscreen = 0;
	if (hoton) {
		hotreaddone();
		if (hotfocus && IS_SET(MODE_FOCUS) && !IS_SET(MODE_FOCUSED))
			ttywrite("\033[O", 3, 0);
		hotfocus = 0;
	}
	/* the window is on the screen once it has a first picture: drawn now,
	 * not when the program in it first writes (a quiet one left it unseen) */
	xw.need = 1;
	maxfd = MAX(MAX(MAX(wfd, ttyfd), xw.repfd), userwatch);

	for (timeout = -1, lastblink = (struct timespec){0};;) {
		if (hotasked)
			hotgo();
		/* what is already read is handled before sleeping */
		while (wl_display_prepare_read(xw.dpy) != 0)
			wl_display_dispatch_pending(xw.dpy);
		if (wl_display_flush(xw.dpy) < 0 && errno != EAGAIN)
			die("the connection to the compositor was lost\n");

		/* the tty, or what is read from it by another thread */
		infd = ttywaitfd(&ttyin);
		if (server_active && server_child_gone())
			ttyin = 1;
		maxfd = MAX(maxfd, infd);

		FD_ZERO(&rfd);
		FD_SET(infd, &rfd);
		FD_SET(wfd, &rfd);
		FD_SET(xw.repfd, &rfd);
		if (userwatch >= 0)
			FD_SET(userwatch, &rfd);
		FD_ZERO(&wset);
		if (ttywaiting())
			FD_SET(ttyfd, &wset);

		if (xw.need)
			timeout = 0;

		/* Decrease the timeout if there are active animations. */
		if (graphics_next_redraw_delay != INT_MAX &&
		    IS_SET(MODE_VISIBLE))
			timeout = timeout < 0 ? graphics_next_redraw_delay
					      : MIN(timeout,
						    graphics_next_redraw_delay);

		if (held.on)
			clock_gettime(CLOCK_MONOTONIC, &now);
		if (heldtick(&now, &timeout)) {
			xw.need = 2;
			timeout = 0;
		}

		/* nothing to wait for: spare buffers go after a while, and
		 * then the picture of the window, and with each what else is
		 * not needed (rest) */
		trim = timeout >= 0 ? 0 : packing || tfindcold() ? 3 :
		       quiet < 1 || wlspare(1, 0) ? 1 :
		       quiet < 2 || wlspare(2, 0) || wlrest(0) || wlgive(0) ? 2 : 0;
		if (trim)
			timeout = trim == 3 ? 0 : trim == 1 ? QUIETMS : RESTMS;

		seltv.tv_sec = timeout / 1E3;
		seltv.tv_nsec = 1E6 * (timeout - 1E3 * seltv.tv_sec);
		tv = timeout >= 0 ? &seltv : NULL;
		if (ttyin) {
			seltv = (struct timespec){0};
			tv = &seltv;
		}

		if ((n = (server_active ?
		    server_pselect(maxfd+1, &rfd, &wset, tv) :
		    pselect(maxfd+1, &rfd, &wset, NULL, tv, NULL))) < 0) {
			wl_display_cancel_read(xw.dpy);
			if (errno == EINTR)
				continue;
			die("select failed: %s\n", strerror(errno));
		}
		clock_gettime(CLOCK_MONOTONIC, &now);
		if (FD_ISSET(infd, &rfd))
			ttyin = 1;
		if (server_active && server_child_gone())
			ttyin = 1;
		if (trim) {
			timeout = -1;
			if (n == 0 && !ttyin) {
				wl_display_cancel_read(xw.dpy);
				if (trim == 3) {
					packing = restpack();
					continue;
				}
				packing = 1;
				wlspare(trim, 1);
				if (trim == 2 && !wlrest(1))
					wlgive(1);
				rest(trim);
				fontssave();
				kbcompose();
				quiet = MAX(quiet, trim);
				rested = now;
				continue;
			}
		}

		if (FD_ISSET(wfd, &rfd)) {
			if (wl_display_read_events(xw.dpy) < 0)
				die("the connection to the compositor was lost\n");
		} else {
			wl_display_cancel_read(xw.dpy);
		}
		if (wl_display_dispatch_pending(xw.dpy) < 0)
			die("the connection to the compositor was lost\n");
		if (FD_ISSET(xw.repfd, &rfd) &&
		    read(xw.repfd, &expired, sizeof(expired)) > 0 &&
		    xw.repkey && !xw.repcb)
			repeatask();

		if (FD_ISSET(ttyfd, &wset))
			ttyflush();
		got = 0;
		if (ttyin)
			got = ttyread();
		if (userwatch >= 0 && FD_ISSET(userwatch, &rfd)) {
			wluserfiles();
			maxfd = MAX(maxfd, userwatch);
		}
		if (wall.change) {
			wall.change = 0;
			wopacity();
			wlsize(0, 0, 1); /* buffers of the other kind */
			redraw();
			xw.need = 1;
		}

		xev = xw.need;
		xw.need = 0;

		/*
		 * Most of what the compositor says changes nothing to draw (a
		 * frame was shown, a buffer is free again): drawing on each
		 * of those would bring the next one, for ever.
		 */
		if (n > 0 && !xev && !upd.drawing && !ttyin)
			continue;

		/*
		 * To reduce flicker and tearing, when new content or event
		 * triggers drawing, we first wait a bit to ensure we got
		 * everything, and if nothing new arrives - we draw: see
		 * settle. Output without a pause is drawn every maxlatency
		 * ms. Something else that woke us up does not end the wait.
		 */
		if (ttyin || xev || (n > 0 && upd.drawing)) {
			clock_gettime(CLOCK_MONOTONIC, &after);
			timeout = settle(TIMEMS(now), TIMEMS(after), got,
					got ? tsyncstate() : 0, xev,
					TIMEDIFF(now, xw.keyat) < 50);
			if (timeout > 0)
				continue;  /* we have time, try to find idle */
		}

		/* an update the application has not finished is not drawn */
		if (tsyncwait(&now, &timeout))
			continue;

		/* idle detected or maxlatency exhausted -> draw */
		timeout = -1;
		tbtell();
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
		carettick(&timeout);
		tbshow();
		settled();
		quiet = packing = 0;
		if (TIMEDIFF(now, rested) > 30000) {
			rest(0);
			rested = now;
		}
	}
}

static void
wldestroy(void)
{
	int i;

	for (i = 0; i < (int)LEN(xw.bufs); i++) {
		WBuf *b = &xw.bufs[i];

		if (b->dmareq) {
			zwp_linux_buffer_params_v1_destroy(b->dmareq);
			b->dmareq = NULL;
		}
		wbuffree(b);
	}
	for (i = 0; i < (int)LEN(xw.mem); i++)
		wmemfree(&xw.mem[i]);
	for (i = 0; i < (int)LEN(xw.lbufs); i++) {
		LBuf *l = &xw.lbufs[i];

		if (l->req)
			zwp_linux_buffer_params_v1_destroy(l->req);
		if (l->buf)
			wl_buffer_destroy(l->buf);
		memset(l, 0, sizeof(*l));
	}
	xw.lay = NULL;
	if (xw.dmafb)
		zwp_linux_dmabuf_feedback_v1_destroy(xw.dmafb);
	xw.dmafb = NULL;

	if (xw.layport)
		wp_viewport_destroy(xw.layport);
	if (xw.laysub)
		wl_subsurface_destroy(xw.laysub);
	if (xw.laysurface)
		wl_surface_destroy(xw.laysurface);
	if (xw.topport)
		wp_viewport_destroy(xw.topport);
	if (xw.topsub)
		wl_subsurface_destroy(xw.topsub);
	if (xw.topsurface)
		wl_surface_destroy(xw.topsurface);
	if (wall.port)
		wp_viewport_destroy(wall.port);
	if (wall.sub)
		wl_subsurface_destroy(wall.sub);
	if (wall.s)
		wl_surface_destroy(wall.s);
	if (wall.buf)
		wl_buffer_destroy(wall.buf);
	if (xw.dot)
		wl_buffer_destroy(xw.dot);
	if (xw.gave)
		wl_buffer_destroy(xw.gave);
	xw.layport = xw.topport = wall.port = NULL;
	xw.laysub = xw.topsub = wall.sub = NULL;
	xw.laysurface = xw.topsurface = wall.s = NULL;
	wall.buf = xw.dot = xw.gave = NULL;
	tbfree();

	if (xw.deco)
		zxdg_toplevel_decoration_v1_destroy(xw.deco);
	if (xw.toplevel)
		xdg_toplevel_destroy(xw.toplevel);
	if (xw.xsurface)
		xdg_surface_destroy(xw.xsurface);
	if (xw.fracscale)
		wp_fractional_scale_v1_destroy(xw.fracscale);
	if (xw.viewport)
		wp_viewport_destroy(xw.viewport);
	if (xw.blur)
		ext_background_effect_surface_v1_destroy(xw.blur);
	if (xw.surface)
		wl_surface_destroy(xw.surface);
	if (xw.framecb)
		wl_callback_destroy(xw.framecb);
	xw.deco = NULL;
	xw.toplevel = NULL;
	xw.xsurface = NULL;
	xw.fracscale = NULL;
	xw.viewport = NULL;
	xw.blur = NULL;
	xw.surface = NULL;
	xw.framecb = NULL;

	if (xw.shapedev)
		wp_cursor_shape_device_v1_destroy(xw.shapedev);
	if (xw.keyboard) {
		if (wl_keyboard_get_version(xw.keyboard) >=
		    WL_KEYBOARD_RELEASE_SINCE_VERSION)
			wl_keyboard_release(xw.keyboard);
		else
			wl_keyboard_destroy(xw.keyboard);
	}
	if (xw.pointer) {
		if (wl_pointer_get_version(xw.pointer) >=
		    WL_POINTER_RELEASE_SINCE_VERSION)
			wl_pointer_release(xw.pointer);
		else
			wl_pointer_destroy(xw.pointer);
	}
	if (xw.cursorsurface)
		wl_surface_destroy(xw.cursorsurface);
	if (xw.seloffer)
		wl_data_offer_destroy(xw.seloffer);
	if (xw.dndoffer)
		wl_data_offer_destroy(xw.dndoffer);
	if (xw.clipsrc)
		wl_data_source_destroy(xw.clipsrc);
	if (xw.dd) {
		if (wl_proxy_get_version((struct wl_proxy *)xw.dd) >=
		    WL_DATA_DEVICE_RELEASE_SINCE_VERSION)
			wl_data_device_release(xw.dd);
		else
			wl_data_device_destroy(xw.dd);
	}
	if (xw.prioffer)
		zwp_primary_selection_offer_v1_destroy(xw.prioffer);
	if (xw.prisrc)
		zwp_primary_selection_source_v1_destroy(xw.prisrc);
	if (xw.psd)
		zwp_primary_selection_device_v1_destroy(xw.psd);
	if (xw.ti)
		zwp_text_input_v3_destroy(xw.ti);
	if (xw.repcb)
		wl_callback_destroy(xw.repcb);
	xw.shapedev = NULL;
	xw.keyboard = NULL;
	xw.pointer = NULL;
	xw.cursorsurface = NULL;
	xw.seloffer = xw.dndoffer = NULL;
	xw.clipsrc = NULL;
	xw.dd = NULL;
	xw.prioffer = NULL;
	xw.prisrc = NULL;
	xw.psd = NULL;
	xw.ti = NULL;
	xw.repcb = NULL;

	if (xw.seat) {
		if (wl_proxy_get_version((struct wl_proxy *)xw.seat) >=
		    WL_SEAT_RELEASE_SINCE_VERSION)
			wl_seat_release(xw.seat);
		else
			wl_seat_destroy(xw.seat);
	}
	if (xw.shapemgr)
		wp_cursor_shape_manager_v1_destroy(xw.shapemgr);
	if (xw.psm)
		zwp_primary_selection_device_manager_v1_destroy(xw.psm);
	if (xw.ddm)
		wl_data_device_manager_destroy(xw.ddm);
	if (xw.timgr)
		zwp_text_input_manager_v3_destroy(xw.timgr);
	if (xw.viewporter)
		wp_viewporter_destroy(xw.viewporter);
	if (xw.fracmgr)
		wp_fractional_scale_manager_v1_destroy(xw.fracmgr);
	if (xw.blurmgr)
		ext_background_effect_manager_v1_destroy(xw.blurmgr);
	if (xw.decomgr)
		zxdg_decoration_manager_v1_destroy(xw.decomgr);
	if (xw.dmabuf)
		zwp_linux_dmabuf_v1_destroy(xw.dmabuf);
	if (xw.wmbase)
		xdg_wm_base_destroy(xw.wmbase);
	if (xw.shm)
		wl_shm_destroy(xw.shm);
	if (xw.subcompositor)
		wl_subcompositor_destroy(xw.subcompositor);
	if (xw.compositor)
		wl_compositor_destroy(xw.compositor);
	if (xw.registry)
		wl_registry_destroy(xw.registry);
	xw.seat = NULL;
	xw.shapemgr = NULL;
	xw.psm = NULL;
	xw.ddm = NULL;
	xw.timgr = NULL;
	xw.viewporter = NULL;
	xw.fracmgr = NULL;
	xw.blurmgr = NULL;
	xw.decomgr = NULL;
	xw.dmabuf = NULL;
	xw.wmbase = NULL;
	xw.shm = NULL;
	xw.subcompositor = NULL;
	xw.compositor = NULL;
	xw.registry = NULL;
}

void
term_server_cleanup(void)
{
	menuhide();
	if (kbnew.map) {
		munmap(kbnew.map, kbnew.size);
		kbnew.map = NULL;
		kbnew.size = 0;
	}
	if (xw.cursortheme) {
		wl_cursor_theme_destroy(xw.cursortheme);
		xw.cursortheme = NULL;
	}
	if (xw.cstate) {
		xkb_compose_state_unref(xw.cstate);
		xw.cstate = NULL;
	}
	if (xw.ctable) {
		xkb_compose_table_unref(xw.ctable);
		xw.ctable = NULL;
	}
	if (xw.xstate) {
		xkb_state_unref(xw.xstate);
		xw.xstate = NULL;
	}
	if (xw.keymap) {
		xkb_keymap_unref(xw.keymap);
		xw.keymap = NULL;
	}
	if (xw.xkb) {
		xkb_context_unref(xw.xkb);
		xw.xkb = NULL;
	}
	xunloadfront();
	settingsforget();
	if (xw.dpy)
		wldestroy();
	gr_deinit();
	if (xw.dpy) {
		wl_display_disconnect(xw.dpy);
		xw.dpy = NULL;
	}
	if (xw.repfd > 2)
		close(xw.repfd);
	xw.repfd = 0;
	free(xw.specbuf);
	xw.specbuf = NULL;
	free(xw.dmg);
	xw.dmg = NULL;
	free(xw.same);
	xw.same = NULL;
	free(xw.unseen);
	xw.unseen = NULL;
	free(xw.preedit);
	xw.preedit = NULL;
	free(xw.nextpreedit);
	xw.nextpreedit = NULL;
	free(xw.nextcommit);
	xw.nextcommit = NULL;
	free(wall.asked);
	wall.asked = NULL;
	free(wall.shown);
	wall.shown = NULL;
	free(xsel.clipboard);
	xsel.clipboard = NULL;
	free(xsel.primary);
	xsel.primary = NULL;
	term_server_shutdown();
}

int
underterm_term_main(int argc, char *argv[])
{
	hotargv = argv;
	argv0 = argv[0];
	if (!server_active) {
		if (argc == 2 && !strcmp(argv[1], "--update"))
			return hotupdate();
		if (argc == 2 && !strcmp(argv[1], "--upgrade"))
			return upgrade();
		hotstart();
	}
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
		opt_title = (opt_line || !opt_cmd) ? "underterm" : opt_cmd[0];

	setlocale(LC_CTYPE, "");
	loaduserconfig();
	xsetcursor(0);
	if (usershell) {
		if (server_active)
			term_shell = usershell;
		else
			setenv("SHELL", usershell, 1);
	}
	if (opt_geom)
		sscanf(opt_geom, "%ux%u", &cols, &rows);
	cols = MAX(cols, 1);
	rows = MAX(rows, 1);
	if (!hoton || !tload())
		tnew(cols, rows);
	xinit(cols, rows);
	xsetenv();
	selinit();
	run();

	return 0;
}

int
main(int argc, char *argv[])
{
	/* the name in process lists: short, so it is not cut off */
	prctl(PR_SET_NAME, "undtrm");
	if (argc == 2 && !strcmp(argv[1], "--server"))
		return server_main(NULL);
	if (argc == 2 && !strncmp(argv[1], "--server=", 9))
		return server_main(argv[1] + 9);
	return underterm_term_main(argc, argv);
}
