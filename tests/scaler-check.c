#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pixman.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif
#define WAYLAND 1
void grwl_touch(int a, int b) {}
#define GRWL_TEST
/* what grwl.h has around these: no background put off, no text to come */
static int grwl_textover;
static int grwl_pending(int y, int *x1, int *x2, uint32_t *c) { return 0; }
/* the routines themselves, cut out of wl-port/grwl.h by run.sh */
#include "bin/scaler.h"

static void fill(uint32_t *s, int pw, int ph, int kind) {
	int x, y;
	for (y = 0; y < ph; y++) for (x = 0; x < pw; x++)
		s[y * pw + x] = 0xff000000 | (kind == 0 ? ((x / 40 + y / 40) % 2 ? 0xfff0f0 : 0x201060) ^ (rand() & 0x0f0f0f)
			: kind == 1 ? (y % 5 < 4 ? 0xff7a8a : 0x231f1a)   /* rows of small letters: 4 lit, 1 dark */
			: 0xff7a8a);                                         /* flat */
}
int main(void) {
	int pw = 640, ph = 480, kind, x, y, c, i, j, bad = 0;
	uint32_t *s = malloc(pw * ph * 4);
	srand(7);
	for (kind = 0; kind < 3; kind++) {
		int sizes[4][2] = { { 900, 700 }, { 427, 331 }, { 213, 197 }, { 640, 480 } }, z;
		fill(s, pw, ph, kind);
		for (z = 0; z < 4; z++) {
			int dw = sizes[z][0], dh = sizes[z][1]; long worst = 0, most = z == 3 ? 0 : z == 0 ? 2 : 1; double sum = 0;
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
			if (worst > most) {
				printf("scaler-check: more than %ld\n", most);
				bad = 1;
			}
		}
	}
	if (!bad)
		puts("scaler-check: ok");
	return bad;
}
