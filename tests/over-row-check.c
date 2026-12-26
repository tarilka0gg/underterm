#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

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

static inline void
grwl_put(uint32_t *o, uint32_t px)
{
	uint32_t a = px >> 24;

	if (a == 255)
		*o = px;
	else if (a)
		*o = 0xff000000 | (px + grwl_lerp(*o, 0, a + (a >> 7)));
}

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

static uint32_t rnd(void){ static uint64_t z=88172645463325252ull; z^=z<<13; z^=z>>7; z^=z<<17; return z>>16; }
int main(void){
  enum { N = 1031 };
  static uint32_t s[N], a[N], b[N]; long bad=0, runs=0; int solid, mode, i, t;
  for (t=0;t<20000;t++) { mode=t%5; solid = (t%7==0) ? 0xff000000 : 0;
    for (i=0;i<N;i++) { uint32_t al = mode==0?255: mode==1?0: mode==2?(rnd()&255): mode==3?((i/9)%3==0?255:(i/9)%3==1?0:rnd()&255):(rnd()%3==0?255:rnd()&255);
      uint32_t r=(rnd()&255)*al/255, g=(rnd()&255)*al/255, bl=(rnd()&255)*al/255;
      s[i]=al<<24|r<<16|g<<8|bl; a[i]=b[i]=(t%3?0xff000000:(rnd()&0xff)<<24)|(rnd()&0xffffff); }
    int n = 1 + rnd()%N;
    for (i=0;i<n;i++) grwl_put(a+i, s[i]|solid);
    grwl_over_row(b, s, n, solid);
    for (i=0;i<N;i++) if (a[i]!=b[i]) { if (bad<3) printf("diff t=%d i=%d n=%d src %08x ref %08x got %08x\n",t,i,n,s[i],a[i],b[i]); bad++; }
    runs++; }
  printf("%ld rows compared, %ld differing pixels\n", runs, bad);
  { static uint32_t S[720*400], D[720*400]; for (i=0;i<720*400;i++){ uint32_t al=160+(rnd()%96); S[i]=al<<24|((rnd()&255)*al/255)<<16|((rnd()&255)*al/255)<<8|((rnd()&255)*al/255); D[i]=0xff231f1a; }
    struct timespec t0,t1; int f; clock_gettime(CLOCK_MONOTONIC,&t0); for (f=0;f<300;f++) for (i=0;i<400;i++) grwl_over_row(D+i*720,S+i*720,720,0); clock_gettime(CLOCK_MONOTONIC,&t1);
    double v=(t1.tv_sec-t0.tv_sec)*1e3+(t1.tv_nsec-t0.tv_nsec)/1e6; clock_gettime(CLOCK_MONOTONIC,&t0); for (f=0;f<300;f++) for (i=0;i<720*400;i++) grwl_put(D+i,S[i]); clock_gettime(CLOCK_MONOTONIC,&t1);
    double sc=(t1.tv_sec-t0.tv_sec)*1e3+(t1.tv_nsec-t0.tv_nsec)/1e6; printf("720x400 frame, half-clear pixels: row routine %.3f ms, pixel by pixel %.3f ms\n", v/300, sc/300); }
  return bad!=0; }
