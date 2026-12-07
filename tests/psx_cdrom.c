#include <assert.h>
#include <stddef.h>
#include <string.h>
#include <cdrom.h>
#include <clock.h>
#include <controller.h>
#include <env.h>
#include <memory.h>
#include <psx_audio.h>

#define REG_INDEX	0
#define REG_COMMAND	1
#define REG_RESPONSE	1
#define REG_IRQ_ENABLE	2
#define REG_DATA	2
#define REG_IRQ_FLAGS	3
#define REG_REQUEST	3
#define SEEKING		0x40

static struct region *regs;
#ifndef TEST_CDROM_SCHEDULER
static struct clock *cmd_clock;
static struct clock *data_clock;
#else
static unsigned int xa_sector_stride;
static unsigned int xa_samples;
static unsigned int xa_sector_count;
static unsigned int xa_previous_sample;
#endif
static unsigned int irqs;
static int audio_fixture;
static bool bad_subq;
static bool locl_fixture;
static int last_track = 1;
static struct psx_cd_audio audio;

struct list_link *controllers;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

#ifndef TEST_CDROM_SCHEDULER
struct clock *current_clock;

void clock_add(struct clock *clock)
{
	if (!cmd_clock)
		cmd_clock = clock;
	else
		data_clock = clock;
	clock->div = 1;
}
#endif

void memory_region_add(struct region *region) { regs = region; }
void dma_channel_add(struct dma_channel *channel) { (void)channel; }
void cpu_interrupt(int irq) { assert(irq == 2); irqs++; }
char *env_get_data_path(void) { return NULL; }
bool cdrom_init(char *source) { (void)source; return true; }
void cdrom_deinit(void) { }
bool cdrom_get_track_pregap(int track, int *sector)
{
	if (track != 2)
		return false;
	*sector = 1350;
	return true;
}
int cdrom_get_first_track_num(void) { return 1; }
int cdrom_get_last_track_num(void) { return last_track; }
int cdrom_get_track_from_sector(int sector) { (void)sector; return 1; }
bool cdrom_subq_bad_crc(int sector) { return bad_subq && sector == 1; }
int cdrom_get_sector_from_msf(struct msf *msf)
{
	return (msf->m * 60 + msf->s) * 75 + msf->f - 150;
}
struct msf cdrom_get_msf_from_sector(int sector)
{
	int absolute = sector + 150;

	return (struct msf){ .m = absolute / (75 * 60),
		.s = (absolute / 75) % 60, .f = absolute % 75 };
}

struct msf cdrom_get_msf_from_track(int track)
{
	switch (track) {
	case 1: return (struct msf){ .s = 2 };
	case 2: return (struct msf){ .s = 22 };
	case 12: return (struct msf){ .m = 23, .s = 47, .f = 74 };
	case CDROM_LEAD_OUT_TRACK: return (struct msf){ .m = 63, .s = 19, .f = 6 };
	default: assert(0); return (struct msf){0};
	}
}

bool cdrom_read_sector(void *dst, int sector, enum cdrom_read_mode mode)
{
	if (locl_fixture && mode == CDROM_READ_MODE_AUDIO) {
		static const uint8_t sync[] = {0, 255, 255, 255, 255, 255,
			255, 255, 255, 255, 255, 0};
		const uint8_t header[] = {0, 2, sector, 2, 7, 3, 0x48, 0x11};

		memset(dst, 0, CDROM_CD_DA_SECTOR_SIZE);
		memcpy(dst, sync, sizeof(sync));
		memcpy((uint8_t *)dst + 12, header, sizeof(header));
		return true;
	}

	if (audio_fixture) {
		uint8_t *p = dst;
		unsigned int g;

		assert(mode == CDROM_READ_MODE_AUDIO);
		memset(p, 0, CDROM_CD_DA_SECTOR_SIZE);
		if (audio_fixture == 2) {
			/* CD-DA sample pair, with a nonsync header. */
			p[0] = 0x34;
			p[1] = 0x12;
			p[2] = 0x00;
			p[3] = 0xe0;
			return true;
		}
		p[15] = 2;
#ifdef TEST_CDROM_SCHEDULER
		/* 18.9 kHz mono XA: every 16 sectors at 1x, 32 at 2x. */
		if (audio_fixture == 3) {
			if (sector % xa_sector_stride)
				return true;
			if (xa_sector_count)
				assert(xa_samples - xa_previous_sample == 9408);
			assert(!audio.count);
			xa_previous_sample = xa_samples;
			xa_sector_count++;
		}
#endif
		p[16] = 1;
		p[17] = 1;
		p[18] = 0x64;
		p[19] = audio_fixture == 3 ? 4 : 1;
		memcpy(p + 20, p + 16, 4);
		for (g = 0; g < 18; g++)
			memset(p + 24 + g * 128 + 16, 0x27, 112);
		return true;
	}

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

#ifndef TEST_CDROM_SCHEDULER
static void tick(void)
{
	assert(cmd_clock->enabled);
	current_clock = cmd_clock;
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

static void get_td_parameter(uint8_t track)
{
	writeb(REG_INDEX, 0);
	writeb(2, track);
	command(0x14);
}

static void test_setloc_after_pause_ack(void)
{
	/* An acknowledged Pause still has an INT2 scheduled. A new
	 * Setloc must report its own INT3 and consume its address packet.
	 */
	command(0x06);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	(void)readb(REG_RESPONSE);
	ack();
	command(0x09);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(readb(REG_RESPONSE) & 0x20);
	ack();
	writeb(REG_INDEX, 0);
	writeb(2, 0);
	writeb(2, 2);
	writeb(2, 1);
	/* Command startup should not publish the old Pause completion. */
	writeb(REG_COMMAND, 0x02);
	tick();
	writeb(REG_INDEX, 1);
	assert((readb(REG_IRQ_FLAGS) & 7) == 0);
	tick();
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	(void)readb(REG_RESPONSE);
	ack();
	assert(readb(REG_INDEX) & 8);
}

static void test_get_td(void)
{
	unsigned int before = irqs;

	last_track = 12;
	get_td_parameter(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(!(readb(REG_RESPONSE) & 1));
	assert(readb(REG_RESPONSE) == 0x00);
	assert(readb(REG_RESPONSE) == 0x02);
	assert(!(readb(REG_INDEX) & 0x20));
	ack();

	get_td_parameter(0x12);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(!(readb(REG_RESPONSE) & 1));
	assert(readb(REG_RESPONSE) == 0x23);
	assert(readb(REG_RESPONSE) == 0x47);
	assert(!(readb(REG_INDEX) & 0x20));
	ack();

	get_td_parameter(0x00);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(!(readb(REG_RESPONSE) & 1));
	assert(readb(REG_RESPONSE) == 0x63);
	assert(readb(REG_RESPONSE) == 0x19);
	ack();

	get_td_parameter(0x13);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(readb(REG_RESPONSE) & 1);
	assert(readb(REG_RESPONSE) == 0x10);
	ack();

	get_td_parameter(0x0a);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(readb(REG_RESPONSE) & 1);
	assert(readb(REG_RESPONSE) == 0x10);
	ack();

	command(0x14);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(readb(REG_RESPONSE) & 1);
	assert(readb(REG_RESPONSE) == 0x20);
	ack();

	assert(irqs == before + 6);
	last_track = 1;
}

static void test_parameter_packet_consumed(void)
{
	/* An unconsumed argument must not be picked up by GetTD. */
	writeb(REG_INDEX, 0);
	writeb(2, 0x7f);
	command(0x01);
	while (readb(REG_INDEX) & 0x20)
		(void)readb(REG_RESPONSE);
	assert(readb(REG_INDEX) & 0x08);
	ack();
	get_td_parameter(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	(void)readb(REG_RESPONSE);
	assert(readb(REG_RESPONSE) == 0x00);
	assert(readb(REG_RESPONSE) == 0x02);
	ack();
}

static void test_response_after_ack(void)
{
	/* Legacy libcd acknowledges before draining the result FIFO. */
	command(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	ack();
	assert(!(readb(REG_IRQ_FLAGS) & 7));
	assert(readb(REG_INDEX) & 0x20);
	assert(readb(REG_RESPONSE) & 2);
	assert(!(readb(REG_INDEX) & 0x20));

	/* A new result must replace a partially unread old packet. */
	get_td_parameter(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	(void)readb(REG_RESPONSE);
	ack();
	command(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	ack();
	assert(readb(REG_RESPONSE) & 2);
	assert(!(readb(REG_INDEX) & 0x20));
}

static void test_stop(void)
{
	command(0x06);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert((readb(REG_RESPONSE) & 0x22) == 0x22);
	ack();

	command(0x08);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert((readb(REG_RESPONSE) & 0xe2) == 0x02);
	ack();
	for (unsigned int i = 0; i < 16 && !
		(readb(REG_IRQ_FLAGS) & 7); i++)
		tick();
	assert((readb(REG_IRQ_FLAGS) & 7) == 2);
	assert(!(readb(REG_RESPONSE) & 0xe2));
	ack();

	command(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(!(readb(REG_RESPONSE) & 0x02));
	ack();

	command(0x06);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert((readb(REG_RESPONSE) & 0x22) == 0x22);
	ack();
	command(0x09);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	(void)readb(REG_RESPONSE);
	ack();
	tick();
	assert((readb(REG_IRQ_FLAGS) & 7) == 2);
	assert(readb(REG_RESPONSE) & 0x02);
	ack();
}

static void test_motor_on_irq_mask(void)
{
	unsigned int before = irqs;

	/* 0x10 would enable an incorrect one-hot INT5, but it does not
	 * match hardware's encoded INT5 (0x05). The drive is already spinning.
	 */
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x10);
	command(0x07);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(irqs == before);
	assert((readb(REG_RESPONSE) & 3) == 3);
	assert(readb(REG_RESPONSE) == 0x20);

	/* Updating the mask can expose a response that is already pending. */
	writeb(REG_IRQ_ENABLE, 0x01);
	assert(irqs == before + 1);
	ack();

	/* Duke masks 0x07; this must still signal an INT5 error. */
	writeb(REG_IRQ_ENABLE, 0x07);
	command(0x07);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(irqs == before + 2);
	assert((readb(REG_RESPONSE) & 3) == 3);
	assert(readb(REG_RESPONSE) == 0x20);
	ack();
	writeb(REG_IRQ_ENABLE, 0x1f);

	/* The command error bit must not carry over to a successful command. */
	command(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert((readb(REG_RESPONSE) & 3) == 2);
	ack();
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

static void test_get_locl(void)
{
	unsigned int sector, i;

	command(0x10);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(readb(REG_RESPONSE) & 1);
	assert(readb(REG_RESPONSE) == 0x80);
	ack();

	locl_fixture = true;
	command(0x1b);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(readb(REG_RESPONSE) & 0x20);
	ack();

	/* GetlocL is valid as soon as ReadS reports READ, before any INT1. */
	command(0x10);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	assert(readb(REG_RESPONSE) == 0);
	assert(readb(REG_RESPONSE) == 2);
	assert(readb(REG_RESPONSE) == 0);
	assert(readb(REG_RESPONSE) == 2);
	ack();

	current_clock = data_clock;
	data_clock->tick(data_clock->data);
	for (sector = 0; sector < 2; sector++) {
		const uint8_t expected[] = {0, 2, sector, 2, 7, 3, 0x48, 0x11};

		current_clock = data_clock;
		data_clock->tick(data_clock->data);
		assert((readb(REG_IRQ_FLAGS) & 7) == 1);
		ack();
		command(0x10);
		assert((readb(REG_IRQ_FLAGS) & 7) == 3);
		for (i = 0; i < sizeof(expected); i++)
			assert(readb(REG_RESPONSE) == expected[i]);
		assert(!(readb(REG_INDEX) & 0x20));
		ack();
	}
	locl_fixture = false;
}

static void assert_subq_position(unsigned int sector)
{
	const uint8_t expected[] = { 1, 1, 0, 0, sector, 0, 2, sector };
	unsigned int i;

	command(0x11);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	for (i = 0; i < sizeof(expected); i++)
		assert(readb(REG_RESPONSE) == expected[i]);
	ack();
}

static void test_seek_subq(void)
{
	writeb(REG_INDEX, 0);
	writeb(2, 0x00);
	writeb(2, 0x02);
	writeb(2, 0x07);
	command(0x02);
	assert(!(readb(REG_RESPONSE) & 1));
	ack();
	test_seek(0x16);
	assert_subq_position(7);
}

static void test_seek_pregap_subq(void)
{
	const uint8_t expected[] = { 2, 0, 0, 0, 0x11, 0, 0x21, 0x64 };
	unsigned int i;

	last_track = 2;
	writeb(REG_INDEX, 0);
	writeb(2, 0x00);
	writeb(2, 0x21);
	writeb(2, 0x64);
	command(0x02);
	assert(!(readb(REG_RESPONSE) & 1));
	ack();
	test_seek(0x16);
	command(0x11);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	for (i = 0; i < sizeof(expected); i++)
		assert(readb(REG_RESPONSE) == expected[i]);
	ack();
	last_track = 1;
}

static void test_subq_bad_crc(void)
{
	unsigned int sector;

	bad_subq = true;
	command(0x06);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	(void)readb(REG_RESPONSE);
	ack();
	current_clock = data_clock;
	data_clock->tick(data_clock->data);
	for (sector = 0; sector <= 2; sector++) {
		current_clock = data_clock;
		data_clock->tick(data_clock->data);
		assert((readb(REG_IRQ_FLAGS) & 7) == 1);
		(void)readb(REG_RESPONSE);
		ack();
		assert_subq_position(sector == 1 ? 0 : sector);
	}
	bad_subq = false;
	writeb(REG_INDEX, 0);
	writeb(2, 0);
	writeb(2, 2);
	writeb(2, 0);
	command(0x02);
	(void)readb(REG_RESPONSE);
	ack();
}

static void test_xa_and_cdda(void)
{
	struct psx_audio_frame sample;
	unsigned int before;

	/* Move back to LSN zero and read a synthetic XA sector. */
	writeb(REG_INDEX, 1);
	ack();
	writeb(REG_INDEX, 0);
	writeb(2, 0);
	writeb(2, 2);
	writeb(2, 0);
	command(0x02);
	ack();
	writeb(REG_INDEX, 0);
	writeb(2, 0x40);
	command(0x0e);
	ack();

	/* Activate a filter which does not match the fixture. */
	writeb(REG_INDEX, 0);
	writeb(2, 0x48);
	command(0x0e);
	ack();
	audio_fixture = 1;
	current_clock = data_clock;
	before = irqs;
	data_clock->tick(data_clock->data);
	assert(audio.count == 0 && irqs == before);
	assert((readb(REG_IRQ_FLAGS) & 7) == 0);

	writeb(REG_INDEX, 0);
	writeb(2, 1);
	writeb(2, 1);
	command(0x0d);
	ack();
	current_clock = data_clock;
	data_clock->tick(data_clock->data);
	assert(audio.count == 2352);
	assert((readb(REG_IRQ_FLAGS) & 7) == 0); /* XA isn't a data IRQ. */
	(void)psx_cd_audio_pop(&audio);
	sample = psx_cd_audio_pop(&audio);
	assert(sample.left == 28672 && sample.right == 8192);

	audio_fixture = 2;
	command(0x03);
	ack();
	current_clock = data_clock;
	data_clock->tick(data_clock->data);
	data_clock->tick(data_clock->data);
	assert(audio.count == 588);
	sample = psx_cd_audio_pop(&audio);
	assert(sample.left == 0x1234 && sample.right == -8192);
}

int main(void)
{
	struct resource resources[] = {
		MEM("mem", 0, 0, 3), DMA("dma", 3), IRQ("irq", 2),
		CLK("clk", 1)
	};
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 4,
		.mach_data = &audio
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);

	assert(controller && controller->init(&instance));
	controller->reset(&instance);
	current_clock = cmd_clock;
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	test_get_td();
	test_motor_on_irq_mask();
	test_response_after_ack();
	test_parameter_packet_consumed();
	test_seek(0x15);
	test_seek(0x16);

	command(0xff);
	assert((readb(REG_IRQ_FLAGS) & 7) == 5);
	assert(readb(REG_RESPONSE) & 1);
	assert(readb(REG_RESPONSE) == 0x40);
	ack();
	command(0x01);
	assert((readb(REG_IRQ_FLAGS) & 7) == 3);
	(void)readb(REG_RESPONSE);
	ack();
	test_get_locl();
	controller->reset(&instance);
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	/* Reset the logical location before the independent SubQ regression. */
	writeb(REG_INDEX, 0);
	writeb(2, 0);
	writeb(2, 2);
	writeb(2, 0);
	command(0x02);
	ack();
	test_subq_bad_crc();
	controller->reset(&instance);
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	test_sector_fifo();
	test_xa_and_cdda();
	test_seek_subq();
	test_seek_pregap_subq();
	controller->reset(&instance);
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	test_stop();
	controller->reset(&instance);
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	test_setloc_after_pause_ack();
	controller->deinit(&instance);
	return 0;
}
#else
/* Exercise the real scheduler, with a one-guest-cycle peer such as the CPU. */
static void tick_cpu(void *unused)
{
	(void)unused;
	clock_consume(1);
}

static void tick_spu(void *unused)
{
	(void)unused;
	xa_samples++;
	(void)psx_cd_audio_pop(&audio);
}

static void wait_for_first_irq(uint8_t code)
{
	unsigned int i;

	for (i = 0; i < 500000 && !(readb(REG_IRQ_FLAGS) & 7); i++)
		clock_tick_all(false);
	assert((readb(REG_IRQ_FLAGS) & 7) == code);
}

static void test_xa_cadence(struct controller *controller,
	struct controller_instance *instance, uint8_t mode, unsigned int stride)
{
	unsigned int i, irq_count;

	controller->reset(instance);
	clock_reset();
	audio_fixture = 3;
	xa_sector_stride = stride;
	xa_sector_count = 0;
	xa_samples = 0;

	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	writeb(REG_INDEX, 0);
	writeb(2, 0x00); /* Start from LBA 0 on each replay. */
	writeb(2, 0x02);
	writeb(2, 0x00);
	writeb(REG_COMMAND, 0x02);
	writeb(REG_INDEX, 1);
	wait_for_first_irq(3);
	(void)readb(REG_RESPONSE);
	writeb(REG_IRQ_FLAGS, 7);

	writeb(REG_INDEX, 0);
	writeb(2, mode);
	writeb(REG_COMMAND, 0x0e);
	writeb(REG_INDEX, 1);
	wait_for_first_irq(3);
	(void)readb(REG_RESPONSE);
	writeb(REG_IRQ_FLAGS, 7);

	writeb(REG_INDEX, 0);
	writeb(REG_COMMAND, 0x1b);
	writeb(REG_INDEX, 1);
	wait_for_first_irq(3);
	(void)readb(REG_RESPONSE);
	writeb(REG_IRQ_FLAGS, 7);

	irq_count = irqs;
	for (i = 0; i < 45000000 && xa_sector_count < 3; i++) {
		clock_tick_all(false);
		if (irq_count != irqs) {
			assert((readb(REG_IRQ_FLAGS) & 7) == 1);
			(void)readb(REG_RESPONSE);
			writeb(REG_IRQ_FLAGS, 7);
			irq_count = irqs;
		}
	}
	assert(xa_sector_count == 3);
}

int main(void)
{
	const unsigned int double_speed_stop_cycles = 0x018a6076;
	struct resource resources[] = {
		MEM("mem", 0, 0, 3), DMA("dma", 3), IRQ("irq", 2),
		CLK("clk", 33868800)
	};
	struct controller_instance instance = {
		.resources = resources, .num_resources = 4, .mach_data = &audio
	};
	struct list_link *link = controllers;
	struct controller *controller = list_get_next(&link);
	struct clock peer = {
		.rate = 33868800, .enabled = true, .tick = tick_cpu
	};
	struct clock gpu = {
		.rate = 53222400, .enabled = true, .tick = tick_cpu
	};
	struct clock spu = {
		.rate = PSX_AUDIO_RATE, .enabled = true, .tick = tick_spu
	};
	unsigned int i;

	clock_add(&peer);
	assert(controller && controller->init(&instance));
	controller->reset(&instance);
	clock_reset();
	writeb(REG_INDEX, 1);
	writeb(REG_IRQ_ENABLE, 0x1f);
	writeb(REG_INDEX, 0);
	writeb(2, 0x80); /* Set double speed. */
	writeb(REG_COMMAND, 0x0e);
	writeb(REG_INDEX, 1);
	wait_for_first_irq(3);
	(void)readb(REG_RESPONSE);
	writeb(REG_IRQ_FLAGS, 7);

	writeb(REG_INDEX, 0);
	writeb(REG_COMMAND, 0x08);
	writeb(REG_INDEX, 1);
	wait_for_first_irq(3);
	assert(readb(REG_RESPONSE) & 2);
	writeb(REG_IRQ_FLAGS, 7);

	for (i = 0; i < double_speed_stop_cycles - 1; i++)
		clock_tick_all(false);
	assert(!(readb(REG_IRQ_FLAGS) & 7));
	clock_tick_all(false);
	assert((readb(REG_IRQ_FLAGS) & 7) == 2);
	assert(!(readb(REG_RESPONSE) & 2));
	writeb(REG_IRQ_FLAGS, 7);

	clock_add(&gpu);
	clock_add_periodic(&spu);
	test_xa_cadence(controller, &instance, 0x40, 16);
	test_xa_cadence(controller, &instance, 0xc0, 32);

	clock_remove_all();
	controller->deinit(&instance);
	return 0;
}
#endif
