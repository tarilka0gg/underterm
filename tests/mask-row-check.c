#ifdef __SSE2__
#include <emmintrin.h>
#endif
/* wmaskrow_avx2 (wl-port/shim.c) against wblend: every coverage, colour and
 * colour under it, every length, and nothing touched past a row's end; and
 * grwl_over_row_const (wl-port/grwl.h), past the cache or not, against
 * painting the colour and putting each pixel on it */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bin/mask-row.h"
int
main(void)
{
	int i, n;
#ifdef WMASK_AVX2
	uint32_t p[40], q[40], f, d, a;
	unsigned char m[40];

	if (!__builtin_cpu_supports("avx2"))
		return puts("mask-row-check: no AVX2 here"), 0;
	for (f = 0; f < 256; f++)
		for (d = 0; d < 256; d++)
			for (a = 0; a < 256; a += 8) {
				uint32_t fg = 0xff000000 | f << 16 | (255 - f) << 8 | (f ^ 0x55);
				for (i = 0; i < 8; i++) {
					p[i] = q[i] = 0xff000000 | d << 16 | (d ^ 0xaa) << 8 | (255 - d);
					m[i] = a + i;
					if (m[i])
						q[i] = wblend(fg, q[i], m[i]);
				}
				wmaskrow_avx2(p, m, 8, fg);
				if (memcmp(p, q, 32))
					return printf("mask-row-check: colour %u over %u, %u\n", f, d, a), 1;
			}
	for (n = 0; n <= 32; n++) {
		for (i = 0; i < 40; i++) {
			p[i] = q[i] = 0x12345678u * (i + 1);
			m[i] = i % 3 ? i * 37 : 0;
			if (i < n && m[i])
				q[i] = wblend(0xffc08040, q[i] | 0xff000000, m[i]);
		}
		wmaskrow_avx2(p, m, n, 0xffc08040);
		if (memcmp(p, q, sizeof(p)))
			return printf("mask-row-check: length %d\n", n), 1;
	}
#endif
	static uint32_t s[128], u[136], v[136];
	int from, past, r;

	for (r = 0; r < 20000; r++) {
		uint32_t c = 0xff000000 | r * 2654435761u >> 8;

		from = r % 8;
		n = r / 8 % 121;
		past = r / 16 % 2;
		for (i = 0; i < 136; i++)
			u[i] = v[i] = 0x55555555;
		for (i = 0; i < n; i++) {
			uint32_t al = r % 3 ? rand() % 256 : rand() % 3 * 127 + rand() % 2;

			s[i] = al << 24 | rand() % (al + 1) << 16 | rand() % (al + 1) << 8 | rand() % (al + 1);
			u[from + i] = c;
			grwl_put(u + from + i, s[i]);
		}
		grwl_over_row_const(v + from, s, n, 0, c, past);
		if (memcmp(u, v, sizeof(u)))
			return printf("mask-row-check: a row of %d from %d, past %d\n", n, from, past), 1;
	}
	puts("mask-row-check: ok");
	return 0;
}
