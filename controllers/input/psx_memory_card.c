#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <log.h>
#include "psx_memory_card.h"

#define CARD_FRAME_SIZE 128
#define CARD_FRAME_COUNT 1024

struct psx_memory_card {
	struct psx_peripheral peripheral;
	char *path;
	uint8_t image[CARD_FRAME_COUNT][CARD_FRAME_SIZE];
	uint8_t pending[CARD_FRAME_SIZE];
	uint8_t command, last_byte, previous, sum, flag, result;
	uint16_t frame;
	unsigned int step;
	bool addressed, active, write_ready;
};


/* Replace the raw image atomically. Never acknowledge success if the new
 * sector was not committed. The old image is intact on pre-rename failure. */
static bool card_store(struct psx_memory_card *card)
{
	size_t size = strlen(card->path) + sizeof(".tmp.XXXXXX");
	char *temp = malloc(size);
	FILE *file;
	int fd;
	bool ok = false;

	if (!temp)
		return false;
	snprintf(temp, size, "%s.tmp.XXXXXX", card->path);
	fd = mkstemp(temp);
	if (fd < 0)
		goto out;
	file = fdopen(fd, "wb");
	if (!file) {
		close(fd);
		goto unlink_temp;
	}
	ok = fwrite(card->image, 1, sizeof(card->image), file) == sizeof(card->image)
		&& fflush(file) == 0 && fsync(fd) == 0;
	if (fclose(file) != 0)
		ok = false;
	if (ok)
		ok = rename(temp, card->path) == 0;
unlink_temp:
	unlink(temp);
out:
	free(temp);
	return ok;
}

static void card_deselect(struct psx_peripheral *p)
{
	struct psx_memory_card *card = p->priv_data;

	card->addressed = card->active = false;
	card->step = 0;
	card->write_ready = false;
	card->command = card->frame = card->sum = card->last_byte = 0;
}

static void card_receive(struct psx_peripheral *p, uint8_t value)
{
	struct psx_memory_card *card = p->priv_data;
	unsigned int step = card->step;

	if (!card->addressed) {
		card->addressed = true;
		card->active = value == 0x81;
		return;
	}
	if (!card->active)
		return;

	card->previous = card->last_byte;
	card->last_byte = value;
	if (step == 1)
		card->command = value;
	else if (step == 4) {
		card->frame = (uint16_t)value << 8;
		card->sum = value;
	} else if (step == 5) {
		card->frame |= value;
		card->sum ^= value;
	} else if (card->command == 0x57) {
		if (step >= 6 && step < 6 + CARD_FRAME_SIZE) {
			card->pending[step - 6] = value;
			card->sum ^= value;
		} else if (step == 6 + CARD_FRAME_SIZE) {
			if (card->frame >= CARD_FRAME_COUNT)
				card->result = 0xff;
			else if (value != card->sum)
				card->result = 0x4e;
			else {
				card->write_ready = true;
				card->result = 0x47;
			}
		}
	}
}

static bool card_send(struct psx_peripheral *p, uint8_t *data)
{
	static const uint8_t id[] = {0x5c, 0x5d, 0x04, 0x00, 0x00, 0x80};
	struct psx_memory_card *card = p->priv_data;
	unsigned int step;

	if (!card->active)
		return false;

	step = card->step++;
	switch (step) {
	case 0: *data = 0xff; return true;
	case 1:
		*data = card->flag;
		card->active = card->command == 0x52 || card->command == 0x53 ||
			card->command == 0x57;
		return card->active;
	case 2: *data = 0x5a; return true;
	case 3: *data = 0x5d; return true;
	}

	if (card->command == 0x53) {
		*data = id[step - 4];
		card->active = step - 4 != sizeof(id) - 1;
	} else if (step == 4)
		*data = 0;
	else if (step == 5)
		*data = card->previous;
	else if (card->command == 0x52) {
		bool valid = card->frame < CARD_FRAME_COUNT;

		switch (step) {
		case 6: *data = 0x5c; break;
		case 7: *data = 0x5d; break;
		case 8: *data = valid ? card->frame >> 8 : 0xff; break;
		case 9:
			*data = valid ? card->frame & 0xff : 0xff;
			card->active = valid;
			break;
		case 10 + CARD_FRAME_SIZE: *data = card->sum; break;
		case 11 + CARD_FRAME_SIZE: *data = 0x47; card->active = false; break;
		default:
			*data = card->image[card->frame][step - 10];
			card->sum ^= *data;
			break;
		}
	} else if (step <= 6 + CARD_FRAME_SIZE)
		*data = card->previous;
	else if (step == 7 + CARD_FRAME_SIZE)
		*data = 0x5c;
	else if (step == 8 + CARD_FRAME_SIZE)
		*data = 0x5d;
	else {
		if (card->write_ready) {
			uint8_t old[CARD_FRAME_SIZE];

			memcpy(old, card->image[card->frame], sizeof(old));
			memcpy(card->image[card->frame], card->pending, sizeof(old));
			if (card->path && !card_store(card)) {
				memcpy(card->image[card->frame], old, sizeof(old));
				LOG_E("Failed to persist PSX memory card frame.\n");
				card->result = 0x4e;
			} else
				card->flag = 0;
			card->write_ready = false;
		}
		*data = card->result;
		card->active = false;
	}

	return card->active;
}


static void card_format(struct psx_memory_card *card)
{
	unsigned int n;

	card->image[0][0] = 'M';
	card->image[0][1] = 'C';
	card->image[0][127] = 'M' ^ 'C';
	for (n = 1; n <= 15; n++) {
		card->image[n][0] = 0xa0; /* Free block. */
		card->image[n][8] = card->image[n][9] = 0xff;
		card->image[n][127] = 0xa0;
	}
	for (n = 16; n <= 35; n++) /* No remapped bad frames. */
		memset(card->image[n], 0xff, 4);
	memcpy(card->image[63], card->image[0], CARD_FRAME_SIZE);
}

struct psx_memory_card *psx_card_open(const char *import, const char *path)
{
	const char *source = path ? path : import;
	struct psx_memory_card *card;
	FILE *file;

	if (!source)
		return NULL;
	card = calloc(1, sizeof(*card));
	if (!card)
		return NULL;
	if (path && !(card->path = strdup(path)))
		goto fail;

	file = fopen(source, "rb");
	if (file) {
		bool valid = fread(card->image, 1, sizeof(card->image), file) ==
			sizeof(card->image) && fgetc(file) == EOF && !ferror(file)
			&& card->image[0][0] == 'M' && card->image[0][1] == 'C';
		fclose(file);
		if (!valid)
			goto fail;
	} else {
		/* Refuse to truncate or replace an unreadable existing image. */
		if (!path || errno != ENOENT)
			goto fail;
		card_format(card);
		if (!card_store(card))
			goto fail;
	}

	card->flag = 8;
	card->peripheral = (struct psx_peripheral) {
		.priv_data = card,
		.port = 1,
		.receive = card_receive,
		.send = card_send,
		.deselect = card_deselect
	};
	return card;
fail:
	psx_card_close(card);
	return NULL;
}

void psx_card_close(struct psx_memory_card *card)
{
	if (!card)
		return;
	free(card->path);
	free(card);
}

struct psx_peripheral *psx_card_peripheral(struct psx_memory_card *card)
{
	return &card->peripheral;
}
