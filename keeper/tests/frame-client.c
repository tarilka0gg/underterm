/*
 * The second terminal of frame-oracle.c: the core once more, given nothing
 * but frames. Its names are made local when it is linked in (frame.sh), all
 * but those that begin with cl_.
 */
#include "../../term.c"
#include "../../rowcolumn_diacritics_helpers.c"
#include "frame-front.h"
#include "frame-client.h"

void
cl_new(int cols, int rows)
{
	int i;

	if (!cmdfd && (cmdfd = open("/dev/null", O_RDWR)) < 0)
		die("/dev/null: %s\n", strerror(errno));
	iofd = -1; /* what is for a printer goes nowhere */
	if (term.row) {
		/* the terminal as ESC c leaves it, its scrollback gone too */
		twrite("\033c", 2, 0);
		tresize(cols, rows);
		twrite("\033c\033[3J", 6, 0);
		for (i = 0; i < LEN(linkurl); i++) {
			free(linkurl[i]);
			linkurl[i] = NULL;
		}
		lastlink = 0;
	} else {
		tnew(cols, rows);
	}
	frontreset();
}

int
cl_write(const char *s, int n)
{
	return twrite(s, n, 0);
}

void
cl_size(int *cols, int *rows)
{
	*cols = term.col;
	*rows = term.row;
}

const Glyph *
cl_row(int y)
{
	return HLINE(y);
}

int cl_histn(void) { return term.histn; }
int cl_text(Rune u, char *s) { return celltext(u, s); }
int cl_alt(void) { return IS_SET(MODE_ALTSCREEN) != 0; }
int cl_kbd(void) { return tkbdflags(); }
const char *cl_link(int id) { return id ? linkurl[id] : NULL; }
const struct front *cl_front(void) { return &front; }

void
cl_cursor(int *x, int *y)
{
	*x = term.c.x;
	*y = term.c.y;
}

/* what a frame has to leave behind: nothing under way, plain looks, no link,
 * no scroll region */
const char *
cl_unclean(void)
{
	if (term.esc)
		return "a sequence is not finished";
	if (term.c.attr.mode || term.c.attr.fg != defaultfg ||
	    term.c.attr.bg != defaultbg || term.c.attr.decor != DECOR_DEFAULT_COLOR)
		return "the looks are not as after CSI 0 m";
	if (term.c.attr.link)
		return "a link is open";
	if (term.top != 0 || term.bot != term.row - 1)
		return "a scroll region is left";
	if (!IS_SET(MODE_WRAP) || IS_SET(MODE_INSERT) || (term.c.state & CURSOR_ORIGIN))
		return "a mode is left";
	return NULL;
}
