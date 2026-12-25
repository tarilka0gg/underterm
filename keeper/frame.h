/*
 * The frame maker: what takes a client from the screen it shows to the one
 * the session has now, as escape sequences from a closed list. The contract
 * is notes/design.md, sections 4 and 5; how it is done is in frame.c.
 */
#ifndef UT_FRAME_H
#define UT_FRAME_H

#include <stddef.h>
#include <stdint.h>

#ifndef UT_PLACE /* (as in term.h) */
#define UT_PLACE
typedef struct { uint32_t row; int x; } Place;                       /* a cell of the main screen or the scrollback */
#endif

typedef struct { unsigned char *p; size_t n, cap; } Buf;            /* grows */
typedef struct Shadow Shadow;                                        /* what one client shows */
typedef struct {
	uint32_t epoch, top;      /* section 5; with push: the first row that is not in the client's own scrollback (0: it has none) */
	uint16_t cols, rows;
	uint8_t  alt;             /* the alternate screen is shown */
	uint8_t  full;            /* made from nothing: the client resets first */
	uint8_t  more;            /* it was cut (framemost): make another one, though nothing new happened */
} FrameInfo;

/* What the functions of win.h keep instead of drawing. core.c has the one instance and fills it in, frame.c reads it
 * (a test has its own). */
struct front {
	unsigned mode;               /* MODE_* of win.h, as xsetmode was told */
	int cursorshape;             /* CSI n SP q */
	char title[512];
	uint32_t palette[260];       /* 0xRRGGBB; 256-259 as in config.def.h */
	unsigned char changed[260];  /* a program changed this one (OSC 4, 10, 11, 12) */
	unsigned bells;              /* counts up */
};
extern struct front front;

/* The first row of the main screen that the program wrote anew since this one watches, if there is one. */
typedef struct { Place at; int is; } Change;
void change_watch(Change *, int on);
/* Now they are all right: each frame, and each change of the size, begins with it. */
void change_look(void);

Shadow *shadow_new(void);
void shadow_free(Shadow *);
void shadow_forget(Shadow *);                /* the next frame is a full one */
/* The client keeps its scrollback when the session's rows are wrapped anew (with another size) or counted anew, and goes on
 * with it: it gets each row once, in all sizes. Without this it is begun anew then. */
void shadow_keep(Shadow *);
/* Its scrollback is to be begun anew. */
void shadow_anew(Shadow *);
/* What its scrollback has ends here. */
Place shadow_place(Shadow *);
/* Its scrollback has the rows before this place, and no others; this one watched since then. (NULL: nobody did. What is on
 * the session's screen then goes there again.) */
void shadow_back(Shadow *, Place, const Change *);
/* ... and since then its window got another size, and its terminal put more there by itself, from this place on, the first
 * of its screen: so many ends of lines and so many cells after those. Or it took so many rows back, each as long as the
 * window is now: back, at the top of its screen, or again, that were lost there. */
typedef struct { uint32_t lines, cells, back, again; int cols; } Moved;
void shadow_moved(Shadow *, Place screen, Moved);
/* The first row of its screen. */
Place shadow_screen(Shadow *);
/* For the frame that was made: so many rows at the top of its screen have to go there again before it is painted. Or, below
 * 0: so many at the top of the session's screen are there already. */
int shadow_lift(Shadow *);
/* ... and so many at the top of its screen, with those that come before it, may be there as they are. All that follow are
 * others since the last frame. -1: it sees that by itself. */
int shadow_same(const Shadow *);
/* Around a change of the session's size. */
void frame_resizing(void);
void frame_resized(void);
/* Append to out what takes a client from s to what the session shows now, and make s that.
 * push: rows to push into the client's own scrollback at most (section 5), 0 for clients that fetch rows.
 * 0: nothing differs, nothing appended (fi is filled in all the same). */
int frame_make(Shadow *s, int push, Buf *out, FrameInfo *fi);
/* Rows [first, first+count) of the scrollback and the main screen as text (section 5). -1: the epoch is over. */
int frame_rows(uint32_t epoch, uint32_t first, uint32_t count, Buf *out);
/* Where a text occurs in the scrollback and the main screen, newest first. Returns how many hits are in hits. */
typedef struct { uint32_t row; uint16_t col, cells; } Hit;
int frame_find(const char *text, size_t n, int matchcase, Hit *hits, int max, uint32_t *total);
/*
 * The same in pieces, so that nobody waits for a long scrollback: find_go looks at about so many cells and says whether
 * it is done. Between two calls the session goes on, and what was found keeps its number (when it does not, the search
 * begins anew by itself).
 */
typedef struct Find Find;
Find *find_new(const char *text, size_t n, int matchcase, int max);
int find_go(Find *, int cells);
int find_hits(const Find *, const Hit **hits, uint32_t *total);     /* how many there are in hits; so far */
void find_free(Find *);

/* ---- besides the contract ---- */

/* A frame ends after the row with which it has this many bytes, the next one goes on from there with what is on the
 * screen by then. So on a slow line a large picture does not hold up what comes after it. Rows for a scrollback of the
 * client's own come 1000 at most in a frame then.
 * 0: frames have no such end. Of rows for a client's scrollback one frame has 4 MiB at most then, the older ones are left
 * out. */
extern size_t framemost;

void buf_add(Buf *, const void *, size_t);
void buf_free(Buf *);

#endif
