/*
 * The screen of a client that shows a session in a real terminal (ut-attach).
 * Frames (notes/design.md, section 4) are put onto a grid of cells, and what
 * differs from what the terminal shows is written to it, whatever its size
 * is. Nothing of what a keeper sends goes to the terminal as it came: a frame
 * with anything in it that is not on the closed list is refused, and the
 * terminal gets only what is written here.
 */
#ifndef UT_VIEW_H
#define UT_VIEW_H

#include <stddef.h>
#include <stdint.h>

#include "frame.h" /* Buf */

/* what has to be undone when the program is killed (the parent does that) */
struct view_left {
	int alt;                /* the terminal is on its alternate screen */
	int colours;            /* some of its colours were changed */
	int asked;              /* it was asked so many things that it has not answered yet */
};
extern struct view_left *view_left;

/* The terminal has this size now. What is on it is not known, but the first time: nothing. */
void view_size(int cols, int rows);
/* It takes two cells for one by what is in them, wherever the cursor was in between (kitty and ghostty do). */
extern int view_joins;
/* It can show pictures: want is called for those that it does not have, by their number. */
void view_pictures(void (*want)(uint32_t number));

typedef struct {
	int cols, rows;         /* the session's size */
	int reset;              /* from nothing (base 0) */
	int cut;                /* the next one goes on with it: not all of the screen is right yet */
	int show;               /* 0: the terminal shows nothing of it before the next one */
	int push;               /* rows that scroll off go into the terminal's own scrollback */
	int told;               /* the keeper knows what view_has said, and goes on from there */
	int early;              /* so many rows at the top went there before, and came back to the session's screen */
	int same;               /* rows from this one on are others now than the last time that the main screen was shown; -1: that
	                         * can be seen */
} Frame;
/* A frame. -1: there is something in it that does not belong there. */
int view_frame(const unsigned char *p, size_t n, const Frame *, Buf *out);
/* A frame ends with the question where the cursor is (1: CSI 6 n, 2: CSI ? 6 n, 0: no more): the answer says that the
 * terminal has got so far. view_asked: the row, from 1, in which the last one left it, 0 if it did not ask. (One that
 * changes nothing writes nothing.) */
void view_ask(int how);
int view_asked(void);
/* So many rows the last frame went up, from the lowest one it was in. If the window is not that high any more, or if its
 * lines are wrapped anew in one of so many columns, it wrote to wrong ones. */
int view_climbed(void);
int view_folds(int cols);
/* It went to the window's edges and back to a place that the terminal remembered, as the window is larger or smaller than
 * the session. If the window got another size just then, nobody can say what it did: before the other question such a frame
 * asks how large that is (CSI 18 t). */
int view_edges(void);
/* When the terminal leaves its alternate screen, the main one is there again as it was. */
void view_restores(int does);
/* The window has another size, and nothing was painted since. */
int view_unknown(void);
/* What of the session's screen is in the terminal's scrollback, as it is above its window: so many ends of lines, and so
 * many cells of the line after those. (Rows are others when a window gets another width. Lines and cells are not.) */
typedef struct { int lines; uint32_t cells; } Up;
Up view_has(void);
/* So many of its last rows came back: those of the session's screen are only there again. Returns how many others there are. */
int view_unskip(int rows);
/* So many rows at the end of the scrollback the session has no more, in a window so wide: a program wrote others over them. */
int view_strays(int cols);
/* Its window has another size, nothing was painted since, and the cursor is in the row now, from 1: what went up so far, and
 * how many rows came back. wraps: whether the terminal wraps lines anew when it gets another width; -1: not known. */
int view_moved(int now, int wraps, Up *up);
/* So many of the terminal's first rows go into its scrollback. */
void view_lift(int rows, Buf *out);
/* Until the next frame: this went up, and is not shown again. */
void view_skip(Up up);
/* The terminal shows its main screen again, as it is: the next frame paints it. */
void view_back(Buf *out);
/* A PICTURE message, without its kind. */
int view_picture(const unsigned char *p, size_t n, Buf *out);
/* Another connection: what was asked for in the old one and did not come is asked for once more. */
void view_asknew(void);
/* A line about the connection over the picture, or (NULL) none any more. The next frame takes it away as well. */
void view_note(const char *text, Buf *out);
/* Everything again: the terminal has another size now, or (foreign) another program was at it. */
void view_repaint(int foreign, Buf *out);
/* Everything as it was, the cursor in a free row. */
void view_leave(Buf *out);

/* Where a cell of the terminal is in the session: 0 if it is outside. From 0. */
int view_place(int *x, int *y);
/* Whether the terminal was asked to tell of the mouse in the old way: CSI M and three bytes. */
int view_oldmouse(void);

#endif
