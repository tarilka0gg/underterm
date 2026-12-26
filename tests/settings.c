/*
 * The user's settings file: what the lines set, what is said about those that
 * cannot be used, which key does what, the scrollback at another size, and
 * that a changed file is noticed. (settings.h with the window left out.)
 */
#define _DEFAULT_SOURCE
#include <sys/inotify.h>
#include <fontconfig/fontconfig.h>
#include <X11/keysym.h>
#include <math.h>
#include <strings.h>
#include <sys/wait.h>
#include <assert.h>
#include "term.c"
#include "rowcolumn_diacritics_helpers.c"

/* ---- the window ---- */

#define XC_xterm 152
#define XftXlfdParse(s, a, b) NULL
#include "bin/settings-types.h" /* the types of config.h, from x.c */

#define XStringToKeysym keysymof /* a few are enough here */
static KeySym
keysymof(const char *s)
{
	return !strcmp(s, "KP_Add") ? XK_KP_Add : !strcmp(s, "KP_Subtract") ? XK_KP_Subtract :
	       !strcmp(s, "Num_Lock") ? XK_Num_Lock : !strcmp(s, "Cyrillic_es") ? XK_Cyrillic_es : 0;
}

/* what a key did last */
static const char *did;
static Arg with;
#define ACTION(f) static void f(const Arg *a) { did = #f; with = *a; }
ACTION(clipcopy) ACTION(copyorint) ACTION(clippaste) ACTION(numlock)
ACTION(selpaste) ACTION(zoom) ACTION(zoomabs) ACTION(zoomreset) ACTION(ttysend)
ACTION(scrollend) ACTION(clearhist) ACTION(wheelup) ACTION(wheeldown)
ACTION(promptjump) ACTION(search) ACTION(pageup) ACTION(pagedown)
ACTION(previewimage) ACTION(showimageinfo) ACTION(togglegrdebug)
ACTION(dumpgrstate) ACTION(unloadimages) ACTION(toggleimages)

#include "../config.def.h"
#include "bin/settings-vars.h" /* the settings that are variables of x.c */

static char *opt_font, *usedfont;
static double usedfontsize, defaultfontsize;
static char told[300];
static int fontloads;
static void xnotice(const char *s, int ms) { snprintf(told, sizeof(told), "%s", s); }
static void xunnotice(const char *s) { if (!strcmp(told, s)) told[0] = '\0'; }
static int xfontopens(const char *s) { return !strstr(s, "Broken"); }
static void xunloadfonts(void) { assert(usedfont && *usedfont); fontloads++; }
static void xloadfonts(const char *s, double size) { usedfontsize = size ? size : 12; assert(strlen(s)); }

GraphicsCommandResult graphics_command_result;
void xbell(void) {}
void xclipcopy(void) {}
void xdrawcursor(int a, int b, Glyph c, int d, int e, Glyph f) {}
void xdrawline_back(Line a, int b, int c, int d) {}
void xdrawline_front(Line a, int b, int c, int d) {}
void xflushunder(void) {}
void xfinishdraw(void) {}
void xfinishimagedraw(void) {}
void xstartimagedraw(int *a, int b) {}
int xgetcolor(int a, unsigned char *b, unsigned char *c, unsigned char *d) { return 1; }
void xloadcols(void) {}
int xsetcolorname(int a, const char *b) { return 0; }
int xsetcursor(int a) { return 0; }
void xseticontitle(char *a) {}
void xsetmode(int set, unsigned int f) {}
int xmodeset(unsigned int f) { return 0; }
void xsetpointermotion(int a) {}
void xsetsel(char *a) {}
void xsettitle(char *a) {}
int xstartdraw(void) { return 0; }
void xximspot(int a, int b) {}
int gr_parse_command(char *a, size_t b) { return 0; }
void gr_remove_cache_dir(void) {}
int gr_image_count(void) { return 0; }
void xscroll(int a, int b, int c) {}
Glyph *gr_get_glyph_underneath_image(uint32_t a, uint32_t b, int c, int d) { return NULL; }
int xtoasted(void) { return 0; }
int xoverlaid(void) { return 0; }
int xlayer(uint32_t a, uint32_t b, int c, int d, int e, int f, int g) { return 0; }

/* (what it says there is looked at in the notice) */
static FILE *quiet;
#undef stderr
#define stderr quiet
#include "../settings.h"

/* ---- the tests ---- */

#define FAIL(...) do { printf("settings, line %d: ", __LINE__); \
	printf(__VA_ARGS__); putchar('\n'); exit(1); } while (0)
#define OK(c) do { if (!(c)) FAIL("not so: %s (told: \"%s\")", #c, told); } while (0)

static char dir[] = "/tmp/ut-settings-XXXXXX", conf[200];

static void
put(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");

	assert(f);
	fputs(text, f);
	fclose(f);
}

static void
load(const char *text)
{
	put(conf, text);
	told[0] = '\0';
	loaduserconfig();
}

/* What a key does now, by the name of the function. */
static const char *
press(KeySym k, KeySym plain, KeySym latin, uint state)
{
	did = "-";
	keyshortcut(k, plain, latin, state);
	return did;
}

static const char *
click(uint button, uint state)
{
	const char *a, *b;

	did = "-";
	buttonshortcut(button, state, 0);
	a = did;
	did = "-";
	buttonshortcut(button, state, 1);
	b = did;
	if (*a != '-' && *b != '-')
		FAIL("button %d does something twice", button);
	return *a != '-' ? a : b;
}

/* data/config: each of its lines, with the "#" taken away, sets what is so
 * without it, and nothing there is to set is missing in it. */
static void
example(void)
{
	static char all[40000], raw[40000];
	char line[1000], *p;
	FILE *f = fopen("data/config", "r");
	struct setting *s;
	Shortcut *k;
	MouseShortcut *m;
	const char *a;
	Arg arg;
	KeySym plain;
	int i;

	assert(f);
	while (fgets(line, sizeof(line), f)) {
		assert(strlen(raw) + strlen(line) < sizeof(raw));
		strcat(raw, line);
		if (line[0] == '#' && line[1] >= 'a' && line[1] <= 'z' &&
		    (p = strchr(line, ' ')) && p[1] == '=')
			strcat(all, line + 1);
	}
	fclose(f);
	load(raw);
	OK(!told[0]);
	OK(!nbindings);
	load(all);
	OK(!told[0]);
	OK(!opt_font && !strcmp(usershell, "/bin/sh"));
	for (s = settings; s < settings + LEN(settings); s++) {
		snprintf(line, sizeof(line), "\n#%s = ", s->name);
		if (!strstr(raw, line))
			FAIL("%s is not in data/config", s->name);
		switch (s->type) {
		case SET_TEXT: case SET_FONT:
			OK(!strcmp(*(char **)s->var, s->def.s)); break;
		case SET_PROGRAM: break;
		case SET_CHARS: OK(!wcscmp(*(wchar_t **)s->var, s->def.w)); break;
		case SET_FLOAT: OK(*(float *)s->var == s->def.f); break;
		case SET_DOUBLE: OK(*(double *)s->var == s->def.d); break;
		default:
			if (s->var != &wheellines && *(int *)s->var != s->def.i)
				FAIL("%s is another in data/config", s->name);
		}
	}
	for (i = 0; i < LEN(actions); i++) {
		if (!strstr(raw, actions[i].name))
			FAIL("%s is not in data/config", actions[i].name);
	}
	/* the keys of config.h: the same by the lines as without them */
	OK(nbindings == 36);
	for (k = shortcuts; k < shortcuts + LEN(shortcuts); k++) {
		if (k->mod == XK_ANY_MOD)
			continue;
		plain = lowersym(k->keysym);
		a = press(k->keysym, plain, 0, k->mod);
		arg = with;
		i = nbindings, nbindings = 0;
		if (strcmp(a, press(k->keysym, plain, 0, k->mod)) ||
		    (!strcmp(a, "zoom") && arg.f != with.f) ||
		    (!strcmp(a, "promptjump") && arg.i != with.i))
			FAIL("key %x is another in data/config: %s", (int)k->keysym, a);
		nbindings = i;
	}
	for (m = mshortcuts; m < mshortcuts + LEN(mshortcuts); m++) {
		uint mod = m->mod == XK_ANY_MOD ? 0 : m->mod;

		a = click(m->button, mod);
		i = nbindings, nbindings = 0;
		if (strcmp(a, click(m->button, mod)))
			FAIL("button %d is another in data/config: %s", m->button, a);
		nbindings = i;
	}
}

static void
values(void)
{
	char *font0;
	int i;

	load("");
	font0 = font;
	/* as people write it */
	load("# mine\r\n\r\nfont = JetBrains Mono:size=12  \r\n  padding-x=12 # as in the bar\n"
	     "padding-y = 10\nbold-is-bright = false\nfaint-blend = on\nbraille-dot = 0.36\n"
	     "word-delimiters = \" ,│\"\ncursor-shape = bar\ncursor-thickness = 3\n"
	     "link-open = firefox --new-tab #x\nscrollback = 5000\nrectangle-select = ctrl+alt\n"
	     "mouse-override = none\nwheel-lines = 7\npicture-memory = 64\nmax-latency = 16.5\n"
	     "cell-height = 1.25\nclipboard-write = yes\nblink-time = 500");
	OK(!told[0]);
	OK(!strcmp(font, "JetBrains Mono:size=12"));
	OK(padx0 == 12 && pady0 == 10 && !boldbright && faintblend && brailledot == 0.36f);
	OK(!wcscmp(worddelimiters, L" ,\x2502"));
	OK(cursorshape == 6 && cursorthick0 == 3 && !strcmp(linkopen, "firefox --new-tab #x"));
	OK(histsize == 5000 && selmasks[SEL_RECTANGULAR] == (ControlMask | Mod1Mask));
	OK(wheellines == 7 && graphics_max_total_ram_size == 64u << 20 && maxlatency == 16.5);
	OK(chscale == 1.25f && allowwindowops && blinktimeout == 500);
	OK(!match(forcemousemod, 0) && !match(forcemousemod, ShiftMask));
	/* and all back when the lines are gone */
	load("");
	OK(font == font0 && !padx0 && boldbright && cursorshape == 2 && cursorthick0 == 2);
	OK(histsize == HISTSIZE && !wcscmp(worddelimiters, L" ") && !strcmp(linkopen, "xdg-open"));
	OK(forcemousemod == ShiftMask && !wheellines && !allowwindowops);

	/* what cannot be used is told, and changes nothing else */
	static const struct { const char *line, *say; } bad[] = {
		{ "fnot = x", "config, line 1: no setting is called \"fnot\"" },
		{ "\n\npadding-x 12", "config, line 3: there is no \"=\"" },
		{ "padding-x = wide", "padding-x is a number" },
		{ "padding-x = ", "padding-x is a number" },
		{ "padding-x = 5000", "padding-x is 0 to 1000" },
		{ "scrollback = -1", "scrollback is 0 to 10000000" },
		{ "scrollback = nan", "scrollback is 0 to" },
		{ "ligatures = maybe", "ligatures is true or false" },
		{ "cursor-shape = beam", "cursor-shape is block, underline or bar" },
		{ "rectangle-select = meta", "rectangle-select is shift, ctrl" },
		{ "rectangle-select = ctrl+x", "rectangle-select is shift, ctrl" },
		{ "shell = fish", "shell: the whole path" },
		{ "shell = /tmp", "shell: the whole path" },
		{ "font = Mono:size=0", "does not name a font" },
		{ "font =", "font has no value" },
		{ "key = ctrl+shift+f", "what \"f\" does is missing" },
		{ "key = hyper+f search", "no key is called \"hyper+f\"" },
		{ "key = ctrl+f find", "nothing is called \"find\"" },
		{ "key = ctrl+f zoom-in big", "comes a number, more than 0" },
		{ "key = ctrl+f zoom-in 0", "comes a number, more than 0" },
		{ "key = ctrl+f scroll-up 0", "comes a number, 1 to" },
		{ "key = ctrl+f scroll-up 99999999999", "comes a number, 1 to" },
		{ "key = ctrl+f copy all", "\"copy\" takes nothing after it" },
		{ "key = ctrl+f send", "the text is missing" },
		{ "key = ctrl+f send \\q", "in the text only" },
		{ "key = ctrl+f send \\x00", "in the text only" },
		{ "mouse = left copy", "no mouse button is called \"left\"" },
		{ "key = f36 copy", "no key is called \"f36\"" },
		{ "a = 1\nb = 2\nc = 3", "config, line 1: no setting is called \"a\" (and 2 more)" },
	};
	for (i = 0; i < LEN(bad); i++) {
		load(bad[i].line);
		if (!strstr(told, bad[i].say))
			FAIL("\"%s\" says \"%s\"", bad[i].line, told);
		OK(!nbindings);
	}
	load("padding-x = 5000\nbold-is-bright = False\nligatures = NO");
	OK(padx0 == 0 && !boldbright && !ligatures);
	load("ligatures = maybe\npadding-y = 4");
	OK(ligatures && pady0 == 4);
}

static void
keys(void)
{
	enum { S = ShiftMask, C = ControlMask, A = Mod1Mask, W = Mod4Mask };

	/* nothing set: config.h's */
	load("");
	OK(!strcmp(press('F', 'f', 'f', C|S), "search"));
	OK(!strcmp(press('c', 'c', 'c', C), "copyorint"));
	OK(!strcmp(press('c', 'c', 'c', C | Mod2Mask), "copyorint")); /* Num Lock */
	OK(!strcmp(press('x', 'x', 'x', C), "-"));
	OK(!strcmp(press(XK_Cyrillic_es, XK_Cyrillic_es, 'c', C), "copyorint"));
	OK(!strcmp(press(XK_Cyrillic_ES, XK_Cyrillic_es, 'c', C|S), "clipcopy"));
	OK(!strcmp(click(Button4, 0), "wheelup") && with.i == 3);
	OK(!strcmp(click(Button4, S), "pageup"));
	OK(!strcmp(click(Button2, S), "selpaste"));

	load("key = ctrl+shift+f none\nkey = Alt+F search\nkey = ctrl+plus zoom-in 2.5\n"
	     "key = ctrl+shift+1 send one\nkey = ctrl++ zoom-out\nkey = f5 send \\e[15~x\\x01\n"
	     "key = super+space clear-scrollback # all\nkey = shift+tab scroll-up 5\n"
	     "key = f6 send \" a \"\nkey = ctrl+l scroll-top\nkey = ctrl+l scroll-bottom\n"
	     "key = CTRL+SHIFT+C none\nkey = ctrl+alt+shift+k prompt-up\n"
	     "mouse = wheel-up scroll-up 9\nmouse = back paste\nmouse = middle none\n"
	     "mouse = shift+right copy\nwheel-lines = 4\nkey = + page-up\nkey = # page-down");
	OK(!told[0]);
	OK(!strcmp(press('F', 'f', 'f', C|S), "-"));
	OK(!strcmp(press('C', 'c', 'c', C|S), "-"));
	OK(!strcmp(press('f', 'f', 'f', A), "search"));
	OK(!strcmp(press('F', 'f', 'f', A|S), "-"));
	OK(!strcmp(press(XK_Cyrillic_a, XK_Cyrillic_a, 'f', A), "search"));
	/* ctrl+plus and ctrl++ are one: the later line counts */
	OK(!strcmp(press('+', '=', '=', C|S), "zoom") && with.f == -1);
	OK(!strcmp(press('+', '+', '+', C), "zoom") && with.f == -1); /* a German one */
	OK(!strcmp(press('=', '=', '=', C), "zoom") && with.f == 1); /* config.h's */
	OK(!strcmp(press('!', '1', '1', C|S), "ttysend") && !strcmp(with.s, "one"));
	OK(!strcmp(press('1', '1', '1', C), "-"));
	OK(!strcmp(press(XK_F5, XK_F5, 0, 0), "ttysend") && !strcmp(with.s, "\033[15~x\001"));
	OK(!strcmp(press(XK_F6, XK_F6, 0, 0), "ttysend") && !strcmp(with.s, " a "));
	OK(!strcmp(press(' ', ' ', 0, W), "clearhist"));
	OK(!strcmp(press(XK_ISO_Left_Tab, XK_Tab, 0, S), "wheelup") && with.i == 5);
	OK(!strcmp(press('l', 'l', 'l', C), "scrollend") && with.i == -1);
	OK(!strcmp(press('K', 'k', 'k', C|S|A), "promptjump"));
	OK(!strcmp(press('+', '=', '=', S), "pageup"));
	OK(!strcmp(press('#', '3', '3', S), "pagedown"));
	OK(!strcmp(click(Button4, 0), "wheelup") && with.i == 9);
	OK(!strcmp(click(Button5, 0), "wheeldown") && with.i == 4); /* wheel-lines */
	OK(!strcmp(click(Button4, S), "pageup")); /* config.h's own */
	OK(!strcmp(click(8, 0), "clippaste"));
	OK(!strcmp(click(8, S), "clippaste")); /* past a program */
	OK(!strcmp(click(Button2, 0), "-") && !strcmp(click(Button2, S), "-"));
	OK(!strcmp(click(Button3, S), "clipcopy") && !strcmp(click(Button3, 0), "-"));
	/* the wheel's and the middle button's stand in for config.h's, which
	 * are for any keys held; Caps Lock and the left button do not matter */
	OK(!strcmp(click(Button4, C), "wheelup") && with.i == 9);
	OK(!strcmp(click(Button4, LockMask), "wheelup") && with.i == 9);
	OK(!strcmp(click(Button4, Button1Mask), "wheelup") && with.i == 9);
	OK(!strcmp(click(Button2, C), "-") && !strcmp(click(Button2, Button1Mask), "-"));
	OK(!strcmp(click(8, C), "-") && !strcmp(click(8, LockMask), "clippaste"));
	OK(!strcmp(press('F', 'f', 'f', A | LockMask), "search"));
	OK(!strcmp(press(XK_F5, XK_F5, 0, LockMask), "ttysend"));

	/* other layouts, and keys that Ctrl and Alt give another symbol */
	load("key = ctrl+shift+[ send prev\nkey = ctrl+[ send one\nkey = alt+Cyrillic_es send es\n"
	     "key = alt+print send ap\nkey = ctrl+pause send cp\nkey = ctrl+\u00fc send ue\n"
	     "key = shift+tab send st\nmouse = ctrl+middle copy");
	OK(!told[0]);
	OK(!strcmp(press('[', XK_Cyrillic_ha, '[', C|S), "ttysend") && !strcmp(with.s, "prev"));
	OK(!strcmp(press('{', XK_Cyrillic_ha, '[', C|S), "ttysend") && !strcmp(with.s, "prev"));
	OK(!strcmp(press('[', XK_Cyrillic_ha, '[', C), "ttysend") && !strcmp(with.s, "one"));
	OK(!strcmp(press(XK_Cyrillic_es, XK_Cyrillic_es, 'c', A), "ttysend") && !strcmp(with.s, "es"));
	OK(!strcmp(press('c', 'c', 'c', A), "-"));
	OK(!strcmp(press(XK_Sys_Req, XK_Print, 0, A), "ttysend") && !strcmp(with.s, "ap"));
	OK(!strcmp(press(XK_Break, XK_Pause, 0, C), "ttysend") && !strcmp(with.s, "cp"));
	OK(!strcmp(press(0xfc, 0xfc, 0, C), "ttysend") && !strcmp(with.s, "ue"));
	OK(!strcmp(press(XK_Break, XK_Pause, 0, 0), "-")); /* config.h's sendbreak */
	OK(!strcmp(click(Button2, C), "clipcopy") && !strcmp(click(Button2, 0), "selpaste"));

	/* two keys for past a program: only both */
	load("mouse-override = ctrl+shift");
	OK(!forced(C) && !forced(S) && forced(C|S) && forced(C|S|A) && unforced(C|S|A) == A);
	load("mouse-override = none");
	OK(!forced(C|S) && !forced(0));

	load("");
	OK(forced(S) && !forced(C));
	OK(!strcmp(press('F', 'f', 'f', C|S), "search"));
	OK(!strcmp(click(Button5, 0), "wheeldown") && with.i == 3);
}

static unsigned rnd(void) { static uint32_t x = 2463534242u; x ^= x << 13; x ^= x >> 17; return x ^= x << 5; }

/* The scrollback at other sizes: the newest rows stay, in their order. */
static void
scrollbacks(void)
{
	int i, k, n = 0, num, sizes[] = { 0, 1, 2, 3, 5, 6, 7, 8, 50, 1000 };
	char buf[32];

	load("scrollback = 50");
	tnew(20, 5);
	for (i = 0; i < 6000; i++) {
		switch (rnd() % 12) {
		case 0:
			thistsize(sizes[rnd() % LEN(sizes)]);
			break;
		case 1:
			tresize(20, 2 + rnd() % 6);
			break;
		case 2:
			if (rnd() % 8 == 0)
				tclearhist(), n = -1;
			break;
		case 3:
			kscroll((int)(rnd() % 100) - 50);
			break;
		default:
			for (k = rnd() % 30; k > 0; k--) {
				static int count;

				num = snprintf(buf, sizeof(buf), "%d\r\n", ++count);
				twrite(buf, num, 0);
			}
		}
		if (term.histn > histsize || term.scr > term.histn || term.scr < 0)
			FAIL("%d rows of %d, view %d", term.histn, histsize, term.scr);
		/* each row one less than the one after it, up from the screen */
		num = -1;
		for (k = term.row - 1; k >= -term.histn; k--) {
			Line l = HLINE(k);
			int v = 0, x;

			for (x = 0; x < 20 && l[x].u >= '0' && l[x].u <= '9'; x++)
				v = v * 10 + l[x].u - '0';
			if (!x) {
				if (k < 0 && num > 0)
					FAIL("row %d of %d is empty", k, term.histn);
				continue;
			}
			if (num >= 0 && v != num - 1)
				FAIL("row %d is %d, before %d", k, v, num);
			num = v;
		}
	}
	/* what a smaller one keeps */
	thistsize(1000);
	for (i = 0; i < 1500; i++) {
		n = snprintf(buf, sizeof(buf), "x%d\r\n", i);
		twrite(buf, n, 0);
	}
	OK(term.histn == 1000);
	kscroll(900);
	thistsize(10);
	OK(term.histn == 10 && term.scr == 10 && histsize == 10);
	n = snprintf(buf, sizeof(buf), "x%d", 1500 - (term.row - 1) - 1);
	for (i = 0; i < n; i++)
		OK(HLINE(-1)[i].u == (Rune)buf[i]);
	/* a selection in the rows that go goes with them, another stays */
	selstart(0, 0, 0);
	selextend(3, 0, SEL_REGULAR, 0);
	selextend(3, 0, SEL_REGULAR, 1);
	OK(sel.ob.y == -10);
	thistsize(500);
	OK(sel.ob.x != -1 && sel.ob.y == -10);
	thistsize(5);
	OK(sel.ob.x == -1);
	/* on the other screen too */
	twrite("\033[?1049h", 8, 0);
	thistsize(0);
	OK(term.histn == 0);
	twrite("\033[?1049l", 8, 0);
	for (i = 0; i < 20; i++)
		twrite("a\r\n", 3, 0);
	kscroll(5);
	OK(term.histn == 0 && term.scr == 0);
	thistsize(HISTSIZE);
}

static int
changed(void)
{
	usleep(20000);
	return userfileschanged();
}

/* The files as editors and theme switchers write them. */
static void
watching(void)
{
	char home[200], under[300], cfg[400], tmp[400], cmd[1500];
	int fd, what;
	pid_t pid;

	snprintf(home, sizeof(home), "%s/home", dir);
	snprintf(cmd, sizeof(cmd), "mkdir -p %s/.config %s/themes", home, home);
	assert(!system(cmd));
	setenv("HOME", home, 1);
	unsetenv("UNDERTERM_CONFIG");
	unsetenv("UNDERTERM_COLORS");
	snprintf(under, sizeof(under), "%s/.config/underterm", home);
	snprintf(cfg, sizeof(cfg), "%s/config", under);
	loaduserconfig();
	loadusercolors();
	watchuserfiles();
	usedfont = font;
	OK(!changed());
	/* the first file ever, with its folder */
	snprintf(cmd, sizeof(cmd), "mkdir %s; echo 'padding-x = 3' > %s", under, cfg);
	assert(!system(cmd));
	OK(changed() & 2);
	reloaduserfiles(3);
	OK(padx0 == 3);
	/* written in place */
	put(cfg, "padding-x = 4\n");
	OK(changed() == 2);
	reloaduserfiles(2);
	OK(padx0 == 4);
	OK(!changed());
	/* made anew and written slowly: not before it is whole */
	unlink(cfg);
	OK(changed() == 2);
	fd = open(cfg, O_WRONLY | O_CREAT, 0644);
	OK(!changed());
	assert(write(fd, "padding-x = 5\n", 14) == 14);
	OK(!changed());
	close(fd);
	OK(changed() == 2);
	/* made elsewhere and linked here, whole */
	unlink(cfg);
	OK(changed() == 2);
	snprintf(tmp, sizeof(tmp), "%s/.new", under);
	put(tmp, "padding-x = 7\n");
	assert(!link(tmp, cfg) && !unlink(tmp));
	OK(changed() == 2);
	/* the old one put aside, and a new one written, as some editors do:
	 * it is not told as gone in between */
	snprintf(tmp, sizeof(tmp), "%s/config~", under);
	assert(!rename(cfg, tmp));
	fd = open(cfg, O_WRONLY | O_CREAT, 0644);
	OK(!changed());
	assert(write(fd, "padding-x = 8\n", 14) == 14);
	close(fd);
	assert(!unlink(tmp));
	OK(changed() == 2);
	OK(!changed());
	/* the same when the new one is a moment late */
	assert(!rename(cfg, tmp));
	if (!(pid = fork())) {
		usleep(10000);
		put(cfg, "padding-x = 9\n");
		_exit(0);
	}
	what = userfileschanged();
	OK(!access(cfg, F_OK));
	assert(pid > 0 && waitpid(pid, NULL, 0) == pid && !unlink(tmp));
	OK((what | changed()) == 2);
	reloaduserfiles(2);
	OK(padx0 == 9);
	/* put in its place */
	snprintf(tmp, sizeof(tmp), "%s/.config.swp", under);
	put(tmp, "padding-x = 6\n");
	OK(!changed());
	rename(tmp, cfg);
	OK(changed() == 2);
	reloaduserfiles(2);
	OK(padx0 == 6);
	/* colours by a link to another folder, which is then pointed elsewhere */
	snprintf(cmd, sizeof(cmd), "cd %s; echo 'background = #111111' > themes/a; "
	         "echo 'background = 222222' > themes/b; ln -s ../../themes/a .config/underterm/colors", home);
	assert(!system(cmd));
	OK(changed() == 1);
	reloaduserfiles(1);
	OK(!strcmp(usercol[defaultbg], "#111111"));
	snprintf(cmd, sizeof(cmd), "cd %s; echo 'background = #333333' > themes/a", home);
	assert(!system(cmd));
	OK(changed() == 1);
	reloaduserfiles(1);
	OK(!strcmp(usercol[defaultbg], "#333333"));
	snprintf(cmd, sizeof(cmd), "cd %s; ln -sfn ../../themes/b .config/underterm/colors", home);
	assert(!system(cmd));
	OK(changed() == 1);
	reloaduserfiles(1);
	OK(!strcmp(usercol[defaultbg], "#222222"));
	snprintf(cmd, sizeof(cmd), "cd %s; echo 'background = #444444' > themes/a", home);
	assert(!system(cmd));
	OK(!changed()); /* not the one linked to any more */
	/* a colour that is none is told, and the others count */
	snprintf(cmd, sizeof(cmd), "cd %s; printf 'background = #12\\npalette = 1=#aabbcc\\n"
	         "palette = 300=#aabbcc\\ncursor-color = cell-foreground\\nselection-background = x\\n' > themes/b", home);
	assert(!system(cmd));
	OK(changed() == 1);
	told[0] = '\0';
	reloaduserfiles(1);
	OK(strstr(told, "line 1: \"#12\" is not a colour") && strstr(told, "(and 1 more)"));
	OK(!usercol[defaultbg] && !strcmp(usercol[1], "#aabbcc"));

	/* the folder moved away and made again, then a link to one */
	snprintf(cmd, sizeof(cmd), "cd %s/.config; mv underterm old; cp -r old underterm", home);
	assert(!system(cmd));
	OK(changed() == 3);
	reloaduserfiles(3);
	put(cfg, "padding-x = 21\n");
	OK(changed() == 2);
	reloaduserfiles(2);
	OK(padx0 == 21);
	snprintf(cmd, sizeof(cmd), "cd %s/.config; rm -r underterm; ln -s old underterm", home);
	assert(!system(cmd));
	OK(changed() == 3);
	reloaduserfiles(3);
	put(cfg, "padding-x = 22\n");
	OK(changed() == 2);
	reloaduserfiles(2);
	OK(padx0 == 22);

	/* a notice goes when its file is right again, not with the other one */
	put(cfg, "nothing = 1\n");
	reloaduserfiles(2);
	OK(strstr(told, "config, line 1"));
	reloaduserfiles(1);
	OK(strstr(told, "config, line 1") || strstr(told, "is not a colour"));
	put(cfg, "padding-x = 1\n");
	snprintf(cmd, sizeof(cmd), "cd %s; echo 'background = #222222' > themes/b", home);
	assert(!system(cmd));
	reloaduserfiles(3);
	OK(!told[0]);

	/* fonts: loaded again only when it is another; the text used is ours */
	put(cfg, "font = One:size=12\n");
	reloaduserfiles(2);
	fontloads = 0;
	put(cfg, "font = One:size=12\npadding-x = 9\n");
	reloaduserfiles(2);
	OK(fontloads == 0 && usedfont == font);
	usedfontsize = 20;
	put(cfg, "font = One:size=12\ncell-height = 1.5\n");
	reloaduserfiles(2);
	OK(fontloads == 1 && usedfontsize == 20); /* zoomed as it was */
	put(cfg, "font = Broken:size=12\ncell-height = 1.5\n");
	told[0] = '\0';
	reloaduserfiles(2);
	OK(fontloads == 1 && !strcmp(font, "One:size=12") && usedfont == font);
	OK(strstr(told, "config: the font \"Broken:size=12\" cannot be opened"));
	put(cfg, "font = Two:size=12\n");
	reloaduserfiles(2);
	OK(fontloads == 2 && !strcmp(usedfont, "Two:size=12") && usedfontsize == 12);
	unlink(cfg);
	reloaduserfiles(2);
	OK(usedfont == font && font == settings[0].def.s);
	put(cfg, "padding-x = 13\n");
	reloaduserfiles(2);
	OK(padx0 == 13);
	while (changed()) ;
	unlink(cfg);
	OK(changed() == 2);
	reloaduserfiles(2);
	OK(padx0 == 0);
	put(cfg, "padding-x = 14\n");
	reloaduserfiles(2);
	OK(padx0 == 14);
	while (changed()) ;
	snprintf(tmp, sizeof(tmp), "%s/.away", under);
	rename(cfg, tmp);
	OK(changed() == 2);
	reloaduserfiles(2);
	OK(padx0 == 0);
	unlink(tmp);
	snprintf(tmp, sizeof(tmp), "%s/colors", under);
	unlink(tmp);
	OK(changed() == 1);
	reloaduserfiles(1);
	OK(!usercol[1]);
}

/* Lines of nonsense: said to be so, and nothing worse. */
static void
nonsense(void)
{
	static const char *bits[] = { "key", "mouse", "=", " ", "ctrl+", "shift+", "+", "f", "\"",
		"#", "\\x", "\\", "send", "zoom-in", "1e999", "-1", "nan", "\t", "\n", "\r", "font",
		"scrollback", "word-delimiters", "\xff\xfe", "\xe2\x82", "0", "wheel-up", "none",
		":size=", "shell", "/", "cursor-shape", "palette", "background", "999999999999", "%s%n" };
	char text[6000];
	int i, k;

	for (i = 0; i < 20000; i++) {
		text[0] = '\0';
		for (k = rnd() % 40; k > 0; k--) {
			strcat(text, bits[rnd() % LEN(bits)]);
			if (rnd() % 4 == 0)
				strcat(text, bits[2 + rnd() % 2]);
		}
		if (i % 500 == 0) {
			memset(text, 'x', 5000);
			strcpy(text + 5000, "\npadding-x = 8\n");
		}
		load(text);
		if (i % 500 == 0 && padx0 != 8) {
			FAIL("a long line spoils the next");
		}
		loadusercolors();
	}
}

int
main(void)
{
	char cmd[300];

	assert(mkdtemp(dir));
	snprintf(conf, sizeof(conf), "%s/config", dir);
	setenv("UNDERTERM_CONFIG", conf, 1);
	setenv("UNDERTERM_COLORS", conf, 1);
	assert((quiet = fopen("/dev/null", "w")));
	example();
	values();
	keys();
	scrollbacks();
	watching();
	setenv("UNDERTERM_CONFIG", conf, 1);
	setenv("UNDERTERM_COLORS", conf, 1);
	nonsense();
	snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
	assert(!system(cmd));
	puts("settings: values, keys, scrollback, watch, 20000 files of nonsense");
	return 0;
}
