/*
 * When what a program sent is drawn.
 *
 * An update of the screen comes in pieces with short pauses between them. A
 * picture drawn in such a pause shows half of it, and one drawn long after
 * the last piece is late. How long the pauses are is learned from the
 * program: the longest one of late, and a little more, is waited, from the
 * start and at most minlatency. More that comes soon after a drawing shows
 * that it was too early, and is learned from as well.
 *
 * It is learned apart for three kinds of what came last:
 * 0: nothing tells whether it is all;
 * 1: its end was marked (mode 2026), and it is short: some programs send the
 *    cursor's part of an update by itself, before the rest;
 * 2: its end was marked, and it is not: drawn at once, as a rule.
 */
#define TIMEMS(t) ((t).tv_sec * 1e3 + (t).tv_nsec / 1e6)
#define PAUSEMIN 0.2  /* the shortest wait for an end that is not marked */

static struct {
	int drawing;      /* something came that is not drawn yet */
	double start;     /* when it began to (all times in ms) */
	double last;      /* when the last of it was read */
	double until;     /* when it is drawn if no more comes */
	size_t got;       /* how much of it the program sent */
	int kind;         /* of what came last */
	int echo;         /* a key was pressed just before */
	int open;         /* its end will be marked */
	double pause[3];  /* the longest of late, after each kind */
	double longest;   /* and in this update, after kind 0 */
	int pauses[3];    /* the program does pause: not forgotten soon */
	int drawn;        /* the kind drawn last, or -1 */
} upd = { .pause = { -1, 0, 0 }, .drawn = -1, .last = -1e9 };

/*
 * How long to wait for more before drawing, in ms; not above 0: draw now.
 * The loop woke up at `woke` and has read n bytes until `now` (sync tells
 * what they said, see tsyncstate); ev: something other than output is to be
 * drawn, 2: a new size, which the program will answer to. key: a key was
 * pressed just before.
 */
static double
settle(double woke, double now, size_t n, int sync, int ev, int key)
{
	double gap = woke - upd.last, w;
	int k;

	if (!n && !ev)
		return upd.drawing ? upd.until - now : 0;
	if (!upd.drawing) {
		upd.drawing = 1;
		upd.start = woke;
		upd.echo = key;
		upd.got = 0;
		upd.kind = 0;
		upd.longest = 0;
	}
	if (upd.pause[0] < 0)
		upd.pause[0] = minlatency;
	if (n) {
		k = upd.got ? upd.kind : upd.drawn;
		if (gap < minlatency && !upd.open && k >= 0) {
			if (upd.got && k == 0) {
				upd.longest = MAX(upd.longest, gap);
			} else {
				upd.pause[k] = MAX(upd.pause[k], gap);
				upd.pauses[k] = 1;
			}
		}
		upd.got += n;
		upd.last = now;
		upd.open = sync == 1;
		if (upd.kind || sync == 2)
			upd.kind = upd.got <= 256 ? 1 : 2;
	}

	w = upd.pause[upd.kind];
	w = upd.kind && w < 0.05 ? 0 : MAX(w * 1.25 + 0.1, PAUSEMIN);
	w = MIN(w, minlatency);
	/*
	 * The answer to a key is a few bytes: an echo is all there is, a line
	 * coloured anew is written in one go or close to it.
	 */
	if (upd.echo && !upd.kind && upd.got <= 256)
		w = upd.got > 32 ? MIN(w, 0.3) : 0;
	if (!upd.got)
		w = ev > 1 ? minlatency : 0;
	/* output without a pause is drawn after maxlatency, and the closer
	 * to it, the shorter the pause that will do */
	w = MIN(w, (maxlatency - (now - upd.start)) / maxlatency * minlatency);
	upd.until = now + w;
	return w;
}

/* It was drawn (or, with the last frame not shown yet, will be). */
static void
settled(void)
{
	int k = upd.kind;

	if (upd.drawing && upd.got) {
		if (upd.echo && !k && upd.got <= 256) {
			upd.drawn = -1;
		} else {
			upd.drawn = k;
			if (upd.longest > PAUSEMIN)
				upd.pauses[0] = 1;
			if (upd.pause[k] < PAUSEMIN)
				upd.pauses[k] = 0;
			/* not every update of a program that pauses does */
			upd.pause[k] = MAX(k ? 0 : upd.longest,
					upd.pause[k] * (upd.pauses[k] ? 0.95 : 0.8));
		}
	}
	upd.drawing = 0;
}
