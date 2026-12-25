/* the second terminal of frame-oracle.c, as it is seen from there */
void cl_new(int cols, int rows);
int cl_write(const char *, int);
void cl_size(int *cols, int *rows);
const Glyph *cl_row(int y);      /* below 0: the scrollback, -1 the newest */
int cl_histn(void);
int cl_alt(void);
int cl_kbd(void);
const char *cl_link(int);
const struct front *cl_front(void);
void cl_cursor(int *x, int *y);
const char *cl_unclean(void);
