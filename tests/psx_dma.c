#include <assert.h>
#include <stdint.h>
#include <stdlib.h>
#include <clock.h>
#include <controller.h>
#include <cpu.h>
#include <memory.h>

#define MADR(ch)	((ch) * 16)
#define BCR(ch)		(MADR(ch) + 4)
#define CHCR(ch)	(MADR(ch) + 8)
#define DPCR		0x70
#define DICR		0x74
#define MASTER_ENABLE	0x00800000u
#define MASTER_FLAG	0x80000000u
#define FORCE		0x00008000u
#define ENABLE(ch)	(1u << (16 + (ch)))
#define FLAG(ch)	(1u << (24 + (ch)))

struct list_link *controllers;
struct clock *current_clock;

static unsigned int irq_count;
static bool halted;
static struct region *regs;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

void clock_add(struct clock *clock)
{
	current_clock = clock;
	clock->div = 1;
}

void cpu_interrupt(int irq)
{
	assert(irq == 3);
	irq_count++;
}

void cpu_halt(bool halt)
{
	halted = halt;
}

static uint32_t readl(unsigned int reg)
{
	return regs->mops->readl(regs->data, reg);
}

static void writel(unsigned int reg, uint32_t val)
{
	regs->mops->writel(regs->data, val, reg);
}

static void writeb(unsigned int reg, uint8_t val)
{
	regs->mops->writeb(regs->data, val, reg);
}

static void complete(unsigned int channel)
{
	int i;

	writel(MADR(channel), 4);
	writel(BCR(channel), 1);
	writel(CHCR(channel), 0x11000001);
	assert(halted);
	for (i = 0; i < 4 && current_clock->enabled; i++)
		current_clock->tick(current_clock->data);
	assert(!(readl(CHCR(channel)) & 0x01000000));
	assert(!halted);
}

static void test_request_transfer_is_asynchronous(unsigned int channel,
	uint32_t direction)
{
	unsigned int before = irq_count;

	writel(DPCR, 8u << (channel * 4));
	writel(DICR, 0x7f000000u);
	writel(DICR, MASTER_ENABLE | ENABLE(channel));
	writel(MADR(channel), 0x1000);
	writel(BCR(channel), 0x00010020);
	writel(CHCR(channel), 0x01000200 | direction);
	assert(!halted && irq_count == before);
	assert(readl(CHCR(channel)) & 0x01000000);

	current_clock->tick(current_clock->data);
	assert(!halted && irq_count == before);
	assert(readl(CHCR(channel)) & 0x01000000);

	current_clock->tick(current_clock->data);
	assert(!halted && irq_count == before + 1);
	assert(!(readl(CHCR(channel)) & 0x01000000));
	assert((readl(DICR) & (MASTER_FLAG | FLAG(channel))) ==
		(MASTER_FLAG | FLAG(channel)));
}

struct spu_payload {
	uint32_t words[32];
	unsigned int written;
};

static void spu_write(dma_channel_data_t *data, uint32_t word)
{
	struct spu_payload *payload = data;

	assert(payload->written < 32);
	payload->words[payload->written++] = word;
	clock_consume(4);
}

static void test_spu_request_payload(void)
{
	struct resource area = MEM("ram", 0, 0x1000, 0x107f);
	struct resource spu_channel = DMA("spu", 4);
	struct spu_payload payload = { 0 };
	struct dma_ops ops = { .writel = spu_write };
	struct dma_channel channel = {
		.res = &spu_channel, .ops = &ops, .data = &payload
	};
	uint8_t ram[128] = { 0 };
	struct region memory = { .area = &area, .mops = &ram_mops, .data = ram };
	unsigned int i, before = irq_count;

	memory_region_add(&memory);
	dma_channel_add(&channel);
	for (i = 0; i < 32; i++)
		memory_writel(0, 0x12345600u + i, 0x1000 + 4 * i);
	writel(DPCR, 8u << (4 * 4));
	writel(DICR, 0x7f000000u);
	writel(DICR, MASTER_ENABLE | ENABLE(4));
	writel(MADR(4), 0x1000);
	writel(BCR(4), 0x00020010);
	writel(CHCR(4), 0x01000201);
	assert(!halted && irq_count == before && payload.written == 0);
	current_clock->num_remaining_cycles = 0;
	current_clock->tick(current_clock->data);
	assert(!halted && irq_count == before && payload.written == 32);
	assert(readl(CHCR(4)) & 0x01000000);
	assert(current_clock->num_remaining_cycles == 128);
	for (i = 0; i < 32; i++)
		assert(payload.words[i] == 0x12345600u + i);
	/* The clock manager invokes the next tick after transfer cycles. */
	current_clock->tick(current_clock->data);
	assert(!halted && irq_count == before + 1);
	assert(!(readl(CHCR(4)) & 0x01000000));
	assert((readl(DICR) & (MASTER_FLAG | FLAG(4))) ==
		(MASTER_FLAG | FLAG(4)));

	dma_channel_remove(&channel);
	memory_region_remove(&memory);
}

static uint32_t gpu_word;

static void gpu_write(dma_channel_data_t *data, uint32_t word)
{
	(void)data;
	gpu_word = word;
}

static void test_gpu_linked_list(void)
{
	struct resource area = MEM("ram", 0, 0x100, 0x13f);
	struct resource gpu_channel = DMA("gpu", 2);
	struct dma_ops ops = { .writel = gpu_write };
	struct dma_channel channel = { .res = &gpu_channel, .ops = &ops };
	uint8_t ram[64] = {0};
	struct region memory = { .area = &area, .mops = &ram_mops, .data = ram };
	unsigned int before = irq_count;

	memory_region_add(&memory);
	dma_channel_add(&channel);
	writel(DPCR, 8u << (2 * 4));
	writel(DICR, 0x7f000000u);
	writel(DICR, MASTER_ENABLE | ENABLE(2));

	/* A two-node cycle yields between packets, stays busy, and can
	 * be aborted by the guest without a fabricated completion IRQ. */
	memory_writel(0, 0x104, 0x100);
	memory_writel(0, 0x100, 0x104);
	writel(MADR(2), 0x100);
	writel(CHCR(2), 0x01000401);
	assert(!halted);
	current_clock->tick(current_clock->data);
	assert(readl(MADR(2)) == 0x104 && !halted);
	current_clock->tick(current_clock->data);
	assert(readl(MADR(2)) == 0x100 && (readl(CHCR(2)) & 0x01000000));
	assert(irq_count == before);
	writel(CHCR(2), 0x00000401);
	current_clock->tick(current_clock->data);
	assert(!current_clock->enabled && irq_count == before);

	/* Packet links and initial address ignore nominal low byte bits;
	 * the end marker must follow the final packet's payload. */
	memory_writel(0, 0x01ffffff, 0x108);
	memory_writel(0, 0xe1001234, 0x10c);
	writel(MADR(2), 0x10b);
	writel(CHCR(2), 0x01000401);
	assert(!halted);
	current_clock->tick(current_clock->data);
	assert(gpu_word == 0xe1001234 && irq_count == before);
	current_clock->tick(current_clock->data);
	assert(!(readl(CHCR(2)) & 0x01000000));
	assert(!halted && irq_count == before + 1);

	dma_channel_remove(&channel);
	memory_region_remove(&memory);
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 0x7f),
		IRQ("irq", 3),
		CLK("clk", 1)
	};
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 3
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);

	assert(controller && controller->init(&instance));
	regs = regions[0];
	controller->reset(&instance);

	writel(DPCR, (8u << (3 * 4)) | (8u << (4 * 4)));
	writel(DICR, MASTER_ENABLE | ENABLE(3) | ENABLE(4));
	assert(regs->mops->readb(regs->data, DICR + 2) == 0x98);
	writeb(DICR + 2, 0x90);
	complete(3);
	assert(!(readl(DICR) & FLAG(3)) && irq_count == 0);

	writeb(DICR + 2, 0x98);
	complete(3);
	complete(4);
	assert((readl(DICR) >> 24) == 0x98 && irq_count == 1);

	/* A byte write to the enables mustn't acknowledge either flag. */
	writeb(DICR + 2, 0x90);
	assert((readl(DICR) >> 24) == 0x98 && irq_count == 1);
	writeb(DICR + 3, 0x08);
	assert((readl(DICR) >> 24) == 0x90);
	writeb(DICR + 3, 0x10);
	assert(!(readl(DICR) & MASTER_FLAG));

	regs->mops->writew(regs->data, FORCE, DICR);
	assert(readl(DICR) == (MASTER_ENABLE | ENABLE(4) | FORCE | MASTER_FLAG));
	assert(irq_count == 2);
	assert(regs->mops->readw(regs->data, DICR + 2) == 0x8090);
	assert(readl(0x78) == 0);
	/* Request sync must leave software time to arm its completion
	 * callback, unlike the SPU channel's manual transfer tested above.
	 */
	test_request_transfer_is_asynchronous(1, 0);
	test_spu_request_payload();
	test_request_transfer_is_asynchronous(4, 0);
	test_gpu_linked_list();
	memory_region_remove_all();
	controller->deinit(&instance);
	return 0;
}
