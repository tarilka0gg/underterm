/* When what a program sent is drawn (settle.h), with a clock of its own. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#define MAX(a, b) ((a) < (b) ? (b) : (a))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
static double minlatency = 2, maxlatency = 33;
#include "settle.h"

static int bad;
#define OK(c) do { if (!(c)) { printf("settle.c:%d: %s\n", __LINE__, #c); bad++; } } while (0)

static double t = 1000;       /* the time */
static int draws, early;

/* An update in n pieces, gap ms apart, the last marked as its end if sync;
 * then nothing for a while. Returns how long after its last piece it was
 * drawn. */
static double
update(int n, double gap, int sync, int key)
{
	double w = 0, last = 0;
	int i, drawn = 0;

	for (i = 0; i < n; i++) {
		if (i && w <= gap) { /* no more came in time */
			t += MAX(w, 0);
			draws++, early++;
			settled();
			t += gap - MAX(w, 0);
		} else if (i) {
			t += gap;
		}
		w = settle(t, t + 0.01, 100, sync ? (i == n - 1 ? 2 : 1) : 0, 0, key);
		if (sync && i < n - 1)
			w = 1000; /* (tsyncwait) */
		last = t += 0.01;
		drawn = 0;
	}
	if (!drawn) {
		t += MAX(w, 0);
		draws++;
		settled();
	}
	w = t - last;
	t += 20;
	return w;
}

int
main(void)
{
	double w, end, cap;
	int i, n;

	/* nothing is known of the program: minlatency; then it is learned */
	OK(update(1, 0, 0, 0) > 1.99);
	for (i = 0; i < 20; i++)
		w = update(1, 0, 0, 0);
	OK(w <= PAUSEMIN + 0.01);

	/* updates in pieces: one is drawn too early, not the next ones */
	early = 0;
	for (i = 0; i < 100; i++)
		w = update(4, 0.7, 0, 0);
	OK(early == 1);
	OK(w > 0.7 && w < 1.1);
	/* ... also when only one in five pauses */
	for (i = 0; i < 100; i++)
		w = update(i % 5 ? 1 : 2, 0.7, 0, 0);
	OK(early == 1);
	/* ... and what it learned is forgotten after a while */
	for (i = 0; i < 60; i++)
		w = update(1, 0, 0, 0);
	OK(w <= PAUSEMIN + 0.01);
	/* a pause longer than minlatency is the end of an update */
	for (i = 0; i < 20; i++)
		w = update(2, 5, 0, 0);
	OK(w <= PAUSEMIN + 0.01);

	/* the end is marked: at once, whatever the pauses before it */
	for (i = 0; i < 5; i++)
		OK(update(5, 1.5, 1, 0) < 0.001);
	/* more comes soon after the marked end: that is waited for */
	for (i = 0; i < 3; i++) {
		w = settle(t, t, 50, 2, 0, 0);
		t += MAX(w, 0);
		if (w < 0.4) {
			settled();
			t += 0.4 - MAX(w, 0);
			settle(t, t, 5, 0, 0, 0);
		}
		settled();
		t += 20;
	}
	OK(settle(t, t, 50, 2, 0, 0) > 0.4);
	settled();
	t += 20;
	/* ... after a short one, not after the rest of the update, however it
	 * comes: a key too is answered in these two parts */
	for (i = 0; i < 20; i++) {
		w = settle(t, t, 38, 2, 0, i % 2);
		OK(w > 1.5 || i == 0);
		t += 1.5;
		OK(settle(t, t, 4000, 1, 0, 0) <= minlatency);
		t += 0.5;
		OK(settle(t, t, 2000, 2, 0, 0) == 0);
		settled();
		t += 20;
	}

	/* events: at once, a new size: when the program has answered */
	OK(settle(t, t, 0, 0, 1, 0) <= 0);
	settled();
	OK(settle(t, t, 0, 0, 2, 0) == minlatency);
	/* something else woke the loop: the rest of the wait */
	OK(settle(t + 0.5, t + 0.5, 0, 0, 0, 0) == minlatency - 0.5);
	settled();
	OK(settle(t, t, 0, 0, 0, 0) <= 0);
	t += 20;

	/* the echo of a key: at once; a line coloured anew: soon */
	for (i = 0; i < 100; i++)
		update(3, 1.5, 0, 0);
	OK(settle(t, t, 5, 0, 0, 1) <= 0);
	settled();
	t += 20;
	w = settle(t, t, 200, 0, 0, 1);
	OK(w > 0 && w <= 0.3);
	settled();
	t += 20;
	OK(settle(t, t, 2000, 0, 0, 1) > 1);
	settled();
	t += 20;

	/* output without an end: drawn before maxlatency, not much more often */
	for (i = 0; i < 100; i++)
		update(1, 0, 0, 0);
	for (n = 0, end = t + 2000; t < end; t += 0.15 + (rand() % 100) / 100.0) {
		if (upd.drawing && t >= upd.until) {
			settled();
			n++;
		}
		if (settle(t, t, 4096, 0, 0, 0) <= 0) {
			settled();
			n++;
		}
	}
	OK(n >= 2000 / 33 && n < 200);
	settled();
	t += 20;

	/* never later than minlatency and maxlatency say */
	for (i = 0; i < 200000; i++) {
		int bytes = rand() % 4 ? rand() % 3000 : 0, s = rand() % 8;

		w = settle(t, t + 0.02, bytes, s > 2 ? 0 : s, rand() % 5 ? 0 : 1 + rand() % 2,
				rand() % 3 == 0);
		cap = (maxlatency - (t + 0.02 - upd.start)) / maxlatency * minlatency;
		if (upd.drawing && w > cap + 1e-9) {
			OK(!"waits too long");
			break;
		}
		if (w <= 0 || rand() % 4 == 0)
			settled();
		t += rand() % 400 / 100.0;
	}

	/* minlatency 0: no wait for anything */
	minlatency = 0;
	settled();
	OK(update(1, 0, 0, 0) <= 0.001);
	OK(settle(t, t, 0, 0, 2, 0) <= 0);
	if (!bad)
		printf("settle: all as expected\n");
	return bad != 0;
}
