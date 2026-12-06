#include "spu_reverb.h"

enum reverb_reg {
	DAPF1, DAPF2, VIIR, VCOMB1, VCOMB2, VCOMB3, VCOMB4, VWALL,
	VAPF1, VAPF2, MLSAME, MRSAME, MLCOMB1, MRCOMB1, MLCOMB2, MRCOMB2,
	DLSAME, DRSAME, MLDIFF, MRDIFF, MLCOMB3, MRCOMB3, MLCOMB4, MRCOMB4,
	DLDIFF, DRDIFF, MLAPF1, MRAPF1, MLAPF2, MRAPF2, VLIN, VRIN
};

struct work_area {
	struct spu_reverb *r;
	uint8_t *ram;
	spu_reverb_access_t access;
	void *data;
};

/* Nonzero even taps of the documented 39-tap half-band filter.
 * The odd phase has only the centre tap, 0x4000 at index 19.
 */
static const int16_t halfband[20] = {
	-1, 2, -10, 35, -103, 266, -616, 1332, -2960, 10246,
	10246, -2960, 1332, -616, 266, -103, 35, -10, 2, -1
};

static uint32_t work_addr(const struct spu_reverb *r, int offset)
{
	int span = SPU_RAM_SIZE - r->base;
	int pos = (int)(r->cursor - r->base) + offset;

	if (pos < 0 || pos >= span) {
		pos %= span;
		if (pos < 0)
			pos += span;
	}
	return r->base + (uint32_t)pos;
}

static int16_t work_read(struct work_area *w, int offset)
{
	uint32_t addr = work_addr(w->r, offset);

	if (w->access)
		w->access(w->data, addr);
	return w->ram[addr] | ((uint16_t)w->ram[addr + 1] << 8);
}

static void work_write(struct work_area *w, int offset, int16_t value)
{
	uint32_t addr = work_addr(w->r, offset);

	if (w->access)
		w->access(w->data, addr);
	w->ram[addr] = (uint16_t)value;
	w->ram[addr + 1] = (uint16_t)value >> 8;
}

static int gain(const struct spu_reverb *r, unsigned int index)
{
	return (int16_t)r->regs[index];
}

static int tap(const struct spu_reverb *r, unsigned int index)
{
	return r->regs[index] * 8;
}

static void reflect(struct work_area *w, int src, int dst, int input)
{
	int old = work_read(w, dst - 2);
	int wall = work_read(w, src);
	int alpha = gain(w->r, VIIR);
	int target = psx_audio_clamp(input + ((wall * gain(w->r, VWALL)) >> 15));
	int wet;

	/* The most-negative IIR coefficient has special signed behaviour. */
	if (alpha == -32768)
		wet = -target - (old == -32768 ? 0 : 2 * old);
	else
		wet = (((int64_t)target * alpha + (int64_t)old *
			(32768 - alpha)) >> 15);

	work_write(w, dst, psx_audio_clamp(wet));
}

static int16_t reverb_side(struct work_area *w, unsigned int side,
	int16_t sample, bool write)
{
	static const unsigned int comb[] = {MLCOMB1, MLCOMB2, MLCOMB3, MLCOMB4};
	struct spu_reverb *r = w->r;
	int input = (sample * gain(r, VLIN + side)) >> 15;
	int src1 = tap(r, MLAPF1 + side);
	int src2 = tap(r, MLAPF2 + side);
	int coeff1 = gain(r, VAPF1);
	int coeff2 = gain(r, VAPF2);
	int delay1, delay2, stage1, stage2;
	int sum = 0;
	unsigned int i;

	if (write) {
		reflect(w, tap(r, DLSAME + side), tap(r, MLSAME + side), input);
		reflect(w, tap(r, DLDIFF + (side ^ 1)), tap(r, MLDIFF + side), input);
	}

	for (i = 0; i < 4; i++)
		sum += (work_read(w, tap(r, comb[i] + side)) *
			gain(r, VCOMB1 + i)) >> 14;

	delay1 = work_read(w, src1 - tap(r, DAPF1));
	delay2 = work_read(w, src2 - tap(r, DAPF2));
	stage1 = psx_audio_clamp((sum - ((delay1 * coeff1) >> 14)) >> 1);
	stage2 = psx_audio_clamp(delay1 +
		((((stage1 * coeff1) >> 14) - ((delay2 * coeff2) >> 14)) >> 1));

	if (write) {
		work_write(w, src1, stage1);
		work_write(w, src2, stage2);
	}
	return psx_audio_clamp(delay2 + ((stage2 * coeff2) >> 15));
}

void spu_reverb_set_base(struct spu_reverb *r, uint16_t base)
{
	r->base = r->cursor = (uint32_t)base * 8;
}

struct psx_audio_frame spu_reverb_tick(struct spu_reverb *r, uint8_t *ram,
	bool write, struct psx_audio_frame input, int16_t left_gain,
	int16_t right_gain, spu_reverb_access_t access, void *data)
{
	struct work_area work = {r, ram, access, data};
	int wet[2];
	unsigned int phase = r->phase;
	unsigned int half = phase >> 1;
	unsigned int ch, i;

	r->input[phase][0] = input.left;
	r->input[phase][1] = input.right;

	if (phase & 1) {
		for (ch = 0; ch < 2; ch++) {
			int sum = 0;

			if (write) {
				sum = 0x4000 * r->input[(phase - 19) & 63][ch];
				for (i = 0; i < 20; i++)
					sum += r->input[(phase - 2 * i) & 63][ch] *
						halfband[i];
			}
			r->output[half][ch] = reverb_side(&work, ch,
				psx_audio_clamp(sum >> 15), write);
		}
		r->cursor += 2;
		if (r->cursor == SPU_RAM_SIZE)
			r->cursor = r->base;
	}

	for (ch = 0; ch < 2; ch++) {
		int sum = 0;

		if (!(ch ? right_gain : left_gain)) {
			wet[ch] = 0;
			continue;
		}
		if (phase & 1) {
			for (i = 0; i < 20; i++)
				sum += r->output[(half - i) & 31][ch] * halfband[i];
			wet[ch] = psx_audio_clamp(sum >> 14);
		} else
			wet[ch] = r->output[(half - 10) & 31][ch];
	}
	r->phase = (phase + 1) & 63;
	return (struct psx_audio_frame) {
		psx_audio_clamp((wet[0] * left_gain) >> 15),
		psx_audio_clamp((wet[1] * right_gain) >> 15)
	};
}
