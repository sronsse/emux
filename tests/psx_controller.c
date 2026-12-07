#include <assert.h>
#include <controller.h>
#include <clock.h>
#include <cpu.h>
#include <memory.h>
#include <input.h>
#include <psx_pad.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

struct list_link *controllers;

static void discard_log(enum log_level level, const char *fmt, ...)
{
	(void)level;
	(void)fmt;
}

log_print_t log_cb = discard_log;

static unsigned int pad_irqs;
static bool allow_pad_irqs;

void cpu_interrupt(int irq)
{
	assert(irq == 7 && allow_pad_irqs);
	pad_irqs++;
}

static void tick(unsigned int n)
{
	while (n--)
		clock_tick_all(false);
}

static struct input_config *sticks;

void input_register(struct input_config *config, bool restore)
{
	if (config->name && !strcmp(config->name, "psx_dualshock_sticks"))
		sticks = config;
	(void)restore;
}

void input_unregister(struct input_config *config)
{
	(void)config;
}

static struct controller *find_controller(const char *name)
{
	struct list_link *link = controllers;
	struct controller *controller;

	while ((controller = list_get_next(&link)))
		if (!strcmp(controller->name, name))
			return controller;
	return NULL;
}

static uint8_t transfer(uint8_t value)
{
	memory_writeb(0, value, 0);
	tick(220);
	assert(memory_readl(0, 4) & (1u << 2));
	return memory_readb(0, 0);
}

static void test_controller_packet(struct controller_instance *psx)
{
	struct resource resources[] = { PORT("port", 1, 1) };
	struct controller_instance instance = {
		.resources = resources,
		.num_resources = 1,
		.mach_data = psx
	};
	struct controller *pad = find_controller("psx_dualshock");

	assert(pad && pad->init(&instance));
	pad->reset(&instance);
	memory_writew(0, 3, 0x0a);
	assert(transfer(0x01) == 0xff);
	assert(transfer(0x42) == 0x41);
	assert(transfer(0x00) == 0x5a);
	assert(transfer(0x01) == 0xff);
	assert(transfer(0x00) == 0xff); /* Data 01 did not restart the packet. */
	memory_writew(0, 0, 0x0a);

	/* The ID shifts out alongside an unsupported command, then no
	 * handshake or button bytes follow. */
	memory_writew(0, 3, 0x0a);
	assert(transfer(0x01) == 0xff);
	assert(transfer(0x43) == 0x41);
	assert(transfer(0x00) == 0xff);
	assert(transfer(0x01) == 0xff);
	assert(transfer(0x00) == 0xff);
	memory_writew(0, 0, 0x0a);

	/* A memory-card address must not arm the pad, even if 01 follows. */
	memory_writew(0, 3, 0x0a);
	assert(transfer(0x81) == 0xff);
	assert(transfer(0x01) == 0xff);
	assert(transfer(0x00) == 0xff);
	memory_writew(0, 0, 0x0a);

	memory_writew(0, 3, 0x0a);
	assert(transfer(0x01) == 0xff);
	assert(transfer(0x42) == 0x41);
	memory_writew(0, 0, 0x0a); /* Abort this packet after its ID. */
	memory_writew(0, 3, 0x0a);
	assert(transfer(0x81) == 0xff); /* No leaked 5A from the old poll. */
	memory_writew(0, 0, 0x0a);
	/* Keep the IRQ request latched after the DSR/ACK pulse ends. */
	allow_pad_irqs = true;
	memory_writew(0, 0x1003, 0x0a);
	assert(transfer(0x01) == 0xff);
	assert(pad_irqs == 0);
	for (unsigned int n = 0; n < 440 && !pad_irqs; n++)
		tick(1);
	assert(pad_irqs == 1);
	assert(memory_readl(0, 4) & (1u << 7));
	tick(95);
	assert(memory_readl(0, 4) & (1u << 7));
	tick(1);
	assert((memory_readl(0, 4) & (1u << 7)) == 0);
	assert(memory_readl(0, 4) & (1u << 9));
	tick(500);
	assert(pad_irqs == 1);
	assert(memory_readl(0, 4) & (1u << 9));
	memory_writew(0, 0x1013, 0x0a);
	assert((memory_readl(0, 4) & (1u << 9)) == 0);
	assert(transfer(0x42) == 0x41);
	assert(pad_irqs == 1);
	tick(440);
	assert(pad_irqs == 2);
	allow_pad_irqs = false;
	memory_writew(0, 0x10, 0x0a);
	pad->deinit(&instance);
}

static void pad_packet(const uint8_t *request, const uint8_t *response, size_t bytes)
{
	memory_writew(0, 3, 0x0a);
	for (size_t i = 0; i < bytes; i++)
		assert(transfer(request[i]) == response[i]);
	memory_writew(0, 0, 0x0a);
}

static void test_analog_packet(struct controller_instance *psx)
{
	struct resource resources[] = { PORT("port", 1, 1) };
	struct controller_instance instance = {
		.controller_name = "psx_dualshock",
		.resources = resources,
		.num_resources = 1,
		.mach_data = psx
	};
	struct controller *pad = find_controller("psx_dualshock");
	const uint8_t enter[] = {1, 0x43, 0, 1, 0};
	const uint8_t digital[] = {0xff, 0x41, 0x5a, 0xff, 0xff};
	const uint8_t enable[] = {1, 0x44, 0, 1, 3, 0, 0, 0, 0};
	const uint8_t query[] = {1, 0x45, 0, 0, 0, 0, 0, 0, 0};
	const uint8_t config[] = {0xff, 0xf3, 0x5a, 0, 0, 0, 0, 0, 0};
	const uint8_t status[] = {0xff, 0xf3, 0x5a, 1, 2, 1, 2, 1, 0};
	const uint8_t leave[] = {1, 0x43, 0, 0, 0x5a, 0x5a, 0x5a, 0x5a, 0x5a};
	const uint8_t poll[] = {1, 0x42, 0, 0, 0, 0, 0, 0, 0, 0};
	uint8_t result[] = {0xff, 0x73, 0x5a, 0xff, 0xff, 128, 128, 128, 128, 0xff};

	assert(pad && pad->init(&instance));
	psx_pad_enable_analog(&instance);
	pad->reset(&instance);
	assert(sticks);
	pad_packet(poll, digital, sizeof(digital));
	pad_packet(enter, digital, sizeof(digital));
	pad_packet(enable, config, sizeof(config));
	pad_packet(query, status, sizeof(status));
	pad_packet(leave, config, sizeof(config));
	pad_packet(poll, result, sizeof(result));

	/* Keyboard fallback moves two independent axes (RX, RY, LX, LY). */
	sticks->callback(1, EVENT_BUTTON_DOWN, sticks->data);
	sticks->callback(6, EVENT_BUTTON_DOWN, sticks->data);
	result[5] = 255;
	result[8] = 0;
	pad_packet(poll, result, sizeof(result));
	sticks->callback(1, EVENT_BUTTON_UP, sticks->data);
	sticks->callback(6, EVENT_BUTTON_UP, sticks->data);
	result[5] = result[8] = 128;
	pad_packet(poll, result, sizeof(result));

	/* Host axes retain intermediate magnitude and buttons are active-low. */
	sticks->gamepad_callback(GAMEPAD_RX, -32768, sticks->data);
	sticks->gamepad_callback(GAMEPAD_LX, 16384, sticks->data);
	sticks->gamepad_callback(GAMEPAD_SOUTH, 1, sticks->data);
	result[4] = 0xbf;
	result[5] = 0;
	result[7] = 192;
	pad_packet(poll, result, sizeof(result));
	pad->reset(&instance);
	pad_packet(poll, digital, sizeof(digital));
	pad->deinit(&instance);
}

static void test_card_io(struct controller *controller,
	struct controller_instance *instance)
{
	static unsigned char image[128 * 1024];
	char name[] = "test-card-XXXXXX";
	int fd = mkstemp(name);
	FILE *fp;
	unsigned int n;
	uint8_t checksum;

	assert(fd >= 0);
	fp = fdopen(fd, "wb");
	assert(fp);
	image[0] = 'M';
	image[1] = 'C';
	for (n = 0; n < 128; n++)
		image[128 + n] = n;
	assert(fwrite(image, 1, sizeof(image), fp) == sizeof(image));
	assert(fclose(fp) == 0);

	assert(setenv("EMUX_PSX_CARD1", name, 1) == 0);
	assert(controller->init(instance));
	assert(unsetenv("EMUX_PSX_CARD1") == 0);
	controller->reset(instance);
	clock_reset();
	memory_writew(0, 3u << 2, 8);
	memory_writew(0, 20, 0x0e);

	/* Read frame 1, including the address echo, XOR and final byte. */
	memory_writew(0, 3, 0x0a);
	assert(transfer(0x81) == 0xff);
	assert(transfer(0x52) == 8);
	assert(transfer(0) == 0x5a);
	assert(transfer(0) == 0x5d);
	assert(transfer(0) == 0);
	assert(transfer(1) == 0);
	assert(transfer(0) == 0x5c);
	assert(transfer(0) == 0x5d);
	assert(transfer(0) == 0);
	assert(transfer(0) == 1);
	checksum = 1;
	for (n = 0; n < 128; n++) {
		uint8_t byte = transfer(0);

		assert(byte == n);
		checksum ^= byte;
	}
	assert(transfer(0) == checksum && checksum == 1);
	assert(transfer(0) == 0x47);
	memory_writew(0, 0, 0x0a);

	/* Valid write is acknowledged, but the imported file is immutable. */
	memory_writew(0, 3, 0x0a);
	(void)transfer(0x81);
	assert(transfer(0x57) == 8);
	(void)transfer(0);
	(void)transfer(0);
	(void)transfer(0);
	(void)transfer(1);
	for (n = 0; n < 128; n++)
		(void)transfer(0x9a);
	(void)transfer(1);
	assert(transfer(0) == 0x5c);
	assert(transfer(0) == 0x5d);
	assert(transfer(0) == 0x47);
	memory_writew(0, 0, 0x0a);

	memory_writew(0, 3, 0x0a);
	(void)transfer(0x81);
	assert(transfer(0x52) == 0);
	(void)transfer(0);
	(void)transfer(0);
	(void)transfer(0);
	(void)transfer(1);
	for (n = 0; n < 4; n++)
		(void)transfer(0);
	assert(transfer(0) == 0x9a);
	memory_writew(0, 0, 0x0a);

	fp = fopen(name, "rb");
	assert(fp && !fseek(fp, 128, SEEK_SET));
	assert(fgetc(fp) == 0);
	assert(fclose(fp) == 0);
	assert(unlink(name) == 0);

	clock_remove_all();
	memory_region_remove_all();
	controller->deinit(instance);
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
	struct controller *controller = find_controller("psx_controller");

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

	test_controller_packet(&instance);
	clock_remove_all();
	memory_region_remove_all();
	controller->deinit(&instance);
	assert(controller->init(&instance));
	controller->reset(&instance);
	clock_reset();
	memory_writew(0, 3u << 2, 8);
	memory_writew(0, 20, 0x0e);
	test_analog_packet(&instance);
	clock_remove_all();
	memory_region_remove_all();
	controller->deinit(&instance);
	test_card_io(controller, &instance);
	return 0;
}
