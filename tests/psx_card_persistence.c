#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <log.h>
#include "psx_memory_card.h"

static void log_nothing(enum log_level level, const char *fmt, ...) {}
log_print_t log_cb = log_nothing;

static uint8_t exchange(struct psx_peripheral *p, uint8_t tx, bool ack)
{
	uint8_t rx = 0xff;
	p->receive(p, tx);
	assert(p->send(p, &rx) == ack);
	return rx;
}

static void select_frame(struct psx_peripheral *p, uint8_t cmd,
	uint8_t flag, uint16_t frame)
{
	p->deselect(p);
	assert(exchange(p, 0x81, true) == 0xff);
	assert(exchange(p, cmd, true) == flag);
	assert(exchange(p, 0, true) == 0x5a);
	assert(exchange(p, 0, true) == 0x5d);
	assert(exchange(p, frame >> 8, true) == 0);
	assert(exchange(p, frame & 0xff, true) == frame >> 8);
}

static void write_frame(struct psx_peripheral *p, uint16_t frame,
	uint8_t flag, uint8_t value, uint8_t corruption,
	bool finish, uint8_t status)
{
	unsigned int i;
	select_frame(p, 0x57, flag, frame);
	for (i = 0; i < 128; i++)
		exchange(p, value, true);
	exchange(p, (frame >> 8) ^ (frame & 0xff) ^ corruption, true);
	assert(exchange(p, 0, true) == 0x5c);
	assert(exchange(p, 0, true) == 0x5d);
	if (finish)
		assert(exchange(p, 0, false) == status);
	p->deselect(p);
}

static void check_file(const char *path, size_t offset, uint8_t byte)
{
	FILE *fp = fopen(path, "rb");
	assert(fp);
	assert(fseek(fp, 0, SEEK_END) == 0 && ftell(fp) == 131072);
	assert(fseek(fp, offset, SEEK_SET) == 0 && fgetc(fp) == byte);
	assert(fclose(fp) == 0);
}

int main(void)
{
	char dir[] = "/tmp/emux-card-test.XXXXXX";
	char path[128], backup[128];
	assert(mkdtemp(dir));
	snprintf(path, sizeof(path), "%s/slot1.mcr", dir);
	snprintf(backup, sizeof(backup), "%s-away", dir);
	struct psx_memory_card *card = psx_card_open(NULL, path);
	assert(card);
	check_file(path, 0, 'M');
	check_file(path, 128, 0xa0);
	struct psx_peripheral *p = psx_card_peripheral(card);
	write_frame(p, 1023, 8, 0x6d, 0, false, 0);
	check_file(path, 1023 * 128, 0);
	write_frame(p, 1023, 8, 0x6d, 1, true, 0x4e);
	check_file(path, 1023 * 128, 0);
	write_frame(p, 1024, 8, 0x6d, 0, true, 0xff);
	write_frame(p, 1023, 8, 0x6d, 0, true, 0x47);
	check_file(path, 1023 * 128, 0x6d);
	assert(rename(dir, backup) == 0);
	write_frame(p, 1023, 0, 0xcc, 0, true, 0x4e);
	assert(rename(backup, dir) == 0);
	psx_card_close(card);

	card = psx_card_open(NULL, path);
	assert(card);
	p = psx_card_peripheral(card);
	select_frame(p, 0x52, 8, 1023);
	assert(exchange(p, 0, true) == 0x5c);
	assert(exchange(p, 0, true) == 0x5d);
	assert(exchange(p, 0, true) == 3);
	assert(exchange(p, 0, true) == 255);
	for (unsigned int i = 0; i < 128; i++)
		assert(exchange(p, 0, true) == 0x6d);
	assert(exchange(p, 0, true) == (3 ^ 255));
	assert(exchange(p, 0, false) == 0x47);
	psx_card_close(card);

	FILE *fp = fopen(path, "wb");
	assert(fp && fputs("bad", fp) >= 0 && fclose(fp) == 0);
	assert(!psx_card_open(NULL, path));
	fp = fopen(path, "rb");
	assert(fp && fgetc(fp) == 'b' && fclose(fp) == 0);
	assert(unlink(path) == 0 && rmdir(dir) == 0);
	puts("Blank card, valid writes, interrupted writes, checksum/sector errors, storage failure, reopen and corrupt-image protection: PASS");
}
