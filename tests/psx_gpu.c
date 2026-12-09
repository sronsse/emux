#include <assert.h>
#include <clock.h>
#include <controller.h>
#include <cpu.h>
#include <event.h>
#include <memory.h>
#include <video.h>

#define XY(x, y) ((uint32_t)(x) | ((uint32_t)(y) << 16))
#define UV(v) ((uint32_t)(v) << 8)
#define PAGE_15BIT (0x0101u << 16)

struct list_link *controllers;
static int width;
static int height;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

void cpu_interrupt(int irq)
{
	(void)irq;
	assert(0 && "unexpected GPU IRQ");
}

bool video_init(struct video_specs *vs)
{
	video_set_size(vs->width, vs->height);
	return true;
}

void video_set_size(int w, int h)
{
	width = w;
	height = h;
}

void video_get_size(int *w, int *h)
{
	*w = width;
	*h = height;
}

void video_deinit(void) {}
void video_lock(void) {}
void video_unlock(void) {}
void video_update(void) {}

void video_set_pixel(int x, int y, struct color color)
{
	(void)x;
	(void)y;
	(void)color;
}

static void gp0(uint32_t word)
{
	memory_writel(0, word, 0);
}

static uint16_t read_pixel(unsigned int x, unsigned int y)
{
	gp0(0xc0000000);
	gp0(XY(x, y));
	gp0(XY(1, 1));
	return memory_readl(0, 0);
}

static void textured_triangle(uint32_t p1, uint32_t p2, uint32_t p3,
	unsigned int v1, unsigned int v2, unsigned int v3)
{
	gp0(0x25000000);
	gp0(p1);
	gp0(UV(v1));
	gp0(p2);
	gp0(PAGE_15BIT | UV(v2));
	gp0(p3);
	gp0(UV(v3));
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 7),
		DMA("dma", 2),
		CLK("clk", 53222400),
		IRQ("vblk_irq", 0),
		IRQ("gpu_irq", 1)
	};
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 5
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);
	unsigned int i;

	assert(controller && controller->init(&instance));
	controller->reset(&instance);

	/* One texel per row; its word is exactly V + 1. */
	gp0(0xa0000000);
	gp0(XY(64, 0));
	gp0(XY(1, 64));
	for (i = 0; i < 64; i += 2)
		gp0((i + 1) | ((i + 2) << 16));
	gp0(0xe3000000);
	gp0(0xe4000000 | 1023 | (511 << 10));

	/* V varies horizontally even though U stays constant. */
	textured_triangle(XY(10, 10), XY(18, 10), XY(10, 18), 0, 32, 0);
	assert(read_pixel(11, 11) == 5);
	assert(read_pixel(15, 11) == 21);

	/* Reversed winding and a split triangle both retain the gradient. */
	textured_triangle(XY(38, 10), XY(30, 10), XY(30, 18), 32, 0, 0);
	assert(read_pixel(31, 11) == 5);
	assert(read_pixel(35, 11) == 21);
	textured_triangle(XY(50, 8), XY(58, 12), XY(50, 20), 0, 32, 0);
	assert(read_pixel(51, 14) == 5);
	assert(read_pixel(54, 14) == 17);

	/* At the exact top edge both vertices specify V=1. This sloped
	 * edge formerly accumulated enough round-off to sample row 0.
	 */
	textured_triangle(XY(167, 134), XY(186, 134), XY(167, 222), 1, 1, 62);
	assert(read_pixel(170, 134) == 2);
	assert(read_pixel(178, 134) == 2);

	/* Raw Gouraud-textured packets carry vertex colors, but the GPU
	 * ignores them and dithering. A zero color must not black out a
	 * nonzero texel, including the second triangle of a quad.
	 */
	gp0(0xe1000200);
	gp0(0x35000000);
	gp0(XY(62, 10));
	gp0(0);
	gp0(0);
	gp0(XY(70, 10));
	gp0(PAGE_15BIT);
	gp0(0);
	gp0(XY(62, 18));
	gp0(0);
	assert(read_pixel(63, 11) == 1);

	gp0(0x3d000000);
	gp0(XY(72, 10));
	gp0(0);
	gp0(0);
	gp0(XY(80, 10));
	gp0(PAGE_15BIT);
	gp0(0);
	gp0(XY(72, 18));
	gp0(0);
	gp0(0);
	gp0(XY(80, 18));
	gp0(0);
	assert(read_pixel(73, 11) == 1);
	assert(read_pixel(78, 16) == 1);


	/* Broken Sword uploads its 256-color palette to the final row of
	 * VRAM. Y=511 is valid; it must not overwrite row zero.
	 */
	gp0(0xa0000000);
	gp0(XY(640, 511));
	gp0(XY(2, 1));
	gp0(0x03e00000);
	assert(read_pixel(641, 0) == 0);
	assert(read_pixel(641, 511) == 0x03e0);
	assert(read_pixel(641, 1023) == 0x03e0);

	/* Draw a raw 4-bit sprite using color index 1 in that palette. */
	gp0(0xa0000000);
	gp0(XY(128, 0));
	gp0(XY(1, 1));
	gp0(1);
	gp0(0xe1000002);
	gp0(0x65000000);
	gp0(XY(120, 160));
	gp0((40u | (511u << 6)) << 16);
	gp0(XY(1, 1));
	assert(read_pixel(120, 160) == 0x03e0);

	/* Both VRAM-to-VRAM origins use the same nine-bit mask. */
	gp0(0x80000000);
	gp0(XY(641, 511));
	gp0(XY(650, 1));
	gp0(XY(1, 1));
	assert(read_pixel(650, 1) == 0x03e0);
	gp0(0x80000000);
	gp0(XY(650, 1));
	gp0(XY(650, 511));
	gp0(XY(1, 1));
	assert(read_pixel(650, 0) == 0);
	assert(read_pixel(650, 511) == 0x03e0);


	/* Textured polygon page selection persists for the next sprite. */
	gp0(0xe1000002);
	textured_triangle(XY(195, 10), XY(200, 10), XY(195, 15), 0, 0, 0);
	assert((memory_readl(0, 4) & 0x1ff) == 0x101);
	gp0(0x65000000);
	gp0(XY(200, 160));
	gp0(0);
	gp0(XY(1, 1));
	assert(read_pixel(200, 160) == 1);

	/* Model-space line vertices can be negative before an E5 offset.
	 * Draw a red diagonal crossing the model origin.
	 */
	gp0(0xe5000000 | 256u | (120u << 11));
	gp0(0x400000ff);
	gp0(XY((-10 & 0x7ff), (-10 & 0x7ff)));
	gp0(XY(2, 2));
	assert(read_pixel(250, 114) == 0x001f);
	assert(read_pixel(257, 121) == 0x001f);
	gp0(0xe5000000);

	/* Polygon size is tested on signed vertices before drawing-area
	 * clipping. These oversized triangles otherwise reach visible pixels. */
	gp0(0xe3000000);
	gp0(0xe4000000 | 1023u | (511u << 10));
	gp0(0x200000ff);
	gp0(XY(-200 & 0x7ff, 260));
	gp0(XY(824, 260));
	gp0(XY(780, 325));
	assert(read_pixel(780, 270) == 0);
	gp0(0x200000ff);
	gp0(XY(-199 & 0x7ff, 260));  /* Horizontal span 1023 is legal. */
	gp0(XY(824, 260));
	gp0(XY(780, 325));
	assert(read_pixel(780, 270) == 0x001f);

	gp0(0x2000ff00);
	gp0(XY(850, -180 & 0x7ff));
	gp0(XY(940, 332));
	gp0(XY(850, 332));
	assert(read_pixel(865, 280) == 0);
	gp0(0x2000ff00);
	gp0(XY(850, -179 & 0x7ff));  /* Vertical span 511 is legal. */
	gp0(XY(940, 332));
	gp0(XY(850, 332));
	assert(read_pixel(865, 280) == 0x03e0);

	/* A display-protected VRAM fill only touches the undrawn field.
	 * Change the origin parity to exercise both choices, then switch
	 * to progressive scanout and confirm both rows are writable.
	 */
	memory_writel(0, 0x08000027, 4);  /* 640x480 interlaced */
	memory_writel(0, 0x05000000, 4);  /* Display origin Y=0 */
	gp0(0xe1000000);                  /* Disable drawing to display */
	gp0(0x020000ff);
	gp0(XY(672, 100));
	gp0(XY(16, 2));
	assert(read_pixel(672, 100) == 0);
	assert(read_pixel(672, 101) == 0x001f);

	memory_writel(0, 0x05000400, 4);  /* Display origin Y=1 */
	gp0(0x0200ff00);
	gp0(XY(672, 100));
	gp0(XY(16, 2));
	assert(read_pixel(672, 100) == 0x03e0);
	assert(read_pixel(672, 101) == 0x001f);

	gp0(0xe1000400);                  /* Allow drawing to display */
	gp0(0x02ff0000);
	gp0(XY(672, 100));
	gp0(XY(16, 2));
	assert(read_pixel(672, 100) == 0x7c00);
	assert(read_pixel(672, 101) == 0x7c00);

	memory_writel(0, 0x08000003, 4);  /* 640x240 noninterlaced */
	gp0(0xe1000000);
	gp0(0x020000ff);
	gp0(XY(672, 100));
	gp0(XY(16, 2));
	assert(read_pixel(672, 100) == 0x001f);
	assert(read_pixel(672, 101) == 0x001f);

	/* Fields suppress writes without advancing their texture more slowly.
	 * The source at y=0..63 was populated with words V+1 above.
	 */
	memory_writel(0, 0x08000027, 4);
	memory_writel(0, 0x05000000, 4);
	gp0(0xe1000101);                  /* 15-bit texture at X=64 */
	gp0(0x65000000);
	gp0(XY(700, 100));
	gp0(0u);
	gp0(XY(1, 6));
	assert(read_pixel(700, 100) == 0);
	assert(read_pixel(700, 101) == 2);
	assert(read_pixel(700, 103) == 4);
	assert(read_pixel(700, 105) == 6);

	/* The flipped rectangle similarly skips source rows in reverse. */
	gp0(0xe1002101);
	gp0(0x65000000);
	gp0(XY(702, 100));
	gp0(UV(8));
	gp0(XY(1, 6));
	assert(read_pixel(702, 101) == 8);
	assert(read_pixel(702, 103) == 6);
	assert(read_pixel(702, 105) == 4);

	/* An additive quad must cover the shared sloped diagonal exactly
	 * once. A 9-by-8 rectangle makes all interior shared X fractional.
	 */
	memory_writel(0, 0x08000003, 4);
	gp0(0xe1000420);
	gp0(0x2a000040);
	gp0(XY(720, 150));
	gp0(XY(729, 150));
	gp0(XY(720, 158));
	gp0(XY(729, 158));
	for (unsigned int y = 150; y < 158; y++)
		for (unsigned int x = 720; x < 729; x++)
			assert(read_pixel(x, y) == 8);

	/* A separated Gouraud triangle follows the same coverage rule;
	 * the left edge is fractional and nothing outside it is touched. */
	gp0(0x32004000);
	gp0(XY(739, 150));
	gp0(0x00004000);
	gp0(XY(730, 158));
	gp0(0x00004000);
	gp0(XY(739, 158));
	assert(read_pixel(737, 151) == 0);
	assert(read_pixel(738, 151) == 0x0100);

	clock_remove_all();
	memory_region_remove_all();
	dma_channel_remove_all();
	event_remove_all();
	controller->deinit(&instance);
	return 0;
}
