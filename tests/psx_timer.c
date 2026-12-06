#include <assert.h>
#include <string.h>
#include <controller.h>
#include <clock.h>
#include <cpu.h>
#include <event.h>
#include <memory.h>

#define BASE 0x20
#define VALUE BASE
#define MODE (BASE + 4)
#define TARGET (BASE + 8)

struct list_link *controllers;
static unsigned int interrupts;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

void cpu_interrupt(int irq)
{
	assert(irq == 6);
	interrupts++;
}

static void advance(unsigned int cycles)
{
	while (cycles--)
		clock_tick_all(false);
}

static void scenario(bool scalar, uint32_t *result)
{
	unsigned int enable_sync = scalar ? 3 : 0;
	unsigned int i;

	memory_writel(0, (1u << 3) | enable_sync, MODE);
	memory_writel(0, 25, TARGET);
	memory_writel(0, 0xfff0, VALUE);
	advance(100);
	result[0] = memory_readl(0, VALUE);
	result[1] = memory_readl(0, MODE) & ~7u;
	result[2] = memory_readl(0, MODE) & ~7u;
	memory_writel(0, 0, TARGET);
	advance(3);
	result[3] = memory_readl(0, VALUE);
	memory_writel(0, enable_sync, MODE);
	memory_writel(0, 5, TARGET);
	advance(65536 + 9);
	result[4] = memory_readl(0, VALUE);
	result[5] = memory_readl(0, MODE) & ~7u;
	for (i = 6; i < 30; i += 3) {
		memory_writel(0, (i & 1 ? (1u << 3) : 0) | enable_sync, MODE);
		memory_writel(0, 3003u * i & 0xffffu, TARGET);
		memory_writel(0, 5001u * i & 0xffffu, VALUE);
		advance(799u * i);
		result[i] = memory_readl(0, VALUE);
		result[i + 1] = memory_readl(0, MODE) & ~7u;
		result[i + 2] = memory_readl(0, MODE) & ~7u;
	}
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 0x2f),
		IRQ("tmr0_irq", 4),
		IRQ("tmr1_irq", 5),
		IRQ("tmr2_irq", 6),
		CLK("clk", 33868800)
	};
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 5
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);
	uint32_t scalar[30], lazy[30];

	assert(controller && controller->init(&instance));
	controller->reset(&instance);
	clock_reset();

	scenario(true, scalar);
	scenario(false, lazy);
	assert(!memcmp(scalar, lazy, sizeof(scalar)));
	assert(interrupts == 0);

	memory_writel(0, 1u << 4, MODE);
	memory_writel(0, 3, TARGET);
	advance(2);
	assert(interrupts == 0);
	advance(1);
	assert(interrupts == 1);
	assert(memory_readl(0, VALUE) == 3);

	clock_remove_all();
	memory_region_remove_all();
	event_remove_all();
	controller->deinit(&instance);
	return 0;
}
