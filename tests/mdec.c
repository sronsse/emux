#include <assert.h>
#include <stdint.h>
#include <clock.h>
#include <controller.h>
#include <memory.h>

#define DATA		0
#define CONTROL		4
#define STATUS		4

#define CMD_MONO_4	0x20000000u
#define CMD_MONO_8	0x28000000u
#define CMD_RGB_24	0x30000000u
#define CMD_RGB_15	0x38000000u
#define CMD_QUANT	0x40000000u
#define CMD_SCALE	0x60000000u
#define OUTPUT_SIGNED	0x04000000u
#define OUTPUT_BIT15	0x02000000u

#define RESET		0x80000000u
#define DMA_IN		0x40000000u
#define DMA_OUT		0x20000000u
#define FIFO_EMPTY	0x80000000u
#define BUSY		0x20000000u
#define OUT_REQUEST	0x08000000u

static struct region *regs;
static struct dma_channel *in;
static struct dma_channel *out;
static struct clock dma_clock = { .div = 1 };

struct list_link *controllers;
struct clock *current_clock = &dma_clock;

void memory_region_add(struct region *region)
{
	regs = region;
}

void dma_channel_add(struct dma_channel *channel)
{
	if (channel->res->data.dma.channel == 0)
		in = channel;
	else
		out = channel;
}

static void writel(uint32_t word)
{
	regs->mops->writel(regs->data, word, DATA);
}

static uint32_t readl(void)
{
	return regs->mops->readl(regs->data, DATA);
}

static uint32_t status(void)
{
	return regs->mops->readl(regs->data, STATUS);
}

static void load_tables(void)
{
	int i;

	writel(CMD_QUANT | 1);
	for (i = 0; i < 16; i++)
		writel(0x04040404);
	for (i = 0; i < 16; i++)
		writel(0x08080808);

	writel(CMD_SCALE);
	/* DC rows plus an alternating second basis vector for an AC test. */
	for (i = 0; i < 4; i++)
		writel(0x5a825a82);
	for (i = 0; i < 2; i++)
		writel(0x40004000);
	for (i = 0; i < 2; i++)
		writel(0xc000c000);
	for (i = 8; i < 32; i++)
		writel(0);
}

static void test_mono(void)
{
	int i;

	writel(CMD_MONO_8 | 2);
	assert((status() & (FIFO_EMPTY | BUSY)) == (FIFO_EMPTY | BUSY));
	writel(0xfe000440); /* Quantized DC = 64 * 4. */
	assert(!(status() & FIFO_EMPTY));
	for (i = 0; i < 16; i++)
		assert(readl() == 0xa0a0a0a0);
	assert(status() & FIFO_EMPTY);
	assert(status() & BUSY);
	writel(0xfe00fe00); /* DMA end padding is not a second block. */
	assert((status() & (FIFO_EMPTY | BUSY)) == FIFO_EMPTY);

	writel(CMD_MONO_4 | OUTPUT_SIGNED | 1);
	writel(0xfe000440);
	for (i = 0; i < 8; i++)
		assert(readl() == 0x22222222);
	assert(status() & FIFO_EMPTY);

	writel(CMD_MONO_8 | 2);
	writel(0x00200000); /* DC=0, first AC coefficient=32 * 2. */
	writel(0xfe00fe00);
	for (i = 0; i < 8; i++) {
		assert(readl() == 0x86868686);
		assert(readl() == 0x7a7a7a7a);
	}

	/* Coefficient 63 completes a block even without a following EOB.
	 * Buffer a second block before draining the first via the port.
	 */
	writel(CMD_MONO_8 | 2);
	writel(0xf8000000); /* Run 62, zero value, writes slot 63. */
	writel(0xfe000440);
	for (i = 0; i < 16; i++)
		assert(readl() == 0x80808080);
	for (i = 0; i < 16; i++)
		assert(readl() == 0xa0a0a0a0);
	assert(status() & FIFO_EMPTY);
}

static void send_color_blocks(void)
{
	int i;
	const uint32_t blocks[] = {
		0xfe000000, 0xfe000000, 0xfe000000,
		0xfe000040, 0xfe0003c0, 0xfe000080
	};

	for (i = 0; i < 6; i++)
		in->ops->writel(in->data, blocks[i]);
}

static void test_color(void)
{
	int i;

	regs->mops->writel(regs->data, DMA_IN | DMA_OUT, CONTROL);
	writel(CMD_RGB_24 | 6);
	send_color_blocks();
	assert(status() & OUT_REQUEST);
	/* In direct reads, the full top-left 8x8 block comes first. */
	for (i = 0; i < 48; i++)
		assert(readl() == 0x80808080);
	assert(readl() == 0x90909090);
	for (i = 49; i < 192; i++)
		readl();
	assert(status() & FIFO_EMPTY);

	writel(CMD_RGB_15 | OUTPUT_BIT15 | 6);
	send_color_blocks();
	/* DMA returns complete scanlines, alternating left/right blocks. */
	for (i = 0; i < 128; i++) {
		uint32_t word = out->ops->readl(out->data);
		unsigned int row = i / 8;
		bool right = i % 8 >= 4;
		uint32_t pixel = row < 8 ? (right ? 0xca52 : 0xc210) :
			(right ? 0xd294 : 0xb9ce);
		assert(word == (pixel | (pixel << 16)));
	}
	assert(!(status() & OUT_REQUEST));

	writel(CMD_MONO_8 | 2);
	writel(0x00000000);
	regs->mops->writel(regs->data, RESET, CONTROL);
	assert(status() == 0x80040000);
	writel(CMD_MONO_8 | 1);
	writel(0xfe000440);
	assert(readl() == 0xa0a0a0a0); /* Control reset preserves tables. */
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 7),
		DMA("dma_in", 0),
		DMA("dma_out", 1)
	};
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 3
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);

	assert(controller && controller->init(&instance));
	assert(regs && in && out);
	controller->reset(&instance);
	assert(status() == 0x80040000);
	load_tables();
	test_mono();
	test_color();
	controller->deinit(&instance);
	return 0;
}
