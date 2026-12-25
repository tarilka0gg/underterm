/*
 * The graphics commands (graphics.c, Wayland build) without a window: what
 * they answer, and that broken ones do no harm. Built with
 * the sanitizers: they see more than the answers say.
 */
#define WAYLAND
#include "../graphics.c"

/* settings and the rest of the terminal */
unsigned graphics_max_single_image_file_size = 20 * 1024 * 1024;
unsigned graphics_total_file_cache_size = 300 * 1024 * 1024;
unsigned graphics_max_single_image_ram_size = 100 * 1024 * 1024;
unsigned graphics_max_total_ram_size = 300 * 1024 * 1024;
unsigned graphics_max_total_placements = 4096;
double graphics_excess_tolerance_ratio = 0.05;
unsigned graphics_animation_min_delay = 20;
const char graphics_cache_dir_template[] = "/tmp/st-images-XXXXXX";
void complain(const char *fmt, ...) { (void)fmt; }
void grwl_touch(int a, int b) { (void)a, (void)b; }
void grwl_touch_keep(int a, int b) { (void)a, (void)b; }
void gr_schedule_image_redraw_by_id(uint32_t id) { (void)id; }
static Glyph cells[2]; /* the screen */
void
gr_for_each_image_cell(int (*callback)(void *, Glyph *), void *data)
{
	int i;

	for (i = 0; i < LEN(cells); i++)
		if (cells[i].mode & ATTR_IMAGE)
			callback(data, &cells[i]);
}
static int shown; /* placement 1/1 is on the screen */
void
gr_for_each_shown_image(void (*callback)(uint32_t, uint32_t))
{
	if (shown)
		callback(1, 1);
}
int grwl_pending(int y, int *a, int *b, uint32_t *c) { return 0; }

static int fails;

/* The answer to a command. */
static const char *
say(const char *fmt, ...)
{
	static char buf[4096];
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	gr_parse_command(buf, strlen(buf));
	return graphics_command_result.response;
}

static void
is(const char *what, int ok)
{
	if (!ok) {
		printf("model-graphics: %s: failed\n", what);
		fails++;
	}
}
#define OK(what, ...)  is(what, strstr(say(__VA_ARGS__), ";OK") != NULL)
#define BAD(what, ...) is(what, strstr(say(__VA_ARGS__), ";OK") == NULL)

/* A file in /dev/shm or /tmp of n bytes; its name as base64. */
static char *
file(const char *dir, const char *name, size_t n)
{
	static char b[512];
	static const char d[] =
		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char path[256], *o = b;
	const unsigned char *s = (const unsigned char *)path;
	size_t i, l;
	int fd;

	snprintf(path, sizeof(path), "%s/%s", dir, name);
	if ((fd = open(path, O_CREAT|O_TRUNC|O_RDWR, 0600)) < 0 || ftruncate(fd, n))
		perror(path), exit(1);
	close(fd);
	if (!strcmp(dir, "/dev/shm"))
		snprintf(path, sizeof(path), "/%s", name);
	for (l = strlen(path), i = 0; i < l; i += 3) {
		unsigned v = s[i] << 16 | (i + 1 < l ? s[i+1] << 8 : 0) |
		             (i + 2 < l ? s[i+2] : 0);
		*o++ = d[v >> 18], *o++ = d[v >> 12 & 63];
		*o++ = i + 1 < l ? d[v >> 6 & 63] : '=';
		*o++ = i + 2 < l ? d[v & 63] : '=';
	}
	*o = '\0';
	return b;
}

/* The first 8 x 8 pixels. */
static void
pixels(Pixmap p, uint32_t *to)
{
	int x, y, s = pixman_image_get_stride(p) / 4;

	for (y = 0; y < MIN(pixman_image_get_height(p), 8); y++)
		for (x = 0; x < MIN(pixman_image_get_width(p), 8); x++)
			to[y * 8 + x] = pixman_image_get_data(p)[y * s + x];
}

int
main(void)
{
	Image *img;
	ImagePlacement *a, *b, *c;
	char name[64], path[128];
	uint32_t cell;

	gr_init(NULL, NULL, 0);
	is("no folder without a picture", !*cache_dir);
	current_cw = 8, current_ch = 16;

	OK("a picture", "Gi=1,f=24,s=1,v=1,a=t;AAAA");

	/* placement ids have 32 bits, a cell of the screen has room for 24 */
	OK("placement 0x1000007", "Ga=p,i=1,p=16777223,c=1,r=1");
	cell = graphics_command_result.placeholder.placement_id;
	OK("placement 0x2000007", "Ga=p,i=1,p=33554439,c=2,r=1");
	OK("placement 7", "Ga=p,i=1,p=7,c=3,r=1");
	is("7 stays 7", graphics_command_result.placeholder.placement_id == 7);
	img = gr_find_image(1);
	a = gr_find_client_placement(img, 16777223);
	b = gr_find_client_placement(img, 33554439);
	c = gr_find_client_placement(img, 7);
	is("three placements", a && b && c && a != b && b != c && a != c);
	is("found by its cell", a && cell <= 0xFFFFFF && gr_find_placement(img, cell) == a);
	is("the answer has the whole id", strstr(say("Ga=p,i=1,p=16777223,c=4,r=1"),
	                                         "p=16777223") != NULL);
	is("placed again, the same cells",
	   graphics_command_result.placeholder.placement_id == cell &&
	   kh_size(img->placements) == 3);

	/* two cells of the default placement, one without its id: once deleted */
	for (int i = 0; i < 2; i++) {
		cells[i].mode = ATTR_IMAGE;
		tsetimgid(&cells[i], 1);
		tsetimgrow(&cells[i], 1);
		tsetimgcol(&cells[i], 1);
		tsetisclassicplaceholder(&cells[i], 1);
	}
	tsetimgplacementid(&cells[0], gr_find_placement(img, 0)->placement_id);
	say("Ga=d,d=i,i=1");
	is("deleted once", kh_size(img->placements) == 2 && !(cells[0].mode & ATTR_IMAGE) &&
	   !(cells[1].mode & ATTR_IMAGE));

	/* a temporary file that is only asked about */
	snprintf(name, sizeof(name), "tty-graphics-protocol-%d", (int)getpid());
	OK("query of a temporary file", "Ga=q,i=2,t=t,f=24,s=2,v=2;%s",
	   file("/tmp", name, 12));
	snprintf(path, sizeof(path), "/tmp/%s", name);
	is("the temporary file is deleted", access(path, F_OK));
	unlink(path);

	/* shared memory without all it is said to hold */
	BAD("short shared memory", "Ga=T,i=3,t=s,f=32,s=512,v=512;%s",
	    file("/dev/shm", name, 4096));
	snprintf(path, sizeof(path), "/dev/shm/%s", name);
	unlink(path);

	/* a picture in pieces: the answer comes with the last, and is for the
	 * whole of it; the pieces after the first have no id */
	is("no answer to the first piece", !*say("Ga=T,i=5,p=6,f=24,s=2,v=1,m=1;AAAA"));
	is("the answer to the last", strstr(say("Gm=0;AAAA"), "i=5,p=6;OK") != NULL);
	say("Ga=T,i=5,f=24,s=3,v=1,m=1;AAAA");
	is("no answer to one between", !*say("Gm=1;AAAA"));
	is("an error is told too", strstr(say("Gm=0;"), "i=5;E") != NULL);
	say("Ga=T,i=5,q=1,f=24,s=2,v=1,m=1;AAAA");
	is("no OK when not wanted", !*say("Gm=0;AAAA"));
	say("Ga=T,i=5,q=2,f=24,s=3,v=1,m=1;AAAA");
	is("nor an error", !*say("Gm=0;AAAA"));
	say("Ga=T,i=5,f=24,s=2,v=1,m=1;AAAA");
	is("nor when a later piece says so", !*say("Gm=0,q=2;AAAA"));
	say("Ga=T,f=24,s=2,v=1,m=1;AAAA");
	is("nor for a picture without an id", !*say("Gm=0;AAAA"));
	say("Ga=d,d=I,i=5");

	/* sizes no picture has */
	BAD("negative size", "Ga=T,i=4,f=24,s=-2147483648,v=2;AAAA");
	BAD("huge size", "Ga=T,i=4,f=24,s=2147483647,v=2147483647;AAAA");
	say("Ga=p,i=1,p=9,c=2147483647,r=-5,x=2147483647,w=2147483647,h=-1");
	say("Ga=p,i=1,p=9,c=100000,r=100000");
	is("a grid of a sane size",
	   graphics_command_result.placeholder.columns <= 4096 &&
	   graphics_command_result.placeholder.rows <= 4096);
	/* a frame far off the picture */
	say("Ga=f,i=1,f=24,s=1,v=1,x=2147483647,y=-2147483648;AAAA");
	say("Ga=f,i=1,f=24,s=1,v=1,x=-2147483648,y=2147483647,c=77;AAAA");
	say("Ga=a,i=1,s=3,v=1,r=2,z=2147483647,c=2");
	say("Ga=d,d=I,i=1");
	say("Ga=d,d=A");

	/* what is let go when a window is quiet, and made again as it was */
	gr_delete_all_images();
	is("nothing is left", images_ram_size == 0);
	{
		static const uint32_t ids[] = { 1, 2 };
		static uint32_t before[2][64];
		Pixmap p;
		ImagePlacement *pl[2];
		int i;

		/* 2 x 2 pixels in one cell of 8 x 16, from a file */
		for (i = 0; i < 2; i++) {
			OK("a picture to rest", "Ga=T,i=%d,p=1,f=100,t=d,c=1,r=1;"
			   "iVBORw0KGgoAAAANSUhEUgAAAAIAAAACCAIAAAD91JpzAAAAFklEQVR4nGNgiNpy"
			   "InE3g1zUlmeJuwEmiAYhs/x9HgAAAABJRU5ErkJggg==", (int)ids[i]);
			pl[i] = gr_find_image_and_placement(ids[i], 1);
			p = pl[i] ? gr_load_pixmap(pl[i], 1, 8, 16) : 0;
			is("it has pixels", p != 0);
			if (!p)
				return 1;
			pixels(p, before[i]);
			pl[i]->atime -= 5000;
			pl[i]->image->first_frame.atime -= 5000;
		}
		gr_rest(1000, LONG_MAX);
		is("the decoded picture goes", !pl[0]->image->first_frame.imlib_object);
		is("what is drawn stays", pl[0]->first_pixmap && pl[1]->first_pixmap);
		shown = 1;
		gr_rest(1000, 0);
		is("so it does when it is on the screen", pl[0]->first_pixmap != 0);
		is("out of sight it goes", !pl[1]->first_pixmap);
		is("all is counted", images_ram_size ==
		   gr_placement_current_ram_size(pl[0]));
		p = gr_load_pixmap(pl[1], 1, 8, 16);
		is("and comes back", p != 0);
		if (p)
			pixels(p, before[0]);
		is("the same as before", !memcmp(before[0], before[1], sizeof(before[0])) &&
		   before[0][0] != before[0][1]);
		/* without its file it is kept */
		gr_delete_imagefile(&pl[1]->image->first_frame);
		pl[1]->atime -= 5000;
		pl[1]->image->first_frame.atime -= 5000;
		gr_rest(1000, 0);
		is("one that could not come back stays", pl[1]->first_pixmap &&
		   pl[1]->image->first_frame.imlib_object);
	}

	/* the folder for the files: made with the first picture, gone in the end */
	snprintf(path, sizeof(path), "%s", cache_dir);
	is("there is a folder", *path && !access(path, F_OK));
	gr_remove_cache_dir();
	is("and then none", access(path, F_OK));
	OK("another picture", "Gi=6,f=24,s=1,v=1,a=t;AAAA");
	snprintf(path, sizeof(path), "%s", cache_dir);
	is("made again for the next", *path && !access(path, F_OK));
	gr_deinit();
	is("and gone", access(path, F_OK));

	if (!fails)
		printf("model-graphics: ok\n");
	return fails != 0;
}
