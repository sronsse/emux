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

static void test_mdec_output_is_asynchronous(void)
{
	unsigned int before = irq_count;

	writel(DPCR, 8u << (1 * 4));
	writel(DICR, MASTER_ENABLE | ENABLE(1));
	writel(MADR(1), 0x1000);
	writel(BCR(1), 0x00010020);
	writel(CHCR(1), 0x01000200);
	assert(!halted && irq_count == before);
	assert(readl(CHCR(1)) & 0x01000000);

	current_clock->tick(current_clock->data);
	assert(!halted && irq_count == before);
	assert(readl(CHCR(1)) & 0x01000000);

	current_clock->tick(current_clock->data);
	assert(!halted && irq_count == before + 1);
	assert(!(readl(CHCR(1)) & 0x01000000));
	assert((readl(DICR) & (MASTER_FLAG | FLAG(1))) ==
		(MASTER_FLAG | FLAG(1)));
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
	test_mdec_output_is_asynchronous();
	memory_region_remove_all();
	controller->deinit(&instance);
	return 0;
}
