/* See LICENSE for license details. */
/*
 * What the Android core (libutcore.so: term.c, graphics.c and x.c made into
 * android.c) offers the host (libuthost.so, the JNI side), and what the
 * host gives it back. The core keeps one terminal in its static memory;
 * the host gives each terminal its own copy of that memory and puts the
 * right one in place before a call (see host.c).
 */
#ifndef UT_ANDROID_H
#define UT_ANDROID_H
#include <stdint.h>

typedef struct {
	/* the window's pixels (0xXXRRGGBB, w by h); dmg[y] is set for each
	 * row that changed */
	void (*present)(const uint32_t *px, int w, int h, const unsigned char *dmg);
	void (*copy)(const char *text);    /* to the clipboard */
	void (*open)(const char *url);     /* a link to open */
	void (*bell)(void);
	void (*title)(const char *title);
	char *(*clipboard)(void);          /* malloc'd, or NULL */
} UtCallbacks;

/* before anything else, once: the callbacks, shared by all terminals */
void ut_setcallbacks(const UtCallbacks *);
/* a terminal in the static memory: tty is the app's end of its tty,
 * cachedir is where pictures may be kept */
void ut_init(int tty, int cols, int rows, const char *cachedir);
/* the size of the window in pixels, and whether the app shows it */
void ut_surface(int w, int h, int shown);
/* columns and rows that would fit a w by h window */
void ut_capacity(int w, int h, int *cols, int *rows);
/* the size the shell has (the machine chooses it) */
void ut_setsize(int cols, int rows);
/* the font size in pixels (0: the default) */
void ut_fontsize(double px);
double ut_getfontsize(void);
/* the tty has something (ready), or a timer or an event is due: returns
 * the ms after which to call again with ready 0, -1 when nothing waits */
int ut_service(int ready);
/* typed text, and keys by X key symbol with X modifier masks */
void ut_text(const char *utf8, unsigned mods);
void ut_key(uint32_t keysym, unsigned mods);
void ut_paste(const char *utf8);
/* touch, in pixels of the window */
int ut_tap(int x, int y);                 /* 1: a link was opened */
void ut_drag(double dy, int x, int y);     /* finger moved dy (down > 0) */
void ut_selstart(int x, int y);
void ut_selmove(int x, int y);
char *ut_seltext(void);                  /* malloc'd, or NULL */
void ut_selclear(void);
char *ut_alltext(void);                  /* malloc'd */
void ut_scrollbottom(void);
void ut_clear(void);
void ut_preedit(const char *utf8);       /* what is being composed */
void ut_redraw(void);
#endif
