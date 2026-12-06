#include <assert.h>
#include <audio.h>
#include <clock.h>
#include <controller.h>
#include <cpu.h>
#include <memory.h>
#include <psx_audio.h>

struct list_link *controllers;
static struct psx_audio_frame output;
static unsigned int frames;
static unsigned int irqs;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

bool audio_init(struct audio_specs *specs)
{
	assert(specs->freq == 44100 && specs->format == AUDIO_FORMAT_S16);
	assert(specs->channels == 2);
	return true;
}

void audio_enqueue(void *buffer, int length)
{
	int16_t *pcm = buffer;

	assert(length == 1);
	output.left = pcm[0];
	output.right = pcm[1];
	frames++;
}

void audio_deinit(void)
{
}

void cpu_interrupt(int irq)
{
	assert(irq == 9);
	irqs++;
}

static void tick(unsigned int ticks)
{
	while (ticks--)
		clock_tick_all(false);
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 0x3ff), DMA("dma", 4), IRQ("irq", 9),
		CLK("clk", 33868800)
	};
	static struct psx_cd_audio cd;
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 4,
		.mach_data = &cd
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);
	int i;

	assert(controller && controller->init(&instance));
	controller->reset(&instance);
	clock_reset();

	memory_writel(0, 0xfedc4321, 0x1c0);
	memory_writew(0, 0xbeef, 0x1fe);
	assert(memory_readl(0, 0x1c0) == 0xfedc4321);
	assert(memory_readw(0, 0x1fe) == 0xbeef);
	memory_writel(0, 0, 0x1c0);
	memory_writew(0, 0, 0x1fe);

	/* Manual upload of one looping BRR block at SPU RAM 0x1000.
	 * Filter/shift 0 and all nibbles 7 give a positive constant.
	 */
	memory_writew(0, 0x200, 0x1a6);
	memory_writew(0, 4, 0x1ac);
	memory_writew(0, 0xc010, 0x1aa);
	memory_writew(0, 0x0700, 0x1a8);
	for (i = 0; i < 7; i++)
		memory_writew(0, 0x7777, 0x1a8);

	/* Left-only voice, full main gain, unit pitch and fast attack. */
	memory_writel(0, 0x3fff3fff, 0x180);
	memory_writel(0, 0x00003fff, 0x000);
	memory_writel(0, 0x02001000, 0x004);
	memory_writel(0, 0x1fc0000f, 0x008);
	memory_writew(0, 0x0200, 0x1a4);
	memory_writew(0, 0xc040, 0x1aa);
	memory_writew(0, 1, 0x188);
	tick(10);
	assert(frames == 10 && output.left == 14276 && output.right == 0);
	assert(irqs == 1 && (memory_readw(0, 0x1ae) & 0x40));
	assert(!(memory_readw(0, 0x19c) & 1));
	tick(20);
	assert((memory_readw(0, 0x19c) & 1) && output.left == 14276);
	assert(memory_readw(0, 0x00e) == 0x200);

	/* Release stops the voice and clearing IRQ enable clears its latch. */
	memory_writew(0, 1, 0x18c);
	memory_writew(0, 0xc000, 0x1aa);
	tick(8);
	assert(output.left == 0 && memory_readw(0, 0x00c) == 0);
	assert(!(memory_readw(0, 0x1ae) & 0x40));

	cd.ll = cd.rr = 0x80;
	memory_writel(0, 0x7fff7fff, 0x1b0);
	memory_writew(0, 0xc001, 0x1aa);
	psx_cd_audio_push(&cd, 10000, -10000);
	tick(1);
	assert(output.left >= 9990 && output.right <= -9990);
	memory_writew(0, 0xc000, 0x1aa);
	psx_cd_audio_push(&cd, 10000, -10000);
	tick(1);
	assert(output.left == 0 && output.right == 0 && cd.count == 0);

	clock_remove_all();
	dma_channel_remove_all();
	memory_region_remove_all();
	controller->deinit(&instance);
	return 0;
}
