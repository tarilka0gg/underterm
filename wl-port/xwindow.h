/* a buffer the compositor shows the window from */
typedef struct {
	struct wl_buffer *buf; /* its first bufh pixel rows */
	int bufh;
	uint32_t *data; /* NULL: there is no such buffer */
	int have;      /* pixel rows it has been given memory for */
	size_t size;
	int fd;        /* that memory */
	/* the same memory for the compositor's GPU to read (see wdirect) */
	struct zwp_linux_buffer_params_v1 *dmareq;
	struct wl_buffer *dma;
	int dmafd, dmah; /* ... and its pixel rows */
	int busy;      /* the compositor has it */
	pixman_image_t *img; /* the same memory, to draw in */
	uchar *stale;  /* its pixel rows that are not the latest picture */
	int nstale;
	/* its pixel rows are of the one colour plainc from plainx on (unknown
	 * is the row's end): that much needs no copying to a row that ends
	 * the same way */
	int *plainx;
	uint32_t *plainc;
} WBuf;

/* the memory of a buffer the window had at another size (wbufold) */
typedef struct {
	uint32_t *data; /* NULL: none */
	size_t size;
	size_t had;    /* bytes of it that are there */
	int fd;
	struct wl_buffer *buf;
	int busy;      /* the compositor still shows it */
} WMem;

/* a program's picture as the compositor shows it (see xlayer) */
typedef struct {
	dev_t dev;     /* that memory */
	ino_t ino;
	struct zwp_linux_buffer_params_v1 *req;
	struct wl_buffer *buf;
	int w, h;
	int busy;
	double used;
} LBuf;

typedef struct {
	struct wl_display *dpy;
	Colormap cmap;
	pixman_image_t *buf; /* the picture being drawn: that of back */
	GlyphFontSpec *specbuf; /* font spec buffer used for rendering */
	Draw draw;
	Visual *vis;
	int scr;
	int isfixed; /* is fixed geometry? */
	int l, t; /* left and top offset */
	int gm; /* geometry mask */

	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_subcompositor *subcompositor;
	struct wl_shm *shm;
	struct zwp_linux_dmabuf_v1 *dmabuf;
	struct zwp_linux_dmabuf_feedback_v1 *dmafb;
	int direct;    /* it may be used: -1 not known yet */
	int covers;    /* full screen or maximized */
	int stream;    /* large frames in a row */
	double streamt;
	struct wl_seat *seat;
	struct xdg_wm_base *wmbase;
	struct zxdg_decoration_manager_v1 *decomgr;
	struct ext_background_effect_manager_v1 *blurmgr;
	struct ext_background_effect_surface_v1 *blur;
	int blurred;
	int blurcap;   /* the desktop says it can blur (ext-background-effect) */
	struct wp_viewporter *viewporter;
	struct wp_fractional_scale_manager_v1 *fracmgr;
	struct wl_data_device_manager *ddm;
	struct zwp_primary_selection_device_manager_v1 *psm;
	struct wp_cursor_shape_manager_v1 *shapemgr;

	struct wl_surface *surface;
	struct xdg_surface *xsurface;
	struct xdg_toplevel *toplevel;
	struct wp_viewport *viewport;
	struct wp_fractional_scale_v1 *fracscale;
	struct zxdg_toplevel_decoration_v1 *deco;
	uchar *unseen; /* rows not in the compositor's copy of the window */
	struct wl_callback *framecb; /* a frame is with the compositor */
	struct wl_keyboard *keyboard;
	struct wl_pointer *pointer;
	struct wp_cursor_shape_device_v1 *shapedev;
	struct wl_cursor_theme *cursortheme;
	struct wl_surface *cursorsurface;
	struct wl_data_device *dd;
	struct wl_data_source *clipsrc;   /* we hold the clipboard */
	struct wl_data_offer *seloffer;   /* someone else's clipboard */
	struct wl_data_offer *dndoffer;
	int inside; /* the pointer is over the window */
	/* the key being handled: without Shift, in the first layout, and
	 * whether it is pressed (1) or repeats (2), for the kitty protocol */
	KeySym kunshifted, kbase, klatin;
	int ktype;
	struct timespec keyat;  /* the last key pressed */
	/* the input method (text-input-v3): what it is composing, shown at the
	 * cursor (spotx, spoty), and what it sent and is not yet done */
	struct zwp_text_input_manager_v3 *timgr;
	struct zwp_text_input_v3 *ti;
	int tion, spotx, spoty, prerow;
	char *preedit, *nextpreedit, *nextcommit;
	struct zwp_primary_selection_device_v1 *psd;
	struct zwp_primary_selection_source_v1 *prisrc;
	struct zwp_primary_selection_offer_v1 *prioffer;

	struct xkb_context *xkb;
	struct xkb_keymap *keymap;
	struct xkb_state *xstate;
	struct xkb_compose_table *ctable;
	struct xkb_compose_state *cstate;
	int repfd;              /* the timer of key repeat */
	struct wl_callback *repcb; /* asked before a key repeats, and when */
	struct timespec repasked;
	int repagain;           /* for the second time */
	int rate, delay;
	xkb_keycode_t repkey;
	uint mods;              /* the modifiers held, as X masks */
	uint btnmask;           /* the buttons held, as X masks */
	uint32_t serial;        /* of the last key or button */
	uint32_t ptrserial;
	int px, py;             /* the pointer, in pixels of the window */
	int ptrmotion;          /* motion without a button is wanted */
	double axis, smooth;    /* scrolling not yet turned into wheel steps */
	int axis120, wheel;

	int scale;              /* pixels to a unit of the compositor, in 120ths */
	int lw, lh;             /* the size in units of the compositor */
	int lwhole;             /* the height with a title bar of ours */
	int given;              /* ... which the compositor chose */
	int pw, ph;             /* the size of a configure not yet acknowledged */
	int resizing;           /* the user is at it with the mouse */
	int configured;
	int cols, rows;
	int ttyup;
	int need;               /* something happened that may need drawing */
	int wantdraw;           /* a draw was put off until the compositor is ready */
	/* the layer over the window with a program's picture */
	uint32_t keycode; /* of the key that went down last */
	struct wl_surface *laysurface;
	struct wl_subsurface *laysub;
	struct wp_viewport *layport;
	LBuf lbufs[16];
	LBuf *lay;              /* what it shows; NULL: it is not there */
	int laychange;          /* since the last frame */
	WBuf bufs[4];
	WBuf *front;            /* the buffer the compositor has: the latest picture */
	WBuf *back;             /* the buffer drawn in */
	WMem mem[2];
	int memw;               /* the width of the buffers there are */
	int resting;            /* the picture was let go (wlrest, wlgive) */
	/*
	 * Of the window's pixel rows only the first band have a picture: those
	 * under them are of the colour blank and nothing else, as most of a
	 * window is until it fills up. The picture is then in a layer (top) and
	 * the window under it a single pixel of that colour (dot).
	 */
	int band;
	uint32_t blank;
	uint32_t tint;          /* the dot's colour when it is the background (tinted) */
	int sent;               /* the band the compositor has: 0 none of use */
	struct wl_surface *topsurface;
	struct wl_subsurface *topsub;
	struct wp_viewport *topport;
	int topon;              /* the layer shows something */
	struct wl_buffer *dot;
	uint32_t dotcolor;
	int doton;              /* the window itself shows the dot */
	struct wl_buffer *gave; /* the picture in the layer that is the
	                         * compositor's alone (wlgive) */
	int giving;             /* wlgive waits for the compositor's answer */
	uchar *dmg;             /* pixel rows changed since the last frame */
	uchar *same;            /* rows drawn, but as they were (wlwake) */
	int dmgany;
} XWindow;

/* The layer under the window with the picture behind the text (wallpaper). */
static struct {
	struct wl_surface *s;
	struct wl_subsurface *sub;
	struct wp_viewport *port;
	struct wl_buffer *buf; /* kept: it is attached again for each size */
	int busy;              /* the compositor reads it */
	char *asked;           /* by a program (OSC 1337); NULL: the setting */
	char *shown;           /* the file it is from */
	int byasked;           /* ... which a program asked for */
	struct timespec mtime;
	int change;            /* another was asked for */
} wall;
