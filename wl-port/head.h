/* See LICENSE for license details. */
/*
 * The Wayland front end: front.c with the window, the input and the fonts done
 * by Wayland, xkbcommon, FreeType and pixman. What draws the cells is the
 * code of front.c, over the few Xft calls written out below.
 */
#include <malloc.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <limits.h>
#include <locale.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/sysmacros.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <strings.h>
#include <wctype.h>
#include <wchar.h>
#include <time.h>
#include <unistd.h>
#include <libgen.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>
#include <xkbcommon/xkbcommon-compose.h>
#include <pixman.h>
#include <png.h>
#include <fontconfig/fontconfig.h>
#include <fontconfig/fcfreetype.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <X11/keysym.h> /* the names of the key symbols, nothing of X */
#include <linux/input-event-codes.h>
#include <linux/udmabuf.h>

#include "xdg-shell.h"
#include "xdg-decoration-unstable-v1.h"
#include "ext-background-effect-v1.h"
#include "viewporter.h"
#include "fractional-scale-v1.h"
#include "primary-selection-unstable-v1.h"
#include "cursor-shape-v1.h"
#include "text-input-unstable-v3.h"
#include "linux-dmabuf-v1.h"

/* the X names config.h and front.c use */
typedef uint32_t KeySym;
typedef unsigned long Atom;
typedef uint32_t Time;
enum { ShiftMask = 1, LockMask = 2, ControlMask = 4, Mod1Mask = 8,
       Mod2Mask = 16, Mod3Mask = 32, Mod4Mask = 64, Mod5Mask = 128,
       Button1Mask = 1<<8, Button2Mask = 1<<9, Button3Mask = 1<<10,
       Button4Mask = 1<<11, Button5Mask = 1<<12 };
enum { Button1 = 1, Button2, Button3, Button4, Button5 };
enum { ButtonPress = 4, ButtonRelease = 5, MotionNotify = 6 };
enum { False, True };
#define XC_xterm 152
#define CurrentTime 0
typedef struct {
	int type;
	struct { int x, y; unsigned int state, button; Time time; } xbutton;
} XEvent;
typedef struct { unsigned short red, green, blue, alpha; } XRenderColor;
typedef struct { unsigned long pixel; XRenderColor color; } XftColor;
typedef struct { short x, y; unsigned short width, height; } XRectangle;
typedef struct { short xOff; } XGlyphInfo;
typedef struct { int unused; } XftDraw;

void grwl_seethrough(int); /* grwl.h: the window's pixels keep their alpha */

/* a glyph as it is put on the window */
typedef struct {
	pixman_image_t *img; /* its coverage (a8), or its colours (an emoji) */
	short left, top, w, h, adv;
	char color;
} WGlyph;

/* marks on the number of a glyph: it is to be no wider than one cell, or two */
#define FIT_ONE (1u << 30)
#define FIT_TWO (1u << 29)

typedef struct {
	FT_Face face;
	FcPattern *pattern;
	int ascent, descent, height, max_advance_width;
	int loadflags, mono, embolden, fixed;
	double scale; /* of a font that only has bitmaps of other sizes */
	WGlyph **glyphs; /* by glyph index, made when first drawn */
	struct WFit { FT_UInt idx; WGlyph g; } *fit; /* those made to fit */
	int nfit;
	unsigned int nglyphs;
} XftFont;

typedef struct { XftFont *font; FT_UInt glyph; short x, y; } XftGlyphFontSpec;
#define XftResultMatch FcResultMatch
#define XftPatternGetInteger FcPatternGetInteger
#define XftColorFree(d, v, c, col)
#define XftXlfdParse(s, a, b) NULL
#define XStringToKeysym(s) xkb_keysym_from_name(s, XKB_KEYSYM_NO_FLAGS)

#include <hb.h>
#include <hb-ft.h>

#include "server.h"
