#include <assert.h>
#include <controller.h>
#include <clock.h>
#include <cpu.h>
#include <memory.h>

struct list_link *controllers;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

void cpu_interrupt(int irq)
{
	(void)irq;
	assert(0 && "unexpected controller IRQ");
}

static void tick(unsigned int n)
{
	while (n--)
		clock_tick_all(false);
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 0x0f),
		IRQ("irq", 7),
		CLK("clk", 33868800)
	};
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 3
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);

	assert(controller && controller->init(&instance));
	controller->reset(&instance);
	clock_reset();

	assert((memory_readl(0, 4) >> 11) == 0);
	tick(5);
	assert((memory_readl(0, 4) >> 11) == (1u << 21) - 5);

	/* ACK IRQ enable alone does not make an idle pad assert ACK. */
	memory_writew(0, 1u << 12, 0x0a);
	memory_writew(0, 20, 0x0e);
	assert((memory_readl(0, 4) >> 11) == 10);
	tick(23);
	assert((memory_readl(0, 4) >> 11) == 7);

	/* Two idle expirations keep the first active transfer on the
	 * original bit-clock phase. The ninth bit ends at clock 177.
	 */
	memory_writew(0, 3u << 2, 8);
	memory_writew(0, 1, 0x0a);
	memory_writeb(0, 0x42, 0);
	tick(176);
	assert(!(memory_readl(0, 4) & (1u << 2)));
	tick(1);
	assert(memory_readl(0, 4) & (1u << 2));
	assert(memory_readl(0, 4) & (1u << 1));
	assert(memory_readb(0, 0) == 0xff);

	clock_remove_all();
	memory_region_remove_all();
	controller->deinit(&instance);
	return 0;
}
