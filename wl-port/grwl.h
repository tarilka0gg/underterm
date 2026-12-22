/*
 * What graphics.c takes from Imlib2 and X, for the Wayland build: pictures
 * are kept and put on the window with pixman, PNG files are read with
 * libpng. Only what graphics.c uses.
 */
#ifdef __SSE2__
#include <emmintrin.h>
#endif
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pixman.h>
#include <png.h>

/* ---- a "pixmap": a picture ready to composite (premultiplied ARGB) ---- */
typedef pixman_image_t *Pixmap;

#define XCreatePixmap(disp, drawable, w, h, depth) \
	pixman_image_create_bits(PIXMAN_a8r8g8b8, (w), (h), NULL, 0)
#define XFreePixmap(disp, pixmap) pixman_image_unref(pixmap)
#define DefaultRootWindow(disp) NULL

/* ---- the part of Imlib2 in use ---- */
typedef uint32_t DATA32;
typedef struct GrwlImage {
	int w, h;
	DATA32 *data; /* ARGB, not premultiplied unless the caller says so */
} *Imlib_Image;

static Imlib_Image grwl_ctx;
static int grwl_blend = 1;
static DATA32 grwl_color;
static pixman_image_t *grwl_drawable;

#define imlib_context_set_display(d)
#define imlib_context_set_visual(v)
#define imlib_context_set_colormap(c)
#define imlib_context_get_display() NULL
#define imlib_context_get_visual() NULL
#define imlib_context_get_colormap() 0
#define imlib_context_set_drawable(d) (grwl_drawable = (d))
#define imlib_context_get_drawable() grwl_drawable
#define imlib_context_set_anti_alias(a)
#define imlib_context_set_blend(b) (grwl_blend = (b))
#define imlib_set_cache_size(n)
#define imlib_image_set_has_alpha(a)
#define imlib_image_put_back_data(d)
#define imlib_context_set_image(i) (grwl_ctx = (i))
#define imlib_image_get_data() (grwl_ctx->data)
#define imlib_image_get_width() (grwl_ctx->w)
#define imlib_image_get_height() (grwl_ctx->h)
#define imlib_context_set_color(r, g, b, a) \
	(grwl_color = (DATA32)(a) << 24 | (DATA32)(r) << 16 | (DATA32)(g) << 8 | (b))

static Imlib_Image
imlib_create_image(int w, int h)
{
	Imlib_Image im;

	if (w <= 0 || h <= 0 || (size_t)w > SIZE_MAX / 4 / (size_t)h)
		return NULL;
	if (!(im = malloc(sizeof(*im))))
		return NULL;
	im->w = w;
	im->h = h;
	if (!(im->data = calloc((size_t)w * h, 4))) {
		free(im);
		return NULL;
	}
	return im;
}

static void
imlib_free_image(void)
{
	if (grwl_ctx) {
		free(grwl_ctx->data);
		free(grwl_ctx);
	}
	grwl_ctx = NULL;
}

#define imlib_free_image_and_decache() imlib_free_image()

extern unsigned graphics_max_single_image_ram_size;

/* A PNG file as ARGB. */
static Imlib_Image
imlib_load_image(const char *filename)
{
	png_image png;
	Imlib_Image im;

	memset(&png, 0, sizeof(png));
	png.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_file(&png, filename))
		return NULL;
	if (png.width > graphics_max_single_image_ram_size / 4 / png.height) {
		/* a few KB of file may say they are many GB of picture */
		png_image_free(&png);
		return NULL;
	}
	png.format = PNG_FORMAT_BGRA; /* the bytes of ARGB, little-endian */
	if (!(im = imlib_create_image(png.width, png.height))) {
		png_image_free(&png);
		return NULL;
	}
	if (!png_image_finish_read(&png, NULL, im->data, 0, NULL)) {
		png_image_free(&png);
		free(im->data);
		free(im);
		return NULL;
	}
	return im;
}

static void
imlib_image_fill_rectangle(int x, int y, int w, int h)
{
	int i, j, x2 = x + w, y2 = y + h;

	if (x < 0)
		x = 0;
	if (y < 0)
		y = 0;
	if (x2 > grwl_ctx->w)
		x2 = grwl_ctx->w;
	if (y2 > grwl_ctx->h)
		y2 = grwl_ctx->h;
	for (j = y; j < y2; j++)
		for (i = x; i < x2; i++)
			grwl_ctx->data[(size_t)j * grwl_ctx->w + i] = grwl_color;
}

/*
 * A part of src onto the image of the context, the same size (graphics.c
 * never scales here): copied, or blended over it when blending is on.
 */
static void
imlib_blend_image_onto_image(Imlib_Image src, char merge_alpha, int sx, int sy,
		int sw, int sh, int dx, int dy, int dw, int dh)
{
	Imlib_Image dst = grwl_ctx;
	int x, y;

	(void)dw;
	(void)dh;
	for (y = 0; y < sh; y++) {
		if (sy + y < 0 || sy + y >= src->h || dy + y < 0 || dy + y >= dst->h)
			continue;
		for (x = 0; x < sw; x++) {
			DATA32 s, d, a, da, r, g, b;

			if (sx + x < 0 || sx + x >= src->w || dx + x < 0 ||
			    dx + x >= dst->w)
				continue;
			s = src->data[(size_t)(sy + y) * src->w + sx + x];
			if (!grwl_blend) {
				dst->data[(size_t)(dy + y) * dst->w + dx + x] = s;
				continue;
			}
			d = dst->data[(size_t)(dy + y) * dst->w + dx + x];
			a = s >> 24;
			da = d >> 24;
			r = ((s >> 16 & 0xff) * a + (d >> 16 & 0xff) * (255 - a) + 127) / 255;
			g = ((s >> 8 & 0xff) * a + (d >> 8 & 0xff) * (255 - a) + 127) / 255;
			b = ((s & 0xff) * a + (d & 0xff) * (255 - a) + 127) / 255;
			if (merge_alpha)
				da = da + ((255 - da) * a + 127) / 255;
			dst->data[(size_t)(dy + y) * dst->w + dx + x] =
				da << 24 | r << 16 | g << 8 | b;
		}
	}
}

/* The rectangle sx, sy, sw, sh of the image of the context as dw x dh. */
static Imlib_Image
imlib_create_cropped_scaled_image(int sx, int sy, int sw, int sh, int dw, int dh)
{
	Imlib_Image src = grwl_ctx, im;
	pixman_image_t *s, *d;
	pixman_transform_t t;
	pixman_fixed_t *params;
	double fx, fy;
	int n;

	if (!src || sw <= 0 || sh <= 0 || !(im = imlib_create_image(dw, dh)))
		return NULL;
	s = pixman_image_create_bits(PIXMAN_a8r8g8b8, src->w, src->h, src->data,
			src->w * 4);
	d = pixman_image_create_bits(PIXMAN_a8r8g8b8, dw, dh, im->data, dw * 4);
	if (!s || !d) {
		if (s)
			pixman_image_unref(s);
		if (d)
			pixman_image_unref(d);
		free(im->data);
		free(im);
		return NULL;
	}
	fx = (double)sw / dw;
	fy = (double)sh / dh;
	/* destination pixel -> source pixel: scale, then move to the
	 * rectangle (a translate after the scale; pixman_transform_translate
	 * would put it before the scale and with the opposite sign) */
	pixman_transform_init_scale(&t, pixman_double_to_fixed(fx),
			pixman_double_to_fixed(fy));
	t.matrix[0][2] = pixman_int_to_fixed(sx);
	t.matrix[1][2] = pixman_int_to_fixed(sy);
	pixman_image_set_transform(s, &t);
	pixman_image_set_repeat(s, PIXMAN_REPEAT_PAD);
	/* made smaller, every pixel of the source counts; larger, bilinear */
	params = fx > 1 || fy > 1 ? pixman_filter_create_separable_convolution(&n,
			pixman_double_to_fixed(fx > 1 ? fx : 1),
			pixman_double_to_fixed(fy > 1 ? fy : 1),
			PIXMAN_KERNEL_LINEAR, PIXMAN_KERNEL_LINEAR,
			PIXMAN_KERNEL_BOX, PIXMAN_KERNEL_BOX, 2, 2) : NULL;
	if (params) {
		pixman_image_set_filter(s, PIXMAN_FILTER_SEPARABLE_CONVOLUTION,
				params, n);
		free(params);
	} else {
		pixman_image_set_filter(s, fx == 1 && fy == 1 ? PIXMAN_FILTER_NEAREST
				: PIXMAN_FILTER_BILINEAR, NULL, 0);
	}
	pixman_image_composite32(PIXMAN_OP_SRC, s, NULL, d, 0, 0, 0, 0, 0, 0, dw, dh);
	pixman_image_unref(s);
	pixman_image_unref(d);
	return im;
}

/* ---- putting a picture on the window ---- */

/*
 * Pixel rows y0 to y1 of the window are about to be drawn in: the window
 * brings them up to date first and shows them afterwards (wlcode.c). A
 * picture is not always drawn in rows the text has just been drawn in.
 */
void grwl_touch(int y0, int y1);
void grwl_touch_keep(int y0, int y1);
int grwl_pending(int y, int *x1, int *x2, uint32_t *c);
/* text is to be drawn over the pictures now put off */
int grwl_textover;

/* b over a by f of 256, the four channels of a pixel at once */
static inline uint32_t
grwl_lerp(uint32_t a, uint32_t b, uint32_t f)
{
	uint32_t rb, ag;

	/* sums, never differences: a channel that goes down must not borrow
	 * from the one packed beside it */
	rb = (a & 0xff00ff) * (256 - f) + (b & 0xff00ff) * f;
	ag = (a >> 8 & 0xff00ff) * (256 - f) + (b >> 8 & 0xff00ff) * f;
	return (rb >> 8 & 0xff00ff) | (ag & 0xff00ff00);
}

/* A pixel over what the window holds; colours come multiplied by their alpha. */
static inline void
grwl_put(uint32_t *o, uint32_t px)
{
	uint32_t a = px >> 24;

	if (a == 255)
		*o = px;
	else if (a)
		*o = 0xff000000 | (px + grwl_lerp(*o, 0, a + (a >> 7)));
}

/* A row of pixels over what the window holds, each as grwl_put does it
 * (`solid`: the pixels cover whatever their fourth byte holds). */
static void
grwl_over_row(uint32_t *o, const uint32_t *s, int n, uint32_t solid)
{
	int x = 0;
#ifdef __SSE2__
	const __m128i zero = _mm_setzero_si128();
	const __m128i full = _mm_set1_epi32(255), top = _mm_set1_epi32((int)0xff000000);
	const __m128i c256 = _mm_set1_epi32(256);
	__m128i p, a, k, d, lo, hi, r, none;

	for (; x + 4 <= n; x += 4) {
		p = _mm_loadu_si128((const __m128i *)(s + x));
		if (solid) {
			_mm_storeu_si128((__m128i *)(o + x), _mm_or_si128(p, top));
			continue;
		}
		a = _mm_srli_epi32(p, 24);
		if (_mm_movemask_epi8(_mm_cmpeq_epi32(a, full)) == 0xffff) {
			_mm_storeu_si128((__m128i *)(o + x), p);
			continue;
		}
		none = _mm_cmpeq_epi32(a, zero);
		if (_mm_movemask_epi8(none) == 0xffff)
			continue;
		/* what is under keeps (256 - f) / 256, f = a + (a >> 7) */
		k = _mm_sub_epi32(c256, _mm_add_epi32(a, _mm_srli_epi32(a, 7)));
		k = _mm_or_si128(k, _mm_slli_epi32(k, 16));
		d = _mm_loadu_si128((const __m128i *)(o + x));
		lo = _mm_srli_epi16(_mm_mullo_epi16(_mm_unpacklo_epi8(d, zero),
					_mm_unpacklo_epi32(k, k)), 8);
		hi = _mm_srli_epi16(_mm_mullo_epi16(_mm_unpackhi_epi8(d, zero),
					_mm_unpackhi_epi32(k, k)), 8);
		r = _mm_or_si128(_mm_add_epi8(_mm_packus_epi16(lo, hi), p), top);
		/* a clear pixel leaves the window's as it is */
		r = _mm_or_si128(_mm_and_si128(none, d), _mm_andnot_si128(none, r));
		_mm_storeu_si128((__m128i *)(o + x), r);
	}
#endif
	for (; x < n; x++)
		grwl_put(o + x, s[x] | solid);
}

#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#define GRWL_AVX2 1
/* grwl_over_row_const, eight pixels at a time, where the processor can.
 * `past`: written past the cache (then _mm_sfence), for a picture too large
 * to stay in it: what it held of the window needs no reading first. */
__attribute__((target("avx2")))
static int
grwl_over_row_const_avx2(uint32_t *o, const uint32_t *s, int n, uint32_t c,
		int past)
{
	const __m256i zero = _mm256_setzero_si256();
	const __m256i top = _mm256_set1_epi32((int)0xff000000);
	const __m256i c256 = _mm256_set1_epi16(256), high = _mm256_set1_epi32(0xff00);
	/* a pixel's alpha in both of its 16-bit halves */
	const __m256i alpha = _mm256_broadcastsi128_si256(_mm_setr_epi8(
			3, -1, 3, -1, 7, -1, 7, -1, 11, -1, 11, -1, 15, -1, 15, -1));
	const __m256i rb = _mm256_set1_epi32((int)(c & 0xff00ff));
	const __m256i g = _mm256_set1_epi32((int)(c >> 8 & 0xff));
	__m256i p, a, k, r;
	uint32_t px, q;
	int x = 0;

	for (; past && x < n && ((uintptr_t)(o + x) & 31); x++) {
		px = s[x];
		q = px >> 24;
		o[x] = q == 255 ? px : !q ? c
			: 0xff000000 | (px + grwl_lerp(c, 0, q + (q >> 7)));
	}
	for (; x + 8 <= n; x += 8) {
		p = _mm256_loadu_si256((const __m256i *)(s + x));
		a = _mm256_shuffle_epi8(p, alpha);
		/* what is under keeps (256 - f) / 256, f = a + (a >> 7) */
		k = _mm256_sub_epi16(c256, _mm256_add_epi16(a, _mm256_srli_epi16(a, 7)));
		r = _mm256_or_si256(_mm256_srli_epi16(_mm256_mullo_epi16(rb, k), 8),
				_mm256_and_si256(_mm256_mullo_epi16(g, k), high));
		/* a clear pixel adds nothing, whatever its colour says */
		p = _mm256_andnot_si256(_mm256_cmpeq_epi32(a, zero), p);
		r = _mm256_or_si256(_mm256_add_epi8(r, p), top);
		if (past)
			_mm256_stream_si256((__m256i *)(o + x), r);
		else
			_mm256_storeu_si256((__m256i *)(o + x), r);
	}
	return x;
}
#endif

/* The same over one colour c (opaque) that the window does not hold yet:
 * what painting c and then grwl_over_row would leave. */
static void
grwl_over_row_const(uint32_t *o, const uint32_t *s, int n, uint32_t solid,
		uint32_t c, int past)
{
	int x = 0;
	uint32_t px, a;
#ifdef GRWL_AVX2
	static int avx2 = -1;

	if (avx2 < 0)
		avx2 = __builtin_cpu_supports("avx2") != 0;
	if (avx2 && !solid)
		x = grwl_over_row_const_avx2(o, s, n, c, past);
#endif
#ifdef __SSE2__
	const __m128i zero = _mm_setzero_si128();
	const __m128i full = _mm_set1_epi32(255), top = _mm_set1_epi32((int)0xff000000);
	const __m128i c256 = _mm_set1_epi32(256);
	const __m128i d = _mm_set1_epi32((int)c);
	const __m128i dlo = _mm_unpacklo_epi8(d, zero), dhi = _mm_unpackhi_epi8(d, zero);
	__m128i p, k, lo, hi, r, none, av;

	for (; x + 4 <= n; x += 4) {
		p = _mm_loadu_si128((const __m128i *)(s + x));
		if (solid) {
			_mm_storeu_si128((__m128i *)(o + x), _mm_or_si128(p, top));
			continue;
		}
		av = _mm_srli_epi32(p, 24);
		if (_mm_movemask_epi8(_mm_cmpeq_epi32(av, full)) == 0xffff) {
			_mm_storeu_si128((__m128i *)(o + x), p);
			continue;
		}
		none = _mm_cmpeq_epi32(av, zero);
		if (_mm_movemask_epi8(none) == 0xffff) {
			_mm_storeu_si128((__m128i *)(o + x), d);
			continue;
		}
		k = _mm_sub_epi32(c256, _mm_add_epi32(av, _mm_srli_epi32(av, 7)));
		k = _mm_or_si128(k, _mm_slli_epi32(k, 16));
		lo = _mm_srli_epi16(_mm_mullo_epi16(dlo, _mm_unpacklo_epi32(k, k)), 8);
		hi = _mm_srli_epi16(_mm_mullo_epi16(dhi, _mm_unpackhi_epi32(k, k)), 8);
		r = _mm_or_si128(_mm_add_epi8(_mm_packus_epi16(lo, hi), p), top);
		r = _mm_or_si128(_mm_and_si128(none, d), _mm_andnot_si128(none, r));
		_mm_storeu_si128((__m128i *)(o + x), r);
	}
#endif
	for (; x < n; x++) {
		px = s[x] | solid;
		a = px >> 24;
		o[x] = a == 255 ? px : !a ? c
			: 0xff000000 | (px + grwl_lerp(c, 0, a + (a >> 7)));
	}
}

/*
 * For `count` pixels of the window from `first` on, each `scale` pixels of
 * the pixmap wide: the pixels of the pixmap it covers (from start[], n[] of
 * them) and how much of it each is, of 256 (w[], k to a pixel).
 */
static int
grwl_taps(double scale, int first, int count, int limit, int **start, int **n,
		uint16_t **w)
{
	int k = (int)scale + 2, i, j, i0, i1, sum;
	double s, e, lo, hi;

	*start = malloc(count * sizeof(int));
	*n = malloc(count * sizeof(int));
	*w = calloc((size_t)count * k, sizeof(uint16_t));
	if (!*start || !*n || !*w)
		return 0;
	for (i = 0; i < count; i++) {
		s = (first + i) * scale;
		e = s + scale;
		if (e > limit)
			e = limit;
		if (s > limit - 1)
			s = limit - 1;
		i0 = (int)s;
		i1 = (int)e;
		if (i1 >= limit || i1 == e)
			i1--;
		if (i1 < i0)
			i1 = i0;
		if (i1 - i0 + 1 > k)
			i1 = i0 + k - 1;
		(*start)[i] = i0;
		(*n)[i] = i1 - i0 + 1;
		for (sum = 0, j = i0; j <= i1; j++) {
			lo = j > s ? j : s;
			hi = j + 1 < e ? j + 1 : e;
			(*w)[(size_t)i * k + j - i0] = hi > lo ? (int)((hi - lo) / (e - s) * 256 + 0.5) : 0;
			sum += (*w)[(size_t)i * k + j - i0];
		}
		/* exactly 256 in all: a flat colour stays what it is */
		(*w)[(size_t)i * k + (i1 - i0) / 2] += 256 - sum;
	}
	return k;
}

/*
 * The same as grwl_scale for a pixmap shown smaller than it is: each pixel
 * of the window is the mean of all it covers of the pixmap. Taking the four
 * around one point there leaves rows and columns of the pixmap out, and a
 * picture of fine lines or small letters comes out striped.
 */
static int
grwl_shrink(pixman_image_t *dst, pixman_image_t *pix, int pw, int ph, double xs,
		double ys, int sx, int sy, int wx, int wy, int sw, int sh)
{
	const uint32_t *src = pixman_image_get_data(pix), *row, *p;
	uint32_t *out = pixman_image_get_data(dst), *o, *arb, *aag, rb, ag, px, wv;
	int sstride = pixman_image_get_stride(pix) / 4;
	int ostride = pixman_image_get_stride(dst) / 4;
	int *cs = NULL, *cn = NULL, *rs = NULL, *rn = NULL, kx, ky, x, y, t, j, ok = 0;
	uint16_t *cw = NULL, *rw = NULL, *w;

	arb = malloc((size_t)sw * 2 * sizeof(uint32_t));
	aag = arb ? arb + sw : NULL;
	kx = grwl_taps(xs, sx, sw, pw, &cs, &cn, &cw);
	ky = grwl_taps(ys, sy, sh, ph, &rs, &rn, &rw);
	if (!arb || !kx || !ky)
		goto out;
	for (y = 0; y < sh; y++) {
		memset(arb, 0, (size_t)sw * 2 * sizeof(uint32_t));
		for (t = 0; t < rn[y]; t++) {
			if (!(wv = rw[(size_t)y * ky + t]))
				continue;
			row = src + (size_t)(rs[y] + t) * sstride;
			for (x = 0; x < sw; x++) {
				p = row + cs[x];
				w = cw + (size_t)x * kx;
				for (rb = ag = 0, j = 0; j < cn[x]; j++) {
					px = p[j];
					rb += (px & 0xff00ff) * w[j];
					ag += (px >> 8 & 0xff00ff) * w[j];
				}
				arb[x] += ((rb + 0x800080) >> 8 & 0xff00ff) * wv;
				aag[x] += ((ag + 0x800080) >> 8 & 0xff00ff) * wv;
			}
		}
		o = out + (size_t)(wy + y) * ostride + wx;
		for (x = 0; x < sw; x++)
			grwl_put(o + x, ((arb[x] + 0x800080) >> 8 & 0xff00ff) |
					((aag[x] + 0x800080) & 0xff00ff00));
	}
	ok = 1;
out:
	free(arb);
	free(cs);
	free(cn);
	free(cw);
	free(rs);
	free(rn);
	free(rw);
	return ok;
}

/*
 * The part sx, sy, sw, sh of the pixmap as it is shown (one pixel of the
 * window is xs by ys of the pixmap) goes over wx, wy of the window:
 * smoothed between the four pixels around, the edge pixels repeated. Our
 * own loop: a frame of video goes through here, and the general one of
 * pixman takes some eighty cycles a pixel for it.
 */
static void
grwl_scale(pixman_image_t *dst, pixman_image_t *pix, int pw, int ph, double xs,
		double ys, int sx, int sy, int wx, int wy, int sw, int sh)
{
	const uint32_t *src = pixman_image_get_data(pix), *r0, *r1;
	uint32_t *out = pixman_image_get_data(dst), *o, px, f, fy;
	int dw = pixman_image_get_width(dst), dh = pixman_image_get_height(dst);
	int sstride = pixman_image_get_stride(pix) / 4;
	int ostride = pixman_image_get_stride(dst) / 4;
	int x, y, x0, x1, y0, plain = xs == 1 && ys == 1;
	/* a pixmap without alpha: whatever its fourth byte holds, it covers */
	uint32_t solid = PIXMAN_FORMAT_A(pixman_image_get_format(pix)) ? 0 : 0xff000000;
	int64_t fx16, fy16, xstep = (int64_t)(xs * 65536), ystep = (int64_t)(ys * 65536);
	struct { int x0, x1; uint32_t f; } *col;

	if (wx < 0)
		sx -= wx, sw += wx, wx = 0;
	if (wy < 0)
		sy -= wy, sh += wy, wy = 0;
	sw = sw < dw - wx ? sw : dw - wx;
	sh = sh < dh - wy ? sh : dh - wy;
	if (sw <= 0 || sh <= 0 || pw <= 0 || ph <= 0)
		return;
	/* shown smaller than it is, either way */
	if (xs >= 1 && ys >= 1 && !plain &&
	    grwl_shrink(dst, pix, pw, ph, xs, ys, sx, sy, wx, wy, sw, sh))
		return;
	if (plain) {
		/* its own size: rows as they are, the edge pixel repeated past
		 * the pixmap's end */
		int inside = sx < pw ? (sw < pw - sx ? sw : pw - sx) : 0;
		int p1, p2;
		uint32_t pc;
		/* 4 MB and more, and no text to be drawn over it */
		int past = !grwl_textover && (size_t)sw * sh >= 1 << 20;

		for (y = 0; y < sh; y++) {
			y0 = sy + y < ph ? sy + y : ph - 1;
			r0 = src + (size_t)y0 * sstride;
			o = out + (size_t)(wy + y) * ostride + wx;
			if (grwl_pending(wy + y, &p1, &p2, &pc)) {
				/* its background was put off: painted here, once */
				if (p1 <= wx && wx + sw <= p2) {
					for (x = p1 - wx; x < 0; x++)
						o[x] = pc;
					grwl_over_row_const(o, r0 + sx, inside, solid, pc, past);
					for (x = inside; x < sw; x++) {
						o[x] = pc;
						grwl_put(o + x, r0[pw - 1] | solid);
					}
					for (x = sw; x < p2 - wx; x++)
						o[x] = pc;
					continue;
				}
				for (x = p1 - wx; x < p2 - wx; x++)
					o[x] = pc;
			}
			grwl_over_row(o, r0 + sx, inside, solid);
			for (x = inside; x < sw; x++)
				grwl_put(o + x, r0[pw - 1] | solid);
		}
#ifdef __SSE2__
		if (past)
			_mm_sfence();
#endif
		return;
	}
	if (!(col = malloc(sw * sizeof(*col))))
		return;
	/* the middle of a pixel of the window, in the pixmap */
	for (x = 0; x < sw; x++) {
		fx16 = (2 * (int64_t)(sx + x) + 1) * xstep / 2 - 32768;
		if (fx16 < 0)
			fx16 = 0;
		x0 = fx16 >> 16;
		if (x0 >= pw - 1)
			x0 = pw - 1, fx16 = (int64_t)x0 << 16;
		col[x].x0 = x0;
		col[x].x1 = x0 < pw - 1 ? x0 + 1 : x0;
		col[x].f = (fx16 & 0xffff) >> 8;
	}
	for (y = 0; y < sh; y++) {
		fy16 = (2 * (int64_t)(sy + y) + 1) * ystep / 2 - 32768;
		if (fy16 < 0)
			fy16 = 0;
		y0 = fy16 >> 16;
		if (y0 >= ph - 1)
			y0 = ph - 1, fy16 = (int64_t)y0 << 16;
		fy = (fy16 & 0xffff) >> 8;
		r0 = src + (size_t)y0 * sstride;
		r1 = y0 < ph - 1 ? r0 + sstride : r0;
		o = out + (size_t)(wy + y) * ostride + wx;
		for (x = 0; x < sw; x++) {
			x0 = col[x].x0;
			if (plain) {
				px = r0[x0];
			} else {
				x1 = col[x].x1;
				f = col[x].f;
				px = grwl_lerp(grwl_lerp(r0[x0], r0[x1], f),
						grwl_lerp(r1[x0], r1[x1], f), fy);
			}
			px |= solid;
			grwl_put(o + x, px);
		}
	}
	free(col);
}

/*
 * The pixmap (pw x ph, shown as dw x dh at dx, dy of its box of cells): its
 * part sx, sy, sw, sh of the box goes to wx, wy of the window. As
 * gr_drawimagerect does with XRender.
 */
static void
grwl_draw(pixman_image_t *dst, pixman_image_t *pix, int pw, int ph, int dw,
		int dh, int dx, int dy, int sx, int sy, int sw, int sh, int wx,
		int wy, int reverse)
{
	pixman_image_t *inv = NULL;
	pixman_transform_t t;
	double xs, ys;
	uint32_t *from, *to;
	size_t i, n = (size_t)pw * ph;

	/* asked to be a few pixels larger or smaller than it is (a layer made
	 * for this window whose cells did not divide evenly): shown as it is,
	 * sharp, instead of resampled by a fraction of a percent */
	if (abs(pw - dw) <= 3 && abs(ph - dh) <= 3)
		dw = pw, dh = ph;
	xs = (double)pw / (dw > 1 ? dw : 1);
	ys = (double)ph / (dh > 1 ? dh : 1);

	if (reverse) {
		/* every bit inverted, as GXcopyInverted */
		if (!(inv = pixman_image_create_bits(PIXMAN_a8r8g8b8, pw, ph, NULL, 0)))
			return;
		from = pixman_image_get_data(pix);
		to = pixman_image_get_data(inv);
		for (i = 0; i < n; i++)
			to[i] = ~from[i];
		pix = inv;
	}
	pixman_transform_init_scale(&t, pixman_double_to_fixed(xs),
			pixman_double_to_fixed(ys));
	pixman_image_set_transform(pix, &t);
	pixman_image_set_filter(pix, xs == 1 && ys == 1 ? PIXMAN_FILTER_NEAREST
			: PIXMAN_FILTER_BILINEAR, NULL, 0);
	pixman_image_set_repeat(pix, PIXMAN_REPEAT_PAD);

	sx -= dx;
	sy -= dy;
	if (sx < 0) {
		wx += -sx;
		sw -= -sx;
		sx = 0;
	}
	if (sy < 0) {
		wy += -sy;
		sh -= -sy;
		sy = 0;
	}
	if (sw > dw - sx)
		sw = dw - sx;
	if (sh > dh - sy)
		sh = dh - sy;
	/* at its own size it takes the backgrounds put off under it */
	if (sw > 0 && sh > 0 && !reverse && xs == 1 && ys == 1)
		grwl_touch_keep(wy, wy + sh);
	else if (sw > 0 && sh > 0)
		grwl_touch(wy, wy + sh);
	if (sw > 0 && sh > 0 && !reverse)
		grwl_scale(dst, pix, pw, ph, xs, ys, sx, sy, wx, wy, sw, sh);
	else if (sw > 0 && sh > 0)
		pixman_image_composite32(PIXMAN_OP_SRC,
				pix, NULL, dst, sx, sy, 0, 0, wx, wy, sw, sh);
	if (inv)
		pixman_image_unref(inv);
}

/* The outline of a rectangle, one pixel wide. */
static void
grwl_frame(pixman_image_t *dst, int x, int y, int w, int h, uint32_t color)
{
	pixman_color_t c = { (color >> 16 & 0xff) * 0x101, (color >> 8 & 0xff) * 0x101,
		(color & 0xff) * 0x101, 0xffff };
	pixman_box32_t b[4] = {
		{ x, y, x + w, y + 1 }, { x, y + h - 1, x + w, y + h },
		{ x, y, x + 1, y + h }, { x + w - 1, y, x + w, y + h },
	};
	int i, dw = pixman_image_get_width(dst), dh = pixman_image_get_height(dst);

	if (w <= 0 || h <= 0)
		return;
	grwl_touch(y, y + h);
	for (i = 0; i < 4; i++) {
		if (b[i].x1 < 0)
			b[i].x1 = 0;
		if (b[i].y1 < 0)
			b[i].y1 = 0;
		if (b[i].x2 > dw)
			b[i].x2 = dw;
		if (b[i].y2 > dh)
			b[i].y2 = dh;
		if (b[i].x1 < b[i].x2 && b[i].y1 < b[i].y2)
			pixman_image_fill_boxes(PIXMAN_OP_SRC, dst, &c, 1, &b[i]);
	}
}
