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
};
extern struct view_left *view_left;

/* The terminal has this size now, and nothing on it. */
void view_size(int cols, int rows);
/* It takes two cells for one by what is in them, wherever the cursor was in between (kitty and ghostty do). */
extern int view_joins;
/* It can show pictures: want is called for those that it does not have, by their number. */
void view_pictures(void (*want)(uint32_t number));

/* A frame of a session of this size; reset: from nothing (base 0). push: rows that scroll off go into the terminal's
 * own scrollback. -1: there is something in it that does not belong there. */
int view_frame(const unsigned char *p, size_t n, int reset, int cols, int rows, int push, Buf *out);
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
