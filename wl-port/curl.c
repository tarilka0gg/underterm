/* Draws an undercurl. `h` is the total height, including line thickness. */
static void
xdrawundercurl(Draw draw, Color *color, int x, int y, int w, int h, int thick)
{
	int yoffset = thick / 2;
	int segh = MAX(1, h - thick);
	/* every segment at 45 degrees, as x.c draws it */
	int wavelen = MAX(1, segh * 2);
	int th = MAX(1, (int)lroundf(thick * 1.4f));
	int px, phase, cy, top, bot;

	for (px = x; px < x + w; px++) {
		phase = px % wavelen;
		cy = y + yoffset + (phase <= segh ? phase : wavelen - phase);
		top = MAX(cy - th / 2, y);
		bot = MIN(cy - th / 2 + th, y + h);
		if (top < bot)
			XftDrawRect(draw, color, px, top, 1, bot - top);
	}
}
