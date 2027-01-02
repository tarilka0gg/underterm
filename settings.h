/* See LICENSE for license details. */
/*
 * The user's files: settings, keys and colours over those of config.h. They
 * are read at start and again whenever they change, and what they set shows
 * in the windows that are open. A part of front.c, in a file of its own so that
 * tests/settings.c can try it without a window.
 */
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/stat.h>

/*
 * A settings file of the user: the one $`env` names, or
 * ~/.config/underterm/`name`, or where st-fast had it, ~/.config/st/`name`.
 * False when there is none.
 */
static int
userfile(const char *env, const char *name, char *path, size_t size)
{
	const char *set = getenv(env), *home = getenv("HOME");

	if (set && *set) {
		snprintf(path, size, "%s", set);
		return 1;
	}
	if (!home)
		return 0;
	snprintf(path, size, "%s/.config/underterm/%s", home, name);
	if (access(path, R_OK) == 0)
		return 1;
	snprintf(path, size, "%s/.config/st/%s", home, name);
	return access(path, R_OK) == 0;
}

static char colorfile[PATH_MAX]; /* where they were read from, links followed */
static char configfile[PATH_MAX];

/* ---- a line that says nothing ---- */

static int nobad; /* nothing is told: the line was not written for us */
static char badfirst[160]; /* the first such line, for the notice */
static int badlines;

/* Line n of a file (0: none of them) cannot be used: told on stderr and in
 * the window. */
static void
badline(const char *path, int n, const char *fmt, ...)
{
	const char *name = strrchr(path, '/');
	void (*old)(int);
	char msg[130], *p;
	va_list ap;

	if (nobad)
		return;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	for (p = msg; *p; p++) {
		if ((uchar)*p < ' ' || *p == 0177)
			*p = '?';
	}
	name = name ? name + 1 : path;
	/* whoever read our stderr may be gone: no reason to end the window */
	old = signal(SIGPIPE, SIG_IGN);
	if (n)
		fprintf(stderr, "underterm: %s:%d: %s\n", path, n, msg);
	else
		fprintf(stderr, "underterm: %s: %s\n", path, msg);
	signal(SIGPIPE, old);
	if (badlines++)
		return;
	if (n)
		snprintf(badfirst, sizeof(badfirst), "%s, line %d: %s", name, n, msg);
	else
		snprintf(badfirst, sizeof(badfirst), "%s: %s", name, msg);
}

/* The notice about them, once all of a file is read (which: 1 the colours,
 * 2 the settings). It goes when the file has none any more. */
static void
tellbadlines(int which)
{
	static char told[2][190];
	char *msg = told[which - 1];

	if (!badlines) {
		if (msg[0])
			xunnotice(msg);
		msg[0] = '\0';
		return;
	}
	if (badlines > 1)
		snprintf(msg, sizeof(told[0]), "%s (and %d more)", badfirst, badlines - 1);
	else
		snprintf(msg, sizeof(told[0]), "%s", badfirst);
	xnotice(msg, 6000);
	badlines = 0;
}

/* ---- the lines of a file ---- */

/*
 * The next "key = value" line ("key value" too, if there may be a kitty theme):
 * its number is counted in *n, the blanks around
 * both are taken off, and quotes around the whole value too (for one that
 * begins or ends with a blank). Empty lines and those that begin with # are
 * passed over. 0 at the end of the file.
 */
static int
nextsetting(FILE *f, const char *path, int kitty, int *n, char *line,
		size_t size, char **key, char **val)
{
	char *e;
	int c;

	while (fgets(line, size, f)) {
		++*n;
		e = line + strlen(line);
		if (e == line + size - 1 && e[-1] != '\n') {
			while ((c = getc(f)) != '\n' && c != EOF)
				;
			badline(path, *n, "the line is too long");
			continue;
		}
		*key = line + strspn(line, " \t");
		if (!**key || **key == '#' || **key == '\n' || **key == '\r')
			continue;
		if (!(*val = strchr(*key, '=')) && kitty)
			*val = strpbrk(*key, " \t");
		if (!*val) {
			badline(path, *n, "there is no \"=\"");
			continue;
		}
		for (e = *val; e > *key && isspace((uchar)e[-1]); e--)
			;
		*e = '\0';
		++*val;
		*val += strspn(*val, " \t");
		for (e = *val + strlen(*val); e > *val && isspace((uchar)e[-1]); e--)
			;
		*e = '\0';
		if (e - *val >= 2 && **val == '"' && e[-1] == '"') {
			e[-1] = '\0';
			++*val;
		}
		return 1;
	}
	return 0;
}

/* A remark after a number or a word: "12 # as wide as the bar". */
static void
dropremark(char *v)
{
	char *p;

	for (p = v; (p = strchr(p, '#')); p++) {
		if (p > v && isspace((uchar)p[-1])) {
			while (p > v && isspace((uchar)p[-1]))
				p--;
			*p = '\0';
			return;
		}
	}
}

/* ---- keys and mouse buttons ---- */

typedef struct {
	uint mod;
	KeySym keysym; /* the key, or 0 */
	uint button;   /* the mouse button, or 0 */
	void (*func)(const Arg *); /* NULL: the program gets it */
	Arg arg;
	char *text;    /* what arg.s points to, when it is ours */
} Binding;

static Binding *bindings; /* the later ones count */
static int nbindings;

#define NEVERMOD (1u<<30) /* no key gives this one */
#define HELDMODS (ShiftMask | ControlMask | Mod1Mask | Mod4Mask)

static const struct { const char *name; uint mask; } modnames[] = {
	{ "shift", ShiftMask }, { "ctrl", ControlMask }, { "control", ControlMask },
	{ "alt", Mod1Mask }, { "super", Mod4Mask },
};

/* Keys by the names they have on them; for others X's names count. */
static const struct { const char *name; KeySym sym; } keynames[] = {
	{ "up", XK_Up }, { "down", XK_Down }, { "left", XK_Left },
	{ "right", XK_Right }, { "page-up", XK_Prior }, { "pageup", XK_Prior },
	{ "page-down", XK_Next }, { "pagedown", XK_Next }, { "home", XK_Home },
	{ "end", XK_End }, { "insert", XK_Insert }, { "delete", XK_Delete },
	{ "enter", XK_Return }, { "return", XK_Return }, { "tab", XK_Tab },
	{ "space", XK_space }, { "backspace", XK_BackSpace },
	{ "escape", XK_Escape }, { "esc", XK_Escape }, { "plus", XK_plus },
	{ "minus", XK_minus }, { "equal", XK_equal }, { "print", XK_Print },
	{ "pause", XK_Pause }, { "break", XK_Break }, { "menu", XK_Menu },
};

static const struct { const char *name; uint button; } buttonnames[] = {
	{ "middle", Button2 }, { "right", Button3 }, { "wheel-up", Button4 },
	{ "wheel-down", Button5 }, { "back", 8 }, { "forward", 9 },
};

/* What a key can do. arg: 'n' a number may follow, 'f' one that may be
 * broken, 't' a text may follow, 'T' it must; without it val is taken. */
static const struct {
	const char *name;
	void (*func)(const Arg *);
	int arg;
	Arg val;
} actions[] = {
	{ "none",               NULL },
	{ "copy",               clipcopy },
	{ "copy-or-interrupt",  copyorint },
	{ "paste",              clippaste },
	{ "paste-selection",    selpaste },
	{ "search",             search },
	{ "menu",               showmenu },
	{ "scroll-up",          wheelup,       'n' },
	{ "scroll-down",        wheeldown,     'n' },
	{ "page-up",            pageup },
	{ "page-down",          pagedown },
	{ "scroll-top",         scrollend,     0,   {.i = +1} },
	{ "scroll-bottom",      scrollend,     0,   {.i = -1} },
	{ "prompt-up",          promptjump,    0,   {.i = +1} },
	{ "prompt-down",        promptjump,    0,   {.i = -1} },
	{ "clear-scrollback",   clearhist },
	{ "zoom-in",            zoom,          'f', {.f = +1} },
	{ "zoom-out",           zoom,          'f', {.f = -1} },
	{ "zoom-reset",         zoomreset },
	{ "send",               ttysend,       'T' },
	{ "send-break",         sendbreak },
	{ "num-lock",           numlock },
	{ "pictures",           toggleimages },
	{ "free-pictures",      unloadimages },
	{ "open-picture",       previewimage,  't', {.s = "feh"} },
	{ "picture-info",       showimageinfo },
	{ "debug-pictures",     togglegrdebug },
	{ "dump-pictures",      dumpgrstate },
	{ "print-screen",       printscreen },
	{ "print-selection",    printsel },
	{ "print-all",          toggleprinter },
};

static KeySym
lowersym(KeySym k)
{
	return BETWEEN(k, 'A', 'Z') ? k + ('a' - 'A') : k;
}

/* A letter of another alphabet (or a key like "louder"). */
static int
foreignsym(KeySym k)
{
	return BETWEEN(k, 0x100, 0xfcff) || k >= 0x1000000;
}

/* The state without the keys that lead past a program that takes the mouse,
 * when all of them are held. */
static uint
unforced(uint state)
{
	return forcemousemod && (state & forcemousemod) == forcemousemod ?
	       state & ~forcemousemod : state;
}

static int
forced(uint state)
{
	return unforced(state) != state;
}

/* "ctrl+shift+" at the start of *s, stepped over, as a mask. */
static uint
modsof(const char **s)
{
	uint mask = 0;
	size_t n;
	int i;

	for (i = 0; i < (int)LEN(modnames); i++) {
		n = strlen(modnames[i].name);
		if (!strncasecmp(*s, modnames[i].name, n) && (*s)[n] == '+' && (*s)[n+1]) {
			mask |= modnames[i].mask;
			*s += n + 1;
			i = -1;
		}
	}
	return mask;
}

static KeySym
keyof(const char *s)
{
	char *e;
	long n;
	int i;
	Rune r = 0;

	if (s[0] > ' ' && s[0] < 0177 && !s[1])
		return lowersym(s[0]);
	/* (the symbols of the Latin-1 letters are the letters) */
	if (utf8decode(s, &r, strlen(s)) == strlen(s) && BETWEEN(r, 0xa1, 0xff))
		return r;
	for (i = 0; i < (int)LEN(keynames); i++) {
		if (!strcasecmp(s, keynames[i].name))
			return keynames[i].sym;
	}
	if ((s[0] == 'f' || s[0] == 'F') && isdigit((uchar)s[1])) {
		n = strtol(s + 1, &e, 10);
		return !*e && BETWEEN(n, 1, 35) ? XK_F1 + n - 1 : 0;
	}
	return XStringToKeysym(s);
}

/* The text after "send", with \e, \n, \r, \t, \\ and \xHH made what they
 * mean; NULL if something else follows a \. */
static char *
unescaped(const char *s)
{
	char *t = xmalloc(strlen(s) + 1), *w = t, hex[3] = { 0 };

	for (; *s; s++) {
		if (*s != '\\') {
			*w++ = *s;
			continue;
		}
		switch (*++s) {
		case 'e':  *w++ = '\033'; break;
		case 'n':  *w++ = '\n'; break;
		case 'r':  *w++ = '\r'; break;
		case 't':  *w++ = '\t'; break;
		case '\\': *w++ = '\\'; break;
		case 'x':
			if (isxdigit((uchar)s[1]) && isxdigit((uchar)s[2])) {
				hex[0] = s[1], hex[1] = s[2];
				if ((*w++ = strtol(hex, NULL, 16))) {
					s += 2;
					break;
				}
			}
			/* FALLTHROUGH */
		default:
			free(t);
			return NULL;
		}
	}
	*w = '\0';
	return t;
}

/* "key = ctrl+shift+f search" or "mouse = shift+wheel-up page-up". */
static void
addbinding(const char *path, int line, int mouse, char *v)
{
	const char *spec = v, *range = NULL;
	Binding b = { 0 };
	char *name, *arg, *e;
	int i;

	name = v + strcspn(v, " \t");
	if (*name)
		*name++ = '\0';
	name += strspn(name, " \t");
	arg = name + strcspn(name, " \t");
	if (*arg)
		*arg++ = '\0';
	arg += strspn(arg, " \t");

	b.mod = modsof(&spec);
	if (mouse) {
		for (i = 0; i < (int)LEN(buttonnames); i++) {
			if (!strcasecmp(spec, buttonnames[i].name))
				b.button = buttonnames[i].button;
		}
	} else {
		b.keysym = keyof(spec);
		/* with Shift the letters are the upper case ones */
		if (b.mod & ShiftMask && BETWEEN(b.keysym, 'a', 'z'))
			b.keysym -= 'a' - 'A';
	}
	if (!b.keysym && !b.button) {
		badline(path, line, "no %s is called \"%s\"",
				mouse ? "mouse button" : "key", spec);
		return;
	}
	if (!*name) {
		badline(path, line, "what \"%s\" does is missing", spec);
		return;
	}
	for (i = 0; i < (int)LEN(actions) && strcmp(name, actions[i].name); i++)
		;
	if (i == LEN(actions)) {
		badline(path, line, "nothing is called \"%s\"", name);
		return;
	}
	b.func = actions[i].func;
	b.arg = actions[i].val;
	switch (actions[i].arg) {
	case 'n':
	case 'f':
		dropremark(arg);
		if (!*arg || *arg == '#')
			break;
		if (actions[i].arg == 'n') {
			b.arg.i = MIN(strtol(arg, &e, 10), 100001);
			if (*e || !BETWEEN(b.arg.i, 1, 100000))
				range = "1 to 100000";
		} else {
			b.arg.f *= strtod(arg, &e);
			if (*e || !(fabs(b.arg.f) > 0 && fabs(b.arg.f) <= 100))
				range = "more than 0, up to 100";
		}
		if (range) {
			badline(path, line, "after \"%s\" comes a number, %s", name, range);
			return;
		}
		break;
	case 't':
	case 'T':
		i = actions[i].arg;
		if (!*arg && i == 't')
			break;
		/* quotes for a text with blanks at its ends */
		if ((e = arg + strlen(arg)) - arg >= 2 && *arg == '"' && e[-1] == '"') {
			e[-1] = '\0';
			arg++;
		}
		if (!*arg || !(b.text = i == 'T' ? unescaped(arg) : xstrdup(arg))) {
			badline(path, line, *arg ? "in the text only \\e \\n \\r \\t \\\\ "
					"and \\x01 to \\xff" : "the text is missing");
			return;
		}
		b.arg.s = b.text;
		break;
	default:
		dropremark(arg);
		if (*arg && *arg != '#') {
			badline(path, line, "\"%s\" takes nothing after it", name);
			return;
		}
	}
	bindings = xrealloc(bindings, (nbindings + 1) * sizeof(*bindings));
	bindings[nbindings++] = b;
}

static void
dropbindings(void)
{
	while (nbindings > 0)
		free(bindings[--nbindings].text);
	free(bindings);
	bindings = NULL;
}

/* Whether a key pressed is the one of a binding: k is its symbol now, plain
 * the one it has without Shift. */
static int
keybound(const Binding *b, KeySym k, KeySym plain, uint state)
{
	if (!b->keysym)
		return 0;
	if (match(b->mod, state)) {
		if (b->keysym == k)
			return 1;
		/* Shift gives most keys another symbol: ctrl+shift+1 is a "!",
		 * Caps Lock gives the letters one, Alt and Ctrl a few others:
		 * alt+print, ctrl+pause */
		if (lowersym(b->keysym) == plain &&
		    (b->mod & ShiftMask || BETWEEN(plain, 'a', 'z') ||
		     k >= 0x1000000 || k == XK_Sys_Req || k == XK_Break))
			return 1;
	}
	/* a symbol that only Shift gives, written without it: ctrl+plus */
	return b->keysym == k && k != plain && BETWEEN(k, '!', '~') &&
	       !isalpha((int)k) && match(b->mod, state & ~ShiftMask);
}

/*
 * The shortcut on a key, done: the user's before those of config.h. latin is
 * the symbol of the key in a layout with Latin letters: where another alphabet
 * is typed, the place of the key counts.
 */
static int
keyshortcut(KeySym k, KeySym plain, KeySym latin, uint state)
{
	Binding *b;
	Shortcut *bp;
	KeySym k0 = k, plain0 = plain;
	uint held = state & ~LockMask;
	int i;

	if (BETWEEN(latin, '!', '~')) {
		if (foreignsym(k))
			k = state & ShiftMask && BETWEEN(latin, 'a', 'z') ?
			    latin - ('a' - 'A') : latin;
		if (foreignsym(plain))
			plain = latin;
	}
	for (i = nbindings - 1; i >= 0; i--) {
		b = &bindings[i];
		/* (a letter of the other alphabet may be asked for itself) */
		if (!keybound(b, k, plain, held) && !(foreignsym(b->keysym) &&
		    (b->keysym == k0 || b->keysym == plain0) && match(b->mod, held)))
			continue;
		if (!b->func)
			return 0;
		b->func(&b->arg);
		return 1;
	}
	for (bp = shortcuts; bp < shortcuts + LEN(shortcuts); bp++) {
		if (k == bp->keysym && match(bp->mod, state)) {
			bp->func(&(bp->arg));
			return 1;
		}
	}
	return 0;
}

/* (Caps Lock and other buttons that are down do not count.) */
static Binding *
buttonbinding(uint button, uint state)
{
	int i;

	for (i = nbindings - 1; i >= 0; i--) {
		if (bindings[i].button == button && bindings[i].mod == (state & HELDMODS))
			return &bindings[i];
	}
	return NULL;
}

/* The same for a mouse button: 1 if there is something on it. */
static int
buttonshortcut(uint button, uint state, uint release)
{
	Binding *b = buttonbinding(button, state);
	MouseShortcut *ms;
	Arg arg;

	if (!b) {
		/* what config.h has for just these keys comes first; then what
		 * is on the button without those that lead past a program; and
		 * where config.h has something for any keys, a line without
		 * keys stands in for that */
		for (ms = mshortcuts; ms < mshortcuts + LEN(mshortcuts) &&
				(ms->button != button || !match(ms->mod, state)); ms++)
			;
		if (ms == mshortcuts + LEN(mshortcuts)) {
			b = forced(state) ? buttonbinding(button, unforced(state)) : NULL;
		} else if (ms->mod == XK_ANY_MOD) {
			b = forced(state) ? buttonbinding(button, unforced(state)) : NULL;
			b = b ? b : buttonbinding(button, 0);
		}
	}
	if (b) {
		if (!b->func)
			return 0;
		/* on release, but the wheel has none to wait for */
		if (release != BETWEEN(button, 4, 7))
			b->func(&b->arg);
		return 1;
	}
	for (ms = mshortcuts; ms < mshortcuts + LEN(mshortcuts); ms++) {
		if (ms->release == release && ms->button == button &&
		    (match(ms->mod, state) ||  /* exact or forced */
		     match(ms->mod, unforced(state)))) {
			arg = ms->arg;
			if (wheellines && (ms->func == wheelup || ms->func == wheeldown))
				arg.i = wheellines;
			ms->func(&arg);
			return 1;
		}
	}
	return 0;
}

/* ---- settings ---- */

/* Room left around the text, in pixels: ours (padx0, pady0 as set, at scale 1). */
static int padx, pady, padx0, pady0;
static uint cursorthick0; /* cursorthickness as set, at scale 1 */
static int scrollback;    /* histsize as set */
static char *usershell;   /* NULL: $SHELL */

enum settingtype {
	SET_BOOL, SET_INT, SET_UINT, SET_MB, SET_FLOAT, SET_DOUBLE,
	SET_TEXT, SET_CHARS, SET_FONT, SET_PROGRAM, SET_CURSOR, SET_MODS
};

/*
 * Each is kept in the variable that has its default (from config.h, mostly),
 * and has it again when its line leaves the file. The last ones count when a
 * window is opened, the others at once.
 */
static struct setting {
	const char *name;
	int type;
	void *var;
	double min, max;
	union { int i; uint u; float f; double d; char *s; wchar_t *w; } def;
} settings[] = {
	{ "font",              SET_FONT,    &font },
	{ "cell-width",        SET_FLOAT,   &cwscale, 0.5, 3 },
	{ "cell-height",       SET_FLOAT,   &chscale, 0.5, 3 },
	{ "bold-is-bright",    SET_BOOL,    &boldbright },
	{ "text-gamma",        SET_FLOAT,   &textgamma, 1, 3 },
	{ "faint-blend",       SET_BOOL,    &faintblend },
	{ "ligatures",         SET_BOOL,    &ligatures },
	{ "box-drawing",       SET_BOOL,    &ownboxes },
	{ "bidi",              SET_BOOL,    &bidi },
	{ "braille-dot",       SET_FLOAT,   &brailledot, 0.1, 1 },
	{ "blink-time",        SET_UINT,    &blinktimeout, 0, 10000 },
	{ "cursor-shape",      SET_CURSOR,  &cursorshape },
	{ "cursor-thickness",  SET_UINT,    &cursorthick0, 1, 20 },
	{ "cursor-blink",      SET_BOOL,    &cursorblink },
	{ "cursor-blink-time", SET_UINT,    &cursorblinktime, 50, 10000 },
	{ "cursor-blink-stop", SET_UINT,    &cursorblinkstop, 0, 100000 },
	{ "cursor-trail",      SET_UINT,    &cursortrail, 0, 10000 },
	{ "cursor-trail-fast", SET_FLOAT,   &trailfast, 0, 5 },
	{ "cursor-trail-slow", SET_FLOAT,   &trailslow, 0, 5 },
	{ "cursor-trail-distance", SET_UINT, &traildist, 0, 1000 },
	{ "padding-x",         SET_INT,     &padx0, 0, 1000 },
	{ "padding-y",         SET_INT,     &pady0, 0, 1000 },
	{ "padding-extend",    SET_BOOL,    &padextend },
	{ "stretch",           SET_BOOL,    &stretch },
	{ "align-x",           SET_INT,     &anysize_halign, 0, 100 },
	{ "align-y",           SET_INT,     &anysize_valign, 0, 100 },
	{ "title-bar",         SET_BOOL,    &titlebar },
	{ "background-opacity", SET_FLOAT,  &bgopacity, 0, 1 },
	{ "background-blur",   SET_BOOL,    &bgblur },
	{ "background-image",  SET_TEXT,    &bgimage },
	{ "background-tint",   SET_FLOAT,   &bgtint, 0, 1 },
	{ "background-change", SET_BOOL,    &bgchange },
	{ "scrollback",        SET_INT,     &scrollback, 0, 10000000 },
	{ "wheel-lines",       SET_INT,     &wheellines, 1, 1000 },
	{ "word-delimiters",   SET_CHARS,   &worddelimiters },
	{ "double-click-time", SET_UINT,    &doubleclicktimeout, 1, 5000 },
	{ "triple-click-time", SET_UINT,    &tripleclicktimeout, 1, 5000 },
	{ "rectangle-select",  SET_MODS,    &selmasks[SEL_RECTANGULAR] },
	{ "mouse-override",    SET_MODS,    &forcemousemod },
	{ "copy-on-select",    SET_BOOL,    &copyonselect },
	{ "copy-notice",       SET_BOOL,    &copynotice },
	{ "scroll-bar",        SET_BOOL,    &scrollbar },
	{ "clipboard-write",   SET_BOOL,    &allowwindowops },
	{ "link-open",         SET_TEXT,    &linkopen },
	{ "min-latency",       SET_DOUBLE,  &minlatency, 0, 1000 },
	{ "max-latency",       SET_DOUBLE,  &maxlatency, 1, 1000 },
	{ "resize-delay",      SET_UINT,    &resizedelay, 0, 1000 },
	{ "picture-memory",    SET_MB,      &graphics_max_total_ram_size, 1, 3000 },
	{ "picture-files",     SET_MB,      &graphics_total_file_cache_size, 1, 3000 },
	/* of a window that is opened */
	{ "shell",             SET_PROGRAM, &usershell },
	{ "term",              SET_TEXT,    &termname },
	{ "columns",           SET_UINT,    &cols, 1, 1000 },
	{ "rows",              SET_UINT,    &rows, 1, 1000 },
};

/* All as it was before the file: the defaults are noted the first time. */
static void
resetsettings(void)
{
	static int noted;
	struct setting *s;
	char **t;
	wchar_t **w;

	if (!noted) {
		cursorthick0 = cursorthickness;
		scrollback = histsize;
	}
	for (s = settings; s < settings + LEN(settings); s++) {
		switch (s->type) {
		case SET_TEXT:
		case SET_FONT:
		case SET_PROGRAM:
			t = s->var;
			if (!noted)
				s->def.s = *t;
			if (*t != s->def.s)
				free(*t);
			*t = s->def.s;
			break;
		case SET_CHARS:
			w = s->var;
			if (!noted)
				s->def.w = *w;
			if (*w != s->def.w)
				free(*w);
			*w = s->def.w;
			break;
		case SET_BOOL:
		case SET_INT:
			if (!noted)
				s->def.i = *(int *)s->var;
			*(int *)s->var = s->def.i;
			break;
		case SET_FLOAT:
			if (!noted)
				s->def.f = *(float *)s->var;
			*(float *)s->var = s->def.f;
			break;
		case SET_DOUBLE:
			if (!noted)
				s->def.d = *(double *)s->var;
			*(double *)s->var = s->def.d;
			break;
		default:
			if (!noted)
				s->def.u = *(uint *)s->var;
			*(uint *)s->var = s->def.u;
		}
	}
	noted = 1;
}

/* Whether a font can be asked for this way, in a size that can be drawn. */
static int
fontname(const char *v)
{
	FcPattern *p = v[0] == '-' ? XftXlfdParse(v, False, False)
	                           : FcNameParse((const FcChar8 *)v);
	double d;
	int ok = p != NULL;

	if (p && (FcPatternGetDouble(p, FC_PIXEL_SIZE, 0, &d) == FcResultMatch ||
	          FcPatternGetDouble(p, FC_SIZE, 0, &d) == FcResultMatch))
		ok = d >= 1 && d <= 500;
	if (p)
		FcPatternDestroy(p);
	return ok;
}

static int
isprogram(const char *v)
{
	struct stat st;

	return v[0] == '/' && stat(v, &st) == 0 && S_ISREG(st.st_mode) &&
	       access(v, X_OK) == 0;
}

/* The characters of a text (UTF-8). */
static wchar_t *
widechars(const char *v)
{
	wchar_t *w = xmalloc((strlen(v) + 1) * sizeof(*w));
	size_t n = strlen(v), l, i = 0;
	Rune r;

	for (; n > 0 && (l = utf8decode(v, &r, n)); v += l, n -= l)
		w[i++] = r;
	w[i] = L'\0';
	return w;
}

static void
setsetting(struct setting *s, char *v, const char *path, int line)
{
	static const struct { const char *name; uint shape; } shapes[] = {
		{ "block", 2 }, { "underline", 4 }, { "bar", 6 },
	};
	char mods[64], *e;
	const char *p;
	double d;
	uint u = 0;
	int i;

	switch (s->type) {
	case SET_TEXT:
	case SET_FONT:
	case SET_PROGRAM:
		if (!*v) {
			badline(path, line, "%s has no value", s->name);
		} else if (s->type == SET_FONT && !fontname(v)) {
			badline(path, line, "\"%s\" does not name a font", v);
		} else if (s->type == SET_PROGRAM && !isprogram(v)) {
			badline(path, line, "%s: the whole path of a program is needed", s->name);
		} else {
			if (*(char **)s->var != s->def.s)
				free(*(char **)s->var);
			*(char **)s->var = xstrdup(v);
		}
		return;
	case SET_CHARS:
		if (*(wchar_t **)s->var != s->def.w)
			free(*(wchar_t **)s->var);
		*(wchar_t **)s->var = widechars(v);
		return;
	}
	dropremark(v);
	switch (s->type) {
	case SET_BOOL:
		if (!strcasecmp(v, "true") || !strcasecmp(v, "yes") ||
		    !strcasecmp(v, "on") || !strcmp(v, "1"))
			*(int *)s->var = 1;
		else if (!strcasecmp(v, "false") || !strcasecmp(v, "no") ||
		         !strcasecmp(v, "off") || !strcmp(v, "0"))
			*(int *)s->var = 0;
		else
			badline(path, line, "%s is true or false", s->name);
		return;
	case SET_CURSOR:
		for (i = 0; i < (int)LEN(shapes); i++) {
			if (!strcmp(v, shapes[i].name)) {
				*(uint *)s->var = shapes[i].shape;
				return;
			}
		}
		badline(path, line, "%s is block, underline or bar", s->name);
		return;
	case SET_MODS:
		if (!strcmp(v, "none")) {
			*(uint *)s->var = NEVERMOD;
			return;
		}
		/* as before a key, with one that is not there */
		snprintf(mods, sizeof(mods), "%s+.", v);
		p = mods;
		if (!(u = modsof(&p)) || strcmp(p, "."))
			badline(path, line, "%s is shift, ctrl, alt or super, or some "
					"of them (ctrl+alt), or none", s->name);
		else
			*(uint *)s->var = u;
		return;
	}
	d = strtod(v, &e);
	if (e == v || *e) {
		badline(path, line, "%s is a number", s->name);
		return;
	}
	if (!(d >= s->min && d <= s->max)) {
		badline(path, line, "%s is %.10g to %.10g", s->name, s->min, s->max);
		return;
	}
	switch (s->type) {
	case SET_INT:
		*(int *)s->var = d;
		break;
	case SET_UINT:
		*(uint *)s->var = d;
		break;
	case SET_MB:
		*(uint *)s->var = d * 1024 * 1024;
		break;
	case SET_FLOAT:
		*(float *)s->var = d;
		break;
	case SET_DOUBLE:
		*(double *)s->var = d;
		break;
	}
}

/* "#rgb", "#rrggbb" or "#rrrrggggbbbb", the # may be missing. */
static int
hexcolor(const char *v)
{
	size_t n;

	v += *v == '#';
	n = strspn(v, "0123456789abcdefABCDEF");
	return !v[n] && (n == 3 || n == 6 || n == 12);
}

/* The colours in other files than the one for them: 0 kitty's, which that one
 * goes before, 1 the config, which goes before it. */
/* past the 260 colours of config.h: those of selected cells */
#define SELBG 260
#define SELFG 261
static char *filecol[2][262];
static char *usercol[262]; /* all together */
/* what selected cells are drawn in, as a cell has it (TRUECOLOR); 0: none,
 * and they are reversed */
static uint32_t selbg, selfg;
static int anyfilecol;

static void
setcolor(char **to, const char *v, const char *path, int line)
{
	if (!hexcolor(v)) {
		badline(path, line, "\"%s\" is not a colour like #1d1f21", v);
		return;
	}
	free(*to);
	*to = xmalloc(strlen(v) + 2);
	sprintf(*to, "%s%s", *v == '#' ? "" : "#", v);
}

/* A colour hexcolor() took, as a cell has it, or 0 for none. */
static uint32_t
cellcolor(const char *v)
{
	uint32_t c = TRUECOLOR(0, 0, 0);
	size_t n, i;

	if (!v)
		return 0;
	v += *v == '#';
	n = strlen(v) / 3;
	for (i = 0; i < 3; i++, v += n) {
		char part[3] = { v[0], v[n > 1] };

		c |= strtoul(part, NULL, 16) << (16 - 8 * i);
	}
	return c;
}

/* A line about a colour, put into its place of col: 0 if it is about something
 * else. The names are Ghostty's, or kitty's. */
static int
colorline(char **col, const char *key, char *val, const char *path, int line)
{
	char *e;
	int i;

	if (!strcmp(key, "palette")) {
		i = strtol(val, &e, 10);
		e += strspn(e, " \t");
		if (e == val || *e != '=' || !BETWEEN(i, 0, 255)) {
			badline(path, line, "palette is 0 to 255, \"=\" and a colour");
			return 1;
		}
		val = e + 1 + strspn(e + 1, " \t");
	} else if (!strncmp(key, "color", 5) && isdigit((uchar)key[5])) {
		i = strtol(key + 5, &e, 10);
		if (*e || i > 255)
			return 0;
	} else {
		i = !strcmp(key, "background") ? (int)defaultbg
		  : !strcmp(key, "foreground") ? (int)defaultfg
		  : !strcmp(key, "cursor-color") || !strcmp(key, "cursor") ? (int)defaultcs
		  : !strcmp(key, "cursor-text") ||
		    !strcmp(key, "cursor_text_color") ? (int)defaultrcs
		  : !strcmp(key, "selection-background") ||
		    !strcmp(key, "selection_background") ? SELBG
		  : !strcmp(key, "selection-foreground") ||
		    !strcmp(key, "selection_foreground") ? SELFG : -1;
		if (i < 0)
			return 0;
	}
	dropremark(val);
	/* (Ghostty's for "as in the cell": what there is anyway; kitty's) */
	if (strncmp(val, "cell-", 5) && strcmp(val, "none") && strcmp(val, "background"))
		setcolor(&col[i], val, path, line);
	return 1;
}

#include "kittyconf.h"

/*
 * Settings of this machine, over those of config.h: $UNDERTERM_CONFIG, or
 * ~/.config/underterm/config, in "key = value" lines (data/config has them
 * all). What is not in it is as config.h has it.
 */
static void
loaduserconfig(void)
{
	char path[PATH_MAX], line[4096], *key, *val;
	FILE *f;
	int n = 0, i;

	resetsettings();
	dropbindings();
	for (i = 0; anyfilecol && i < (int)LEN(filecol[0]); i++) {
		free(filecol[0][i]);
		free(filecol[1][i]);
		filecol[0][i] = filecol[1][i] = NULL;
	}
	anyfilecol = kittyfiles = 0;
	configfile[0] = '\0';
	if (userfile("UNDERTERM_CONFIG", "config", path, sizeof(path))) {
		if (!realpath(path, configfile))
			configfile[0] = '\0';
		if ((f = fopen(path, "r"))) {
			while (nextsetting(f, path, 0, &n, line, sizeof(line),
					&key, &val)) {
				if (!strcmp(key, "key") || !strcmp(key, "mouse")) {
					addbinding(path, n, key[0] == 'm', val);
					continue;
				}
				if (!strcmp(key, "kitty-config")) {
					dropremark(val);
					loadkitty(val, path, n);
					anyfilecol = 1;
					continue;
				}
				if (colorline(filecol[1], key, val, path, n)) {
					anyfilecol = 1;
					continue;
				}
				for (i = 0; i < (int)LEN(settings) &&
						strcmp(key, settings[i].name); i++)
					;
				if (i < (int)LEN(settings))
					setsetting(&settings[i], val, path, n);
				else
					badline(path, n, "no setting is called \"%s\"", key);
			}
			fclose(f);
		}
	}
	thistsize(scrollback);
	tellbadlines(2);
}

/* ---- colours ---- */

/*
 * Colours from a file, over those of config.h: $UNDERTERM_COLORS, or
 * ~/.config/underterm/colors. Lines as in a Ghostty theme: "palette = N=#rrggbb",
 * "background = #rrggbb", "foreground", "cursor-color", "cursor-text", or as in
 * one of kitty's: "color0 #rrggbb"; also "selection-background" and
 * "selection-foreground". A theme has others too, which are not looked at.
 * Those in the config count over them.
 */
static void
loadusercolors(void)
{
	char path[PATH_MAX], line[4096], *key, *val;
	FILE *f;
	int n = 0, i;

	for (i = 0; i < (int)LEN(usercol); i++) {
		free(usercol[i]);
		usercol[i] = filecol[0][i] ? xstrdup(filecol[0][i]) : NULL;
	}
	colorfile[0] = '\0';
	if (userfile("UNDERTERM_COLORS", "colors", path, sizeof(path))) {
		if (!realpath(path, colorfile))
			colorfile[0] = '\0';
		if ((f = fopen(path, "r"))) {
			while (nextsetting(f, path, 1, &n, line, sizeof(line), &key, &val))
				colorline(usercol, key, val, path, n);
			fclose(f);
		}
	}
	for (i = 0; i < (int)LEN(usercol); i++) {
		if (filecol[1][i]) {
			free(usercol[i]);
			usercol[i] = xstrdup(filecol[1][i]);
		}
	}
	selbg = cellcolor(usercol[SELBG]);
	selfg = cellcolor(usercol[SELFG]);
	tellbadlines(1);
}

/* ---- when they change ---- */

/*
 * The two files are watched (their directories: such files are replaced,
 * not written in place, and a link may be pointed elsewhere). The watch is
 * kept, so a change made while they are read is seen too.
 */
static int userwatch = -1;
static struct { int wd; char dir[PATH_MAX]; } watched[] = {
	{ -1 }, /* where the colours are */
	{ -1 }, /* where the settings are */
	{ -1 }, /* ~/.config/underterm */
	{ -1 }, /* ~/.config, for when that is made (again) */
	{ -1 }, { -1 }, { -1 }, { -1 }, /* where a kitty.conf is, and its parts */
};

static void
watchuserfiles(void)
{
	const char *home = getenv("HOME");
	char *e;
	int i, j, old[LEN(watched)];

	if (userwatch < 0 && (userwatch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) < 0)
		return;
	for (i = 0; i < (int)LEN(watched); i++) {
		old[i] = watched[i].wd;
		watched[i].dir[0] = '\0';
	}
	for (i = 0; i < kittyfiles; i++) {
		snprintf(watched[4 + i].dir, PATH_MAX, "%s", kittyfile[i]);
		if ((e = strrchr(watched[4 + i].dir, '/')))
			e[e == watched[4 + i].dir] = '\0';
	}
	snprintf(watched[0].dir, PATH_MAX, "%s", colorfile);
	snprintf(watched[1].dir, PATH_MAX, "%s", configfile);
	for (i = 0; i < 2; i++) {
		if ((e = strrchr(watched[i].dir, '/')))
			e[e == watched[i].dir] = '\0'; /* ("/" itself stays) */
	}
	if (home) {
		snprintf(watched[2].dir, PATH_MAX, "%s/.config/underterm", home);
		snprintf(watched[3].dir, PATH_MAX, "%s/.config", home);
	}
	for (i = 0; i < (int)LEN(watched); i++) {
		watched[i].wd = !watched[i].dir[0] ? -1 : inotify_add_watch(userwatch,
				watched[i].dir, IN_CLOSE_WRITE | IN_MOVED_FROM | IN_MOVED_TO |
				IN_CREATE | IN_DELETE);
	}
	for (i = 0; i < (int)LEN(watched); i++) {
		for (j = 0; j < (int)LEN(watched) && old[i] != watched[j].wd; j++)
			;
		if (old[i] >= 0 && j == (int)LEN(watched))
			inotify_rm_watch(userwatch, old[i]);
	}
}

static int
samename(const char *name, const char *path)
{
	const char *b = strrchr(path, '/');

	return path[0] && !strcmp(name, b ? b + 1 : path);
}

/* Whether what was made there is a file still to be written: the end of that
 * is told too. */
static int
unwritten(int wd, const char *name)
{
	char path[2 * PATH_MAX];
	struct stat st;
	int i;

	for (i = 0; i < (int)LEN(watched); i++) {
		if (watched[i].wd != wd)
			continue;
		snprintf(path, sizeof(path), "%s/%s", watched[i].dir, name);
		return lstat(path, &st) == 0 && S_ISREG(st.st_mode) && !st.st_size;
	}
	return 0;
}

/* What the watch has told by now: added to what changed (1 the colours, 2 the
 * settings), and to what is gone, unless it is back. */
static void
readuserwatch(int *what, int *gone)
{
	union { struct inotify_event ev; char b[4096]; } buf;
	struct inotify_event *ev;
	ssize_t n, i;
	int now, j;

	while ((n = read(userwatch, &buf, sizeof(buf))) > 0) {
		for (i = 0; i + (ssize_t)sizeof(*ev) <= n; i += sizeof(*ev) + ev->len) {
			ev = (struct inotify_event *)(buf.b + i);
			if (!ev->len)
				continue;
			now = 0;
			if (samename(ev->name, colorfile) || !strcmp(ev->name, "colors"))
				now |= 1;
			if (samename(ev->name, configfile) || !strcmp(ev->name, "config"))
				now |= 2;
			for (j = 0; j < kittyfiles; j++) {
				if (samename(ev->name, kittyfile[j]))
					now |= 2;
			}
			if (!strcmp(ev->name, "underterm")) /* the folder */
				now |= 3;
			if (ev->mask & (IN_DELETE | IN_MOVED_FROM)) {
				*gone |= now;
				continue;
			}
			*gone &= ~now;
			if (now && ev->mask & IN_CREATE && unwritten(ev->wd, ev->name))
				now = 0;
			*what |= now;
		}
	}
}

/*
 * What changed: 1 the colours, 2 the settings. Some editors put the old file
 * aside and then write a new one: one that is gone gets BACKMS ms to come
 * back, or the window would jump to the defaults and back at each save.
 */
#define BACKMS 50
static int
userfileschanged(void)
{
	struct pollfd pfd = { .fd = userwatch, .events = POLLIN };
	struct timespec since, now;
	int what = 0, gone = 0, left;

	clock_gettime(CLOCK_MONOTONIC, &since);
	for (;;) {
		readuserwatch(&what, &gone);
		if (!gone)
			return what;
		clock_gettime(CLOCK_MONOTONIC, &now);
		if ((left = BACKMS - (int)TIMEDIFF(now, since)) <= 0)
			return what | gone;
		poll(&pfd, 1, left);
	}
}

/* The files read again, and the fonts loaded again if they are others now.
 * The rest is for the caller: sizes, colours, and to draw all anew. What changed
 * is returned: the settings may have colours in them too. */
static int
reloaduserfiles(int what)
{
	char *old = xstrdup(font);
	float cw = cwscale, ch = chscale, tg = textgamma;
	int other;

	/* first: what is made from here on is told */
	watchuserfiles();
	if (what & 2) {
		what |= anyfilecol;
		loaduserconfig();
		what |= anyfilecol;
		other = !opt_font && strcmp(old, font);
		if (other && !xfontopens(font)) {
			badline(configfile, 0, "the font \"%s\" cannot be opened", font);
			tellbadlines(2);
			if (font != settings[0].def.s)
				free(font);
			font = xstrdup(old);
			other = 0;
		}
		if (!opt_font)
			usedfont = font;
		if (other) {
			defaultfontsize = 0;
			xunloadfonts();
			xloadfonts(usedfont, 0);
		} else if (cw != cwscale || ch != chscale || tg != textgamma) {
			/* the same font, in the size it is zoomed to */
			xunloadfonts();
			xloadfonts(usedfont, usedfontsize);
		}
	}
	if (what & 1)
		loadusercolors();
	free(old);
	watchuserfiles();
	return what;
}

static void
settingsforget(void)
{
	int i;

	dropbindings();
	resetsettings();
	for (i = 0; i < (int)LEN(usercol); i++) {
		free(usercol[i]);
		usercol[i] = NULL;
		free(filecol[0][i]);
		filecol[0][i] = NULL;
		free(filecol[1][i]);
		filecol[1][i] = NULL;
	}
	anyfilecol = kittyfiles = 0;
	if (userwatch >= 0) {
		close(userwatch);
		userwatch = -1;
	}
	for (i = 0; i < (int)LEN(watched); i++)
		watched[i].wd = -1;
}
