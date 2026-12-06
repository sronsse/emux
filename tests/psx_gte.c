#include <assert.h>
#include <stdint.h>
#include <clock.h>
#include <cpu.h>
#include <log.h>
#include <memory.h>
#include <resource.h>

#define ROM 0x1fc00000u
#define DATA 0x1000u
#define COP2_WRITE(rt, dr) (0x48800000u | (rt) << 16 | (dr) << 11)
#define COP2_CTRL(rt, cr) (0x48c00000u | (rt) << 16 | (cr) << 11)
#define LWC2(dr, offset) (0xc8000000u | (dr) << 16 | (offset))
#define SWC2(dr, offset) (0xe8000000u | (dr) << 16 | (offset))

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

int main(void)
{
	static const uint32_t instructions[] = {
		0x34011000u,		/* ori $1,$0,0x1000 */
		COP2_CTRL(1, 0),	/* RT11 = 1.0 */
		0x3401ffccu,		/* ori $1,$0,0xffcc */
		COP2_WRITE(1, 0),	/* VX0 = -52, VY0 = 0 */
		0x4a086012u,		/* MVMVA: RT*V0, sf=12, no translation */
		SWC2(9, DATA),		/* Store sign-extended IR1 */
		LWC2(13, DATA + 4),
		LWC2(14, DATA + 8),
		LWC2(15, DATA + 12),	/* SXYP pushes the screen FIFO */
		SWC2(12, DATA + 16),
		SWC2(13, DATA + 20),
		SWC2(14, DATA + 24),
		SWC2(15, DATA + 28),	/* Reading SXYP mirrors SXY2 */
	};
	struct resource resources[] = {
		CLK("clk", 33868800),
		MEM("scratchpad", 0, 0x1f800000, 0x1f8003ff),
		MEM("int_control", 0, 0x1f801070, 0x1f801077),
		MEM("cache_control", 0, 0xfffe0130, 0xfffe0133),
	};
	struct cpu_instance cpu = {
		.cpu_name = "r3051",
		.resources = resources,
		.num_resources = sizeof(resources) / sizeof(resources[0]),
	};
	uint8_t program[4096] = { 0 }, data[4096] = { 0 };
	struct resource rom_area = MEM("rom", 0, ROM, ROM + 4095);
	struct resource data_area = MEM("data", 0, DATA, DATA + 4095);
	struct region rom = { .area = &rom_area, .mops = &ram_mops,
		.data = program };
	struct region ram = { .area = &data_area, .mops = &ram_mops,
		.data = data };
	unsigned int i;

	memory_region_add(&rom);
	memory_region_add(&ram);
	for (i = 0; i < sizeof(instructions) / sizeof(instructions[0]); i++)
		memory_writel(0, instructions[i], ROM + i * sizeof(uint32_t));
	memory_writel(0, 0x00020001, DATA + 4);
	memory_writel(0, 0x00040003, DATA + 8);
	memory_writel(0, 0x00060005, DATA + 12);
	assert(cpu_add(&cpu));
	cpu_reset_all();
	clock_reset();

	for (i = 0; i < sizeof(instructions) / sizeof(instructions[0]); i++)
		clock_tick_all(false);

	assert(memory_readl(0, DATA) == 0xffffffccu);
	assert(memory_readl(0, DATA + 16) == 0x00020001u);
	assert(memory_readl(0, DATA + 20) == 0x00040003u);
	assert(memory_readl(0, DATA + 24) == 0x00060005u);
	assert(memory_readl(0, DATA + 28) == 0x00060005u);
	clock_remove_all();
	memory_region_remove_all();
	cpu_remove_all();
	return 0;
}
