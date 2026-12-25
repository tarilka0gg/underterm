/*
 * What the keeper needs of underterm's core (core.c) and of the pictures
 * (gstore.c). There is one terminal in a process.
 */
#ifndef UT_CORE_H
#define UT_CORE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

#include "frame.h"
#include "keeper.h"

/* The clock of everything here, in ms. Only differences mean something. */
static inline double
ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

/* Before the sandbox: what needs files. Then the terminal, of the size given in the options. */
void core_prepare(void);
void core_start(const struct keeper_options *);

/* Reads what the program prints, for about so many ms at most; with stop also not further than the end of an update
 * (mode 2026), so that a frame can be made of it. Bytes read; -1: nobody has the other side of the terminal open (which
 * may change). *more: it may not all have been read. */
ssize_t core_read(double most, int stop, int *more);

/* For a client that comes back and has the rows before top in a scrollback of its own: its first frame brings only
 * those that are newer. 0: nothing is done, as the epoch is over, or some of them are gone (which does not matter for one
 * that keeps its scrollback, shadow_keep: it hears how many it does not get). */
int core_resume(Shadow *, uint32_t epoch, Place top);
void core_follow(Place *);           /* from now on it is the place of the same character, in every epoch */
uint32_t core_epoch(void);

/* Bytes and pasted text for the program (the text is changed on the way). What the terminal has no room for waits.
 * They return a place in all that was written: core_given() reaches it when the program can read it. */
uint64_t core_type(const char *, size_t);
uint64_t core_paste(char *, size_t);
uint64_t core_given(void);
size_t core_waiting(void);
void core_flush(void);
void core_focus(int in);             /* for a program that wants to know (mode 1004) */

void core_resize(int cols, int rows, int cw, int ch);
void core_size(int *cols, int *rows);
void core_theme(uint32_t fg, uint32_t bg, uint32_t cursor);  /* 0xRRGGBB */
int core_colour(const char *, uint32_t *rgb);                /* "#rrggbb" and such; -1: none */

void core_look(void);                /* before frames are made: what a killed program left turned on is off */
int core_sync(double *wait);         /* the program is in the middle of an update: so many ms at most */
void core_rows(uint32_t *epoch, uint32_t *oldest, uint32_t *end); /* the rows there are, end not among them */
char *core_clip(void);               /* text for the clipboard since the last call, to be freed; NULL: none */
int core_droplinks(void);            /* the links go, their text stays. Whether there were any */

/* pictures (gstore.c), and what they need of the core */
void gr_limit(size_t bytes);
void gr_seed(uint32_t from);         /* their numbers begin after this one */
void gr_newlook(void);               /* the screen may have changed since the last gr_clientcell */
size_t gr_bytes(void);
int gr_picture(uint32_t number, Buf *out);   /* what a PICTURE message says after the number; 0: unknown */
#ifdef TRUECOLOR /* term.h */
void gr_clientcell(const Glyph *line, int x, Glyph *g); /* the image cell line[x] as clients get it */
/* Calls fn for the cells of pictures on the screen that is shown, and the other one too when hidden. It says whether
 * it changed one. */
void core_eachpicture(int hidden, int (*fn)(void *arg, int x, int y, Glyph *g), void *arg);
void core_place(uint32_t number, uint32_t inner, int cols, int rows, int stay, Glyph *under);
void core_cell(int *cw, int *ch);    /* a cell in pixels */
void core_cursor(int *x, int *y);
#endif

#endif
