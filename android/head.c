/* See LICENSE for license details. */
/*
 * The Android front end: x.c with the window and the input done by the app
 * around it (host.c and the Kotlin view), the fonts by FreeType and
 * fontconfig and the drawing by pixman, as on Wayland (wl-port/shim.c).
 */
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
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <strings.h>
#include <wctype.h>
#include <wchar.h>
#include <time.h>
#include <unistd.h>
#include <libgen.h>
#include <pixman.h>
#include <fontconfig/fontconfig.h>
#include <fontconfig/fcfreetype.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_SYNTHESIS_H
#include <X11/keysym.h> /* the names of the key symbols, nothing of X */
#include <pthread.h>
#include "android.h"


/* the X names config.h and the code taken from x.c use */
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

/* a glyph as it is put on the window */
typedef struct {
	pixman_image_t *img; /* its coverage (a8), or its colours (an emoji) */
	short left, top, w, h, adv;
	char color;
} WGlyph;

typedef struct {
	FT_Face face;
	FcPattern *pattern;
	int ascent, descent, height, max_advance_width;
	int loadflags, mono, embolden, fixed;
	double scale; /* of a font that only has bitmaps of other sizes */
	WGlyph **glyphs; /* by glyph index, made when first drawn */
	unsigned int nglyphs;
} XftFont;

typedef struct { XftFont *font; FT_UInt glyph; short x, y; } XftGlyphFontSpec;
#define XftResultMatch FcResultMatch
#define XftPatternGetInteger FcPatternGetInteger
#define XftColorFree(d, v, c, col)
#define XftXlfdParse(s, a, b) NULL

/* Keys by X's names for them: those config.h has one for, X itself knows
 * two thousand. */
static KeySym
XStringToKeysym(const char *s)
{
	static const struct { const char *name; KeySym sym; } names[] = {
		{ "Prior", XK_Prior }, { "Next", XK_Next },
		{ "Num_Lock", XK_Num_Lock }, { "KP_Add", XK_KP_Add },
		{ "KP_Subtract", XK_KP_Subtract }, { "KP_Enter", XK_KP_Enter },
		{ "comma", XK_comma }, { "period", XK_period },
		{ "slash", XK_slash }, { "backslash", XK_backslash },
		{ "semicolon", XK_semicolon }, { "apostrophe", XK_apostrophe },
		{ "bracketleft", XK_bracketleft }, { "bracketright", XK_bracketright },
		{ "grave", XK_grave },
	};
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (!strcmp(s, names[i].name))
			return names[i].sym;
	}
	return 0;
}

#include <hb.h>
#include <hb-ft.h>

/* What xkbcommon gave on Wayland: the character a key symbol types. */
static uint32_t
xkb_keysym_to_utf32(uint32_t k)
{
	if ((k >= 0x20 && k <= 0x7e) || (k >= 0xa0 && k <= 0xff))
		return k;
	if ((k & 0xff000000) == 0x01000000)
		return k & 0xffffff;
	switch (k) {
	case XK_BackSpace: return 8;
	case XK_Tab: case XK_KP_Tab: return 9;
	case XK_Return: case XK_KP_Enter: return 13;
	case XK_Escape: return 27;
	case XK_Delete: return 127;
	case XK_KP_Space: return ' ';
	}
	if (k >= XK_KP_0 && k <= XK_KP_9)
		return '0' + (k - XK_KP_0);
	return 0;
}
