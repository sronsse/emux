#include <assert.h>
#include <memory.h>

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

int main(void)
{
	struct resource alias[] = {
		MEM("mirror", 0, 0x5000, 0x6fff)
	};
	struct resource areas[] = {
		MEM("ram", 0, 0x1000, 0x3fff),
		MEM("overlay", 0, 0x1ffe, 0x1fff),
		MEMX("mirrored", 0, 0x4000, 0x4fff, alias, 1),
		MEM("other bus", 1, 0x1000, 0x1fff)
	};
	uint8_t ram[0x3004] = {0};
	uint8_t overlay[4] = {0};
	uint8_t mirrored[0x1004] = {0};
	uint8_t other[0x1004] = {0};
	struct region regions[] = {
		{ &areas[0], &ram_mops, ram },
		{ &areas[1], &ram_mops, overlay },
		{ &areas[2], &ram_mops, mirrored },
		{ &areas[3], &ram_mops, other }
	};

	memory_region_add(&regions[0]);
	assert(memory_page_region(0, 0x1ffe) == &regions[0]);
	memory_writel(0, 0x12345678u, 0x2000);
	assert(memory_readl(0, 0x2000) == 0x12345678u);

	/* Adding an overlap invalidates the cached page. Reads follow
	 * priority; writes are broadcast. Other pages stay eligible.
	 */
	memory_region_add(&regions[1]);
	assert(!memory_page_region(0, 0x1ffe));
	overlay[0] = 0x11;
	ram[0xffe] = 0x22;
	assert(memory_readb(0, 0x1ffe) == 0x11);
	memory_writew(0, 0x4433, 0x1ffe);
	assert(overlay[0] == 0x33 && overlay[1] == 0x44);
	assert(ram[0xffe] == 0x33 && ram[0xfff] == 0x44);
	assert(memory_readl(0, 0x2000) == 0x12345678u);
	memory_region_remove(&regions[1]);
	assert(memory_page_region(0, 0x1ffe) == &regions[0]);

	memory_region_add(&regions[2]);
	assert(!memory_page_region(0, 0x6123));
	memory_writeb(0, 0xab, 0x6123);
	assert(memory_readb(0, 0x4123) == 0xab);
	assert(memory_readb(0, 0x5123) == 0xab);

	memory_region_add(&regions[3]);
	memory_writeb(1, 0x55, 0x1ffe);
	assert(memory_readb(1, 0x1ffe) == 0x55);
	assert(memory_readb(0, 0x1ffe) == 0x33);

	memory_region_remove_all();
	assert(!memory_page_region(0, 0x2000));
	memory_region_add(&regions[0]);
	assert(memory_readl(0, 0x2000) == 0x12345678u);
	memory_region_remove_all();
	return 0;
}
