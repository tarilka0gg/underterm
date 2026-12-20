typedef struct {
	void *dpy;
	Colormap cmap;
	pixman_image_t *buf; /* the picture of the window, drawn in */
	uint32_t *px;        /* ... its pixels, which the app shows */
	GlyphFontSpec *specbuf; /* font spec buffer used for rendering */
	Draw draw;
	Visual *vis;
	int scr;
	int isfixed; /* is fixed geometry? */
	int l, t; /* left and top offset */
	int gm; /* geometry mask */

	int shown;   /* the app has a surface for it */
	int inside;  /* the pointer is over the window (never: touch) */
	/* the key being handled: without Shift, in the first layout, and
	 * whether it is pressed (1) or repeats (2), for the kitty protocol */
	KeySym kunshifted, kbase;
	int ktype;
	uint mods;              /* the modifiers held, as X masks */
	int px0, py0;           /* where a touch went down */
	int ptrmotion;          /* motion without a button is wanted */
	double scrolled;        /* pixels dragged not yet a whole row */
	int scale;              /* pixels to a unit, in 120ths (always 120) */
	int cols, rows;
	int need;               /* something happened that may need drawing */
	uchar *dmg;             /* pixel rows changed since the last frame */
	int dmgany;
	char *preedit;          /* what the keyboard is composing, at the cursor */
	int spotx, spoty, prerow;
} XWindow;
