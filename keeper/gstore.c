/* The keeper's own picture store. Not written yet: there are no pictures. */
#define WAYLAND
#include <stddef.h>
#include "../term.h"
#include "../graphics.h"
#include "core.h"

GraphicsCommandResult graphics_command_result;

int gr_image_count(void) { return 0; }
int gr_parse_command(char *s, size_t n) { (void)s, (void)n; return 0; }
void gr_limit(size_t n) { (void)n; }
size_t gr_bytes(void) { return 0; }
int gr_picture(uint32_t n, Buf *b) { (void)n, (void)b; return 0; }

Glyph *
gr_get_glyph_underneath_image(uint32_t id, uint32_t placement, int col, int row)
{
	(void)id, (void)placement, (void)col, (void)row;
	return NULL;
}
