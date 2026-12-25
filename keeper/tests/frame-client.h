/* What frame-oracle.c may ask of its second terminal (frame-client.c). */
void cl_new(int cols, int rows);
int cl_write(const char *, int n);          /* bytes taken */
void cl_size(int *cols, int *rows);
const Glyph *cl_row(int y);                 /* below 0: its scrollback, -1 the newest */
int cl_text(Rune u, char *s);               /* celltext, with its own table of clusters */
int cl_histn(void);
int cl_alt(void);
int cl_kbd(void);
const char *cl_link(int id);
const struct front *cl_front(void);
void cl_cursor(int *x, int *y);
const char *cl_unclean(void);
