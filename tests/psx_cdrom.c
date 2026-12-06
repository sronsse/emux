#include <assert.h>
#include <stddef.h>
#include <string.h>
#include <cdrom.h>
#include <clock.h>
#include <controller.h>
#include <env.h>
#include <memory.h>

#define REG_INDEX	0
#define REG_COMMAND	1
#define REG_RESPONSE	1
#define REG_IRQ_ENABLE	2
#define REG_DATA	2
#define REG_IRQ_FLAGS	3
#define REG_REQUEST	3
#define SEEKING		0x40

static struct region *regs;
static struct clock *cmd_clock;
static struct clock *data_clock;
static unsigned int irqs;

struct list_link *controllers;
struct clock *current_clock;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

void clock_add(struct clock *clock)
{
	if (!cmd_clock)
		cmd_clock = clock;
	else
		data_clock = clock;
	clock->div = 1;
}

void memory_region_add(struct region *region) { regs = region; }
void dma_channel_add(struct dma_channel *channel) { (void)channel; }
void cpu_interrupt(int irq) { assert(irq == 2); irqs++; }
char *env_get_data_path(void) { return NULL; }
bool cdrom_init(char *source) { (void)source; return true; }
void cdrom_deinit(void) { }
int cdrom_get_first_track_num(void) { return 1; }
int cdrom_get_last_track_num(void) { return 1; }
int cdrom_get_track_from_sector(int sector) { (void)sector; return 1; }
int cdrom_get_sector_from_msf(struct msf *msf) { (void)msf; return 0; }
struct msf cdrom_get_msf_from_sector(int sector)
{
	(void)sector;
	return (struct msf){0};
}

struct msf cdrom_get_msf_from_track(int track)
{
	(void)track;
	return (struct msf){0};
}

bool cdrom_read_sector(void *dst, int sector, enum cdrom_read_mode mode)
{
	assert(mode == CDROM_READ_MODE_M2F1);
	memset(dst, 0x80 + sector, CDROM_M2F1_SECTOR_SIZE);
	((uint8_t *)dst)[1] = 0x40 + sector;
	return true;
}

static void writeb(unsigned int reg, uint8_t data)
{
	regs->mops->writeb(regs->data, data, reg);
}

static uint8_t readb(unsigned int reg)
{
	return regs->mops->readb(regs->data, reg);
}

static void tick(void)
{
	assert(cmd_clock->enabled);
	cmd_clock->tick(cmd_clock->data);
}

static void command(uint8_t cmd)
{
	writeb(REG_INDEX, 0);
	writeb(REG_COMMAND, cmd);
	tick(); /* Command startup. */
	tick(); /* First response. */
	writeb(REG_INDEX, 1);
}

static void ack(void)
{
	writeb(REG_IRQ_FLAGS, 7);
}

static void test_seek(uint8_t cmd)
{
	unsigned int before = irqs;

	command(cmd);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(readb(REG_RESPONSE) & SEEKING);
	tick(); /* Still waiting for the first interrupt to be acknowledged. */
	assert(!cmd_clock->enabled);
	ack();
	tick();
	assert((readb(REG_IRQ_FLAGS) & 7) == 2);
	assert(!(readb(REG_RESPONSE) & SEEKING));
	assert(irqs == before + 2);
	ack();
}

static void test_sector_fifo(void)
{
	command(0x06);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	ack();

	current_clock = data_clock;
	assert(data_clock->enabled);
	data_clock->tick(data_clock->data); /* First-sector setup. */
	data_clock->tick(data_clock->data);
	assert((readb(REG_IRQ_FLAGS) & 7) == 1);
	writeb(REG_INDEX, 0);
	writeb(REG_REQUEST, 0x80);
	assert(readb(REG_DATA) == 0x80);
	writeb(REG_REQUEST, 0x80);
	assert(readb(REG_DATA) == 0x40); /* No new sector; keep position. */

	writeb(REG_INDEX, 1);
	ack();
	data_clock->tick(data_clock->data);
	assert((readb(REG_IRQ_FLAGS) & 7) == 1);
	writeb(REG_INDEX, 0);
	writeb(REG_REQUEST, 0x80);
	assert(readb(REG_DATA) == 0x81); /* Old unread tail must be gone. */
	assert(readb(REG_DATA) == 0x41);
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 3), DMA("dma", 3), IRQ("irq", 2),
		CLK("clk", 1)
	};
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 4
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);

	assert(controller && controller->init(&instance));
	controller->reset(&instance);
	current_clock = cmd_clock;
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	test_seek(0x15);
	test_seek(0x16);

	command(0xff);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(readb(REG_RESPONSE) & 1);
	assert(readb(REG_RESPONSE) == 0x40);
	ack();
	command(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	ack();
	test_sector_fifo();
	controller->deinit(&instance);
	return 0;
}
