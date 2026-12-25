/*
 * The frame maker: what takes a client from the screen it shows to the one
 * the session has now, as escape sequences from a closed list. The contract
 * is notes/design.md, sections 4 and 5; how it is done is in frame.c.
 */
#ifndef UT_FRAME_H
#define UT_FRAME_H

#include <stddef.h>
#include <stdint.h>

typedef struct { unsigned char *p; size_t n, cap; } Buf;            /* grows */
typedef struct Shadow Shadow;                                        /* what one client shows */
typedef struct {
	uint32_t epoch, top;      /* section 5 */
	uint16_t cols, rows;
	uint8_t  alt;             /* the alternate screen is shown */
	uint8_t  full;            /* made from nothing: the client resets first */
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

Shadow *shadow_new(void);
void shadow_free(Shadow *);
void shadow_forget(Shadow *);                /* the next frame is a full one */
/* Append to out what takes a client from s to what the session shows now, and make s that.
 * push: rows to push into the client's own scrollback at most (section 5), 0 for clients that fetch rows.
 * 0: nothing differs, nothing appended (fi is filled in all the same). */
int frame_make(Shadow *s, int push, Buf *out, FrameInfo *fi);
/* Rows [first, first+count) of the scrollback and the main screen as text (section 5). -1: the epoch is over. */
int frame_rows(uint32_t epoch, uint32_t first, uint32_t count, Buf *out);
/* Where a text occurs in the scrollback and the main screen, newest first. Returns how many hits are in hits. */
typedef struct { uint32_t row; uint16_t col, cells; } Hit;
int frame_find(const char *text, size_t n, int matchcase, Hit *hits, int max, uint32_t *total);

/* ---- besides the contract ---- */

void buf_add(Buf *, const void *, size_t);
void buf_free(Buf *);

#endif
