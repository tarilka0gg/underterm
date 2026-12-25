/*
 * Plays recordings of real programs (bench/recordings/README.md has their
 * format) and makes frames as the keeper does: when there is nothing more to
 * read a frame goes at once, while output keeps coming at most one in
 * `pace` ms. Prints the bytes the program wrote and those of the frames, both
 * also compressed (one stream, flushed for each frame, or each chunk of
 * output), and how long frame_make took.
 *
 *   frame-bench [-p PACE] [-n PUSH] [-r ROUNDS] [-o DIR] FILE...
 *
 * -o: the frames of the first round go to DIR/NAME.frames, each as its time
 * (f64, ms), its length (u32) and its bytes.
 */
#define _GNU_SOURCE
#include <locale.h>
#include <zlib.h>
#include "../../term.c"
#include "../../rowcolumn_diacritics_helpers.c"
#include "frame-front.h"
#include "../frame.c"

typedef struct {
	double at; /* ms */
	uint32_t n;
	char *p;
} Chunk;

static double
now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static int
less(const void *a, const void *b)
{
	double d = *(double *)a - *(double *)b;

	return (d > 0) - (d < 0);
}

static size_t
squeezed(z_stream *z, const void *p, size_t n)
{
	static unsigned char o[1 << 20];
	size_t sum = 0;

	z->next_in = (void *)p;
	z->avail_in = n;
	do {
		z->next_out = o;
		z->avail_out = sizeof(o);
		deflate(z, Z_SYNC_FLUSH);
		sum += sizeof(o) - z->avail_out;
	} while (!z->avail_out);
	return sum;
}

int
main(int argc, char **argv)
{
	static double took[1 << 20], size[1 << 20];
	double pace = 8, last, t, t0, parse;
	int push = 0, rounds = 5, c, cols, rows, kind, i, k, w, nchunk, frames, full, round;
	size_t raw, bytes, zraw, zbytes;
	uint64_t us;
	uint32_t n;
	Chunk *chunk;
	FrameInfo fi;
	Shadow *s;
	Buf out = { 0 };
	FILE *f, *keep = NULL;
	const char *dir = NULL;
	char name[4096];

	setlocale(LC_CTYPE, "C.UTF-8");
	while ((c = getopt(argc, argv, "p:n:r:o:")) != -1) {
		if (c == 'p')
			pace = atof(optarg);
		else if (c == 'n')
			push = atoi(optarg);
		else if (c == 'r')
			rounds = atoi(optarg);
		else if (c == 'o')
			dir = optarg;
		else
			return 2;
	}
	cmdfd = open("/dev/null", O_RDWR);
	selinit();
	printf("%-14s %9s %9s %6s %9s %8s %7s %7s %7s %7s %8s %8s\n", "", "output", "deflated", "frames", "bytes",
	       "deflated", "median", "p95", "largest", "us med", "us p95", "us max");
	for (; optind < argc; optind++) {
		if (!(f = fopen(argv[optind], "rb")) || fscanf(f, "utrec 1 %d %d", &cols, &rows) != 2 || fgetc(f) != '\n')
			return fprintf(stderr, "%s: no recording\n", argv[optind]), 1;
		chunk = NULL;
		nchunk = 0;
		raw = zraw = 0;
		while ((kind = fgetc(f)) != EOF && fread(&us, 8, 1, f) && fread(&n, 4, 1, f)) {
			char *p = xmalloc(n + 1);

			if (fread(p, 1, n, f) != n)
				break;
			if (kind != 'o') {
				free(p);
				continue;
			}
			if (!(nchunk & (nchunk + 1)))
				chunk = xrealloc(chunk, 2 * (nchunk + 1) * sizeof(*chunk));
			chunk[nchunk++] = (Chunk){ us / 1e3, n, p };
			raw += n;
		}
		fclose(f);
		if (dir) {
			snprintf(name, sizeof(name), "%s/%s.frames", dir, basename(argv[optind]));
			if (!(keep = fopen(name, "wb")))
				return perror(name), 1;
		}
		for (frames = round = 0; round < rounds; round++) {
			z_stream z = { 0 }, zr = { 0 };

			deflateInit2(&z, 6, Z_DEFLATED, -15, 8, 0);
			deflateInit2(&zr, 6, Z_DEFLATED, -15, 8, 0);
			n = term.histgen;
			tnew(cols, rows);
			term.histgen = n + 1; /* (hline knows rows of the terminal before by it) */
			frontreset();
			s = shadow_new();
			bytes = zbytes = zraw = full = 0;
			parse = 0;
			last = -1e9;
			for (i = 0; i < nchunk; i++) {
				t0 = now();
				for (k = 0; k < (int)chunk[i].n; k += w ? w : (int)chunk[i].n)
					w = twrite(chunk[i].p + k, chunk[i].n - k, 0);
				parse += now() - t0;
				if (!round)
					zraw += squeezed(&zr, chunk[i].p, chunk[i].n);
				/* the time at which a frame is due; more output before that goes into it */
				t = MAX(chunk[i].at, last + pace);
				if (i + 1 < nchunk && chunk[i+1].at <= t)
					continue;
				last = t;
				out.n = 0;
				t0 = now();
				k = frame_make(s, push, &out, &fi);
				t0 = now() - t0;
				if (!k)
					continue;
				if (frames < (int)LEN(took))
					took[frames] = t0, size[frames++] = out.n;
				if (keep && !round) {
					n = out.n;
					fwrite(&t, 8, 1, keep);
					fwrite(&n, 4, 1, keep);
					fwrite(out.p, 1, n, keep);
				}
				full += fi.full;
				bytes += out.n;
				zbytes += squeezed(&z, out.p, out.n);
			}
			shadow_free(s);
			deflateEnd(&z);
			deflateEnd(&zr);
			if (!round)
				us = zraw;
		}
		if (keep)
			fclose(keep);
		qsort(took, frames, sizeof(*took), less);
		qsort(size, frames, sizeof(*size), less);
		printf("%-14s %9zu %9zu %6d %9zu %8zu %7.0f %7.0f %7.0f %7.1f %8.1f %8.1f   core %.0f MB/s%s\n",
		       strrchr(argv[optind], '/') ? strrchr(argv[optind], '/') + 1 : argv[optind], raw, (size_t)us,
		       frames / rounds, bytes, zbytes, size[frames/2], size[frames*95/100], size[frames-1],
		       took[frames/2], took[frames*95/100], took[frames-1], raw / parse, full > 1 ? "   (full ones again!)" : "");
		for (i = 0; i < nchunk; i++)
			free(chunk[i].p);
		free(chunk);
	}
	return 0;
}
