#if defined(__aarch64__)
#include "psx_sprite_neon.h"
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <bitops.h>
#include <clock.h>
#include <cpu.h>
#include <controller.h>
#include <event.h>
#include <memory.h>
#include <util.h>
#include <video.h>

#define SCREEN_WIDTH	640
#define SCREEN_HEIGHT	480
#define FPS		60.0f

#define GP0		0x00
#define GP1		0x04
#define GPUREAD		0x00
#define GPUSTAT		0x04

#define VRAM_SIZE	MB(1)
#define FIFO_SIZE	16
#define FB_W		1024
#define FB_H		512

#define STP_HALF	0
#define STP_ADD		1
#define STP_SUB		2
#define STP_QUARTER	3

#define TEX_4BIT	0
#define TEX_8BIT	1
#define TEX_15BIT	2

#define GPU_TYPE	2

#define DMA_DIR_OFF		0
#define DMA_DIR_FIFO_STATUS	1
#define DMA_DIR_CPU_TO_GP0	2
#define DMA_DIR_GPUREAD_TO_CPU	3

struct render_data {
	uint8_t tex_page_x;
	uint8_t tex_page_y;
	uint8_t tex_page_colors;
	uint8_t clut_x;
	uint16_t clut_y;
	uint8_t semi_transparency;
	bool opaque;
	bool textured;
	bool raw;
	bool dithering;
};

struct pixel {
	int16_t x;
	int16_t y;
	struct color c;
	uint8_t u;
	uint8_t v;
	struct render_data *render_data;
};

struct line {
	int left;
	int right;
	float x1;
	float x2;
	float y;
	struct color c1;
	struct color c2;
	float u1;
	float u2;
	float v1;
	float v2;
	struct render_data *render_data;
};

struct triangle_edge {
	int x;
	int y;
	int dx;
	int dy;
};

struct triangle {
	float x1;
	float y1;
	float x2;
	float y2;
	float x3;
	float y3;
	struct color c1;
	struct color c2;
	struct color c3;
	float u1;
	float v1;
	float u2;
	float v2;
	float u3;
	float v3;
	struct render_data *render_data;
};

struct rectangle {
	int16_t x;
	int16_t y;
	uint16_t width;
	uint16_t height;
	struct color c;
	uint8_t u;
	uint8_t v;
	struct render_data *render_data;
};

struct ray {
	int16_t x1;
	int16_t y1;
	int16_t x2;
	int16_t y2;
	struct color c1;
	struct color c2;
	struct render_data *render_data;
};

union vertex {
	uint32_t raw;
	struct {
		int32_t x_coord:11;
		int32_t unused1:5;
		int32_t y_coord:11;
		int32_t unused2:5;
	};
};

union color_attr {
	uint32_t raw;
	struct {
		uint32_t red:8;
		uint32_t green:8;
		uint32_t blue:8;
		uint32_t unused:8;
	};
};

struct tex_page_attr {
	uint16_t x_base:4;
	uint16_t y_base:1;
	uint16_t semi_transparency:2;
	uint16_t colors:2;
	uint16_t unused1:2;
	uint16_t tex_disable:1;
	uint16_t unused2:2;
	uint16_t unused3:2;
};

struct clut_attr {
	uint16_t x_coord:6;
	uint16_t y_coord:9;
	uint16_t unused:1;
};

struct tex_coords {
	uint8_t u;
	uint8_t v;
};

struct dimensions {
	uint32_t width:16;
	uint32_t height:16;
};

union cmd_fill_rectangle {
	uint32_t raw[3];
	struct {
		union color_attr color;
		union vertex top_left;
		struct dimensions dimensions;
	};
};

union cmd_monochrome_poly {
	uint32_t raw[5];
	struct {
		union color_attr color;
		union vertex v1;
		union vertex v2;
		union vertex v3;
		union vertex v4;
	};
};

union cmd_textured_poly {
	uint32_t raw[9];
	struct {
		union color_attr color;
		union vertex v1;
		struct {
			struct tex_coords tex_coords1;
			struct clut_attr palette;
		};
		union vertex v2;
		struct {
			struct tex_coords tex_coords2;
			struct tex_page_attr tex_page;
		};
		union vertex v3;
		struct {
			struct tex_coords tex_coords3;
			uint16_t unused1;
		};
		union vertex v4;
		struct {
			struct tex_coords tex_coords4;
			uint16_t unused2;
		};
	};
};

union cmd_shaded_poly {
	uint32_t raw[8];
	struct {
		union color_attr color1;
		union vertex v1;
		union color_attr color2;
		union vertex v2;
		union color_attr color3;
		union vertex v3;
		union color_attr color4;
		union vertex v4;
	};
};

union cmd_shaded_textured_poly {
	uint32_t raw[12];
	struct {
		union color_attr color1;
		union vertex v1;
		struct {
			struct tex_coords tex_coords1;
			struct clut_attr palette;
		};
		union color_attr color2;
		union vertex v2;
		struct {
			struct tex_coords tex_coords2;
			struct tex_page_attr tex_page;
		};
		union color_attr color3;
		union vertex v3;
		struct {
			struct tex_coords tex_coords3;
			uint16_t unused1;
		};
		union color_attr color4;
		union vertex v4;
		struct {
			struct tex_coords tex_coords4;
			uint16_t unused2;
		};
	};
};

union cmd_monochrome_line {
	uint32_t raw[3];
	struct {
		union color_attr color;
		union vertex v1;
		union vertex v2;
	};
};

union cmd_shaded_line {
	uint32_t raw[4];
	struct {
		union color_attr color1;
		union vertex v1;
		union color_attr color2;
		union vertex v2;
	};
};

union cmd_monochrome_rect {
	uint32_t raw[3];
	struct {
		union color_attr color;
		union vertex top_left;
		struct dimensions dimensions;
	};
};

union cmd_textured_rect {
	uint32_t raw[4];
	struct {
		union color_attr color;
		union vertex top_left;
		struct {
			struct tex_coords tex_coords;
			struct clut_attr palette;
		};
		struct dimensions dimensions;
	};
};

union cmd_copy_rect_vram_to_vram {
	uint32_t raw[4];
	struct {
		uint32_t command;
		union vertex src;
		union vertex dest;
		struct dimensions dimensions;
	};
};

union cmd_copy_rect {
	uint32_t raw[3];
	struct {
		uint32_t command;
		union vertex xy;
		struct dimensions dimensions;
	};
};

struct cmd_draw_mode_setting {
	uint32_t x_base:4;
	uint32_t y_base:1;
	uint32_t semi_transparency:2;
	uint32_t colors:2;
	uint32_t dither:1;
	uint32_t drawing_allowed:1;
	uint32_t disable:1;
	uint32_t rect_x_flip:1;
	uint32_t rect_y_flip:1;
	uint32_t unused:10;
	uint32_t opcode:8;
};

struct cmd_tex_window_setting {
	uint32_t mask_x:5;
	uint32_t mask_y:5;
	uint32_t offset_x:5;
	uint32_t offset_y:5;
	uint32_t unused:4;
	uint32_t opcode:8;
};

struct cmd_set_drawing_area {
	uint32_t x_coord:10;
	uint32_t y_coord:10;
	uint32_t unused:4;
	uint32_t opcode:8;
};

struct cmd_set_drawing_offset {
	int32_t x_offset:11;
	int32_t y_offset:11;
	uint32_t unused:2;
	uint32_t opcode:8;
};

struct cmd_mask_bit_setting {
	uint32_t set_while_drawing:1;
	uint32_t check_before_draw:1;
	uint32_t unused:22;
	uint32_t opcode:8;
};

struct cmd_display_enable {
	uint32_t display_on_off:1;
	uint32_t unused:23;
	uint32_t opcode:8;
};

struct cmd_dma_dir {
	uint32_t dir:2;
	uint32_t unused:22;
	uint32_t opcode:8;
};

struct cmd_start_of_display_area {
	uint32_t x:10;
	uint32_t y:9;
	uint32_t unused:5;
	uint32_t opcode:8;
};

struct cmd_horizontal_display_range {
	uint32_t x1:12;
	uint32_t x2:12;
	uint32_t opcode:8;
};

struct cmd_vertical_display_range {
	uint32_t y1:10;
	uint32_t y2:10;
	uint32_t unused:4;
	uint32_t opcode:8;
};

struct cmd_display_mode {
	uint32_t horizontal_res_1:2;
	uint32_t vertical_res:1;
	uint32_t video_mode:1;
	uint32_t color_depth:1;
	uint32_t vertical_interlace:1;
	uint32_t horizontal_res_2:1;
	uint32_t reverse:1;
	uint32_t unused:16;
	uint32_t opcode:8;
};

struct cmd_texture_disable {
	uint32_t disable:1;
	uint32_t unused:23;
	uint32_t opcode:8;
};

struct cmd_get_gpu_info {
	uint32_t info:4;
	uint32_t unused:20;
	uint32_t opcode:8;
};

union cmd {
	uint32_t raw;
	struct {
		uint32_t data:24;
		uint32_t opcode:8;
	};
	struct cmd_draw_mode_setting draw_mode_setting;
	struct cmd_tex_window_setting tex_window_setting;
	struct cmd_set_drawing_area set_drawing_area;
	struct cmd_set_drawing_offset set_drawing_offset;
	struct cmd_mask_bit_setting mask_bit_setting;
	struct cmd_display_enable display_enable;
	struct cmd_dma_dir dma_dir;
	struct cmd_start_of_display_area start_of_display_area;
	struct cmd_horizontal_display_range horizontal_display_range;
	struct cmd_vertical_display_range vertical_display_range;
	struct cmd_display_mode display_mode;
	struct cmd_texture_disable texture_disable;
	struct cmd_get_gpu_info get_gpu_info;
};

struct poly_line_data {
	int step;
	union vertex v1;
	union vertex v2;
	union color_attr color1;
	union color_attr color2;
};

struct copy_data {
	uint16_t x;
	uint16_t y;
	uint16_t min_x;
	uint16_t min_y;
	uint16_t max_x;
};

union stat {
	uint32_t raw;
	struct {
		uint32_t tex_page_x_base:4;
		uint32_t tex_page_y_base:1;
		uint32_t semi_transparency:2;
		uint32_t tex_page_colors:2;
		uint32_t dither:1;
		uint32_t drawing_allowed:1;
		uint32_t set_mask_bit:1;
		uint32_t draw_pixels:1;
		uint32_t reserved:1;
		uint32_t reverse:1;
		uint32_t tex_disable:1;
		uint32_t horizontal_res_2:1;
		uint32_t horizontal_res_1:2;
		uint32_t vertical_res:1;
		uint32_t video_mode:1;
		uint32_t color_depth:1;
		uint32_t vertical_interlace:1;
		uint32_t display_disable:1;
		uint32_t irq:1;
		uint32_t dma_data_req:1;
		uint32_t ready_recv_cmd:1;
		uint32_t ready_send_vram:1;
		uint32_t ready_recv_dma:1;
		uint32_t dma_dir:2;
		uint32_t odd:1;
	};
};

struct fifo {
	uint32_t data[FIFO_SIZE];
	int pos;
	int num;
	bool cmd_in_progress;
	uint8_t cmd_opcode;
	int cmd_half_word_count;
};

struct read_buffer {
	uint8_t cmd;
	uint32_t data;
	struct copy_data copy_data;
};

struct gpu {
	uint8_t vram[VRAM_SIZE];
	union stat stat;
	uint8_t tex_window_mask_x;
	uint8_t tex_window_mask_y;
	uint8_t tex_window_offset_x;
	uint8_t tex_window_offset_y;
	uint16_t drawing_area_x1;
	uint16_t drawing_area_y1;
	uint16_t drawing_area_x2;
	uint16_t drawing_area_y2;
	int16_t drawing_offset_x;
	int16_t drawing_offset_y;
	uint16_t display_area_src_x;
	uint16_t display_area_src_y;
	uint16_t display_area_dest_x1;
	uint16_t display_area_dest_x2;
	uint16_t display_area_dest_y1;
	uint16_t display_area_dest_y2;
	int dot_cycles;
	int dot_reciprocal;
	int display_cycles;
	int display_height;
	bool interlaced_480;
	bool x_flip;
	bool y_flip;
	bool tex_disable;
	bool odd;
	uint16_t h;
	uint16_t v;
	struct read_buffer read_buffer;
	struct poly_line_data poly_line_data;
	struct copy_data copy_data;
	struct fifo fifo;
	struct region region;
	struct dma_channel dma_channel;
	struct clock clock;
	struct event *dot_clock;
	int vblk_irq;
	int gpu_irq;
};

static bool gpu_init(struct controller_instance *instance);
static void gpu_reset();
static void gpu_deinit(struct controller_instance *instance);
static uint32_t gpu_readl(struct gpu *gpu, address_t address);
static void gpu_writel(struct gpu *gpu, uint32_t l, address_t address);
static uint32_t gpu_dma_readl(struct gpu *gpu);
static void gpu_dma_writel(struct gpu *gpu, uint32_t l);
static void gpu_process_fifo(struct gpu *gpu);
static void gpu_gp0_cmd(struct gpu *gpu, union cmd cmd);
static void gpu_gp1_cmd(struct gpu *gpu, union cmd cmd);
static void gpu_inc_counters(struct gpu *gpu, int num_cycles);
static void gpu_tick(struct gpu *gpu);
#ifdef EMUX_PSX_FAST_TICKS
void emux_gpu_tick(void *data) { gpu_tick(data); }
#endif


static bool draw_allowed(struct gpu *gpu, int y);
static void draw_pixel(struct gpu *gpu, struct pixel *pixel);
static void draw_line(struct gpu *gpu, struct line *line);
static void draw_triangle_flat_bottom(struct gpu *gpu, struct triangle *tri,
	const struct triangle_edge *a, const struct triangle_edge *b);
static void draw_triangle_flat_top(struct gpu *gpu, struct triangle *tri,
	const struct triangle_edge *a, const struct triangle_edge *b);
static void draw_triangle(struct gpu *gpu, struct triangle *tri);
static void draw_rectangle(struct gpu *gpu, struct rectangle *rectangle);
static void draw_ray(struct gpu *gpu, struct ray *ray);

static inline bool fifo_empty(struct fifo *fifo);
static inline bool fifo_full(struct fifo *fifo);
static inline uint8_t fifo_cmd(struct fifo *fifo);
static inline bool fifo_enqueue(struct fifo *fifo, uint32_t data);
static inline bool fifo_dequeue(struct fifo *fifo, uint32_t *data, int size);

static inline void cmd_nop();
static inline void cmd_clear_cache(struct gpu *gpu);
static inline void cmd_fill_rectangle(struct gpu *gpu);
static inline void cmd_int_request(struct gpu *gpu);
static inline void cmd_monochrome_3p_poly(struct gpu *gpu, bool opaque);
static inline void cmd_monochrome_4p_poly(struct gpu *gpu, bool opaque);
static inline void cmd_textured_3p_poly(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_textured_4p_poly(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_shaded_3p_poly(struct gpu *gpu, bool opaque);
static inline void cmd_shaded_4p_poly(struct gpu *gpu, bool opaque);
static inline void cmd_shaded_textured_3p_poly(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_shaded_textured_4p_poly(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_monochrome_line(struct gpu *gpu, bool opaque);
static inline void cmd_monochrome_poly_line(struct gpu *gpu, bool opaque);
static inline void cmd_shaded_line(struct gpu *gpu, bool opaque);
static inline void cmd_shaded_poly_line(struct gpu *gpu, bool opaque);
static inline void cmd_monochrome_rect_var(struct gpu *gpu, bool opaque);
static inline void cmd_monochrome_rect_1x1(struct gpu *gpu, bool opaque);
static inline void cmd_monochrome_rect_8x8(struct gpu *gpu, bool opaque);
static inline void cmd_monochrome_rect_16x16(struct gpu *gpu, bool opaque);
static inline void cmd_tex_rect_var(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_tex_rect_1x1(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_tex_rect_8x8(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_tex_rect_16x16(struct gpu *gpu, bool opaque, bool raw);
static inline void cmd_copy_rect_vram_to_vram(struct gpu *gpu);
static inline void cmd_copy_rect_cpu_to_vram(struct gpu *gpu);
static inline void cmd_copy_rect_vram_to_cpu(struct gpu *gpu);
static inline void cmd_draw_mode_setting(struct gpu *gpu, union cmd cmd);
static inline void cmd_tex_window_setting(struct gpu *gpu, union cmd cmd);
static inline void cmd_set_drawing_area_tl(struct gpu *gpu, union cmd cmd);
static inline void cmd_set_drawing_area_br(struct gpu *gpu, union cmd cmd);
static inline void cmd_set_drawing_offset(struct gpu *gpu, union cmd cmd);
static inline void cmd_mask_bit_setting(struct gpu *gpu, union cmd cmd);

static inline void cmd_reset_gpu(struct gpu *gpu);
static inline void cmd_reset_cmd_buffer(struct gpu *gpu);
static inline void cmd_ack_interrupt(struct gpu *gpu);
static inline void cmd_display_enable(struct gpu *gpu, union cmd cmd);
static inline void cmd_dma_dir(struct gpu *gpu, union cmd cmd);
static inline void cmd_start_of_display_area(struct gpu *gpu, union cmd cmd);
static inline void cmd_horizontal_display_range(struct gpu *gpu, union cmd cmd);
static inline void cmd_vertical_display_range(struct gpu *gpu, union cmd cmd);
static inline void cmd_display_mode(struct gpu *gpu, union cmd cmd);
static inline void cmd_texture_disable(struct gpu *gpu, union cmd cmd);
static inline void cmd_get_gpu_info(struct gpu *gpu, union cmd cmd);

static struct mops gpu_mops = {
	.readl = (readl_t)gpu_readl,
	.writel = (writel_t)gpu_writel
};

static struct dma_ops gpu_dma_ops = {
	.readl = (dma_readl_t)gpu_dma_readl,
	.writel = (dma_writel_t)gpu_dma_writel
};

static int8_t dither_pattern[] = {
	-4, 0, -3, 1,
	2, -2, 3, -1,
	-3, 1, -4, 0,
	3, -1, 2, -2
};

bool draw_allowed(struct gpu *gpu, int y)
{
	bool mode_480;
	bool odd_a;
	bool odd_b;

	/* Certain rendering commands prohibit rendering. This is a technique
	used for interlaced mode preventing odd or even lines from being
	rendered depending on the current odd/even state. This effectively
	brings double-buffering capability to interlaced mode. */

	/* Return true if drawing is allowed */
	if (gpu->stat.drawing_allowed)
		return true;

	/* Return true if 480-lines interlaced mode is disabled */
	mode_480 = (gpu->stat.vertical_res == 1);
	mode_480 &= (gpu->stat.vertical_interlace == 1);
	if (!mode_480)
		return true;

	/* Set odd A flag based on Y coordinate (line to be rendered) */
	odd_a = (y & 1);

	/* Set odd B flag based on display area Y coordinate and GPU state */
	odd_b = ((gpu->display_area_src_y + (gpu->stat.odd ? 1 : 0)) & 1);

	/* Allow rendering only if odd flags do not match */
	return (odd_a != odd_b);
}

static void draw_pixel_at(struct gpu *gpu, const struct pixel *pixel,
	int x, int y)
{
	struct render_data *render_data = pixel->render_data;
	struct color dest;
	uint16_t data;
	uint16_t bg;
	uint32_t pixel_off;
	uint32_t clut_off;
	uint32_t tex_off;
	uint8_t index;
	int16_t r;
	int16_t g;
	int16_t b;
	uint8_t u;
	uint8_t v;
	int8_t dither;
	int dither_x;
	int dither_y;
	bool opaque;

	/* Coordinates have already been clipped by the caller. */
	pixel_off = (x + y * FB_W) * sizeof(uint16_t);

	/* A masked destination can be rejected without loading its low byte. */
	if (gpu->stat.draw_pixels && (gpu->vram[pixel_off] & 0x80))
		return;

	/* Set initial color components and data */
	r = pixel->c.r;
	g = pixel->c.g;
	b = pixel->c.b;
	data = 0;

	/* Set opaque flag based on render data */
	opaque = render_data->opaque;

	/* Check if texture data needs to be sampled */
	if (render_data->textured && !gpu->stat.tex_disable) {
		/* Adapt texture coordinates based on texture window as such:
		(Texcoord AND (NOT (Mask * 8))) OR ((Offset AND Mask) * 8) */
		u = pixel->u & ~(gpu->tex_window_mask_x * 8);
		u |= (gpu->tex_window_offset_x & gpu->tex_window_mask_x) * 8;
		v = pixel->v & ~(gpu->tex_window_mask_y * 8);
		v |= (gpu->tex_window_offset_y & gpu->tex_window_mask_y) * 8;

		/* Set palette offset (unused for 15-bit textures) */
		clut_off = render_data->clut_x * 16;
		clut_off += render_data->clut_y * FB_W;
		clut_off *= sizeof(uint16_t);

		/* Set texel offset based on texture page and V coordinate */
		tex_off = render_data->tex_page_x * 64;
		tex_off += (render_data->tex_page_y * 256 + v) * FB_W;
		tex_off *= sizeof(uint16_t);

		/* Set final texel offset based on texture bits per pixel */
		switch (render_data->tex_page_colors) {
		case TEX_4BIT:
			/* Update offset (each texel is 4-bit wide) */
			tex_off += (u / 4) * sizeof(uint16_t);

			/* Set palette index (get appropriate nibble) */
			data = gpu->vram[tex_off] << 8;
			data |= gpu->vram[tex_off + 1];
			index = bitops_getw(&data, (u % 4) * 4, 4);

			/* Compute final texture offset */
			tex_off = clut_off + index * sizeof(uint16_t);
			break;
		case TEX_8BIT:
			/* Update offset (each texel is 8-bit wide) */
			tex_off += (u / 2) * sizeof(uint16_t);

			/* Set palette index (get appropriate byte) */
			data = gpu->vram[tex_off] << 8;
			data |= gpu->vram[tex_off + 1];
			index = bitops_getw(&data, (u % 2) * 8, 8);

			/* Compute final texture offset */
			tex_off = clut_off + index * sizeof(uint16_t);
			break;
		case TEX_15BIT:
		default:
			/* Update offset (each texel is 16-bit wide) */
			tex_off += u * sizeof(uint16_t);
			break;
		}

		/* Get final texel data and discard pixel if texel is 0 */
		data = (gpu->vram[tex_off] << 8) | gpu->vram[tex_off + 1];
		if (data == 0)
			return;

		/* Update opaque state based on texel STP bit if needed */
		if (!opaque)
			opaque = !bitops_getw(&data, 15, 1);

		/* Extract texel color components */
		r = bitops_getw(&data, 0, 5) << 3;
		g = bitops_getw(&data, 5, 5) << 3;
		b = bitops_getw(&data, 10, 5) << 3;

		/* Blend color if needed (8bit values of 0x80 are brightest and
		values 0x81..0xFF are "brighter than bright" allowing to make
		textures about twice brighter than they are) */
		if (!render_data->raw) {
			/* Blend pixel */
			r = (r * pixel->c.r) / 0x80;
			g = (g * pixel->c.g) / 0x80;
			b = (b * pixel->c.b) / 0x80;

			/* Clamp result */
			r = (r >= 0x00) ? ((r <= 0xFF) ? r : 0xFF) : 0x00;
			g = (g >= 0x00) ? ((g <= 0xFF) ? g : 0xFF) : 0x00;
			b = (b >= 0x00) ? ((b <= 0xFF) ? b : 0xFF) : 0x00;
		}
	}

	/* Handle dithering if requested */
	if (render_data->dithering) {
		/* Get dither value from 4x4 dither pattern */
		dither_x = x & 0x03;
		dither_y = y & 0x03;
		dither = dither_pattern[dither_x + dither_y * 4];

		/* Set color components */
		r += dither;
		g += dither;
		b += dither;

		/* Clamp result */
		r = (r >= 0x00) ? ((r <= 0xFF) ? r : 0xFF) : 0x00;
		g = (g >= 0x00) ? ((g <= 0xFF) ? g : 0xFF) : 0x00;
		b = (b >= 0x00) ? ((b <= 0xFF) ? b : 0xFF) : 0x00;
	}

	/* Convert pixel from 24-bit to 15-bit */
	r >>= 3;
	g >>= 3;
	b >>= 3;

	/* Check if semi-transparency mode is requested */
	if (!opaque) {
		/* Only semitransparent pixels need the destination color. */
		bg = (gpu->vram[pixel_off] << 8) | gpu->vram[pixel_off + 1];
		dest.r = bitops_getw(&bg, 0, 5);
		dest.g = bitops_getw(&bg, 5, 5);
		dest.b = bitops_getw(&bg, 10, 5);

		/* Handle semi-transparency operation */
		switch (render_data->semi_transparency) {
		case STP_HALF:
			r = (dest.r + r) / 2;
			g = (dest.g + g) / 2;
			b = (dest.b + b) / 2;
			break;
		case STP_ADD:
			r += dest.r;
			g += dest.g;
			b += dest.b;
			break;
		case STP_SUB:
			r = dest.r - r;
			g = dest.g - g;
			b = dest.b - b;
			break;
		case STP_QUARTER:
		default:
			r = dest.r + (r / 4);
			g = dest.g + (g / 4);
			b = dest.b + (b / 4);
			break;
		}

		/* Clamp result */
		r = (r >= 0x00) ? ((r <= 0x1F) ? r : 0x1F) : 0x00;
		g = (g >= 0x00) ? ((g <= 0x1F) ? g : 0x1F) : 0x00;
		b = (b >= 0x00) ? ((b <= 0x1F) ? b : 0x1F) : 0x00;
	}

	/* Replace RGB; retain the texel mask bit unless forcing it on. */
	data = (data & 0x8000) | r | (g << 5) | (b << 10);
	if (gpu->stat.set_mask_bit)
		data |= 0x8000;

	/* Write data to frame buffer */
	gpu->vram[pixel_off] = data >> 8;
	gpu->vram[pixel_off + 1] = data;
}

void draw_pixel(struct gpu *gpu, struct pixel *pixel)
{
	int x = pixel->x + gpu->drawing_offset_x;
	int y = pixel->y + gpu->drawing_offset_y;

	if (x < 0 || y < 0 || x >= FB_W || y >= FB_H ||
		x < gpu->drawing_area_x1 || y < gpu->drawing_area_y1 ||
		x > gpu->drawing_area_x2 || y > gpu->drawing_area_y2)
		return;

	draw_pixel_at(gpu, pixel, x, y);
}

void draw_line(struct gpu *gpu, struct line *line)
{
	struct pixel pixel;
	int x;
	int start;
	int left;
	int right;
	int y = (int)line->y + gpu->drawing_offset_y;
	float f;
	float width;
	uint16_t packed;
	uint8_t *dest;
	int dr, dg, db;
	float du, dv;

	/* The hardware's coordinate and offset ranges fit in int16_t.
	 * Reject invisible rows and compute the horizontal clip once.
	 */
	if (y < gpu->drawing_area_y1 || y > gpu->drawing_area_y2 ||
		y < 0 || y >= FB_H)
		return;

	left = gpu->drawing_area_x1;
	right = gpu->drawing_area_x2;
	if (right >= FB_W)
		right = FB_W - 1;
	left -= gpu->drawing_offset_x;
	right -= gpu->drawing_offset_x;

	start = line->left;
	if (start < left)
		start = left;
	if (right >= line->right)
		right = line->right - 1;
	if (start > right)
		return;

	dr = line->c2.r - line->c1.r;
	dg = line->c2.g - line->c1.g;
	db = line->c2.b - line->c1.b;
	du = line->u2 - line->u1;
	dv = line->v2 - line->v1;
	width = line->x2 - line->x1;

	/* Flat opaque spans need neither interpolation nor destination reads. */
	if (!dr && !dg && !db && !line->render_data->textured &&
		line->render_data->opaque && !line->render_data->dithering &&
		!gpu->stat.draw_pixels) {
		packed = (line->c1.r >> 3) | ((line->c1.g >> 3) << 5) |
			((line->c1.b >> 3) << 10);
		if (gpu->stat.set_mask_bit)
			packed |= 0x8000;
		dest = gpu->vram + (y * FB_W + start + gpu->drawing_offset_x) *
			sizeof(uint16_t);
		for (x = start; x <= right; x++) {
			*dest++ = packed >> 8;
			*dest++ = packed;
		}
		return;
	}

	pixel.render_data = line->render_data;
	for (x = start; x <= right; x++) {
		f = (x - line->x1) / width;
		f = (f > 0.0f) ? f : 0.0f;

		pixel.c.r = line->c1.r + f * dr;
		pixel.c.g = line->c1.g + f * dg;
		pixel.c.b = line->c1.b + f * db;
		pixel.u = line->u1 + f * du;
		pixel.v = line->v1 + f * dv;

		draw_pixel_at(gpu, &pixel, x + gpu->drawing_offset_x, y);
	}
}

/* A triangle owns [ceil(left), ceil(right)) on each row. Compute both
 * bounds from the original integer vertices, not from independently
 * accumulated floating-point edges or the synthetic split vertex.
 */
static inline int triangle_edge_x(const struct triangle_edge *edge, int y)
{
	int n = edge->dx * (y - edge->y);

	return edge->x + n / edge->dy + (n % edge->dy > 0);
}

static inline void triangle_span_bounds(struct line *line, int y,
	const struct triangle_edge *a, const struct triangle_edge *b)
{
	int x0 = triangle_edge_x(a, y);
	int x1 = triangle_edge_x(b, y);

	line->left = x0 < x1 ? x0 : x1;
	line->right = x0 < x1 ? x1 : x0;
}

void draw_triangle_flat_bottom(struct gpu *gpu, struct triangle *triangle,
	const struct triangle_edge *a, const struct triangle_edge *b)
{
	float x;
	float y;
	struct color c;
	float u;
	float v;
	struct line l;
	float x1;
	float x2;
	float x1_inc;
	float x2_inc;
	float height;
	float f;

	/* Swap second and third vertices if needed */
	if (triangle->x3 < triangle->x2) {
		x = triangle->x2;
		y = triangle->y2;
		c = triangle->c2;
		u = triangle->u2;
		v = triangle->v2;
		triangle->x2 = triangle->x3;
		triangle->y2 = triangle->y3;
		triangle->c2 = triangle->c3;
		triangle->u2 = triangle->u3;
		triangle->v2 = triangle->v3;
		triangle->x3 = x;
		triangle->y3 = y;
		triangle->c3 = c;
		triangle->u3 = u;
		triangle->v3 = v;
	}

	/* Calculate line X increments. Both edges span the same height. */
	height = triangle->y2 - triangle->y1;
	if (!height)
		return;
	x1_inc = triangle->x2 - triangle->x1;
	x1_inc /= height;
	x2_inc = triangle->x3 - triangle->x1;
	x2_inc /= height;

	/* Initialize X coordinates to first vertex X coordinate */
	x1 = triangle->x1;
	x2 = triangle->x1;

	/* Copy render data */
	l.render_data = triangle->render_data;

	/* Draw triangle */
	for (y = triangle->y1; y < triangle->y2; y++) {
		/* Set line coordinates */
		l.x1 = x1;
		l.x2 = x2;
		l.y = y;

		/* Affine progress depends only on the scanline. Deriving it
		 * from accumulated X can miss an exact texel at an edge.
		 */
		f = (y - triangle->y1) / height;

		/* Compute first vertex color */
		l.c1.r = triangle->c1.r + f * (triangle->c2.r - triangle->c1.r);
		l.c1.g = triangle->c1.g + f * (triangle->c2.g - triangle->c1.g);
		l.c1.b = triangle->c1.b + f * (triangle->c2.b - triangle->c1.b);

		/* Compute first vertex texture coordinates */
		l.u1 = triangle->u1 + f * (triangle->u2 - triangle->u1);
		l.v1 = triangle->v1 + f * (triangle->v2 - triangle->v1);

		/* Compute second vertex color */
		l.c2.r = triangle->c1.r + f * (triangle->c3.r - triangle->c1.r);
		l.c2.g = triangle->c1.g + f * (triangle->c3.g - triangle->c1.g);
		l.c2.b = triangle->c1.b + f * (triangle->c3.b - triangle->c1.b);

		/* Compute second vertex texture coordinates */
		l.u2 = triangle->u1 + f * (triangle->u3 - triangle->u1);
		l.v2 = triangle->v1 + f * (triangle->v3 - triangle->v1);

		/* Update X coordinates */
		x1 += x1_inc;
		x2 += x2_inc;

		/* Draw single line if allowed */
		if (draw_allowed(gpu, l.y)) {
			triangle_span_bounds(&l, (int)y, a, b);
			draw_line(gpu, &l);
		}
	}
}

void draw_triangle_flat_top(struct gpu *gpu, struct triangle *triangle,
	const struct triangle_edge *a, const struct triangle_edge *b)
{
	float x;
	float y;
	struct color c;
	float u;
	float v;
	struct line l;
	float x1;
	float x2;
	float x1_inc;
	float x2_inc;
	float height;
	float f;

	/* Swap first and second vertices if needed */
	if (triangle->x2 < triangle->x1) {
		x = triangle->x1;
		y = triangle->y1;
		c = triangle->c1;
		u = triangle->u1;
		v = triangle->v1;
		triangle->x1 = triangle->x2;
		triangle->y1 = triangle->y2;
		triangle->c1 = triangle->c2;
		triangle->u1 = triangle->u2;
		triangle->v1 = triangle->v2;
		triangle->x2 = x;
		triangle->y2 = y;
		triangle->c2 = c;
		triangle->u2 = u;
		triangle->v2 = v;
	}

	/* Calculate line X increments. Both edges span the same height. */
	height = triangle->y1 - triangle->y3;
	if (!height)
		return;
	x1_inc = triangle->x1 - triangle->x3;
	x1_inc /= height;
	x2_inc = triangle->x2 - triangle->x3;
	x2_inc /= height;

	/* Initialize X coordinates to third vertex X coordinate */
	x1 = triangle->x3;
	x2 = triangle->x3;

	/* Copy render data */
	l.render_data = triangle->render_data;

	/* Draw triangle */
	for (y = triangle->y3; y >= triangle->y1; y--) {
		/* Set line coordinates */
		l.x1 = x1;
		l.x2 = x2;
		l.y = y;

		/* Affine progress depends only on the scanline. Deriving it
		 * from accumulated X can miss an exact texel at an edge.
		 */
		f = (y - triangle->y3) / height;

		/* Compute first vertex color */
		l.c1.r = triangle->c3.r + f * (triangle->c1.r - triangle->c3.r);
		l.c1.g = triangle->c3.g + f * (triangle->c1.g - triangle->c3.g);
		l.c1.b = triangle->c3.b + f * (triangle->c1.b - triangle->c3.b);

		/* Compute first vertex texture coordinates */
		l.u1 = triangle->u3 + f * (triangle->u1 - triangle->u3);
		l.v1 = triangle->v3 + f * (triangle->v1 - triangle->v3);

		/* Compute second vertex color */
		l.c2.r = triangle->c3.r + f * (triangle->c2.r - triangle->c3.r);
		l.c2.g = triangle->c3.g + f * (triangle->c2.g - triangle->c3.g);
		l.c2.b = triangle->c3.b + f * (triangle->c2.b - triangle->c3.b);

		/* Compute second vertex texture coordinates */
		l.u2 = triangle->u3 + f * (triangle->u2 - triangle->u3);
		l.v2 = triangle->v3 + f * (triangle->v2 - triangle->v3);

		/* Update X coordinates */
		x1 -= x1_inc;
		x2 -= x2_inc;

		/* Draw single line if allowed */
		if (draw_allowed(gpu, l.y)) {
			triangle_span_bounds(&l, (int)y, a, b);
			draw_line(gpu, &l);
		}
	}
}

void draw_triangle(struct gpu *gpu, struct triangle *triangle)
{
	float x;
	float y;
	struct color c;
	float u;
	float v;
	struct triangle flat;
	struct triangle_edge upper, lower, full;
	float f;
	float min_x = triangle->x1;
	float max_x = triangle->x1;
	float min_y = triangle->y1;
	float max_y = triangle->y1;

	/* The GPU drops triangles with an oversized vertex span before
	 * clipping. This applies to each triangle of a quad separately. */
	if (triangle->x2 < min_x)
		min_x = triangle->x2;
	if (triangle->x2 > max_x)
		max_x = triangle->x2;
	if (triangle->x3 < min_x)
		min_x = triangle->x3;
	if (triangle->x3 > max_x)
		max_x = triangle->x3;
	if (triangle->y2 < min_y)
		min_y = triangle->y2;
	if (triangle->y2 > max_y)
		max_y = triangle->y2;
	if (triangle->y3 < min_y)
		min_y = triangle->y3;
	if (triangle->y3 > max_y)
		max_y = triangle->y3;
	if (max_x - min_x >= FB_W || max_y - min_y >= FB_H)
		return;

	/* Swap first and second vertices if needed */
	if (triangle->y2 < triangle->y1) {
		x = triangle->x1;
		y = triangle->y1;
		c = triangle->c1;
		u = triangle->u1;
		v = triangle->v1;
		triangle->x1 = triangle->x2;
		triangle->y1 = triangle->y2;
		triangle->c1 = triangle->c2;
		triangle->u1 = triangle->u2;
		triangle->v1 = triangle->v2;
		triangle->x2 = x;
		triangle->y2 = y;
		triangle->c2 = c;
		triangle->u2 = u;
		triangle->v2 = v;
	}

	/* Swap first and third vertices if needed */
	if (triangle->y3 < triangle->y1) {
		x = triangle->x1;
		y = triangle->y1;
		c = triangle->c1;
		u = triangle->u1;
		v = triangle->v1;
		triangle->x1 = triangle->x3;
		triangle->y1 = triangle->y3;
		triangle->c1 = triangle->c3;
		triangle->u1 = triangle->u3;
		triangle->v1 = triangle->v3;
		triangle->x3 = x;
		triangle->y3 = y;
		triangle->c3 = c;
		triangle->u3 = u;
		triangle->v3 = v;
	}

	/* Swap second and third vertices if needed */
	if (triangle->y3 < triangle->y2) {
		x = triangle->x2;
		y = triangle->y2;
		c = triangle->c2;
		u = triangle->u2;
		v = triangle->v2;
		triangle->x2 = triangle->x3;
		triangle->y2 = triangle->y3;
		triangle->c2 = triangle->c3;
		triangle->u2 = triangle->u3;
		triangle->v2 = triangle->v3;
		triangle->x3 = x;
		triangle->y3 = y;
		triangle->c3 = c;
		triangle->u3 = u;
		triangle->v3 = v;
	}

	if (triangle->y1 == triangle->y3)
		return;

	full = (struct triangle_edge){triangle->x1, triangle->y1,
		triangle->x3 - triangle->x1, triangle->y3 - triangle->y1};
	upper = (struct triangle_edge){triangle->x1, triangle->y1,
		triangle->x2 - triangle->x1, triangle->y2 - triangle->y1};
	lower = (struct triangle_edge){triangle->x2, triangle->y2,
		triangle->x3 - triangle->x2, triangle->y3 - triangle->y2};

	/* Draw flat bottom triangle and return if possible */
	if (triangle->y2 == triangle->y3) {
		draw_triangle_flat_bottom(gpu, triangle, &full, &upper);
		return;
	}

	/* Draw flat top triangle and return if possible */
	if (triangle->y1 == triangle->y2) {
		draw_triangle_flat_top(gpu, triangle, &full, &lower);
		return;
	}

	/* Compute new vertex */
	f = triangle->y2 - triangle->y1;
	if (triangle->y1 != triangle->y3)
		f /= triangle->y3 - triangle->y1;
	x = triangle->x1 + f * (triangle->x3 - triangle->x1);
	y = triangle->y2;
	c.r = triangle->c1.r + f * (triangle->c3.r - triangle->c1.r);
	c.g = triangle->c1.g + f * (triangle->c3.g - triangle->c1.g);
	c.b = triangle->c1.b + f * (triangle->c3.b - triangle->c1.b);
	u = triangle->u1 + f * (triangle->u3 - triangle->u1);
	v = triangle->v1 + f * (triangle->v3 - triangle->v1);

	/* Copy render data */
	flat.render_data = triangle->render_data;

	/* Create flat bottom triangle and draw it */
	flat.x1 = triangle->x1;
	flat.y1 = triangle->y1;
	flat.c1 = triangle->c1;
	flat.u1 = triangle->u1;
	flat.v1 = triangle->v1;
	flat.x2 = triangle->x2;
	flat.y2 = triangle->y2;
	flat.c2 = triangle->c2;
	flat.u2 = triangle->u2;
	flat.v2 = triangle->v2;
	flat.x3 = x;
	flat.y3 = y;
	flat.c3 = c;
	flat.u3 = u;
	flat.v3 = v;
	draw_triangle_flat_bottom(gpu, &flat, &full, &upper);

	/* Create flat top triangle and draw it */
	flat.x1 = triangle->x2;
	flat.y1 = triangle->y2;
	flat.c1 = triangle->c2;
	flat.u1 = triangle->u2;
	flat.v1 = triangle->v2;
	flat.x2 = x;
	flat.y2 = y;
	flat.c2 = c;
	flat.u2 = u;
	flat.v2 = v;
	flat.x3 = triangle->x3;
	flat.y3 = triangle->y3;
	flat.c3 = triangle->c3;
	flat.u3 = triangle->u3;
	flat.v3 = triangle->v3;
	draw_triangle_flat_top(gpu, &flat, &full, &lower);
}

/* Raw or neutrally modulated opaque sprites with no texture window can
 * copy texels directly. Keep texture/CLUT reads live: VRAM feedback and
 * overlapping source and destination still observe the original order.
 */
static bool draw_opaque_sprite(struct gpu *gpu, const struct rectangle *rect)
{
	const struct render_data *r = rect->render_data;
	if (!r->textured || !r->opaque || r->dithering || gpu->stat.tex_disable ||
		gpu->stat.draw_pixels || gpu->x_flip || gpu->y_flip ||
		gpu->tex_window_mask_x || gpu->tex_window_mask_y)
		return false;
	if (!r->raw && (rect->c.r != 128 || rect->c.g != 128 || rect->c.b != 128))
		return false;

	const int left = rect->x + gpu->drawing_offset_x;
	const int top = rect->y + gpu->drawing_offset_y;
	int x0 = (left < gpu->drawing_area_x1) ? gpu->drawing_area_x1 : left;
	int y0 = (top < gpu->drawing_area_y1) ? gpu->drawing_area_y1 : top;
	int x1 = left + rect->width;
	int y1 = top + rect->height;
	if (x1 > gpu->drawing_area_x2 + 1) x1 = gpu->drawing_area_x2 + 1;
	if (y1 > gpu->drawing_area_y2 + 1) y1 = gpu->drawing_area_y2 + 1;
	if (x1 > FB_W) x1 = FB_W;
	if (y1 > FB_H) y1 = FB_H;
	if (x0 >= x1 || y0 >= y1) return true;

	uint8_t *vram = gpu->vram;
	const uint8_t *palette = vram + 2 * (r->clut_x * 16 + r->clut_y * FB_W);
	const unsigned u0 = (uint8_t)(rect->u + x0 - left);
	const unsigned tex_x = r->tex_page_x * 128;
	const unsigned tex_y = r->tex_page_y * 256;
	const uint8_t mask = gpu->stat.set_mask_bit ? 0x80 : 0;
#if defined(__aarch64__)
	/* The scalar path preserves draw-order feedback when either source
	 * could be modified by this rectangle. SIMD preloads sources only
	 * for a geometrically disjoint destination.
	 */
	int page_x_words = tex_x / 2;
	int pal_x_words = r->clut_x * 16;
	int py = r->clut_y;
	bool vec4 = r->tex_page_colors == TEX_4BIT && x1 - x0 >= 32 &&
		page_x_words + 64 <= FB_W && pal_x_words + 16 <= FB_W &&
		(x1 <= page_x_words || x0 >= page_x_words + 64 ||
		 y1 <= (int)tex_y || y0 >= (int)tex_y + 256) &&
		(y1 <= py || y0 > py || x1 <= pal_x_words || x0 >= pal_x_words + 16);
	uint8x16x2_t vpalette;
	if (vec4)
		vpalette = vld2q_u8(palette);
#endif


	for (int y = y0; y < y1; y++) {
		if (!draw_allowed(gpu, y - gpu->drawing_offset_y))
			continue;
		unsigned u = u0;
		unsigned v = (uint8_t)(rect->v + y - top);
		const uint8_t *tex = vram + (tex_y + v) * FB_W * 2 + tex_x;
		uint8_t *out = vram + (y * FB_W + x0) * 2;
		switch (r->tex_page_colors) {
		case TEX_4BIT:
#if defined(__aarch64__)
			if (vec4) {
				int x = x0;
				for (; x < x1;) {
					if (!(u & 3u) && u <= 240 && x <= x1 - 16) {
						sprite4_neon_16(out, tex + u / 2, vpalette, mask);
						x += 16;
						u = (u + 16) & 255u;
						out += 32;
					} else {
						unsigned index = (tex[(u >> 1) ^ 1u] >> ((u & 1u) * 4)) & 15u;
						uint8_t hi = palette[index * 2];
						uint8_t lo = palette[index * 2 + 1];
						if (hi | lo) { out[0] = hi | mask; out[1] = lo; }
						x++;
						u = (u + 1) & 255u;
						out += 2;
					}
				}
				break;
			}
#endif
			for (int x = x0; x < x1; x++, out += 2, u = (u + 1) & 255u) {
				unsigned index = (tex[(u >> 1) ^ 1u] >> ((u & 1u) * 4)) & 15u;
				uint8_t hi = palette[index * 2];
				uint8_t lo = palette[index * 2 + 1];
				if (hi | lo) { out[0] = hi | mask; out[1] = lo; }
			}
			break;
		case TEX_8BIT:
			for (int x = x0; x < x1; x++, out += 2, u = (u + 1) & 255u) {
				unsigned index = tex[u ^ 1u];
				uint8_t hi = palette[index * 2];
				uint8_t lo = palette[index * 2 + 1];
				if (hi | lo) { out[0] = hi | mask; out[1] = lo; }
			}
			break;
		default:
			for (int x = x0; x < x1; x++, out += 2, u = (u + 1) & 255u) {
				uint8_t hi = tex[u * 2];
				uint8_t lo = tex[u * 2 + 1];
				if (hi | lo) { out[0] = hi | mask; out[1] = lo; }
			}
			break;
		}
	}
	return true;
}

void draw_rectangle(struct gpu *gpu, struct rectangle *rectangle)
{
	struct pixel pixel;
	int32_t x;
	int32_t y;
	uint8_t u;
	uint8_t v;

	if (draw_opaque_sprite(gpu, rectangle))
		return;

	/* Copy render data */
	pixel.render_data = rectangle->render_data;

	/* Set texture U coordinate LSB on horizontal flip */
	if (gpu->x_flip)
		rectangle->u |= 0x01;

	/* Draw rectangle */
	for (y = 0; y < rectangle->height; y++) {
		/* Skip line if drawing is not allowed */
		if (!draw_allowed(gpu, rectangle->y + y))
			continue;

		/* A protected scanline suppresses writes, not V progression. */
		v = rectangle->v + (gpu->y_flip ? -y : y);

		/* Reset texture U coordinate */
		u = rectangle->u;

		/* Draw line */
		for (x = 0; x < rectangle->width; x++) {
			/* Build and draw pixel */
			pixel.x = rectangle->x + x;
			pixel.y = rectangle->y + y;
			pixel.c = rectangle->c;
			pixel.u = u;
			pixel.v = v;
			draw_pixel(gpu, &pixel);

			/* Increment U coordinate based on horizontal flip */
			u += gpu->x_flip ? -1 : 1;
		}
	}
}

static inline int16_t ray_coord(uint64_t fixed)
{
	/* Keep the GP0 vertex sign until after the drawing offset is added. */
	unsigned int coord = (fixed >> 32) & 0x7ff;

	return (int16_t)((int)(coord & 0x3ff) - (int)(coord & 0x400));
}

void draw_ray(struct gpu *gpu, struct ray *ray)
{
	struct pixel pixel;
	struct color c;
	uint64_t x;
	uint64_t y;
	uint32_t r;
	uint32_t g;
	uint32_t b;
	int32_t i_dx;
	int32_t i_dy;
	int32_t dk;
	int64_t delta;
	int64_t dx_dk = 0;
	int64_t dy_dk = 0;
	int32_t dr_dk = 0;
	int32_t dg_dk = 0;
	int32_t db_dk = 0;
	int32_t i;

	/* Initialize pixel data */
	pixel.u = 0;
	pixel.v = 0;

	/* Copy render data */
	pixel.render_data = ray->render_data;

	/* Compute X/Y and main deltas */
	i_dx = abs(ray->x2 - ray->x1);
	i_dy = abs(ray->y2 - ray->y1);
	dk = (i_dx > i_dy) ? i_dx : i_dy;

	/* Discard ray if deltas are too large */
	if ((i_dx >= FB_W) || (i_dy >= FB_H))
		return;

	/* Swap points if needed */
	if ((ray->x1 >= ray->x2) && (dk != 0)) {
		x = ray->x1;
		y = ray->y1;
		c = ray->c1;
		ray->x1 = ray->x2;
		ray->y1 = ray->y2;
		ray->c1 = ray->c2;
		ray->x2 = x;
		ray->y2 = y;
		ray->c2 = c;
	}

	/* Compute steps if needed */
	if (dk != 0) {
		/* Compute X step */
		delta = (uint64_t)(ray->x2 - ray->x1) << 32;
		if (delta < 0)
			delta -= dk - 1;
		else if (delta > 0)
			delta += dk - 1;
		dx_dk = delta / dk;

		/* Compute Y step */
		delta = (uint64_t)(ray->y2 - ray->y1) << 32;
		if (delta < 0)
			delta -= dk - 1;
		else if (delta > 0)
			delta += dk - 1;
		dy_dk = delta / dk;

		/* Compute color steps */
		dr_dk = (int32_t)((uint32_t)(ray->c2.r - ray->c1.r) << 12) / dk;
		dg_dk = (int32_t)((uint32_t)(ray->c2.g - ray->c1.g) << 12) / dk;
		db_dk = (int32_t)((uint32_t)(ray->c2.b - ray->c1.b) << 12) / dk;
	}

	/* Add 32-bit decimal portion to X/Y (using fixed-point arithmetic) */
	x = ((uint64_t)ray->x1 << 32) | (1ULL << 31);
	y = ((uint64_t)ray->y1 << 32) | (1ULL << 31);

	/* Fix up coordinates */
	x -= 1024;
	if (dy_dk < 0)
		y -= 1024;

	/* Add 12-bit decimal portion to color */
	r = (ray->c1.r << 12) | (1 << 11);
	g = (ray->c1.g << 12) | (1 << 11);
	b = (ray->c1.b << 12) | (1 << 11);

	/* Draw line */
	for (i = 0; i <= dk; i++) {
		/* Only draw pixel if drawing is allowed */
		if (draw_allowed(gpu, y)) {
			/* Build and draw pixel */
			pixel.x = ray_coord(x);
			pixel.y = ray_coord(y);
			pixel.c.r = (r >> 12);
			pixel.c.g = (g >> 12);
			pixel.c.b = (b >> 12);
			draw_pixel(gpu, &pixel);
		}

		/* Update coordinates/color */
		x += dx_dk;
		y += dy_dk;
		r += dr_dk;
		g += dg_dk;
		b += db_dk;
	}
}

/* GP0(00h) - NOP
   GP0(04h..1Eh, E0h, E7h..EFh) - Mirrors of GP0(00h) - NOP */
void cmd_nop()
{
}

/* GP0(01h) - Clear Cache */
void cmd_clear_cache(struct gpu *gpu)
{
	/* Reset command buffer */
	memset(&gpu->fifo, 0, sizeof(struct fifo));

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(02h) - Fill Rectangle in VRAM */
void cmd_fill_rectangle(struct gpu *gpu)
{
	union cmd_fill_rectangle cmd;
	uint32_t offset;
	uint16_t data;
	uint16_t dest_x;
	uint16_t dest_y;
	uint16_t w;
	uint16_t h;
	uint16_t x;
	uint16_t y;

	/* Dequeue FIFO (fill rectangle needs 3 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* Get parameters from command, handling masking/rounding as such:
	Xpos = (Xpos AND 3F0h)                       range 0..3F0h (10h steps)
	Ypos = (Ypos AND 1FFh)                       range 0..1FFh
	Xsiz = ((Xsiz AND 3FFh) + 0Fh) AND (NOT 0Fh) range 0..400h (10h steps)
	Ysiz = (Ysiz AND 1FFh)                       range 0..1FFh */
	dest_x = cmd.top_left.x_coord & 0x3F0;
	dest_y = cmd.top_left.y_coord & 0x1FF;
	w = ((cmd.dimensions.width & 0x3FF) + 0x0F) & ~0x0F;
	h = cmd.dimensions.height & 0x1FF;

	/* Fill color components (discarding lower 3 bits of each color) */
	data = 0;
	bitops_setw(&data, 0, 5, cmd.color.red >> 3);
	bitops_setw(&data, 5, 5, cmd.color.green >> 3);
	bitops_setw(&data, 10, 5, cmd.color.blue >> 3);

	/* Fill rectangle (fill is not affected by mask settings) */
	for (y = 0; y < h; y++) {
		if (!draw_allowed(gpu, (dest_y + y) & 0x1FF))
			continue;
		for (x = 0; x < w; x++) {
			/* Compute offset */
			offset = (dest_x + x) % FB_W;
			offset += ((dest_y + y) % FB_H) * FB_W;
			offset *= sizeof(uint16_t);

			/* Write data to frame buffer */
			gpu->vram[offset] = data >> 8;
			gpu->vram[offset + 1] = data;
		}
	}

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(1Fh) - Interrupt Request (IRQ1) */
void cmd_int_request(struct gpu *gpu)
{
	uint32_t cmd;

	/* Dequeue FIFO (interrupt request needs 1 argument) */
	fifo_dequeue(&gpu->fifo, &cmd, 1);

	/* Interrupt CPU on new requests */
	if (!gpu->stat.irq) {
		cpu_interrupt(gpu->gpu_irq);
		gpu->stat.irq = true;
	}

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(20h) - Monochrome three-point polygon, opaque
   GP0(22h) - Monochrome three-point polygon, semi-transparent */
void cmd_monochrome_3p_poly(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_poly cmd;
	struct render_data render_data;
	struct triangle triangle = {0};
	struct color c;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (monochrome 3-point polygon needs 4 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 4))
		return;

	/* Extract color from command */
	c.r = cmd.color.red;
	c.g = cmd.color.green;
	c.b = cmd.color.blue;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = false;
	triangle.render_data = &render_data;

	/* Build and draw triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1 = c;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2 = c;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3 = c;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(28h) - Monochrome four-point polygon, opaque
   GP0(2Ah) - Monochrome four-point polygon, semi-transparent */
void cmd_monochrome_4p_poly(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_poly cmd;
	struct render_data render_data;
	struct triangle triangle = {0};
	struct color c;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (monochrome 4-point polygon needs 5 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 5))
		return;

	/* Extract color from command */
	c.r = cmd.color.red;
	c.g = cmd.color.green;
	c.b = cmd.color.blue;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = false;
	triangle.render_data = &render_data;

	/* Build and draw first triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1 = c;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2 = c;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3 = c;
	draw_triangle(gpu, &triangle);

	/* Build and draw second triangle */
	triangle.x1 = cmd.v2.x_coord;
	triangle.y1 = cmd.v2.y_coord;
	triangle.c1 = c;
	triangle.x2 = cmd.v3.x_coord;
	triangle.y2 = cmd.v3.y_coord;
	triangle.c2 = c;
	triangle.x3 = cmd.v4.x_coord;
	triangle.y3 = cmd.v4.y_coord;
	triangle.c3 = c;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* A textured polygon selects a texture page for subsequent primitives.
 * Keep the drawing and dithering flags set by E1 unchanged.
 */
static void gpu_set_polygon_texture_page(struct gpu *gpu,
	const struct tex_page_attr *page)
{
	gpu->stat.tex_page_x_base = page->x_base;
	gpu->stat.tex_page_y_base = page->y_base;
	gpu->stat.semi_transparency = page->semi_transparency;
	gpu->stat.tex_page_colors = page->colors;
	gpu->stat.tex_disable = gpu->tex_disable && page->tex_disable;
}

/* GP0(24h) - Textured three-point polygon, opaque, texture-blending
   GP0(25h) - Textured three-point polygon, opaque, raw-texture
   GP0(26h) - Textured three-point polygon, semi-transparent, texture-blending
   GP0(27h) - Textured three-point polygon, semi-transparent, raw-texture */
void cmd_textured_3p_poly(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_textured_poly cmd;
	struct render_data render_data;
	struct triangle triangle;
	struct color c;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (textured 3-point polygon needs 7 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 7))
		return;

	/* Extract color from command */
	c.r = cmd.color.red;
	c.g = cmd.color.green;
	c.b = cmd.color.blue;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = cmd.tex_page.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = (gpu->stat.dither && !raw);
	gpu_set_polygon_texture_page(gpu, &cmd.tex_page);
	render_data.tex_page_x = cmd.tex_page.x_base;
	render_data.tex_page_y = cmd.tex_page.y_base;
	render_data.tex_page_colors = cmd.tex_page.colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	triangle.render_data = &render_data;

	/* Build and draw triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1 = c;
	triangle.u1 = cmd.tex_coords1.u;
	triangle.v1 = cmd.tex_coords1.v;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2 = c;
	triangle.u2 = cmd.tex_coords2.u;
	triangle.v2 = cmd.tex_coords2.v;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3 = c;
	triangle.u3 = cmd.tex_coords3.u;
	triangle.v3 = cmd.tex_coords3.v;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(2Ch) - Textured four-point polygon, opaque, texture-blending
   GP0(2Dh) - Textured four-point polygon, opaque, raw-texture
   GP0(2Eh) - Textured four-point polygon, semi-transparent, texture-blending
   GP0(2Fh) - Textured four-point polygon, semi-transparent, raw-texture */
void cmd_textured_4p_poly(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_textured_poly cmd;
	struct render_data render_data;
	struct triangle triangle;
	struct color c;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (textured 4-point polygon needs 9 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 9))
		return;

	/* Extract color from command */
	c.r = cmd.color.red;
	c.g = cmd.color.green;
	c.b = cmd.color.blue;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = cmd.tex_page.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = (gpu->stat.dither && !raw);
	gpu_set_polygon_texture_page(gpu, &cmd.tex_page);
	render_data.tex_page_x = cmd.tex_page.x_base;
	render_data.tex_page_y = cmd.tex_page.y_base;
	render_data.tex_page_colors = cmd.tex_page.colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	triangle.render_data = &render_data;

	/* Build and draw first triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1 = c;
	triangle.u1 = cmd.tex_coords1.u;
	triangle.v1 = cmd.tex_coords1.v;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2 = c;
	triangle.u2 = cmd.tex_coords2.u;
	triangle.v2 = cmd.tex_coords2.v;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3 = c;
	triangle.u3 = cmd.tex_coords3.u;
	triangle.v3 = cmd.tex_coords3.v;
	draw_triangle(gpu, &triangle);

	/* Build and draw second triangle */
	triangle.x1 = cmd.v2.x_coord;
	triangle.y1 = cmd.v2.y_coord;
	triangle.c1 = c;
	triangle.u1 = cmd.tex_coords2.u;
	triangle.v1 = cmd.tex_coords2.v;
	triangle.x2 = cmd.v3.x_coord;
	triangle.y2 = cmd.v3.y_coord;
	triangle.c2 = c;
	triangle.u2 = cmd.tex_coords3.u;
	triangle.v2 = cmd.tex_coords3.v;
	triangle.x3 = cmd.v4.x_coord;
	triangle.y3 = cmd.v4.y_coord;
	triangle.c3 = c;
	triangle.u3 = cmd.tex_coords4.u;
	triangle.v3 = cmd.tex_coords4.v;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(30h) - Shaded three-point polygon, opaque
   GP0(32h) - Shaded three-point polygon, semi-transparent */
void cmd_shaded_3p_poly(struct gpu *gpu, bool opaque)
{
	union cmd_shaded_poly cmd;
	struct render_data render_data;
	struct triangle triangle = {0};

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (shaded 3-point polygon needs 6 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 6))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = gpu->stat.dither;
	triangle.render_data = &render_data;

	/* Build and draw triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1.r = cmd.color1.red;
	triangle.c1.g = cmd.color1.green;
	triangle.c1.b = cmd.color1.blue;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2.r = cmd.color2.red;
	triangle.c2.g = cmd.color2.green;
	triangle.c2.b = cmd.color2.blue;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3.r = cmd.color3.red;
	triangle.c3.g = cmd.color3.green;
	triangle.c3.b = cmd.color3.blue;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(38h) - Shaded four-point polygon, opaque
   GP0(3Ah) - Shaded four-point polygon, semi-transparent */
void cmd_shaded_4p_poly(struct gpu *gpu, bool opaque)
{
	union cmd_shaded_poly cmd;
	struct render_data render_data;
	struct triangle triangle = {0};

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (shaded 4-point polygon needs 8 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 8))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = gpu->stat.dither;
	triangle.render_data = &render_data;

	/* Build and draw first triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1.r = cmd.color1.red;
	triangle.c1.g = cmd.color1.green;
	triangle.c1.b = cmd.color1.blue;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2.r = cmd.color2.red;
	triangle.c2.g = cmd.color2.green;
	triangle.c2.b = cmd.color2.blue;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3.r = cmd.color3.red;
	triangle.c3.g = cmd.color3.green;
	triangle.c3.b = cmd.color3.blue;
	draw_triangle(gpu, &triangle);

	/* Build and draw second triangle */
	triangle.x1 = cmd.v2.x_coord;
	triangle.y1 = cmd.v2.y_coord;
	triangle.c1.r = cmd.color2.red;
	triangle.c1.g = cmd.color2.green;
	triangle.c1.b = cmd.color2.blue;
	triangle.x2 = cmd.v3.x_coord;
	triangle.y2 = cmd.v3.y_coord;
	triangle.c2.r = cmd.color3.red;
	triangle.c2.g = cmd.color3.green;
	triangle.c2.b = cmd.color3.blue;
	triangle.x3 = cmd.v4.x_coord;
	triangle.y3 = cmd.v4.y_coord;
	triangle.c3.r = cmd.color4.red;
	triangle.c3.g = cmd.color4.green;
	triangle.c3.b = cmd.color4.blue;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(34h) - Shaded Textured three-point polygon, opaque, blending
   GP0(36h) - Shaded Textured three-point polygon, semi-transparent, blending */
void cmd_shaded_textured_3p_poly(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_shaded_textured_poly cmd;
	struct render_data render_data;
	struct triangle triangle;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (textured 3-point polygon needs 9 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 9))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = cmd.tex_page.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = gpu->stat.dither && !raw;
	gpu_set_polygon_texture_page(gpu, &cmd.tex_page);
	render_data.tex_page_x = cmd.tex_page.x_base;
	render_data.tex_page_y = cmd.tex_page.y_base;
	render_data.tex_page_colors = cmd.tex_page.colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	triangle.render_data = &render_data;

	/* Build and draw first triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1.r = cmd.color1.red;
	triangle.c1.g = cmd.color1.green;
	triangle.c1.b = cmd.color1.blue;
	triangle.u1 = cmd.tex_coords1.u;
	triangle.v1 = cmd.tex_coords1.v;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2.r = cmd.color2.red;
	triangle.c2.g = cmd.color2.green;
	triangle.c2.b = cmd.color2.blue;
	triangle.u2 = cmd.tex_coords2.u;
	triangle.v2 = cmd.tex_coords2.v;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3.r = cmd.color3.red;
	triangle.c3.g = cmd.color3.green;
	triangle.c3.b = cmd.color3.blue;
	triangle.u3 = cmd.tex_coords3.u;
	triangle.v3 = cmd.tex_coords3.v;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(3Ch) - Shaded Textured four-point polygon, opaque, blending
   GP0(3Eh) - Shaded Textured four-point polygon, semi-transparent, blending */
void cmd_shaded_textured_4p_poly(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_shaded_textured_poly cmd;
	struct render_data render_data;
	struct triangle triangle;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (textured 4-point polygon needs 12 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 12))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = cmd.tex_page.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = gpu->stat.dither && !raw;
	gpu_set_polygon_texture_page(gpu, &cmd.tex_page);
	render_data.tex_page_x = cmd.tex_page.x_base;
	render_data.tex_page_y = cmd.tex_page.y_base;
	render_data.tex_page_colors = cmd.tex_page.colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	triangle.render_data = &render_data;

	/* Build and draw first triangle */
	triangle.x1 = cmd.v1.x_coord;
	triangle.y1 = cmd.v1.y_coord;
	triangle.c1.r = cmd.color1.red;
	triangle.c1.g = cmd.color1.green;
	triangle.c1.b = cmd.color1.blue;
	triangle.u1 = cmd.tex_coords1.u;
	triangle.v1 = cmd.tex_coords1.v;
	triangle.x2 = cmd.v2.x_coord;
	triangle.y2 = cmd.v2.y_coord;
	triangle.c2.r = cmd.color2.red;
	triangle.c2.g = cmd.color2.green;
	triangle.c2.b = cmd.color2.blue;
	triangle.u2 = cmd.tex_coords2.u;
	triangle.v2 = cmd.tex_coords2.v;
	triangle.x3 = cmd.v3.x_coord;
	triangle.y3 = cmd.v3.y_coord;
	triangle.c3.r = cmd.color3.red;
	triangle.c3.g = cmd.color3.green;
	triangle.c3.b = cmd.color3.blue;
	triangle.u3 = cmd.tex_coords3.u;
	triangle.v3 = cmd.tex_coords3.v;
	draw_triangle(gpu, &triangle);

	/* Build and draw second triangle */
	triangle.x1 = cmd.v2.x_coord;
	triangle.y1 = cmd.v2.y_coord;
	triangle.c1.r = cmd.color2.red;
	triangle.c1.g = cmd.color2.green;
	triangle.c1.b = cmd.color2.blue;
	triangle.u1 = cmd.tex_coords2.u;
	triangle.v1 = cmd.tex_coords2.v;
	triangle.x2 = cmd.v3.x_coord;
	triangle.y2 = cmd.v3.y_coord;
	triangle.c2.r = cmd.color3.red;
	triangle.c2.g = cmd.color3.green;
	triangle.c2.b = cmd.color3.blue;
	triangle.u2 = cmd.tex_coords3.u;
	triangle.v2 = cmd.tex_coords3.v;
	triangle.x3 = cmd.v4.x_coord;
	triangle.y3 = cmd.v4.y_coord;
	triangle.c3.r = cmd.color4.red;
	triangle.c3.g = cmd.color4.green;
	triangle.c3.b = cmd.color4.blue;
	triangle.u3 = cmd.tex_coords4.u;
	triangle.v3 = cmd.tex_coords4.v;
	draw_triangle(gpu, &triangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(40h) - Monochrome line, opaque
   GP0(42h) - Monochrome line, semi-transparent */
void cmd_monochrome_line(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_line cmd;
	struct render_data render_data;
	struct ray ray;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (monochrome line needs 3 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = gpu->stat.dither;
	ray.render_data = &render_data;

	/* Build and draw ray */
	ray.x1 = cmd.v1.x_coord;
	ray.y1 = cmd.v1.y_coord;
	ray.c1.r = cmd.color.red;
	ray.c1.g = cmd.color.green;
	ray.c1.b = cmd.color.blue;
	ray.x2 = cmd.v2.x_coord;
	ray.y2 = cmd.v2.y_coord;
	ray.c2.r = cmd.color.red;
	ray.c2.g = cmd.color.green;
	ray.c2.b = cmd.color.blue;
	draw_ray(gpu, &ray);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(48h) - Monochrome Poly-line, opaque
   GP0(4Ah) - Monochrome Poly-line, semi-transparent */
void cmd_monochrome_poly_line(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_line cmd;
	struct render_data render_data;
	union vertex v;
	struct ray ray;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Handle appropriate poly-line step */
	switch (gpu->poly_line_data.step) {
	case 0:
		/* Dequeue FIFO (monochrome poly-line needs 3 arguments) */
		if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
			return;

		/* Set attributes */
		gpu->poly_line_data.v1 = cmd.v1;
		gpu->poly_line_data.v2 = cmd.v2;
		gpu->poly_line_data.color1 = cmd.color;
		gpu->poly_line_data.color2 = cmd.color;

		/* Go to next step */
		gpu->poly_line_data.step++;
		break;
	case 1:
		/* Dequeue FIFO (1 vertex) */
		if (!fifo_dequeue(&gpu->fifo, &v.raw, 1))
			return;

		/* Set attributes */
		gpu->poly_line_data.v1 = gpu->poly_line_data.v2;
		gpu->poly_line_data.v2 = v;
		break;
	}

	/* Check for termination: the termination code should be usually
	55555555h but could be 50005000h (unknown which exact bits/values are
	relevant there). */
	if ((gpu->poly_line_data.v2.raw & 0xF000F000) == 0x50005000) {
		gpu->fifo.cmd_in_progress = false;
		return;
	}

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = gpu->stat.dither;
	ray.render_data = &render_data;

	/* Build and draw ray */
	ray.x1 = gpu->poly_line_data.v1.x_coord;
	ray.y1 = gpu->poly_line_data.v1.y_coord;
	ray.c1.r = gpu->poly_line_data.color1.red;
	ray.c1.g = gpu->poly_line_data.color1.green;
	ray.c1.b = gpu->poly_line_data.color1.blue;
	ray.x2 = gpu->poly_line_data.v2.x_coord;
	ray.y2 = gpu->poly_line_data.v2.y_coord;
	ray.c2.r = gpu->poly_line_data.color2.red;
	ray.c2.g = gpu->poly_line_data.color2.green;
	ray.c2.b = gpu->poly_line_data.color2.blue;
	draw_ray(gpu, &ray);
}

/* GP0(50h) - Shaded line, opaque
   GP0(52h) - Shaded line, semi-transparent */
void cmd_shaded_line(struct gpu *gpu, bool opaque)
{
	union cmd_shaded_line cmd;
	struct render_data render_data;
	struct ray ray;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Dequeue FIFO (shaded line needs 4 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 4))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = gpu->stat.dither;
	ray.render_data = &render_data;

	/* Build and draw ray */
	ray.x1 = cmd.v1.x_coord;
	ray.y1 = cmd.v1.y_coord;
	ray.c1.r = cmd.color1.red;
	ray.c1.g = cmd.color1.green;
	ray.c1.b = cmd.color1.blue;
	ray.x2 = cmd.v2.x_coord;
	ray.y2 = cmd.v2.y_coord;
	ray.c2.r = cmd.color2.red;
	ray.c2.g = cmd.color2.green;
	ray.c2.b = cmd.color2.blue;
	draw_ray(gpu, &ray);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(58h) - Shaded Poly-line, opaque
   GP0(5Ah) - Shaded Poly-line, semi-transparent */
void cmd_shaded_poly_line(struct gpu *gpu, bool opaque)
{
	union cmd_shaded_line cmd;
	struct render_data render_data;
	union vertex v;
	union color_attr color;
	struct ray ray;
	bool render;

	/* For polygon and line rendering commands, the receive DMA block
	ready bit gets cleared immediately after receiving the command word. */
	gpu->stat.ready_recv_dma = 0;

	/* Handle appropriate poly-line step */
	render = true;
	switch (gpu->poly_line_data.step) {
	case 0:
		/* Dequeue FIFO (shaded poly-line needs 4 arguments) */
		if (!fifo_dequeue(&gpu->fifo, cmd.raw, 4))
			return;

		/* Set attributes */
		gpu->poly_line_data.v1 = cmd.v1;
		gpu->poly_line_data.v2 = cmd.v2;
		gpu->poly_line_data.color1 = cmd.color1;
		gpu->poly_line_data.color2 = cmd.color2;

		/* Go to next step */
		gpu->poly_line_data.step++;
		break;
	case 1:
		/* Dequeue FIFO (1 color) */
		if (!fifo_dequeue(&gpu->fifo, &color.raw, 1))
			return;

		/* Set attributes */
		gpu->poly_line_data.color1 = gpu->poly_line_data.color2;
		gpu->poly_line_data.color2 = color;

		/* We are not ready to render yet (waiting for vertex) */
		render = false;

		/* Go to next step */
		gpu->poly_line_data.step++;
		break;
	case 2:
		/* Dequeue FIFO (1 vertex) */
		if (!fifo_dequeue(&gpu->fifo, &v.raw, 1))
			return;

		/* Set attributes */
		gpu->poly_line_data.v1 = gpu->poly_line_data.v2;
		gpu->poly_line_data.v2 = v;

		/* Go back to previous step */
		gpu->poly_line_data.step--;
		break;
	}

	/* Check for termination: the termination code should be usually
	55555555h but could be 50005000h (unknown which exact bits/values are
	relevant there). */
	if ((gpu->poly_line_data.color2.raw & 0xF000F000) == 0x50005000) {
		gpu->fifo.cmd_in_progress = false;
		return;
	}

	/* Return already if set of attributes is incomplete */
	if (!render)
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = gpu->stat.dither;
	ray.render_data = &render_data;

	/* Build and draw ray */
	ray.x1 = gpu->poly_line_data.v1.x_coord;
	ray.y1 = gpu->poly_line_data.v1.y_coord;
	ray.c1.r = gpu->poly_line_data.color1.red;
	ray.c1.g = gpu->poly_line_data.color1.green;
	ray.c1.b = gpu->poly_line_data.color1.blue;
	ray.x2 = gpu->poly_line_data.v2.x_coord;
	ray.y2 = gpu->poly_line_data.v2.y_coord;
	ray.c2.r = gpu->poly_line_data.color2.red;
	ray.c2.g = gpu->poly_line_data.color2.green;
	ray.c2.b = gpu->poly_line_data.color2.blue;
	draw_ray(gpu, &ray);
}

/* GP0(60h) - Monochrome Rectangle (variable size) (opaque)
   GP0(62h) - Monochrome Rectangle (variable size) (semi-transparent) */
void cmd_monochrome_rect_var(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (variable size monochrome rect needs 3 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = false;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = cmd.dimensions.width;
	rectangle.height = cmd.dimensions.height;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = 0;
	rectangle.v = 0;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(68h) - Monochrome Rectangle (1x1) (Dot) (opaque)
   GP0(6Ah) - Monochrome Rectangle (1x1) (Dot) (semi-transparent) */
void cmd_monochrome_rect_1x1(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (1x1 monochrome rect needs 2 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 2))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = false;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = 1;
	rectangle.height = 1;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = 0;
	rectangle.v = 0;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(70h) - Monochrome Rectangle (8x8) (opaque)
   GP0(72h) - Monochrome Rectangle (8x8) (semi-transparent) */
void cmd_monochrome_rect_8x8(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (8x8 monochrome rect needs 2 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 2))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = false;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = 8;
	rectangle.height = 8;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = 0;
	rectangle.v = 0;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(78h) - Monochrome Rectangle (16x16) (opaque)
   GP0(7Ah) - Monochrome Rectangle (16x16) (semi-transparent) */
void cmd_monochrome_rect_16x16(struct gpu *gpu, bool opaque)
{
	union cmd_monochrome_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (16x16 monochrome rect needs 2 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 2))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = false;
	render_data.dithering = false;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = 16;
	rectangle.height = 16;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = 0;
	rectangle.v = 0;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(64h) - Textured Rectangle, variable size, opaque, texture-blending
   GP0(65h) - Textured Rectangle, variable size, opaque, raw-texture
   GP0(66h) - Textured Rectangle, variable size, semi-transp, texture-blending
   GP0(67h) - Textured Rectangle, variable size, semi-transp, raw-texture */
void cmd_tex_rect_var(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_textured_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (variable size textured rectangle needs 4 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 4))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = false;
	render_data.tex_page_x = gpu->stat.tex_page_x_base;
	render_data.tex_page_y = gpu->stat.tex_page_y_base;
	render_data.tex_page_colors = gpu->stat.tex_page_colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = cmd.dimensions.width;
	rectangle.height = cmd.dimensions.height;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = cmd.tex_coords.u;
	rectangle.v = cmd.tex_coords.v;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(6Ch) - Textured Rectangle, 1x1, opaque, texture-blending
   GP0(6Dh) - Textured Rectangle, 1x1, opaque, raw-texture
   GP0(6Eh) - Textured Rectangle, 1x1, semi-transparent, texture-blending
   GP0(6Fh) - Textured Rectangle, 1x1, semi-transparent, raw-texture */
void cmd_tex_rect_1x1(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_textured_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (1x1 textured rectangle needs 3 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = false;
	render_data.tex_page_x = gpu->stat.tex_page_x_base;
	render_data.tex_page_y = gpu->stat.tex_page_y_base;
	render_data.tex_page_colors = gpu->stat.tex_page_colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = 1;
	rectangle.height = 1;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = cmd.tex_coords.u;
	rectangle.v = cmd.tex_coords.v;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(74h) - Textured Rectangle, 8x8, opaque, texture-blending
   GP0(75h) - Textured Rectangle, 8x8, opaque, raw-texture
   GP0(76h) - Textured Rectangle, 8x8, semi-transparent, texture-blending
   GP0(77h) - Textured Rectangle, 8x8, semi-transparent, raw-texture */
void cmd_tex_rect_8x8(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_textured_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (8x8 textured rectangle needs 3 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = false;
	render_data.tex_page_x = gpu->stat.tex_page_x_base;
	render_data.tex_page_y = gpu->stat.tex_page_y_base;
	render_data.tex_page_colors = gpu->stat.tex_page_colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = 8;
	rectangle.height = 8;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = cmd.tex_coords.u;
	rectangle.v = cmd.tex_coords.v;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(7Ch) - Textured Rectangle, 16x16, opaque, texture-blending
   GP0(7Dh) - Textured Rectangle, 16x16, opaque, raw-texture
   GP0(7Eh) - Textured Rectangle, 16x16, semi-transparent, texture-blending
   GP0(7Fh) - Textured Rectangle, 16x16, semi-transparent, raw-texture */
void cmd_tex_rect_16x16(struct gpu *gpu, bool opaque, bool raw)
{
	union cmd_textured_rect cmd;
	struct render_data render_data;
	struct rectangle rectangle;

	/* Dequeue FIFO (16x16 textured rectangle needs 3 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* Set render data */
	render_data.opaque = opaque;
	render_data.semi_transparency = gpu->stat.semi_transparency;
	render_data.textured = true;
	render_data.raw = raw;
	render_data.dithering = false;
	render_data.tex_page_x = gpu->stat.tex_page_x_base;
	render_data.tex_page_y = gpu->stat.tex_page_y_base;
	render_data.tex_page_colors = gpu->stat.tex_page_colors;
	render_data.clut_x = cmd.palette.x_coord;
	render_data.clut_y = cmd.palette.y_coord;
	rectangle.render_data = &render_data;

	/* Build and draw rectangle */
	rectangle.x = cmd.top_left.x_coord;
	rectangle.y = cmd.top_left.y_coord;
	rectangle.width = 16;
	rectangle.height = 16;
	rectangle.c.r = cmd.color.red;
	rectangle.c.g = cmd.color.green;
	rectangle.c.b = cmd.color.blue;
	rectangle.u = cmd.tex_coords.u;
	rectangle.v = cmd.tex_coords.v;
	draw_rectangle(gpu, &rectangle);

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(80h) - Copy Rectangle (VRAM to VRAM) */
void cmd_copy_rect_vram_to_vram(struct gpu *gpu)
{
	union cmd_copy_rect_vram_to_vram cmd;
	uint32_t src_off;
	uint32_t dest_off;
	uint16_t half_word;
	uint16_t src_x;
	uint16_t src_y;
	uint16_t dest_x;
	uint16_t dest_y;
	uint16_t w;
	uint16_t h;
	int x;
	int y;

	/* Dequeue FIFO (copy rectangle VRAM to VRAM needs 4 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 4))
		return;

	/* Get parameters from command, handling masking as such:
	Xpos = (Xpos AND 3FFh)           range 0..3FFh
	Ypos = (Ypos AND 1FFh)           range 0..1FFh
	Xsiz = ((Xsiz - 1) AND 3FFh) + 1 range 1..400h
	Ysiz = ((Ysiz - 1) AND 1FFh) + 1 range 1..200h */
	src_x = cmd.src.x_coord & 0x3FF;
	src_y = cmd.src.y_coord & 0x1FF;
	dest_x = cmd.dest.x_coord & 0x3FF;
	dest_y = cmd.dest.y_coord & 0x1FF;
	w = ((cmd.dimensions.width - 1) & 0x3FF) + 1;
	h = ((cmd.dimensions.height - 1) & 0x1FF) + 1;

	/* Copy data */
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++) {
			/* Compute destination offset in frame buffer */
			dest_off = (dest_x + x) % FB_W;
			dest_off += ((dest_y + y) % FB_H) * FB_W;
			dest_off *= sizeof(uint16_t);

			/* Get existing pixel data within frame buffer */
			half_word = gpu->vram[dest_off] << 8;
			half_word |= gpu->vram[dest_off + 1];

			/* The transfer is affected by mask setting */
			if (!gpu->stat.draw_pixels ||
				!bitops_getw(&half_word, 15, 1)) {
				/* Compute source offset in frame buffer */
				src_off = (src_x + x) % FB_W;
				src_off += ((src_y + y) % FB_H) * FB_W;
				src_off *= sizeof(uint16_t);

				/* Grab half word */
				half_word = gpu->vram[src_off] << 8;
				half_word |= gpu->vram[src_off + 1];

				/* Force masking bit (MSB) if required */
				if (gpu->stat.set_mask_bit)
					bitops_setw(&half_word, 15, 1, 1);

				/* Write bytes to frame buffer */
				gpu->vram[dest_off] = half_word >> 8;
				gpu->vram[dest_off + 1] = half_word;
			}
		}

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(A0h) - Copy Rectangle (CPU to VRAM) */
void cmd_copy_rect_cpu_to_vram(struct gpu *gpu)
{
	union cmd_copy_rect cmd;
	bool decoded;
	uint32_t data;
	uint32_t offset;
	uint16_t half_word;
	uint16_t x;
	uint16_t y;
	uint16_t w;
	uint16_t h;
	int i;

	/* Check if command is decoded */
	decoded = (gpu->fifo.cmd_half_word_count > 0);

	/* Retrieve command parameters if needed (3 arguments) */
	if (!decoded && !fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* Intialize copy data and half word count */
	if (gpu->fifo.cmd_half_word_count == 0) {
		/* Get parameters from command, handling masking as such:
		Xpos = (Xpos AND 3FFh)           range 0..3FFh
		Ypos = (Ypos AND 1FFh)           range 0..1FFh
		Xsiz = ((Xsiz - 1) AND 3FFh) + 1 range 1..400h
		Ysiz = ((Ysiz - 1) AND 1FFh) + 1 range 1..200h */
		x = cmd.xy.x_coord & 0x3FF;
		y = cmd.xy.y_coord & 0x1FF;
		w = ((cmd.dimensions.width - 1) & 0x3FF) + 1;
		h = ((cmd.dimensions.height - 1) & 0x1FF) + 1;

		/* Save copy data parameters */
		gpu->copy_data.x = x;
		gpu->copy_data.y = y;
		gpu->copy_data.min_x = x;
		gpu->copy_data.min_y = y;
		gpu->copy_data.max_x = x + w;

		/* Save half word count based on pixel count */
		gpu->fifo.cmd_half_word_count = w * h;
	}

	/* Dequeue data */
	if (fifo_dequeue(&gpu->fifo, &data, 1)) {
		/* Copy two half words (data contains two pixels) */
		for (i = 0; i < 2; i++) {
			/* Compute destination offset in frame buffer */
			offset = gpu->copy_data.x % FB_W;
			offset += (gpu->copy_data.y % FB_H) * FB_W;
			offset *= sizeof(uint16_t);

			/* Get existing pixel data within frame buffer */
			half_word = gpu->vram[offset] << 8;
			half_word |= gpu->vram[offset + 1];

			/* The transfer is affected by mask setting */
			if (!gpu->stat.draw_pixels ||
				!bitops_getw(&half_word, 15, 1)) {
				/* Get appropriate half word */
				half_word = ((i % 2) == 0) ?
					data & 0xFFFF : data >> 16;

				/* Force masking bit (MSB) if required */
				if (gpu->stat.set_mask_bit)
					bitops_setw(&half_word, 15, 1, 1);

				/* Write bytes to frame buffer */
				gpu->vram[offset] = half_word >> 8;
				gpu->vram[offset + 1] = half_word;
			}

			/* Update destination coordinates (handling bounds) */
			if (++gpu->copy_data.x == gpu->copy_data.max_x) {
				gpu->copy_data.x = gpu->copy_data.min_x;
				gpu->copy_data.y++;
			}

			/* Decrement count and stop processing if needed */
			if (--gpu->fifo.cmd_half_word_count == 0) {
				gpu->fifo.cmd_in_progress = false;
				return;
			}
		}
	}
}

/* GP0(C0h) - Copy Rectangle (VRAM to CPU) */
void cmd_copy_rect_vram_to_cpu(struct gpu *gpu)
{
	union cmd_copy_rect cmd;
	struct read_buffer *read_buffer = &gpu->read_buffer;
	uint16_t x;
	uint16_t y;
	uint16_t w;
	uint16_t h;

	/* Retrieve command parameters (3 arguments) */
	if (!fifo_dequeue(&gpu->fifo, cmd.raw, 3))
		return;

	/* The send VRAM to CPU ready bit gets set after sending GP0(C0h) and
	its parameters, and stays set until all data words are received. */
	gpu->stat.ready_send_vram = 1;

	/* Save command for GPUREAD access */
	read_buffer->cmd = 0xC0;

	/* Get parameters from command, handling masking as such:
	Xpos = (Xpos AND 3FFh)           range 0..3FFh
	Ypos = (Ypos AND 1FFh)           range 0..1FFh
	Xsiz = ((Xsiz - 1) AND 3FFh) + 1 range 1..400h
	Ysiz = ((Ysiz - 1) AND 1FFh) + 1 range 1..200h */
	x = cmd.xy.x_coord & 0x3FF;
	y = cmd.xy.y_coord & 0x1FF;
	w = ((cmd.dimensions.width - 1) & 0x3FF) + 1;
	h = ((cmd.dimensions.height - 1) & 0x1FF) + 1;

	/* Save copy data parameters */
	read_buffer->copy_data.x = x;
	read_buffer->copy_data.y = y;
	read_buffer->copy_data.min_x = x;
	read_buffer->copy_data.min_y = y;
	read_buffer->copy_data.max_x = x + w;

	/* Save half word count based on pixel count */
	gpu->fifo.cmd_half_word_count = w * h;

	/* Flag command as complete */
	gpu->fifo.cmd_in_progress = false;
}

/* GP0(E1h) - Draw Mode setting (aka "Texpage") */
void cmd_draw_mode_setting(struct gpu *gpu, union cmd cmd)
{
	/* Save drawing mode parameters */
	gpu->stat.tex_page_x_base = cmd.draw_mode_setting.x_base;
	gpu->stat.tex_page_y_base = cmd.draw_mode_setting.y_base;
	gpu->stat.semi_transparency = cmd.draw_mode_setting.semi_transparency;
	gpu->stat.tex_page_colors = cmd.draw_mode_setting.colors;
	gpu->stat.dither = cmd.draw_mode_setting.dither;
	gpu->stat.drawing_allowed = cmd.draw_mode_setting.drawing_allowed;
	gpu->x_flip = cmd.draw_mode_setting.rect_x_flip;
	gpu->y_flip = cmd.draw_mode_setting.rect_y_flip;

	/* Allow texture disable flag change only if global flag is set */
	if (gpu->tex_disable)
		gpu->stat.tex_disable = cmd.draw_mode_setting.disable;
}

/* GP0(E2h) - Texture Window setting */
void cmd_tex_window_setting(struct gpu *gpu, union cmd cmd)
{
	/* Save texture window parameters */
	gpu->tex_window_mask_x = cmd.tex_window_setting.mask_x;
	gpu->tex_window_mask_y = cmd.tex_window_setting.mask_y;
	gpu->tex_window_offset_x = cmd.tex_window_setting.offset_x;
	gpu->tex_window_offset_y = cmd.tex_window_setting.offset_y;
}

/* GP0(E3h) - Set Drawing Area top left (X1,Y1) */
void cmd_set_drawing_area_tl(struct gpu *gpu, union cmd cmd)
{
	/* Update top-left X/Y drawing area coordinates */
	gpu->drawing_area_x1 = cmd.set_drawing_area.x_coord;
	gpu->drawing_area_y1 = cmd.set_drawing_area.y_coord;
}

/* GP0(E4h) - Set Drawing Area bottom right (X2,Y2) */
void cmd_set_drawing_area_br(struct gpu *gpu, union cmd cmd)
{
	/* Update bottom-right X/Y drawing area coordinates */
	gpu->drawing_area_x2 = cmd.set_drawing_area.x_coord;
	gpu->drawing_area_y2 = cmd.set_drawing_area.y_coord;
}

/* GP0(E5h) - Set Drawing Offset (X,Y) */
void cmd_set_drawing_offset(struct gpu *gpu, union cmd cmd)
{
	/* Update X/Y drawing offset */
	gpu->drawing_offset_x = (int16_t)cmd.set_drawing_offset.x_offset;
	gpu->drawing_offset_y = (int16_t)cmd.set_drawing_offset.y_offset;
}

/* GP0(E6h) - Mask Bit Setting */
void cmd_mask_bit_setting(struct gpu *gpu, union cmd cmd)
{
	/* Save mask bit parameters */
	gpu->stat.set_mask_bit = cmd.mask_bit_setting.set_while_drawing;
	gpu->stat.draw_pixels = cmd.mask_bit_setting.check_before_draw;
}

/* GP1(00h) - Reset GPU */
void cmd_reset_gpu(struct gpu *gpu)
{
	union cmd cmd;

	/* Reset status register */
	gpu->stat.raw = 0;
	gpu->stat.reserved = 1;
	gpu->stat.ready_recv_cmd = 1;
	gpu->stat.ready_recv_dma = 1;

	/* Resets the GPU to the following values:
	GP1(01h)      clear fifo
	GP1(02h)      ack irq (0)
	GP1(03h)      display off (1)
	GP1(04h)      dma off (0)
	GP1(05h)      display address (0)
	GP1(06h)      display x1, x2 (x1 = 200h, x2 = 200h + 256 * 10)
	GP1(07h)      display y1, y2 (y1 = 010h, y2 = 010h + 240)
	GP1(08h)      display mode 320x200 NTSC (0)
	GP0(E1h..E6h) rendering attributes (0) */

	/* Clear FIFO */
	cmd_reset_cmd_buffer(gpu);

	/* Acknowledge interrupt */
	cmd_ack_interrupt(gpu);

	/* Disable display */
	cmd.raw = 0;
	cmd.display_enable.display_on_off = 1;
	cmd_display_enable(gpu, cmd);

	/* Reset DMA direction (off) */
	cmd.raw = 0;
	cmd_dma_dir(gpu, cmd);

	/* Reset display address */
	cmd.raw = 0;
	cmd_start_of_display_area(gpu, cmd);

	/* Reset horizontal display range */
	cmd.raw = 0;
	cmd.horizontal_display_range.x1 = 0x200;
	cmd.horizontal_display_range.x2 = 0x200 + 256 * 10;
	cmd_horizontal_display_range(gpu, cmd);

	/* Reset vertical display range */
	cmd.raw = 0;
	cmd.vertical_display_range.y1 = 0x010;
	cmd.vertical_display_range.y2 = 0x010 + 240;
	cmd_vertical_display_range(gpu, cmd);

	/* Reset display mode */
	cmd.raw = 0;
	cmd_display_mode(gpu, cmd);

	/* Reset rendering attributes */
	cmd.raw = 0;
	cmd_draw_mode_setting(gpu, cmd);
	cmd_tex_window_setting(gpu, cmd);
	cmd_set_drawing_area_tl(gpu, cmd);
	cmd_set_drawing_area_br(gpu, cmd);
	cmd_set_drawing_offset(gpu, cmd);
	cmd_mask_bit_setting(gpu, cmd);
}

/* GP1(01h) - Reset Command Buffer */
void cmd_reset_cmd_buffer(struct gpu *gpu)
{
	/* Reset command buffer */
	gpu->fifo.pos = 0;
	gpu->fifo.num = 0;
	gpu->fifo.cmd_in_progress = false;
}

/* GP1(02h) - Acknowledge GPU Interrupt (IRQ1) */
void cmd_ack_interrupt(struct gpu *gpu)
{
	/* Acknowledge IRQ flag in status register */
	gpu->stat.irq = 0;
}

/* GP1(03h) - Display Enable */
void cmd_display_enable(struct gpu *gpu, union cmd cmd)
{
	/* Enable/disable display */
	gpu->stat.display_disable = cmd.display_enable.display_on_off;
}

/* GP1(04h) - DMA Direction / Data Request */
void cmd_dma_dir(struct gpu *gpu, union cmd cmd)
{
	/* Save DMA direction */
	gpu->stat.dma_dir = cmd.dma_dir.dir;

	/* Update status register (DMA / Data Request meaning depends on
	GP1(04h) DMA Direction:
		When GP1(04h) = 0 ---> Always zero (0)
		When GP1(04h) = 1 ---> FIFO State  (0 = Full, 1 = Not Full)
		When GP1(04h) = 2 ---> Same as GPUSTAT.28
		When GP1(04h) = 3 ---> Same as GPUSTAT.27 */
	switch (gpu->stat.dma_dir) {
	case DMA_DIR_OFF:
		gpu->stat.dma_data_req = 0;
		break;
	case DMA_DIR_FIFO_STATUS:
		gpu->stat.dma_data_req = !fifo_full(&gpu->fifo);
		break;
	case DMA_DIR_CPU_TO_GP0:
		gpu->stat.dma_data_req = gpu->stat.ready_recv_dma;
		break;
	case DMA_DIR_GPUREAD_TO_CPU:
		gpu->stat.dma_data_req = gpu->stat.ready_send_vram;
		break;
	}
}

/* GP1(05h) - Start of Display area (in VRAM) */
void cmd_start_of_display_area(struct gpu *gpu, union cmd cmd)
{
	/* Save display area origin */
	gpu->display_area_src_x = cmd.start_of_display_area.x;
	gpu->display_area_src_y = cmd.start_of_display_area.y;
}

static void gpu_update_scanout(struct gpu *gpu)
{
	int w;
	int h;
	int width;
	int height;

	video_get_size(&w, &h);
	/* The scanout width determines the GPU clocks per pixel. */
	switch (w) {
	case 256: gpu->dot_cycles = 10; break;
	case 320: gpu->dot_cycles = 8; break;
	case 368: gpu->dot_cycles = 7; break;
	case 512: gpu->dot_cycles = 5; break;
	default: gpu->dot_cycles = 4; break;
	}

	gpu->interlaced_480 = gpu->stat.vertical_res &&
		gpu->stat.vertical_interlace;
	width = gpu->display_area_dest_x2 - gpu->display_area_dest_x1;
	height = gpu->display_area_dest_y2 - gpu->display_area_dest_y1;

	/* The displayed width rounds to a multiple of four pixels. */
	width = ((width / gpu->dot_cycles) + 2) & ~3;
	if (gpu->interlaced_480)
		height *= 2;

	/* The horizontal counter and display registers are at most 12 bits.
	 * A rounded-up Q16 reciprocal gives exact quotients over that range
	 * for each of the supported dot divisors, without a per-dot divide.
	 */
	gpu->dot_reciprocal = (65536 + gpu->dot_cycles - 1) /
		gpu->dot_cycles;
	gpu->display_cycles = ((width > w) ? w : width) * gpu->dot_cycles;
	gpu->display_height = (height > h) ? h : height;
}

/* GP1(06h) - Horizontal Display range (on Screen) */
void cmd_horizontal_display_range(struct gpu *gpu, union cmd cmd)
{
	/* Save horizontal display range */
	gpu->display_area_dest_x1 = cmd.horizontal_display_range.x1;
	gpu->display_area_dest_x2 = cmd.horizontal_display_range.x2;
	gpu_update_scanout(gpu);
}

/* GP1(07h) - Vertical Display range (on Screen) */
void cmd_vertical_display_range(struct gpu *gpu, union cmd cmd)
{
	/* Save horizontal display range */
	gpu->display_area_dest_y1 = cmd.vertical_display_range.y1;
	gpu->display_area_dest_y2 = cmd.vertical_display_range.y2;
	gpu_update_scanout(gpu);
}

/* GP1(08h) - Display mode */
void cmd_display_mode(struct gpu *gpu, union cmd cmd)
{
	int prev_w;
	int prev_h;
	int w;
	int h;

	/* Get current screen size */
	video_get_size(&prev_w, &prev_h);

	/* Save parameters */
	gpu->stat.horizontal_res_1 = cmd.display_mode.horizontal_res_1;
	gpu->stat.vertical_res = cmd.display_mode.vertical_res;
	gpu->stat.video_mode = cmd.display_mode.video_mode;
	gpu->stat.color_depth = cmd.display_mode.color_depth;
	gpu->stat.vertical_interlace = cmd.display_mode.vertical_interlace;
	gpu->stat.horizontal_res_2 = cmd.display_mode.horizontal_res_2;
	gpu->stat.reverse = cmd.display_mode.reverse;

	/* Set horizontal resolution based on the following parameters:
	Horizontal Resolution 1 (0 = 256, 1 = 320, 2 = 512, 3 = 640)
	Horizontal Resolution 2 (0 = 256/320/512/640, 1 = 368) */
	if (gpu->stat.horizontal_res_2 == 0)
		switch (gpu->stat.horizontal_res_1) {
		case 0:
			w = 256;
			break;
		case 1:
			w = 320;
			break;
		case 2:
			w = 512;
			break;
		case 3:
			w = 640;
			break;
		}
	else
		w = 368;

	/* Set vertical resolution based on the following parameter:
	Vertical Resolution (0 = 240, 1 = 480, when Vertical Interlace = 1)
	Vertical Interlace (0 = Off, 1 = On) */
	if (gpu->stat.vertical_interlace == 1)
		switch (gpu->stat.vertical_res) {
		case 0:
			h = 240;
			break;
		case 1:
			h = 480;
			break;
		}
	else
		h = 240;

	/* Update screen resolution if requested */
	if ((w != prev_w) || (h != prev_h))
		video_set_size(w, h);
	gpu_update_scanout(gpu);
}

/* GP1(09h) - Texture Disable */
void cmd_texture_disable(struct gpu *gpu, union cmd cmd)
{
	/* Save texture disable flag */
	gpu->tex_disable = cmd.texture_disable.disable;
}

/* GP1(10h) - Get GPU Info
   GP1(11h..1Fh) - Mirrors of GP1(10h), Get GPU Info */
void cmd_get_gpu_info(struct gpu *gpu, union cmd cmd)
{
	union cmd result;

	/* Save command for GPUREAD access */
	gpu->read_buffer.cmd = 0x10;

	/* Fill GPUREAD buffer based on requested information */
	result.raw = 0;
	switch (cmd.get_gpu_info.info) {
	case 0x02:
		/* Read texture window setting (GP0(E2h)) */
		result.tex_window_setting.mask_x = gpu->tex_window_mask_x;
		result.tex_window_setting.mask_y = gpu->tex_window_mask_y;
		result.tex_window_setting.offset_x = gpu->tex_window_offset_x;
		result.tex_window_setting.offset_y = gpu->tex_window_offset_y;
		gpu->read_buffer.data = result.raw;
		break;
	case 0x03:
		/* Read draw area top left (GP0(E3h)) */
		result.set_drawing_area.x_coord = gpu->drawing_area_x1;
		result.set_drawing_area.y_coord = gpu->drawing_area_y1;
		gpu->read_buffer.data = result.raw;
		break;
	case 0x04:
		/* Read draw area bottom right (GP0(E4h)) */
		result.set_drawing_area.x_coord = gpu->drawing_area_x2;
		result.set_drawing_area.y_coord = gpu->drawing_area_y2;
		gpu->read_buffer.data = result.raw;
		break;
	case 0x05:
		/* Read draw offset (GP0(E5h)) */
		result.set_drawing_offset.x_offset = gpu->drawing_offset_x;
		result.set_drawing_offset.y_offset = gpu->drawing_offset_y;
		gpu->read_buffer.data = result.raw;
		break;
	case 0x07:
		/* Read GPU type */
		gpu->read_buffer.data = GPU_TYPE;
		break;
	case 0x08:
		/* Unknown (returns 00000000h) */
		gpu->read_buffer.data = 0;
		break;
	case 0x00:
	case 0x01:
	case 0x06:
	case 0x09:
	case 0x0A:
	case 0x0B:
	case 0x0C:
	case 0x0D:
	case 0x0E:
	case 0x0F:
	default:
		/* Returns nothing (old value in GPUREAD remains unchanged) */
		break;
	}
}

bool fifo_empty(struct fifo *fifo)
{
	/* Return whether FIFO is empty or not */
	return (fifo->num == 0);
}

bool fifo_full(struct fifo *fifo)
{
	/* Return whether FIFO is full or not */
	return (fifo->num == FIFO_SIZE);
}

uint8_t fifo_cmd(struct fifo *fifo)
{
	union cmd cmd;
	int index;

	/* Return command opcode in original enquued element */
	index = ((fifo->pos - fifo->num) + FIFO_SIZE) % FIFO_SIZE;
	cmd.raw = fifo->data[index];
	return cmd.opcode;
}

bool fifo_enqueue(struct fifo *fifo, uint32_t data)
{
	/* Return already if FIFO is full */
	if (fifo_full(fifo))
		return false;

	/* Add command/data to FIFO and handle position overflow */
	fifo->data[fifo->pos++] = data;
	if (fifo->pos == FIFO_SIZE)
		fifo->pos = 0;

	/* Increment number of elements */
	fifo->num++;

	/* Return success */
	return true;
}

bool fifo_dequeue(struct fifo *fifo, uint32_t *data, int size)
{
	int index;
	int i;

	/* Return if FIFO does not have enough elements */
	if (fifo->num < size)
		return false;

	/* Remove command/data from FIFO */
	for (i = 0; i < size; i++) {
		index = ((fifo->pos - fifo->num) + FIFO_SIZE) % FIFO_SIZE;
		data[i] = fifo->data[index];
		fifo->num--;
	}

	/* Return success */
	return true;
}

uint32_t gpu_readl(struct gpu *gpu, address_t address)
{
	struct read_buffer *read_buffer = &gpu->read_buffer;
	struct copy_data *copy_data = &read_buffer->copy_data;
	uint32_t data;
	uint32_t offset;
	uint16_t half_word;
	int i;

	/* Handle read */
	switch (address) {
	case GPUREAD:
		switch (read_buffer->cmd) {
		case 0xC0:
			/* Handle GP0(C0h) VRAM to CPU copy */
			data = 0;
			for (i = 0; i < 2; i++) {
				/* Compute destination offset in frame buffer */
				offset = copy_data->x % FB_W;
				offset += (copy_data->y % FB_H) * FB_W;
				offset *= sizeof(uint16_t);

				/* Get half word from frame buffer */
				half_word = gpu->vram[offset] << 8;
				half_word |= gpu->vram[offset + 1];

				/* Set appropriate data half word */
				bitops_setl(&data, i * 16, 16, half_word);

				/* Update X coordinate */
				copy_data->x++;

				/* Decrement count */
				if (gpu->fifo.cmd_half_word_count > 0)
					gpu->fifo.cmd_half_word_count--;

				/* Handle completion */
				if (gpu->fifo.cmd_half_word_count == 0) {
					/* Reset saved command */
					read_buffer->cmd = 0;

					/* Reset send VRAM to CPU ready bit */
					gpu->stat.ready_send_vram = 0;

					/* Skip bound check */
					continue;
				}

				/* Update coordinates (handling bounds) */
				if (copy_data->x == copy_data->max_x) {
					copy_data->x = copy_data->min_x;
					copy_data->y++;
				}
			}
			break;
		default:
			/* Get data from read buffer */
			data = read_buffer->data;
			break;
		}
		break;
	case GPUSTAT:
	default:
		/* Get status register */
		data = gpu->stat.raw;
		break;
	}

	/* Return filled data */
	return data;
}

void gpu_writel(struct gpu *gpu, uint32_t l, address_t address)
{
	union cmd cmd;

	/* Capture raw command */
	cmd.raw = l;

	/* Call appropriate command handler based on address */
	switch (address) {
	case GP0:
		gpu_gp0_cmd(gpu, cmd);
		break;
	case GP1:
	default:
		gpu_gp1_cmd(gpu, cmd);
		break;
	}

	/* Update receive command ready bit */
	gpu->stat.ready_recv_cmd = !gpu->fifo.cmd_in_progress;

	/* Set receive DMA block ready bit once command is complete */
	if (!gpu->fifo.cmd_in_progress)
		gpu->stat.ready_recv_dma = 1;
}

uint32_t gpu_dma_readl(struct gpu *gpu)
{
	/* Consume a single clock cycle */
	clock_consume(1);

	/* DMA operation is equivalent to accessing GPUREAD by software */
	return gpu_readl(gpu, GPUREAD);
}

void gpu_dma_writel(struct gpu *gpu, uint32_t l)
{
	/* Consume a single clock cycle */
	clock_consume(1);

	/* DMA operation is equivalent to accessing GP0 by software */
	gpu_writel(gpu, l, GP0);
}

void gpu_process_fifo(struct gpu *gpu)
{
	struct fifo *fifo = &gpu->fifo;

	/* Check if command is not being processed already */
	if (!fifo->cmd_in_progress) {
		/* Return if FIFO is empty */
		if (fifo_empty(fifo))
			return;

		/* Retrieve command opcode */
		fifo->cmd_opcode = fifo_cmd(fifo);

		/* Flag command as in progress */
		fifo->cmd_in_progress = true;

		/* Reset command-related data */
		fifo->cmd_half_word_count = 0;
		gpu->poly_line_data.step = 0;
	}

	/* Handle GP0 command */
	switch (fifo->cmd_opcode) {
	case 0x01:
		cmd_clear_cache(gpu);
		break;
	case 0x02:
		cmd_fill_rectangle(gpu);
		break;
	case 0x1F:
		cmd_int_request(gpu);
		break;
	case 0x20:
	case 0x21:
		cmd_monochrome_3p_poly(gpu, true);
		break;
	case 0x22:
	case 0x23:
		cmd_monochrome_3p_poly(gpu, false);
		break;
	case 0x24:
		cmd_textured_3p_poly(gpu, true, false);
		break;
	case 0x25:
		cmd_textured_3p_poly(gpu, true, true);
		break;
	case 0x26:
		cmd_textured_3p_poly(gpu, false, false);
		break;
	case 0x27:
		cmd_textured_3p_poly(gpu, false, true);
		break;
	case 0x28:
	case 0x29:
		cmd_monochrome_4p_poly(gpu, true);
		break;
	case 0x2A:
	case 0x2B:
		cmd_monochrome_4p_poly(gpu, false);
		break;
	case 0x2C:
		cmd_textured_4p_poly(gpu, true, false);
		break;
	case 0x2D:
		cmd_textured_4p_poly(gpu, true, true);
		break;
	case 0x2E:
		cmd_textured_4p_poly(gpu, false, false);
		break;
	case 0x2F:
		cmd_textured_4p_poly(gpu, false, true);
		break;
	case 0x30:
	case 0x31:
		cmd_shaded_3p_poly(gpu, true);
		break;
	case 0x32:
	case 0x33:
		cmd_shaded_3p_poly(gpu, false);
		break;
	case 0x34:
		cmd_shaded_textured_3p_poly(gpu, true, false);
		break;
	case 0x35:
		cmd_shaded_textured_3p_poly(gpu, true, true);
		break;
	case 0x36:
		cmd_shaded_textured_3p_poly(gpu, false, false);
		break;
	case 0x37:
		cmd_shaded_textured_3p_poly(gpu, false, true);
		break;
	case 0x38:
	case 0x39:
		cmd_shaded_4p_poly(gpu, true);
		break;
	case 0x3A:
	case 0x3B:
		cmd_shaded_4p_poly(gpu, false);
		break;
	case 0x3C:
		cmd_shaded_textured_4p_poly(gpu, true, false);
		break;
	case 0x3D:
		cmd_shaded_textured_4p_poly(gpu, true, true);
		break;
	case 0x3E:
		cmd_shaded_textured_4p_poly(gpu, false, false);
		break;
	case 0x3F:
		cmd_shaded_textured_4p_poly(gpu, false, true);
		break;
	case 0x40:
	case 0x41:
	case 0x44:
	case 0x45:
		cmd_monochrome_line(gpu, true);
		break;
	case 0x42:
	case 0x43:
	case 0x46:
	case 0x47:
		cmd_monochrome_line(gpu, false);
		break;
	case 0x48:
	case 0x49:
	case 0x4C:
	case 0x4D:
		cmd_monochrome_poly_line(gpu, true);
		break;
	case 0x4A:
	case 0x4B:
	case 0x4E:
	case 0x4F:
		cmd_monochrome_poly_line(gpu, false);
		break;
	case 0x50:
	case 0x51:
	case 0x54:
	case 0x55:
		cmd_shaded_line(gpu, true);
		break;
	case 0x52:
	case 0x53:
	case 0x56:
	case 0x57:
		cmd_shaded_line(gpu, false);
		break;
	case 0x58:
	case 0x59:
	case 0x5C:
	case 0x5D:
		cmd_shaded_poly_line(gpu, true);
		break;
	case 0x5A:
	case 0x5B:
	case 0x5E:
	case 0x5F:
		cmd_shaded_poly_line(gpu, false);
		break;
	case 0x60:
	case 0x61:
		cmd_monochrome_rect_var(gpu, true);
		break;
	case 0x62:
	case 0x63:
		cmd_monochrome_rect_var(gpu, false);
		break;
	case 0x64:
		cmd_tex_rect_var(gpu, true, false);
		break;
	case 0x65:
		cmd_tex_rect_var(gpu, true, true);
		break;
	case 0x66:
		cmd_tex_rect_var(gpu, false, false);
		break;
	case 0x67:
		cmd_tex_rect_var(gpu, false, true);
		break;
	case 0x68:
	case 0x69:
		cmd_monochrome_rect_1x1(gpu, true);
		break;
	case 0x6A:
	case 0x6B:
		cmd_monochrome_rect_1x1(gpu, false);
		break;
	case 0x6C:
		cmd_tex_rect_1x1(gpu, true, false);
		break;
	case 0x6D:
		cmd_tex_rect_1x1(gpu, true, true);
		break;
	case 0x6E:
		cmd_tex_rect_1x1(gpu, false, false);
		break;
	case 0x6F:
		cmd_tex_rect_1x1(gpu, false, true);
		break;
	case 0x70:
	case 0x71:
		cmd_monochrome_rect_8x8(gpu, true);
		break;
	case 0x72:
	case 0x73:
		cmd_monochrome_rect_8x8(gpu, false);
		break;
	case 0x74:
		cmd_tex_rect_8x8(gpu, true, false);
		break;
	case 0x75:
		cmd_tex_rect_8x8(gpu, true, true);
		break;
	case 0x76:
		cmd_tex_rect_8x8(gpu, false, false);
		break;
	case 0x77:
		cmd_tex_rect_8x8(gpu, false, true);
		break;
	case 0x78:
	case 0x79:
		cmd_monochrome_rect_16x16(gpu, true);
		break;
	case 0x7A:
	case 0x7B:
		cmd_monochrome_rect_16x16(gpu, false);
		break;
	case 0x7C:
		cmd_tex_rect_16x16(gpu, true, false);
		break;
	case 0x7D:
		cmd_tex_rect_16x16(gpu, true, true);
		break;
	case 0x7E:
		cmd_tex_rect_16x16(gpu, false, false);
		break;
	case 0x7F:
		cmd_tex_rect_16x16(gpu, false, true);
		break;
	case 0x80:
	case 0x81:
	case 0x82:
	case 0x83:
	case 0x84:
	case 0x85:
	case 0x86:
	case 0x87:
	case 0x88:
	case 0x89:
	case 0x8A:
	case 0x8B:
	case 0x8C:
	case 0x8D:
	case 0x8E:
	case 0x8F:
	case 0x90:
	case 0x91:
	case 0x92:
	case 0x93:
	case 0x94:
	case 0x95:
	case 0x96:
	case 0x97:
	case 0x98:
	case 0x99:
	case 0x9A:
	case 0x9B:
	case 0x9C:
	case 0x9D:
	case 0x9E:
	case 0x9F:
		cmd_copy_rect_vram_to_vram(gpu);
		break;
	case 0xA0:
	case 0xA1:
	case 0xA2:
	case 0xA3:
	case 0xA4:
	case 0xA5:
	case 0xA6:
	case 0xA7:
	case 0xA8:
	case 0xA9:
	case 0xAA:
	case 0xAB:
	case 0xAC:
	case 0xAD:
	case 0xAE:
	case 0xAF:
	case 0xB0:
	case 0xB1:
	case 0xB2:
	case 0xB3:
	case 0xB4:
	case 0xB5:
	case 0xB6:
	case 0xB7:
	case 0xB8:
	case 0xB9:
	case 0xBA:
	case 0xBB:
	case 0xBC:
	case 0xBD:
	case 0xBE:
	case 0xBF:
		cmd_copy_rect_cpu_to_vram(gpu);
		break;
	case 0xC0:
	case 0xC1:
	case 0xC2:
	case 0xC3:
	case 0xC4:
	case 0xC5:
	case 0xC6:
	case 0xC7:
	case 0xC8:
	case 0xC9:
	case 0xCA:
	case 0xCB:
	case 0xCC:
	case 0xCD:
	case 0xCE:
	case 0xCF:
	case 0xD0:
	case 0xD1:
	case 0xD2:
	case 0xD3:
	case 0xD4:
	case 0xD5:
	case 0xD6:
	case 0xD7:
	case 0xD8:
	case 0xD9:
	case 0xDA:
	case 0xDB:
	case 0xDC:
	case 0xDD:
	case 0xDE:
	case 0xDF:
		cmd_copy_rect_vram_to_cpu(gpu);
		break;
	default:
		LOG_W("Unhandled GP0 opcode (%02x)!\n", fifo->cmd_opcode);
		break;
	}
}

void gpu_gp0_cmd(struct gpu *gpu, union cmd cmd)
{
	/* Handle immediate commands and leave if no command is in progress */
	if (!gpu->fifo.cmd_in_progress)
		switch (cmd.opcode) {
		case 0x00:
		case 0x04:
		case 0x05:
		case 0x06:
		case 0x07:
		case 0x08:
		case 0x09:
		case 0x0A:
		case 0x0B:
		case 0x0C:
		case 0x0D:
		case 0x0E:
		case 0x0F:
		case 0x10:
		case 0x11:
		case 0x12:
		case 0x13:
		case 0x14:
		case 0x15:
		case 0x16:
		case 0x17:
		case 0x18:
		case 0x19:
		case 0x1A:
		case 0x1B:
		case 0x1C:
		case 0x1D:
		case 0x1E:
		case 0xE0:
		case 0xE7:
		case 0xE8:
		case 0xE9:
		case 0xEA:
		case 0xEB:
		case 0xEC:
		case 0xED:
		case 0xEE:
		case 0xEF:
			cmd_nop();
			return;
		case 0xE1:
			cmd_draw_mode_setting(gpu, cmd);
			return;
		case 0xE2:
			cmd_tex_window_setting(gpu, cmd);
			return;
		case 0xE3:
			cmd_set_drawing_area_tl(gpu, cmd);
			return;
		case 0xE4:
			cmd_set_drawing_area_br(gpu, cmd);
			return;
		case 0xE5:
			cmd_set_drawing_offset(gpu, cmd);
			return;
		case 0xE6:
			cmd_mask_bit_setting(gpu, cmd);
			return;
		default:
			break;
		}

	/* Add command/data to FIFO */
	fifo_enqueue(&gpu->fifo, cmd.raw);

	/* Process FIFO commands */
	gpu_process_fifo(gpu);

	/* Update DMA / Data Request status bit if needed */
	if (gpu->stat.dma_dir == DMA_DIR_FIFO_STATUS)
		gpu->stat.dma_data_req = !fifo_full(&gpu->fifo);
}

void gpu_gp1_cmd(struct gpu *gpu, union cmd cmd)
{
	/* Execute command */
	switch (cmd.opcode) {
	case 0x00:
		cmd_reset_gpu(gpu);
		break;
	case 0x01:
		cmd_reset_cmd_buffer(gpu);
		break;
	case 0x02:
		cmd_ack_interrupt(gpu);
		break;
	case 0x03:
		cmd_display_enable(gpu, cmd);
		break;
	case 0x04:
		cmd_dma_dir(gpu, cmd);
		break;
	case 0x05:
		cmd_start_of_display_area(gpu, cmd);
		break;
	case 0x06:
		cmd_horizontal_display_range(gpu, cmd);
		break;
	case 0x07:
		cmd_vertical_display_range(gpu, cmd);
		break;
	case 0x08:
		cmd_display_mode(gpu, cmd);
		break;
	case 0x09:
		cmd_texture_disable(gpu, cmd);
		break;
	case 0x10:
	case 0x11:
	case 0x12:
	case 0x13:
	case 0x14:
	case 0x15:
	case 0x16:
	case 0x17:
	case 0x18:
	case 0x19:
	case 0x1A:
	case 0x1B:
	case 0x1C:
	case 0x1D:
	case 0x1E:
	case 0x1F:
		cmd_get_gpu_info(gpu, cmd);
		break;
	default:
		LOG_W("Unhandled GP1 opcode (%02x)!\n", cmd.opcode);
		break;
	}
}

void gpu_inc_counters(struct gpu *gpu, int num_cycles)
{
	int prev_h;
	int num_cycles_per_scanline;
	int num_scanlines;
	bool vblk;

	/* Get number of cycles per scanline based on video mode:
	0 = 3413 (NTSC / 60Hz), 1 = 3406 (PAL / 50Hz) */
	num_cycles_per_scanline = (gpu->stat.video_mode == 0) ? 3413 : 3406;

	/* Get number of scanline based on video mode:
	0 = 263 (NTSC / 60Hz), 1 = 314 (PAL / 50Hz) */
	num_scanlines = (gpu->stat.video_mode == 0) ? 263 : 314;

	/* Save current H counter */
	prev_h = gpu->h;

	/* Increment H counter */
	gpu->h += num_cycles;

	/* Fire HBLANK start event if needed */
	if ((prev_h < gpu->display_area_dest_x1) &&
		(gpu->h >= gpu->display_area_dest_x1))
		event_fire("hblank_start");

	/* Fire HBLANK end event if needed */
	if ((prev_h < gpu->display_area_dest_x2) &&
		(gpu->h >= gpu->display_area_dest_x2))
		event_fire("hblank_end");

	/* Handle H counter reset */
	if (gpu->h >= num_cycles_per_scanline) {
		/* Reset H counter */
		gpu->h -= num_cycles_per_scanline;

		/* Increment V counter */
		gpu->v++;

		/* In 240-lines mode, the odd/even bit changes per scanline. */
		if (!gpu->interlaced_480)
			gpu->odd = (gpu->v & 1);

		/* Handle VBLANK start */
		if (gpu->v == gpu->display_area_dest_y2) {
			/* Fire VBLANK start event */
			event_fire("vblank_start");

			/* Generate VBLANK IRQ */
			cpu_interrupt(gpu->vblk_irq);

			/* Update screen contents */
			video_unlock();
			video_update();
			video_lock();

			/* In 480-lines mode, the odd/even flag changes per
			frame. */
			if (gpu->interlaced_480)
				gpu->odd = !gpu->odd;
		}

		/* Fire VBLANK end event if needed */
		if (gpu->v == gpu->display_area_dest_y1)
			event_fire("vblank_end");

		/* Update status odd/even flag based on saved global flag. The
		odd/even bit is always zero during VBLANK. */
		vblk = (gpu->v < gpu->display_area_dest_y1);
		vblk |= (gpu->v >= gpu->display_area_dest_y2);
		gpu->stat.odd = vblk ? 0 : gpu->odd;

		/* Reset V counter if needed */
		if (gpu->v == num_scanlines)
			gpu->v = 0;
	}

	/* Fire dot clock event */
	event_emit(gpu->dot_clock);
}

void gpu_tick(struct gpu *gpu)
{
	uint16_t data;
	uint32_t offset;
	uint16_t src_x;
	uint16_t src_y;
	int x;
	int y;
	int num_cycles = gpu->dot_cycles;
	struct color c;

	/* Check if display is enabled */
	if (!gpu->stat.display_disable) {
		/* Compute destination X/Y coordinates */
		x = gpu->h - gpu->display_area_dest_x1;
		y = gpu->v - gpu->display_area_dest_y1;

		/* Adapt Y coord based on 480-lines mode and odd/even state */
		if (gpu->interlaced_480) {
			y *= 2;
			y += gpu->stat.odd ? 1 : 0;
		}

		/* Draw pixel if within screen bounds */
		if ((gpu->display_cycles > 0) && (x > -num_cycles) &&
			(x < gpu->display_cycles) && (y >= 0) &&
			(y < gpu->display_height)) {
			/* A small negative offset previously truncated to zero. */
			x = (x > 0) ? (x * gpu->dot_reciprocal) >> 16 : 0;
			src_y = (y + gpu->display_area_src_y) % FB_H;
			offset = src_y * FB_W * sizeof(uint16_t);

			if (gpu->stat.color_depth) {
				/* The display origin is in VRAM words even in
				 * 24-bit mode. VRAM stores each word high byte
				 * first, but RGB888 scans low byte first.
				 */
				src_x = gpu->display_area_src_x * 2 + x * 3;
				c.r = gpu->vram[offset + ((src_x %
					(FB_W * 2)) ^ 1)];
				c.g = gpu->vram[offset + (((src_x + 1) %
					(FB_W * 2)) ^ 1)];
				c.b = gpu->vram[offset + (((src_x + 2) %
					(FB_W * 2)) ^ 1)];
			} else {
				src_x = (x + gpu->display_area_src_x) % FB_W;
				offset += src_x * sizeof(uint16_t);
				data = gpu->vram[offset] << 8;
				data |= gpu->vram[offset + 1];
				c.r = (data & 31) << 3;
				c.g = ((data >> 5) & 31) << 3;
				c.b = ((data >> 10) & 31) << 3;
			}

			/* Draw pixel on screen */
			video_set_pixel(x, y, c);
		}
	}

	/* Increment counters */
	gpu_inc_counters(gpu, num_cycles);

	/* Consume cycles */
	clock_consume(num_cycles);
}

bool gpu_init(struct controller_instance *instance)
{
	struct gpu *gpu;
	struct resource *res;
	struct video_specs video_specs;

	/* Allocate GPU structure */
	instance->priv_data = calloc(1, sizeof(struct gpu));
	gpu = instance->priv_data;

	/* Initialize video frontend */
	video_specs.width = SCREEN_WIDTH;
	video_specs.height = SCREEN_HEIGHT;
	video_specs.fps = FPS;
	if (!video_init(&video_specs)) {
		free(gpu);
		return false;
	}

	/* Add GPU memory region */
	res = resource_get("mem",
		RESOURCE_MEM,
		instance->resources,
		instance->num_resources);
	gpu->region.area = res;
	gpu->region.mops = &gpu_mops;
	gpu->region.data = gpu;
	memory_region_add(&gpu->region);

	/* Add GPU DMA channel */
	res = resource_get("dma",
		RESOURCE_DMA,
		instance->resources,
		instance->num_resources);
	gpu->dma_channel.res = res;
	gpu->dma_channel.ops = &gpu_dma_ops;
	gpu->dma_channel.data = gpu;
	dma_channel_add(&gpu->dma_channel);

	gpu->dot_clock = event_resolve("dot_clk");

	/* Add GPU clock */
	res = resource_get("clk",
		RESOURCE_CLK,
		instance->resources,
		instance->num_resources);
	gpu->clock.rate = res->data.clk;
	gpu->clock.data = gpu;
	gpu->clock.tick = 
#ifdef EMUX_PSX_FAST_TICKS
		emux_gpu_tick;
#else
		(clock_tick_t)gpu_tick;
#endif
	clock_add(&gpu->clock);

	/* Get VBLANK IRQ */
	res = resource_get("vblk_irq",
		RESOURCE_IRQ,
		instance->resources,
		instance->num_resources);
	gpu->vblk_irq = res->data.irq;

	/* Get GPU IRQ */
	res = resource_get("gpu_irq",
		RESOURCE_IRQ,
		instance->resources,
		instance->num_resources);
	gpu->gpu_irq = res->data.irq;

	return true;
}

void gpu_reset(struct controller_instance *instance)
{
	struct gpu *gpu = instance->priv_data;

	/* Reset private data */
	memset(gpu->vram, 0, VRAM_SIZE);
	gpu->stat.raw = 0;
	gpu->stat.reserved = 1;
	gpu->tex_window_mask_x = 0;
	gpu->tex_window_mask_y = 0;
	gpu->tex_window_offset_x = 0;
	gpu->tex_window_offset_y = 0;
	gpu->drawing_area_x1 = 0;
	gpu->drawing_area_y1 = 0;
	gpu->drawing_area_x2 = 0;
	gpu->drawing_area_y2 = 0;
	gpu->drawing_offset_x = 0;
	gpu->drawing_offset_y = 0;
	gpu->display_area_src_x = 0;
	gpu->display_area_src_y = 0;
	gpu->display_area_dest_x1 = 0;
	gpu->display_area_dest_x2 = 0;
	gpu->display_area_dest_y1 = 0;
	gpu->display_area_dest_y2 = 0;
	gpu->fifo.pos = 0;
	gpu->fifo.num = 0;
	gpu->fifo.cmd_in_progress = false;
	gpu->poly_line_data.step = 0;
	gpu->tex_disable = false;
	gpu->odd = false;
	gpu->h = 0;
	gpu->v = 0;

	/* Issue reset command */
	cmd_reset_gpu(gpu);

	/* Enable clock */
	gpu->clock.enabled = true;
}

void gpu_deinit(struct controller_instance *instance)
{
	video_deinit();
	free(instance->priv_data);
}

CONTROLLER_START(gpu)
	.init = gpu_init,
	.reset = gpu_reset,
	.deinit = gpu_deinit
CONTROLLER_END

