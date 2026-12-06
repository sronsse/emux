#include <string.h>
#include <clock.h>
#include <controller.h>
#include <memory.h>

#define COMMAND		0
#define RESPONSE	0
#define STATUS		4
#define CONTROL		4

#define LUM_IQTAB_SIZE	64
#define COL_IQTAB_SIZE	64
#define SCALE_TAB_SIZE	64

#define BLOCK_SIZE	8
#define BLOCK_PIXELS	(BLOCK_SIZE * BLOCK_SIZE)
#define MB_SIZE		(2 * BLOCK_SIZE)
#define MB_PIXELS	(MB_SIZE * MB_SIZE)
#define MB_BLOCKS	6

#define BLOCK_Y		4
#define BLOCK_CR	0
#define BLOCK_CB	1
#define BLOCK_Y1	2

#define DEPTH_4		0
#define DEPTH_8		1
#define DEPTH_24	2
#define DEPTH_15	3

#define CMD_NOP		0
#define CMD_DECODE	1
#define CMD_SET_IQTAB	2
#define CMD_SET_SCALE	3

#define END_OF_BLOCK	0xfe00
#define MAX_PARAM_WORDS	0xffff

static const uint8_t zigzag[BLOCK_PIXELS] = {
	 0,  1,  8, 16,  9,  2,  3, 10,
	17, 24, 32, 25, 18, 11,  4,  5,
	12, 19, 26, 33, 40, 48, 41, 34,
	27, 20, 13,  6,  7, 14, 21, 28,
	35, 42, 49, 56, 57, 50, 43, 36,
	29, 22, 15, 23, 30, 37, 44, 51,
	58, 59, 52, 45, 38, 31, 39, 46,
	53, 60, 61, 54, 47, 55, 62, 63
};

union stat {
	uint32_t raw;
	struct {
		uint32_t num_param_words:16;
		uint32_t current_block:3;
		uint32_t unused:4;
		uint32_t data_output_bit15:1;
		uint32_t data_output_signed:1;
		uint32_t data_output_depth:2;
		uint32_t data_out_req:1;
		uint32_t data_in_req:1;
		uint32_t cmd_busy:1;
		uint32_t data_in_fifo_full:1;
		uint32_t data_out_fifo_empty:1;
	};
};

union ctrl {
	uint32_t raw;
	struct {
		uint32_t unknown:29;
		uint32_t en_data_out_req:1;
		uint32_t en_data_in_req:1;
		uint32_t reset:1;
	};
};

struct mdec {
	union stat stat;
	union ctrl ctrl;
	unsigned int cmd;
	unsigned int words_left;
	unsigned int table_pos;
	uint8_t lum_iqtab[LUM_IQTAB_SIZE];
	uint8_t col_iqtab[COL_IQTAB_SIZE];
	int16_t scale_tab[SCALE_TAB_SIZE];

	/* PSX DMA currently moves a whole transfer before polling the device
	 * again. Stage one command's input, but decode one macroblock at a time.
	 */
	uint16_t input[MAX_PARAM_WORDS * 2];
	unsigned int input_pos;
	unsigned int input_size;
	int16_t block[MB_BLOCKS][BLOCK_PIXELS];
	int coeff;
	unsigned int qscale;
	unsigned int block_pos;
	uint8_t output[MB_PIXELS * 3];
	unsigned int output_pos;
	unsigned int output_size;

	struct region region;
	struct dma_channel dma_in_channel;
	struct dma_channel dma_out_channel;
};

static bool mdec_init(struct controller_instance *instance);
static void mdec_reset(struct controller_instance *instance);
static void mdec_deinit(struct controller_instance *instance);
static uint32_t mdec_readl(struct mdec *mdec, address_t address);
static void mdec_writel(struct mdec *mdec, uint32_t l, address_t address);
static void mdec_dma_in_writel(struct mdec *mdec, uint32_t l);
static uint32_t mdec_dma_out_readl(struct mdec *mdec);
static struct mops mdec_mops = {
	.readl = (readl_t)mdec_readl,
	.writel = (writel_t)mdec_writel
};

static struct dma_ops mdec_dma_in_ops = {
	.writel = (dma_writel_t)mdec_dma_in_writel
};

static struct dma_ops mdec_dma_out_ops = {
	.readl = (dma_readl_t)mdec_dma_out_readl
};

static int mdec_clamp(int value, int min, int max)
{
	if (value < min)
		return min;
	if (value > max)
		return max;
	return value;
}

static int mdec_sign_extend(unsigned int value, unsigned int bits)
{
	unsigned int sign = 1u << (bits - 1);

	return (int)(value & (sign - 1)) - (int)(value & sign);
}

/* Round a signed fixed-point value without relying on signed shifts. */
static int mdec_round(int64_t value, int divisor)
{
	value += divisor / 2;
	if (value < 0)
		value -= divisor - 1;
	return value / divisor;
}

/* The uploaded scale table is the separable inverse transform matrix.
 * Use the upper 13 bits of each entry, as on the MDEC.
 */
static void mdec_idct(struct mdec *mdec, int16_t *block)
{
	int16_t temp[BLOCK_PIXELS];
	const int16_t *src = block;
	int16_t *dst = temp;
	int pass;
	int x;
	int y;
	int z;
	int scale;
	int64_t sum;

	for (pass = 0; pass < 2; pass++) {
		for (y = 0; y < BLOCK_SIZE; y++)
			for (x = 0; x < BLOCK_SIZE; x++) {
				sum = 0;
				for (z = 0; z < BLOCK_SIZE; z++) {
					scale = mdec->scale_tab[z * BLOCK_SIZE + x];
					if (scale < 0)
						scale -= 7;
					sum += src[z * BLOCK_SIZE + y] * (scale / 8);
				}
				dst[y * BLOCK_SIZE + x] = mdec_round(sum, 8192);
			}
		src = temp;
		dst = block;
	}
}

static bool mdec_color(struct mdec *mdec)
{
	return mdec->stat.data_output_depth >= DEPTH_24;
}

static unsigned int mdec_component(struct mdec *mdec, int value)
{
	value = mdec_clamp(value, -128, 127);
	if (!mdec->stat.data_output_signed)
		value += 128;
	return (uint8_t)value;
}

/* The color blocks are shared by all four luma blocks. DMA and the GPU
 * consume the resulting 16x16 pixels in scanline order.
 */
static void mdec_output_color(struct mdec *mdec)
{
	uint8_t *out = mdec->output;
	unsigned int mask = mdec->stat.data_output_bit15 ? 0x8000 : 0;
	unsigned int r;
	unsigned int g;
	unsigned int b;
	unsigned int pixel;
	int x;
	int y;
	int luma;
	int cr;
	int cb;
	int chroma;
	int quadrant;

	for (y = 0; y < MB_SIZE; y++)
		for (x = 0; x < MB_SIZE; x++) {
			chroma = (y / 2) * BLOCK_SIZE + x / 2;
			quadrant = 2 * (y / BLOCK_SIZE) + x / BLOCK_SIZE;
			luma = mdec->block[BLOCK_Y1 + quadrant]
				[(y % BLOCK_SIZE) * BLOCK_SIZE + x % BLOCK_SIZE];
			cr = mdec->block[BLOCK_CR][chroma];
			cb = mdec->block[BLOCK_CB][chroma];
			r = mdec_component(mdec, luma +
				mdec_round(359 * cr, 256));
			g = mdec_component(mdec, luma -
				mdec_round(88 * cb + 183 * cr, 256));
			b = mdec_component(mdec, luma +
				mdec_round(454 * cb, 256));

			if (mdec->stat.data_output_depth == DEPTH_24) {
				*out++ = r;
				*out++ = g;
				*out++ = b;
			} else {
				pixel = mask | (r >> 3) | ((g >> 3) << 5) |
					((b >> 3) << 10);
				*out++ = pixel;
				*out++ = pixel >> 8;
			}
		}
	mdec->output_size = out - mdec->output;
}

static void mdec_output_mono(struct mdec *mdec)
{
	unsigned int pixel;
	int i;

	if (mdec->stat.data_output_depth == DEPTH_8) {
		for (i = 0; i < BLOCK_PIXELS; i++)
			mdec->output[i] = mdec_component(mdec,
				mdec_sign_extend(mdec->block[0][i], 9));
		mdec->output_size = BLOCK_PIXELS;
	} else {
		for (i = 0; i < BLOCK_PIXELS; i += 2) {
			pixel = mdec_component(mdec,
				mdec_sign_extend(mdec->block[0][i], 9)) >> 4;
			mdec->output[i / 2] = pixel | (mdec_component(mdec,
				mdec_sign_extend(mdec->block[0][i + 1], 9)) & 0xf0);
		}
		mdec->output_size = BLOCK_PIXELS / 2;
	}
}

/* Consume run-level halfwords until another macroblock is ready or the
 * input is exhausted. Preserve a partial block across CPU/DMA writes.
 */
static void mdec_decode(struct mdec *mdec)
{
	bool color = mdec_color(mdec);
	int16_t *block;
	const uint8_t *quant;
	uint16_t code;
	int value;
	int index;

	while (!mdec->output_size && mdec->input_pos < mdec->input_size) {
		code = mdec->input[mdec->input_pos++];
		block = mdec->block[mdec->block_pos];
		quant = color && mdec->block_pos < BLOCK_Y1 ?
			mdec->col_iqtab : mdec->lum_iqtab;
		value = mdec_sign_extend(code, 10);

		if (mdec->coeff < 0) {
			/* Padding is ignored between blocks. */
			if (code == END_OF_BLOCK)
				continue;
			memset(block, 0, sizeof(mdec->block[0]));
			mdec->qscale = code >> 10;
			mdec->coeff = 0;
			value *= mdec->qscale ? quant[0] : 2;
		} else {
			mdec->coeff += (code >> 10) + 1;
			if (mdec->coeff < BLOCK_PIXELS)
				value = mdec->qscale ? mdec_round(value *
					quant[mdec->coeff] * (int)mdec->qscale,
					8) : value * 2;
		}
		if (mdec->coeff < BLOCK_PIXELS) {
			index = mdec->qscale ? zigzag[mdec->coeff] : mdec->coeff;
			block[index] = mdec_clamp(value, -1024, 1023);
		}

		/* A nonzero last coefficient also terminates the block. */
		if (mdec->coeff >= BLOCK_PIXELS - 1) {
			mdec_idct(mdec, block);
			mdec->coeff = -1;
			mdec->block_pos++;
			if (!color || mdec->block_pos == MB_BLOCKS) {
				if (color)
					mdec_output_color(mdec);
				else
					mdec_output_mono(mdec);
				mdec->block_pos = 0;
			}
		}
	}
}

static void mdec_update_stat(struct mdec *mdec)
{
	bool output = mdec->output_size != 0;
	static const uint8_t blocks[MB_BLOCKS] = { 4, 5, 0, 1, 2, 3 };

	mdec->stat.data_out_fifo_empty = !output;
	mdec->stat.data_in_fifo_full = 0;
	mdec->stat.data_in_req = mdec->ctrl.en_data_in_req;
	mdec->stat.data_out_req = mdec->ctrl.en_data_out_req && output;
	mdec->stat.cmd_busy = mdec->words_left || output;
	mdec->stat.current_block = BLOCK_Y;
	if (mdec->cmd == CMD_DECODE) {
		/* A finished transfer reports 0xffff. */
		mdec->stat.num_param_words = mdec->words_left - 1;
		if (mdec_color(mdec))
			mdec->stat.current_block = output ?
				mdec->output_pos / (mdec->output_size / 4) :
				blocks[mdec->block_pos];
	}
}

static void mdec_clear_command(struct mdec *mdec)
{
	mdec->cmd = CMD_NOP;
	mdec->words_left = 0;
	mdec->table_pos = 0;
	mdec->input_pos = 0;
	mdec->input_size = 0;
	mdec->coeff = -1;
	mdec->block_pos = 0;
	mdec->output_pos = 0;
	mdec->output_size = 0;
}

static void mdec_start_command(struct mdec *mdec, uint32_t l)
{
	mdec_clear_command(mdec);
	mdec->cmd = l >> 29;
	mdec->stat.data_output_depth = (l >> 27) & 3;
	mdec->stat.data_output_signed = (l >> 26) & 1;
	mdec->stat.data_output_bit15 = (l >> 25) & 1;

	switch (mdec->cmd) {
	case CMD_DECODE:
		mdec->words_left = l & 0xffff;
		break;
	case CMD_SET_IQTAB:
		mdec->words_left = LUM_IQTAB_SIZE / 4;
		if (l & 1)
			mdec->words_left += COL_IQTAB_SIZE / 4;
		break;
	case CMD_SET_SCALE:
		mdec->words_left = SCALE_TAB_SIZE / 2;
		break;
	default:
		mdec->stat.num_param_words = l;
		break;
	}
}

static void mdec_write_param(struct mdec *mdec, uint32_t l)
{
	unsigned int pos;
	int i;

	mdec->words_left--;
	switch (mdec->cmd) {
	case CMD_DECODE:
		mdec->input[mdec->input_size++] = l;
		mdec->input[mdec->input_size++] = l >> 16;
		mdec_decode(mdec);
		break;
	case CMD_SET_IQTAB:
		for (i = 0; i < 4; i++) {
			pos = mdec->table_pos++;
			if (pos < LUM_IQTAB_SIZE)
				mdec->lum_iqtab[pos] = l;
			else
				mdec->col_iqtab[pos - LUM_IQTAB_SIZE] = l;
			l >>= 8;
		}
		break;
	case CMD_SET_SCALE:
		mdec->scale_tab[mdec->table_pos++] = mdec_sign_extend(l, 16);
		mdec->scale_tab[mdec->table_pos++] =
			mdec_sign_extend(l >> 16, 16);
		break;
	}
}

static uint32_t mdec_read_output(struct mdec *mdec, bool dma)
{
	uint32_t l = 0;
	unsigned int pos = mdec->output_pos;
	unsigned int width;
	unsigned int block;
	unsigned int i;

	if (!mdec->output_size)
		return 0;

	/* Direct port reads return consecutive 8x8 blocks. DMA arranges
	 * their scanlines into the 16x16 macroblock in RAM.
	 */
	if (!dma && mdec_color(mdec)) {
		width = mdec->output_size / MB_SIZE / 2;
		block = pos / (mdec->output_size / 4);
		pos %= mdec->output_size / 4;
		pos = ((block / 2) * BLOCK_SIZE + pos / width) * width * 2 +
			(block % 2) * width + pos % width;
	}
	for (i = 0; i < 4; i++)
		l |= (uint32_t)mdec->output[pos + i] << (8 * i);

	mdec->output_pos += 4;
	if (mdec->output_pos == mdec->output_size) {
		mdec->output_pos = 0;
		mdec->output_size = 0;
		mdec_decode(mdec);
	}
	mdec_update_stat(mdec);
	return l;
}

uint32_t mdec_readl(struct mdec *mdec, address_t address)
{
	switch (address) {
	case RESPONSE:
		return mdec_read_output(mdec, false);
	case STATUS:
		return mdec->stat.raw;
	}
	return 0;
}

void mdec_writel(struct mdec *mdec, uint32_t l, address_t address)
{
	switch (address) {
	case COMMAND:
		if (mdec->words_left)
			mdec_write_param(mdec, l);
		else
			mdec_start_command(mdec, l);
		break;
	case CONTROL:
		mdec->ctrl.raw = l;
		if (mdec->ctrl.reset) {
			mdec_clear_command(mdec);
			mdec->stat.raw = 0;
			mdec->ctrl.reset = 0;
		}
		break;
	}
	mdec_update_stat(mdec);
}

void mdec_dma_in_writel(struct mdec *mdec, uint32_t l)
{
	clock_consume(1);
	if (mdec->ctrl.en_data_in_req)
		mdec_writel(mdec, l, COMMAND);
}

uint32_t mdec_dma_out_readl(struct mdec *mdec)
{
	clock_consume(1);
	if (!mdec->ctrl.en_data_out_req)
		return 0;
	return mdec_read_output(mdec, true);
}

bool mdec_init(struct controller_instance *instance)
{
	struct mdec *mdec;
	struct resource *res;

	/* Allocate MDEC structure */
	mdec = calloc(1, sizeof(*mdec));
	if (!mdec)
		return false;
	instance->priv_data = mdec;

	/* Add MDEC memory region */
	res = resource_get("mem",
		RESOURCE_MEM,
		instance->resources,
		instance->num_resources);
	mdec->region.area = res;
	mdec->region.mops = &mdec_mops;
	mdec->region.data = mdec;
	memory_region_add(&mdec->region);

	/* Add MDECin DMA channel */
	res = resource_get("dma_in",
		RESOURCE_DMA,
		instance->resources,
		instance->num_resources);
	mdec->dma_in_channel.res = res;
	mdec->dma_in_channel.ops = &mdec_dma_in_ops;
	mdec->dma_in_channel.data = mdec;
	dma_channel_add(&mdec->dma_in_channel);

	/* Add MDECout DMA channel */
	res = resource_get("dma_out",
		RESOURCE_DMA,
		instance->resources,
		instance->num_resources);
	mdec->dma_out_channel.res = res;
	mdec->dma_out_channel.ops = &mdec_dma_out_ops;
	mdec->dma_out_channel.data = mdec;
	dma_channel_add(&mdec->dma_out_channel);

	return true;
}

void mdec_reset(struct controller_instance *instance)
{
	struct mdec *mdec = instance->priv_data;

	mdec->stat.raw = 0;
	mdec->ctrl.raw = 0;
	memset(mdec->lum_iqtab, 0, sizeof(mdec->lum_iqtab));
	memset(mdec->col_iqtab, 0, sizeof(mdec->col_iqtab));
	memset(mdec->scale_tab, 0, sizeof(mdec->scale_tab));
	mdec_clear_command(mdec);
	mdec_update_stat(mdec);
}

void mdec_deinit(struct controller_instance *instance)
{
	free(instance->priv_data);
}

CONTROLLER_START(mdec)
	.init = mdec_init,
	.reset = mdec_reset,
	.deinit = mdec_deinit
CONTROLLER_END

