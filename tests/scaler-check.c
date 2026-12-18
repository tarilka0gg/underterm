#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pixman.h>
#define WAYLAND 1
void grwl_touch(int a, int b) {}
#define GRWL_TEST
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

static void fill(uint32_t *s, int pw, int ph, int kind) {
	int x, y;
	for (y = 0; y < ph; y++) for (x = 0; x < pw; x++)
		s[y * pw + x] = 0xff000000 | (kind == 0 ? ((x / 40 + y / 40) % 2 ? 0xfff0f0 : 0x201060) ^ (rand() & 0x0f0f0f)
			: kind == 1 ? (y % 5 < 4 ? 0xff7a8a : 0x231f1a)   /* rows of small letters: 4 lit, 1 dark */
			: 0xff7a8a);                                         /* flat */
}
int main(void) {
	int pw = 640, ph = 480, kind, x, y, c, i, j;
	uint32_t *s = malloc(pw * ph * 4);
	srand(7);
	for (kind = 0; kind < 3; kind++) {
		int sizes[3][2] = { { 900, 700 }, { 427, 331 }, { 213, 197 } }, z;
		fill(s, pw, ph, kind);
		for (z = 0; z < 3; z++) {
			int dw = sizes[z][0], dh = sizes[z][1]; long worst = 0; double sum = 0;
			uint32_t *d = calloc(dw * dh, 4), *r = calloc(dw * dh, 4);
			pixman_image_t *src = pixman_image_create_bits(PIXMAN_a8r8g8b8, pw, ph, s, pw * 4);
			pixman_image_t *dst = pixman_image_create_bits(PIXMAN_x8r8g8b8, dw, dh, d, dw * 4);
			pixman_image_t *ref = pixman_image_create_bits(PIXMAN_x8r8g8b8, dw, dh, r, dw * 4);
			double xs = (double)pw / dw, ys = (double)ph / dh;
			grwl_scale(dst, src, pw, ph, xs, ys, 0, 0, 0, 0, dw, dh);
			if (xs < 1) {
				pixman_transform_t t; pixman_transform_init_scale(&t, pixman_double_to_fixed(xs), pixman_double_to_fixed(ys));
				pixman_image_set_transform(src, &t); pixman_image_set_filter(src, PIXMAN_FILTER_BILINEAR, NULL, 0); pixman_image_set_repeat(src, PIXMAN_REPEAT_PAD);
				pixman_image_composite32(PIXMAN_OP_OVER, src, NULL, ref, 0, 0, 0, 0, 0, 0, dw, dh);
			} else {
				for (y = 0; y < dh; y++) for (x = 0; x < dw; x++) {
					double acc[3] = { 0, 0, 0 }, area = 0, x0 = x * xs, x1 = x0 + xs, y0 = y * ys, y1 = y0 + ys;
					for (j = (int)y0; j < ph && j < y1; j++) for (i = (int)x0; i < pw && i < x1; i++) {
						double w = ((i + 1 < x1 ? i + 1 : x1) - (i > x0 ? i : x0)) * ((j + 1 < y1 ? j + 1 : y1) - (j > y0 ? j : y0));
						for (c = 0; c < 3; c++) acc[c] += w * (s[j * pw + i] >> (c * 8) & 255);
						area += w;
					}
					r[y * dw + x] = 0xff000000 | (uint32_t)(acc[2] / area + 0.5) << 16 | (uint32_t)(acc[1] / area + 0.5) << 8 | (uint32_t)(acc[0] / area + 0.5);
				}
			}
			for (i = 0; i < dw * dh; i++) for (c = 0; c < 24; c += 8) { long e = labs((long)(d[i] >> c & 255) - (long)(r[i] >> c & 255)); if (e > worst) worst = e; sum += e; }
			/* how even the rows are: a flat or finely striped source must not come out in bands */
			long lo = 255, hi = 0; for (y = 2; y < dh - 2; y++) { long g = d[y * dw + dw / 2] >> 8 & 255; if (g < lo) lo = g; if (g > hi) hi = g; }
			printf("picture %d to %dx%d (%s): worst channel difference %ld, mean %.3f; green down the middle %ld..%ld\n", kind, dw, dh, xs < 1 ? "vs pixman bilinear" : "vs exact mean", worst, sum / (dw * dh * 3), lo, hi);
		}
	}
	return 0;
}
