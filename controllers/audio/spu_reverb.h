#ifndef _SPU_REVERB_H
#define _SPU_REVERB_H

#include <stdbool.h>
#include <stdint.h>
#include <psx_audio.h>

#define SPU_RAM_SIZE (512 * 1024)
#define SPU_REVERB_REGS 32

typedef void (*spu_reverb_access_t)(void *data, uint32_t addr);

struct spu_reverb {
	uint16_t regs[SPU_REVERB_REGS];
	uint32_t base;
	uint32_t cursor;
	unsigned int phase;
	int16_t input[64][2];
	int16_t output[32][2];
};

void spu_reverb_set_base(struct spu_reverb *r, uint16_t base);
struct psx_audio_frame spu_reverb_tick(struct spu_reverb *r, uint8_t *ram,
	bool write, struct psx_audio_frame input, int16_t left_gain,
	int16_t right_gain, spu_reverb_access_t access, void *data);

#endif
