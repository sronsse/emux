#include <assert.h>
#include <string.h>
#include "spu_reverb.h"

#define WORK_START 0xfc00
#define FIRST_BYTE (8 * WORK_START)

enum reg {
	DAPF1 = 0,
	DAPF2 = 1,
	VIIR = 2,
	VCOMB1 = 3,
	MLSAME = 10,
	MRSAME = 11,
	MLCOMB1 = 12,
	MRCOMB1 = 13,
	MLDIFF = 18,
	MRDIFF = 19,
	MLAPF1 = 26,
	MRAPF1 = 27,
	MLAPF2 = 28,
	MRAPF2 = 29,
	VLIN = 30,
	VRIN = 31
};

static uint8_t ram[SPU_RAM_SIZE];
static uint8_t saved[SPU_RAM_SIZE - FIRST_BYTE];

static void access(void *counter, uint32_t address)
{
	assert(address >= FIRST_BYTE && address < SPU_RAM_SIZE);
	assert(!(address & 1));
	(*(unsigned int *)counter)++;
}

static void configure(struct spu_reverb *r)
{
	spu_reverb_set_base(r, WORK_START);
	r->regs[DAPF1] = r->regs[DAPF2] = 1;
	r->regs[VIIR] = r->regs[VCOMB1] = 0x7fff;
	r->regs[MLSAME] = r->regs[MLCOMB1] = 10;
	r->regs[MRSAME] = r->regs[MRCOMB1] = 20;
	r->regs[MLDIFF] = 30;
	r->regs[MRDIFF] = 40;
	r->regs[MLAPF1] = 50;
	r->regs[MRAPF1] = 60;
	r->regs[MLAPF2] = 70;
	r->regs[MRAPF2] = 80;
	r->regs[VLIN] = r->regs[VRIN] = 0x7fff;
}

int main(void)
{
	struct spu_reverb reverb = {0};
	struct psx_audio_frame out;
	unsigned int accesses = 0;
	unsigned int i;
	int peak = 0;
	bool echoed = false;

	ram[FIRST_BYTE - 1] = 0xa5;
	configure(&reverb);
	for (i = 0; i < 1024; i++) {
		struct psx_audio_frame in = {i == 7 ? 16000 : 0, 0};

		out = spu_reverb_tick(&reverb, ram, true, in,
			32767, 32767, access, &accesses);
		assert(out.right == 0);
		if (i <= 8)
			assert(out.left == 0);
		if (i > 16 && out.left) {
			echoed = true;
			if (out.left > peak)
				peak = out.left;
		}
	}
	assert(echoed && peak > 4000 && accesses > 0);
	assert(ram[FIRST_BYTE - 1] == 0xa5);

	/* With writes disabled even nonzero input must not alter work RAM.
	 * The last all-pass taps are still audible when RAM already holds PCM.
	 */
	for (i = FIRST_BYTE; i < SPU_RAM_SIZE; i += 2) {
		ram[i] = 0x00;
		ram[i + 1] = 0x10;
	}
	memcpy(saved, &ram[FIRST_BYTE], sizeof(saved));
	for (i = 0; i < 9000; i++)
		out = spu_reverb_tick(&reverb, ram, false,
			(struct psx_audio_frame) {3000, -3000},
			32767, 0, access, &accesses);

	assert(out.left > 4000 && out.right == 0);
	assert(!memcmp(saved, &ram[FIRST_BYTE], sizeof(saved)));
	assert(reverb.cursor >= FIRST_BYTE && reverb.cursor < SPU_RAM_SIZE);
	spu_reverb_set_base(&reverb, 0xffe0);
	assert(reverb.cursor == 0x7ff00 && reverb.base == reverb.cursor);
	return 0;
}
