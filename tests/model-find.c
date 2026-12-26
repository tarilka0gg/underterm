/* The search in the scrollback (tfind and what follows it in term.c). */
#include "stubs.h"
void xdrawtoast(void) {}
int xbarcells(int moved) { return 0; }
void xdrawbar(int y1, int y2, int moved) {}

static int fails;

static void
put(const char *s)
{
	twrite(s, strlen(s), 0);
}

/* What is selected is s, and it is in the view. */
static void
at(const char *what, const char *s)
{
	char *g = getsel();

	if (!(g ? s && !strcmp(g, s) : !s) || (g && (sel.nb.y + term.scr < 0 ||
	    sel.ne.y + term.scr >= term.row))) {
		printf("model-find: %s: \"%s\" at row %d (view %d), not \"%s\"\n", what,
		       g ? g : "nothing", sel.nb.y, term.scr, s ? s : "nothing");
		fails++;
	}
	free(g);
}

static void
type(const char *s)
{
	tfindtext(s, strlen(s));
}

int
main(void)
{
	char buf[320];
	int i, y;

	setlocale(LC_CTYPE, "C.UTF-8");
	selinit();
	tnew(20, 5);
	put("first needle\r\n");
	for (i = 0; i < 100; i++)
		put(i == 50 ? "x Needle and needle\r\n" : i == 70 ?
		    "0123456789abcdefSPLITword\r\n" : i == 80 ?
		    "\xd0\x9f\xd1\x80\xd0\xb8\xd0\xb2\xd0\xb5\xd1\x82 "
		    "\xe6\xbc\xa2\xe5\xad\x97 z\r\n" : "row\r\n");
	put("end");

	tfind(1);
	at("nothing typed", NULL);
	type("n"); at("n", "n");
	type("eedle"); at("typed on", "needle");
	y = sel.nb.y;
	tfindgo(1); at("older, the same row", "Needle");
	if (sel.nb.y != y)
		printf("model-find: not in the same row\n"), fails++;
	tfindgo(1); at("older", "needle");
	if (sel.nb.y != -term.histn)
		printf("model-find: not the first row\n"), fails++;
	tfindgo(1); at("no older one", "needle");
	tfindbar(buf, sizeof(buf));
	if (!strstr(buf, "no more"))
		printf("model-find: \"%s\"\n", buf), fails++;
	tfindgo(-1); at("newer", "Needle");
	/* what is written meanwhile does not move it away */
	put("\r\nmore\r\nand more\r\n"); at("output", "Needle");
	tfindgo(-1); at("newer again", "needle");
	type("Q"); at("not there", NULL);
	tfindtext(NULL, 0); at("the letter taken away", "needle");

	tfind(0); at("ended", NULL);
	if (tfinding())
		printf("model-find: still on\n"), fails++;
	kscroll(-HISTSIZE);
	tfind(1); type("Needle"); at("upper case is itself", "Needle");
	tfindgo(1); at("no other one", "Needle");

	tfind(0); kscroll(-HISTSIZE);
	tfind(1); type("splitw"); at("over a wrapped row", "SPLITw");
	tfind(0); tfind(1); type("\xd0\xbf\xd1\x80\xd0\xb8"); at("Cyrillic", "\xd0\x9f\xd1\x80\xd0\xb8");
	tfind(0); tfind(1); type("\xe6\xbc\xa2\xe5\xad\x97 z"); at("wide", "\xe6\xbc\xa2\xe5\xad\x97 z");

	/* pasted text is searched for, its first line */
	tfind(0); kscroll(-HISTSIZE); tfind(1);
	snprintf(buf, sizeof(buf), "first\nrm -rf");
	ttypaste(buf, strlen(buf), 1, 1); at("paste", "first");

	/* matches over many rows of a narrow window, where others in the same row
	 * go nearly as far: in reading those the row itself was lost once */
	tfind(0); tresize(3, 60);
	put("\r\n---");
	for (i = 0; i < 60; i++)
		put("a");
	put("b\r\n");
	for (i = 0; i < 70; i++)
		put("-\r\n");
	for (i = 1; i < 60; i++) {
		memset(buf, 'a', i);
		strcpy(buf + i, "b");
		tfind(0); tfind(1); type(buf);
		at("many rows", buf);
	}
	tresize(20, 5);

	/* longer than the search takes, and other window sizes */
	for (i = 0; i < 100; i++)
		type("long");
	tresize(7, 3); tfindgo(1); tresize(90, 40); tfindgo(0);
	tfind(0); tfind(1); type("NEEDLE"); tfindtext(NULL, 0);
	put("\033[?1049h\033[Halternate needle"); tfind(0); tfind(1);
	type("needle"); at("alternate screen", "needle");
	tfindgo(1); at("only what it shows", "needle");
	put("\033[?1049l"); tfindgo(1);

	if (!fails)
		printf("model-find: ok\n");
	return fails != 0;
}
