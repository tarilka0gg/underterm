/*
 * What Xft and Xlib did for the code below: fonts opened with FreeType
 * from a fontconfig pattern, glyphs and rectangles put on the picture of
 * the window (xw.buf) with pixman.
 */
/*
 * A settings file of the user: the one $`env` names, or
 * ~/.config/underterm/`name`, or where st-fast had it, ~/.config/st/`name`.
 * False when there is none.
 */
static int
userfile(const char *env, const char *name, char *path, size_t size)
{
	const char *set = getenv(env), *home = getenv("HOME");

	if (set && *set) {
		snprintf(path, size, "%s", set);
		return 1;
	}
	if (!home)
		return 0;
	snprintf(path, size, "%s/.config/underterm/%s", home, name);
	if (access(path, R_OK) == 0)
		return 1;
	snprintf(path, size, "%s/.config/st/%s", home, name);
	return access(path, R_OK) == 0;
}

/*
 * Colours from a file, over those of config.h: $UNDERTERM_COLORS, or
 * ~/.config/underterm/colors. Lines as in a Ghostty theme: "palette = N=#rrggbb",
 * "background = #rrggbb", "foreground", "cursor-color", "cursor-text".
 */
static char *usercol[260];
static char colorfile[PATH_MAX]; /* where they were read from, links followed */

/* Room left around the text, in pixels: ours (padx0, pady0 as set, at scale 1). */
static int padx, pady, padx0, pady0;

/*
 * Settings of this machine, over those of config.h: $UNDERTERM_CONFIG, or
 * ~/.config/underterm/config. "key = value" lines: font (a fontconfig pattern),
 * padding-x, padding-y, bold-is-bright (true/false), braille-dot (0.1-1).
 */
static void
loaduserconfig(void)
{
	char path[PATH_MAX], line[512], key[32], val[400];
	FILE *f;

	if (!userfile("UNDERTERM_CONFIG", "config", path, sizeof(path)))
		return;
	if (!(f = fopen(path, "r")))
		return;
	while (fgets(line, sizeof(line), f)) {
		if (line[0] == '#' ||
		    sscanf(line, " %31[a-z-] = %399[^\n]", key, val) != 2)
			continue;
		if (!strcmp(key, "font"))
			font = xstrdup(val);
		else if (!strcmp(key, "padding-x"))
			padx0 = MAX(0, atoi(val));
		else if (!strcmp(key, "padding-y"))
			pady0 = MAX(0, atoi(val));
		else if (!strcmp(key, "bold-is-bright"))
			boldbright = !strcmp(val, "true") || atoi(val);
		else if (!strcmp(key, "faint-blend"))
			faintblend = !strcmp(val, "true") || atoi(val);
		else if (!strcmp(key, "braille-dot"))
			brailledot = MIN(1.0, MAX(0.1, atof(val)));
	}
	fclose(f);
}

static void
loadusercolors(void)
{
	char path[PATH_MAX], line[256], key[32], val[64];
	FILE *f;
	int n;

	if (!userfile("UNDERTERM_COLORS", "colors", path, sizeof(path)))
		return;
	if (!realpath(path, colorfile))
		colorfile[0] = '\0';
	if (!(f = fopen(path, "r")))
		return;
	while (fgets(line, sizeof(line), f)) {
		if (sscanf(line, " palette = %d = %63s", &n, val) == 2) {
			;
		} else if (sscanf(line, " %31[a-z-] = %63s", key, val) == 2) {
			n = !strcmp(key, "background") ? (int)defaultbg
			  : !strcmp(key, "foreground") ? (int)defaultfg
			  : !strcmp(key, "cursor-color") ? (int)defaultcs
			  : !strcmp(key, "cursor-text") ? (int)defaultrcs : -1;
		} else {
			continue;
		}
		if (n < 0 || n >= (int)LEN(usercol) || val[0] != '#')
			continue;
		free(usercol[n]);
		usercol[n] = xstrdup(val);
	}
	fclose(f);
}

static void wsync(int, int);

/*
 * A background under a picture is not painted and then painted over: it is
 * put off (wdeferrect), and the picture drawn there at its own size takes
 * it as the colour to blend with (grwl_pending). What no picture took is
 * painted when anything else is about to draw in those rows (wsync), or
 * when the pictures are done (wmaterial). One span to a pixel row.
 */
static int *pendx1, *pendx2;
static uint32_t *pendc;
static int pendany, pendkeep;

static void
wmaterial(int y0, int y1)
{
	uint32_t *bits, *p, c;
	int y, x, n = 0;

	if (!pendany)
		return;
	y0 = MAX(y0, 0);
	y1 = MIN(y1, win.h);
	bits = pixman_image_get_data(xw.buf);
	for (y = y0; y < y1; y++) {
		if (pendx2[y] <= pendx1[y])
			continue;
		p = bits + (size_t)y * win.w;
		c = pendc[y];
		for (x = pendx1[y]; x < pendx2[y]; x++)
			p[x] = c;
		pendx2[y] = 0;
	}
	for (y = 0; y < win.h && !n; y++)
		n = pendx2[y] > pendx1[y];
	pendany = n;
}

/* The span put off in pixel row y, which the caller now paints all of. */
int
grwl_pending(int y, int *x1, int *x2, uint32_t *c)
{
	if (!pendany || y < 0 || y >= win.h || pendx2[y] <= pendx1[y])
		return 0;
	*x1 = pendx1[y];
	*x2 = pendx2[y];
	*c = pendc[y];
	pendx2[y] = 0;
	return 1;
}

static FT_Library ftlib;
static pixman_box32_t clipbox;
static int clipped;

/* Pixel rows y0 to y1 of the window have changed. */
static void
wdamage(int y0, int y1)
{
	y0 = MAX(y0, 0);
	y1 = MIN(y1, win.h);
	if (y0 >= y1 || !xw.dmg)
		return;
	memset(xw.dmg + y0, 1, y1 - y0);
	xw.dmgany = 1;
}

static int
XftColorAllocValue(Display *d, Visual *v, Colormap cm, const XRenderColor *c,
		XftColor *out)
{
	out->color = *c;
	out->pixel = 0xff000000UL | (c->red >> 8) << 16 | (c->green >> 8) << 8
		| c->blue >> 8;
	return 1;
}

/* "#rgb", "#rrggbb", "#rrrrggggbbbb", "rgb:r/g/b" and a few names. */
static int
XftColorAllocName(Display *d, Visual *v, Colormap cm, const char *name,
		XftColor *out)
{
	static const struct { const char *name; unsigned int rgb; } named[] = {
		{ "black", 0x000000 }, { "white", 0xffffff }, { "red", 0xff0000 },
		{ "green", 0x00ff00 }, { "blue", 0x0000ff }, { "yellow", 0xffff00 },
		{ "cyan", 0x00ffff }, { "magenta", 0xff00ff }, { "gray", 0xbebebe },
		{ "grey", 0xbebebe },
	};
	XRenderColor c = { .alpha = 0xffff };
	unsigned int rgb[3], i, n, len;
	const char *p;
	char *e;

	if (!name)
		return 0;
	if (name[0] == '#') {
		len = strlen(name + 1);
		if (len != 3 && len != 6 && len != 12)
			return 0;
		n = len / 3;
		for (i = 0, p = name + 1; i < 3; i++, p += n) {
			char part[5] = { 0 };
			memcpy(part, p, n);
			rgb[i] = strtoul(part, &e, 16);
			if (*e)
				return 0;
			rgb[i] = rgb[i] * 0xffff / ((1u << (4 * n)) - 1);
		}
	} else if (!strncmp(name, "rgb:", 4)) {
		for (i = 0, p = name + 4; i < 3; i++) {
			rgb[i] = strtoul(p, &e, 16);
			n = e - p;
			if (n < 1 || n > 4 || *e != (i < 2 ? '/' : '\0'))
				return 0;
			rgb[i] = rgb[i] * 0xffff / ((1u << (4 * n)) - 1);
			p = e + 1;
		}
	} else {
		for (i = 0; i < LEN(named) && strcasecmp(name, named[i].name); i++)
			;
		if (i == LEN(named))
			return 0;
		rgb[0] = (named[i].rgb >> 16) * 0x101;
		rgb[1] = (named[i].rgb >> 8 & 0xff) * 0x101;
		rgb[2] = (named[i].rgb & 0xff) * 0x101;
	}
	c.red = rgb[0];
	c.green = rgb[1];
	c.blue = rgb[2];
	return XftColorAllocValue(d, v, cm, &c, out);
}

static void
XftDrawSetClipRectangles(XftDraw *d, int x, int y, const XRectangle *r, int n)
{
	pixman_region32_t reg;

	clipbox.x1 = MAX(x + r->x, 0);
	clipbox.y1 = MAX(y + r->y, 0);
	clipbox.x2 = MIN(x + r->x + r->width, win.w);
	clipbox.y2 = MIN(y + r->y + r->height, win.h);
	clipped = 1;
	pixman_region32_init_rects(&reg, &clipbox, 1);
	pixman_image_set_clip_region32(xw.buf, &reg);
	pixman_region32_fini(&reg);
	/* whatever is drawn within is taken as changed */
	wsync(clipbox.y1, clipbox.y2);
	wdamage(clipbox.y1, clipbox.y2);
}

static void
XftDrawSetClip(XftDraw *d, void *none)
{
	clipped = 0;
	pixman_image_set_clip_region32(xw.buf, NULL);
}

static void
XftDrawRect(XftDraw *d, const XftColor *c, int x, int y, unsigned int w,
		unsigned int h)
{
	int x1 = x, y1 = y, x2 = x + (int)w, y2 = y + (int)h;

	x1 = MAX(x1, clipped ? clipbox.x1 : 0);
	y1 = MAX(y1, clipped ? clipbox.y1 : 0);
	x2 = MIN(x2, clipped ? clipbox.x2 : win.w);
	y2 = MIN(y2, clipped ? clipbox.y2 : win.h);
	if (x1 >= x2 || y1 >= y2)
		return;
	wsync(y1, y2);
	pixman_fill(pixman_image_get_data(xw.buf), win.w, 32, x1, y1,
			x2 - x1, y2 - y1, c->pixel | 0xff000000);
	wdamage(y1, y2);
}

/* XftDrawRect, put off: see wmaterial. */
static void
wdeferrect(const XftColor *c, int x, int y, unsigned int w, unsigned int h)
{
	int x1 = MAX(x, 0), y1 = MAX(y, 0), yy;
	int x2 = MIN(x + (int)w, win.w), y2 = MIN(y + (int)h, win.h);

	if (clipped || !pendx1) {
		XftDrawRect(NULL, c, x, y, w, h);
		return;
	}
	if (x1 >= x2 || y1 >= y2)
		return;
	/* brings the rows up to date, and paints what was put off there */
	wsync(y1, y2);
	for (yy = y1; yy < y2; yy++) {
		pendx1[yy] = x1;
		pendx2[yy] = x2;
		pendc[yy] = c->pixel | 0xff000000;
	}
	pendany = 1;
	wdamage(y1, y2);
}

/* A picture s times the size of src, which is given up. */
static pixman_image_t *
wscaled(pixman_image_t *src, pixman_format_code_t fmt, double s, int *w, int *h)
{
	pixman_image_t *dst;
	pixman_transform_t t;
	pixman_fixed_t *params, f = pixman_double_to_fixed(1 / s);
	int n, nw = MAX(1, (int)ceil(*w * s)), nh = MAX(1, (int)ceil(*h * s));

	dst = pixman_image_create_bits(fmt, nw, nh, NULL, 0);
	pixman_transform_init_scale(&t, f, f);
	pixman_image_set_transform(src, &t);
	params = pixman_filter_create_separable_convolution(&n, f, f,
			PIXMAN_KERNEL_LINEAR, PIXMAN_KERNEL_LINEAR,
			PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, 2, 2);
	if (params) {
		pixman_image_set_filter(src, PIXMAN_FILTER_SEPARABLE_CONVOLUTION,
				params, n);
		free(params);
	} else {
		pixman_image_set_filter(src, PIXMAN_FILTER_BILINEAR, NULL, 0);
	}
	pixman_image_composite32(PIXMAN_OP_SRC, src, NULL, dst, 0, 0, 0, 0,
			0, 0, nw, nh);
	pixman_image_unref(src);
	*w = nw;
	*h = nh;
	return dst;
}

static WGlyph *
wglyph(XftFont *f, FT_UInt idx)
{
	WGlyph *g;
	FT_GlyphSlot s;
	FT_Bitmap *b;
	pixman_format_code_t fmt;
	unsigned char *src, *dst;
	int x, y, w, h, stride;

	if (idx >= f->nglyphs)
		idx = 0;
	if ((g = f->glyphs[idx]))
		return g;
	g = f->glyphs[idx] = xmalloc(sizeof(*g));
	memset(g, 0, sizeof(*g));
	if (FT_Load_Glyph(f->face, idx, f->loadflags))
		return g;
	s = f->face->glyph;
	if (f->embolden)
		FT_GlyphSlot_Embolden(s);
	if (s->format != FT_GLYPH_FORMAT_BITMAP && FT_Render_Glyph(s,
			f->mono ? FT_RENDER_MODE_MONO : FT_RENDER_MODE_NORMAL))
		return g;
	g->adv = f->fixed ? f->max_advance_width
			: (int)lround(s->advance.x / 64.0 * f->scale);
	b = &s->bitmap;
	w = b->width;
	h = b->rows;
	if (!w || !h)
		return g;
	fmt = b->pixel_mode == FT_PIXEL_MODE_BGRA ? PIXMAN_a8r8g8b8 : PIXMAN_a8;
	if (b->pixel_mode != FT_PIXEL_MODE_BGRA && b->pixel_mode != FT_PIXEL_MODE_GRAY
			&& b->pixel_mode != FT_PIXEL_MODE_MONO)
		return g;
	g->img = pixman_image_create_bits(fmt, w, h, NULL, 0);
	if (!g->img)
		return g;
	stride = pixman_image_get_stride(g->img);
	for (y = 0; y < h; y++) {
		src = b->buffer + y * b->pitch;
		dst = (unsigned char *)pixman_image_get_data(g->img) + y * stride;
		if (b->pixel_mode == FT_PIXEL_MODE_MONO) {
			for (x = 0; x < w; x++)
				dst[x] = src[x >> 3] & (0x80 >> (x & 7)) ? 0xff : 0;
		} else {
			memcpy(dst, src, fmt == PIXMAN_a8 ? w : w * 4);
		}
	}
	g->color = fmt == PIXMAN_a8r8g8b8;
	g->left = s->bitmap_left;
	g->top = s->bitmap_top;
	if (f->scale != 1) {
		g->img = wscaled(g->img, fmt, f->scale, &w, &h);
		g->left = lround(g->left * f->scale);
		g->top = lround(g->top * f->scale);
	}
	g->w = w;
	g->h = h;
	return g;
}

/* Colour f over colour d with coverage a (0..255), a pixel of xw.buf. */
static inline uint32_t
wblend(uint32_t f, uint32_t d, uint32_t a)
{
	uint32_t rb, g;

	rb = (f & 0xff00ff) * a + (d & 0xff00ff) * (255 - a) + 0x800080;
	rb = (rb + ((rb >> 8) & 0xff00ff)) >> 8 & 0xff00ff;
	g = (f & 0xff00) * a + (d & 0xff00) * (255 - a) + 0x8000;
	g = (g + (g >> 8)) >> 8 & 0xff00;
	return 0xff000000 | rb | g;
}

/*
 * Text is mostly one colour on one colour: what each coverage gives for
 * such a pair is worked out once, and a glyph is then put by looking its
 * pixels up. A pixel that is not of the background (a picture, an
 * underline, a glyph already there) is blended as it is.
 */
typedef struct {
	uint32_t fg, bg, used;
	uint32_t px[256];
} WLut;

static WLut *
wlut(uint32_t fg, uint32_t bg)
{
	static WLut luts[8];
	static uint32_t clock;
	WLut *l, *old = luts;
	uint32_t a;

	for (l = luts; l < luts + LEN(luts); l++) {
		if (l->used && l->fg == fg && l->bg == bg) {
			l->used = ++clock;
			return l;
		}
		if (l->used < old->used)
			old = l;
	}
	old->fg = fg;
	old->bg = bg;
	old->used = ++clock;
	for (a = 0; a < 256; a++)
		old->px[a] = wblend(fg, bg, a);
	return old;
}

static void
XftDrawGlyphFontSpec(XftDraw *d, const XftColor *c,
		const XftGlyphFontSpec *specs, int len)
{
	uint32_t *bits = pixman_image_get_data(xw.buf), *p, fg, bg, dpx, a;
	const unsigned char *mask, *m;
	WLut *lut;
	WGlyph *g;
	int i, x, y, gx, gy, x0, y0, x1, y1, stride;
	int cx0 = clipped ? clipbox.x1 : 0, cy0 = clipped ? clipbox.y1 : 0;
	int cx1 = clipped ? clipbox.x2 : win.w, cy1 = clipped ? clipbox.y2 : win.h;

	if (cx0 >= cx1 || cy0 >= cy1)
		return;
	fg = (c->pixel & 0xffffff) | 0xff000000;
	/* the corner of what is drawn in is of the background, as a rule */
	bg = bits[(size_t)cy0 * win.w + cx0] | 0xff000000;
	lut = wlut(fg, bg);

	for (i = 0; i < len; i++) {
		g = wglyph(specs[i].font, specs[i].glyph);
		if (!g->img)
			continue;
		gx = specs[i].x + g->left;
		gy = specs[i].y - g->top;
		if (g->color) {
			pixman_image_composite32(PIXMAN_OP_OVER, g->img, NULL,
					xw.buf, 0, 0, 0, 0, gx, gy, g->w, g->h);
			continue;
		}
		x0 = MAX(gx, cx0);
		y0 = MAX(gy, cy0);
		x1 = MIN(gx + g->w, cx1);
		y1 = MIN(gy + g->h, cy1);
		if (x0 >= x1)
			continue;
		mask = (const unsigned char *)pixman_image_get_data(g->img);
		stride = pixman_image_get_stride(g->img);
		for (y = y0; y < y1; y++) {
			m = mask + (size_t)(y - gy) * stride + (x0 - gx);
			p = bits + (size_t)y * win.w + x0;
			for (x = 0; x < x1 - x0; x++) {
				if (!(a = m[x]))
					continue;
				dpx = p[x] | 0xff000000;
				p[x] = dpx == bg ? lut->px[a] : wblend(fg, dpx, a);
			}
		}
	}
}

static FT_UInt
XftCharIndex(Display *d, XftFont *f, FcChar32 rune)
{
	return FcFreeTypeCharIndex(f->face, rune);
}

static void
XftTextExtentsUtf8(Display *d, XftFont *f, const FcChar8 *s, int len,
		XGlyphInfo *ext)
{
	int i, w = 0;

	/* only asked for ASCII */
	for (i = 0; i < len; i++)
		w += wglyph(f, XftCharIndex(d, f, s[i]))->adv;
	ext->xOff = w;
}

/*
 * A size in pixels is one of an unscaled window; one in points is taken
 * at 96 dots an inch.
 */
static void
XftDefaultSubstitute(Display *d, int scr, FcPattern *p)
{
	double v, s = xw.scale / 120.0;

	if (FcPatternGetDouble(p, FC_PIXEL_SIZE, 0, &v) == FcResultMatch) {
		FcPatternDel(p, FC_PIXEL_SIZE);
		FcPatternAddDouble(p, FC_PIXEL_SIZE, v * s);
	} else if (FcPatternGetDouble(p, FC_DPI, 0, &v) != FcResultMatch) {
		FcPatternAddDouble(p, FC_DPI, 96 * s);
	}
	FcDefaultSubstitute(p);
}

static void
XftFontClose(Display *d, XftFont *f)
{
	unsigned int i;

	for (i = 0; i < f->nglyphs; i++) {
		if (f->glyphs[i] && f->glyphs[i]->img)
			pixman_image_unref(f->glyphs[i]->img);
		free(f->glyphs[i]);
	}
	free(f->glyphs);
	FT_Done_Face(f->face);
	FcPatternDestroy(f->pattern);
	free(f);
}

/* The font of a pattern as FcFontMatch gives it; the pattern is kept. */
static XftFont *
XftFontOpenPattern(Display *d, FcPattern *p)
{
	XftFont *f;
	FcChar8 *file;
	FcMatrix *m;
	FT_Matrix ftm;
	FT_Size_Metrics *sm;
	FcBool b;
	int idx = 0, hs = FC_HINT_FULL, antialias = 1, hinting = 1, i, best, sp;
	double psize = 12;

	if (!ftlib && FT_Init_FreeType(&ftlib))
		die("could not init freetype.\n");
	if (FcPatternGetString(p, FC_FILE, 0, &file) != FcResultMatch)
		return NULL;
	FcPatternGetInteger(p, FC_INDEX, 0, &idx);
	f = xmalloc(sizeof(*f));
	memset(f, 0, sizeof(*f));
	if (FT_New_Face(ftlib, (char *)file, idx, &f->face)) {
		free(f);
		return NULL;
	}
	FcPatternGetDouble(p, FC_PIXEL_SIZE, 0, &psize);
	f->scale = 1;
	if (FT_IS_SCALABLE(f->face)) {
		FT_Set_Char_Size(f->face, psize * 64, psize * 64, 0, 0);
	} else if (f->face->num_fixed_sizes > 0) {
		for (i = best = 0; i < f->face->num_fixed_sizes; i++) {
			if (fabs(f->face->available_sizes[i].y_ppem / 64.0 - psize) <
			    fabs(f->face->available_sizes[best].y_ppem / 64.0 - psize))
				best = i;
		}
		FT_Select_Size(f->face, best);
		if (f->face->size->metrics.y_ppem)
			f->scale = psize / f->face->size->metrics.y_ppem;
		if (f->scale > 0.95 && f->scale < 1.05)
			f->scale = 1;
	}

	if (FcPatternGetBool(p, FC_ANTIALIAS, 0, &b) == FcResultMatch)
		antialias = b;
	if (FcPatternGetBool(p, FC_HINTING, 0, &b) == FcResultMatch)
		hinting = b;
	FcPatternGetInteger(p, FC_HINT_STYLE, 0, &hs);
	f->loadflags = FT_LOAD_DEFAULT | FT_LOAD_COLOR;
	if (!antialias) {
		f->loadflags |= FT_LOAD_TARGET_MONO;
		f->mono = 1;
	} else if (FC_HINT_NONE < hs && hs < FC_HINT_FULL) {
		f->loadflags |= FT_LOAD_TARGET_LIGHT;
	}
	if (!hinting || hs == FC_HINT_NONE)
		f->loadflags |= FT_LOAD_NO_HINTING;
	if (FcPatternGetBool(p, FC_AUTOHINT, 0, &b) == FcResultMatch && b)
		f->loadflags |= FT_LOAD_FORCE_AUTOHINT;
	if (FcPatternGetBool(p, FC_EMBEDDED_BITMAP, 0, &b) == FcResultMatch
			&& !b && antialias)
		f->loadflags |= FT_LOAD_NO_BITMAP;
	if (FcPatternGetBool(p, FC_EMBOLDEN, 0, &b) == FcResultMatch && b)
		f->embolden = 1;
	sp = FC_PROPORTIONAL;
	FcPatternGetInteger(p, FC_SPACING, 0, &sp);
	f->fixed = sp >= FC_MONO;
	if (FcPatternGetMatrix(p, FC_MATRIX, 0, &m) == FcResultMatch) {
		ftm.xx = m->xx * 0x10000;
		ftm.xy = m->xy * 0x10000;
		ftm.yx = m->yx * 0x10000;
		ftm.yy = m->yy * 0x10000;
		FT_Set_Transform(f->face, &ftm, NULL);
		f->fixed = 0;
	}

	sm = &f->face->size->metrics;
	f->ascent = lround((sm->ascender >> 6) * f->scale);
	f->descent = lround(-(sm->descender >> 6) * f->scale);
	f->height = lround((sm->height >> 6) * f->scale);
	f->max_advance_width = lround((sm->max_advance >> 6) * f->scale);
	f->nglyphs = MAX(f->face->num_glyphs, 1);
	f->glyphs = xmalloc(f->nglyphs * sizeof(*f->glyphs));
	memset(f->glyphs, 0, f->nglyphs * sizeof(*f->glyphs));
	f->pattern = p;
	return f;
}

