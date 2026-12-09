#include <string.h>
#include <audio.h>
#include <bitops.h>
#include <clock.h>
#include <controller.h>
#include <cpu.h>
#include <memory.h>
#include <psx_audio.h>
#include "spu_gauss.h"
#include "spu_reverb.h"

#define VOICE_VOLUME_LEFT(n)			(0x0000 + (n * 0x10))
#define VOICE_VOLUME_RIGHT(n)			(0x0002 + (n * 0x10))
#define VOICE_ADPCM_SAMPLE_RATE(n)		(0x0004 + (n * 0x10))
#define VOICE_ADPCM_START_ADDR(n)		(0x0006 + (n * 0x10))
#define VOICE_ADSR_LO(n)			(0x0008 + (n * 0x10))
#define VOICE_ADSR_HI(n)			(0x000A + (n * 0x10))
#define VOICE_ADSR_CURRENT_VOLUME(n)		(0x000C + (n * 0x10))
#define VOICE_REPEAT_ADDR(n) (0x000E + (n * 0x10))
#define VOICE_END_LO 0x019C
#define VOICE_END_HI 0x019E
#define SPU_IRQ_ADDR 0x01A4
#define SPU_BLOCK_SAMPLES 28
#define MAIN_VOLUME_LEFT			0x0180
#define MAIN_VOLUME_RIGHT			0x0182
#define REVERB_OUTPUT_VOLUME_LEFT		0x0184
#define REVERB_OUTPUT_VOLUME_RIGHT		0x0186
#define VOICE_KEY_ON_LO				0x0188
#define VOICE_KEY_ON_HI				0x018A
#define VOICE_KEY_OFF_LO			0x018C
#define VOICE_KEY_OFF_HI			0x018E
#define VOICE_PITCH_MODE_ENABLE_LO		0x0190
#define VOICE_PITCH_MODE_ENABLE_HI		0x0192
#define VOICE_NOISE_MODE_ENABLE_LO		0x0194
#define VOICE_NOISE_MODE_ENABLE_HI		0x0196
#define VOICE_REVERB_MODE_ENABLE_LO		0x0198
#define VOICE_REVERB_MODE_ENABLE_HI		0x019A
#define SND_RAM_REVERB_WORK_AREA_START_ADDR	0x01A2
#define SND_RAM_DATA_TRANSFER_ADDR		0x01A6
#define SND_RAM_DATA_TRANSFER_FIFO		0x01A8
#define SPUCNT					0x01AA
#define SND_RAM_DATA_TRANSFER_CTRL		0x01AC
#define SPUSTAT					0x01AE
#define CD_AUDIO_INPUT_VOL_LEFT			0x01B0
#define CD_AUDIO_INPUT_VOL_RIGHT		0x01B2
#define EXT_AUDIO_INPUT_VOL_LEFT		0x01B4
#define EXT_AUDIO_INPUT_VOL_RIGHT		0x01B6

#define REVERB_REGS_START 0x01C0
#define REVERB_REGS_END 0x0200
#define FIFO_SIZE				32

#define NUM_VOICES				24
#define VOICE_VOLUME_LEFT_INDEX(a)		((a - 0x0000) / 0x10)
#define VOICE_VOLUME_RIGHT_INDEX(a)		((a - 0x0002) / 0x10)
#define VOICE_ADPCM_SAMPLE_RATE_INDEX(a)	((a - 0x0004) / 0x10)
#define VOICE_ADPCM_START_ADDR_INDEX(a)		((a - 0x0006) / 0x10)
#define VOICE_ADSR_LO_INDEX(a)			((a - 0x0008) / 0x10)
#define VOICE_ADSR_HI_INDEX(a)			((a - 0x000A) / 0x10)
#define VOICE_ADSR_CURRENT_VOLUME_INDEX(a)	((a - 0x000C) / 0x10)

#define TRANSFER_NORMAL				2
#define TRANSFER_REP2				3
#define TRANSFER_REP4				4
#define TRANSFER_REP8				5

#define TRANSFER_MODE_STOP			0
#define TRANSFER_MODE_MANUAL_WRITE		1
#define TRANSFER_MODE_DMA_WRITE			2
#define TRANSFER_MODE_DMA_READ			3

union volume {
	uint16_t raw;
	struct {
		uint16_t mode:1;
		uint16_t unused:15;
	};
	struct {
		uint16_t unused2:1;
		uint16_t volume:15;
	} fixed;
	struct {
		uint16_t unused3:1;
		uint16_t mode:1;
		uint16_t dir:1;
		uint16_t phase:1;
		uint16_t unused4:5;
		uint16_t shift:5;
		uint16_t step:2;
	} sweep;
};

union voice_adsr {
	uint32_t raw;
	struct {
		uint16_t low;
		uint16_t high;
	};
	struct {
		uint32_t sustain_level:4;
		uint32_t decay_shift:4;
		uint32_t attack_step:2;
		uint32_t attack_shift:5;
		uint32_t attack_mode:1;
		uint32_t release_shift:5;
		uint32_t release_mode:1;
		uint32_t sustain_step:2;
		uint32_t sustain_shift:5;
		uint32_t unused:1;
		uint32_t sustain_dir:1;
		uint32_t sustain_mode:1;
	};
};

union voice_pitch_mode_en {
	uint32_t raw;
	struct {
		uint16_t low;
		uint16_t high;
	};
	struct {
		uint32_t unknown:1;
		uint32_t flags:23;
		uint32_t unused:8;
	};
};

union voice_noise_mode_en {
	uint32_t raw;
	struct {
		uint16_t low;
		uint16_t high;
	};
	struct {
		uint32_t noise:24;
		uint32_t unused:8;
	};
};

union voice_reverb_mode_en {
	uint32_t raw;
	struct {
		uint16_t low;
		uint16_t high;
	};
	struct {
		uint32_t destination:24;
		uint32_t unused:8;
	};
};

union cnt {
	uint16_t raw;
	struct {
		uint16_t cd_audio_en:1;
		uint16_t ext_audio_en:1;
		uint16_t cd_audio_reverb:1;
		uint16_t ext_audio_reverb:1;
		uint16_t snd_ram_tfer_mode:2;
		uint16_t irq_en:1;
		uint16_t reverb_master_en:1;
		uint16_t noise_freq_step:2;
		uint16_t noise_freq_shift:4;
		uint16_t unmute:1;
		uint16_t enable:1;
	};
};

union snd_ram_data_transfer_ctrl {
	uint16_t raw;
	struct {
		uint16_t unknown:1;
		uint16_t transfer_type:3;
		uint16_t unknown2:12;
	};
};

union stat {
	uint16_t raw;
	struct {
		uint16_t cd_audio_en:1;
		uint16_t ext_audio_en:1;
		uint16_t cd_audio_reverb:1;
		uint16_t ext_audio_reverb:1;
		uint16_t snd_ram_tfer_mode:2;
		uint16_t irq:1;
		uint16_t data_transfer_dma_rw_req:1;
		uint16_t data_transfer_dma_r_req:1;
		uint16_t data_transfer_dma_w_req:1;
		uint16_t data_transfer_busy:1;
		uint16_t writing_to_second_half:1;
		uint16_t unknown:4;
	};
};

struct fifo {
	uint16_t data[FIFO_SIZE];
	int pos;
	int num;
};

enum spu_phase {
	SPU_OFF, SPU_ATTACK, SPU_DECAY, SPU_SUSTAIN, SPU_RELEASE
};

struct spu_voice {
	enum spu_phase phase;
	uint32_t block_addr;
	unsigned int position;
	unsigned int env_counter;
	int16_t decoded[SPU_BLOCK_SAMPLES + 3];
	int16_t hist1, hist2;
	uint8_t flags;
	bool need_block;
};

struct spu_gain {
	int level;
	unsigned int counter;
};

struct spu {
	struct spu_reverb reverb;
	struct spu_voice voices[NUM_VOICES];
	struct spu_gain voice_gain[NUM_VOICES][2];
	struct spu_gain main_gain[2];
	struct psx_cd_audio *cd_audio;
	struct clock clock;
	uint16_t voice_repeat_addr[NUM_VOICES];
	uint32_t key_on, key_off, end_flags;
	uint16_t irq_addr, noise;
	unsigned int noise_counter, capture_pos;
	int irq;
	union volume voice_vol_left[NUM_VOICES];
	union volume voice_vol_right[NUM_VOICES];
	uint16_t voice_adpcm_sample_rate[NUM_VOICES];
	uint16_t voice_adpcm_start_addr[NUM_VOICES];
	union voice_adsr voice_adsr[NUM_VOICES];
	int16_t voice_adsr_current_vol[NUM_VOICES];
	union volume main_vol_left;
	union volume main_vol_right;
	int16_t reverb_output_vol_left;
	int16_t reverb_output_vol_right;
	union voice_pitch_mode_en voice_pitch_mode_en;
	union voice_noise_mode_en voice_noise_mode_en;
	union voice_reverb_mode_en voice_reverb_mode_en;
	uint16_t snd_ram_reverb_work_area_start_addr;
	uint16_t snd_ram_data_addr;
	union cnt cnt;
	union snd_ram_data_transfer_ctrl snd_ram_data_transfer_ctrl;
	union stat stat;
	int16_t cd_audio_input_vol_left;
	int16_t cd_audio_input_vol_right;
	int16_t ext_audio_input_vol_left;
	int16_t ext_audio_input_vol_right;
	uint32_t cur_snd_ram_data_addr;
	uint8_t ram[SPU_RAM_SIZE];
	struct fifo fifo;
	struct region region;
	struct dma_channel dma_channel;
};

static bool spu_init(struct controller_instance *instance);
static void spu_reset(struct controller_instance *instance);
static void spu_deinit(struct controller_instance *instance);
static uint16_t spu_readw(struct spu *spu, address_t address);
static void spu_writew(struct spu *spu, uint16_t w, address_t address);
static uint32_t spu_dma_readl(struct spu *spu);
static void spu_dma_writel(struct spu *spu, uint32_t l);
static uint32_t spu_readl(struct spu *spu, address_t address);
static void spu_writel(struct spu *spu, uint32_t l, address_t address);
static void spu_fifo_enqueue(struct spu *spu, uint16_t data);
static bool spu_fifo_dequeue(struct spu *spu, uint16_t *data, int size);

static struct mops spu_mops = {
	.readw = (readw_t)spu_readw,
	.readl = (readl_t)spu_readl,
	.writew = (writew_t)spu_writew,
	.writel = (writel_t)spu_writel
};

static struct dma_ops spu_dma_ops = {
	.readl = (dma_readl_t)spu_dma_readl,
	.writel = (dma_writel_t)spu_dma_writel
};

static void spu_irq_check(struct spu *spu, uint32_t addr)
{
	if (spu->cnt.irq_en && !spu->stat.irq &&
		(addr >> 3) == spu->irq_addr) {
		spu->stat.irq = 1;
		cpu_interrupt(spu->irq);
	}
}

static void spu_reverb_irq(void *data, uint32_t addr)
{
	spu_irq_check(data, addr);
}

static void spu_capture(struct spu *spu, unsigned int base, int16_t value)
{
	unsigned int addr = base + 2 * spu->capture_pos;

	spu->ram[addr] = (uint16_t)value;
	spu->ram[addr + 1] = (uint16_t)value >> 8;
	spu_irq_check(spu, addr);
}

static void spu_decode_block(struct spu *spu, unsigned int index)
{
	static const int pos[] = {0, 60, 115, 98, 122};
	static const int neg[] = {0, 0, -52, -55, -60};
	struct spu_voice *v = &spu->voices[index];
	uint32_t addr = v->block_addr & (SPU_RAM_SIZE - 1);
	unsigned int filter = (spu->ram[addr] >> 4) & 7;
	unsigned int shift = spu->ram[addr] & 15;
	int i;

	if (filter > 4)
		filter = 0;
	if (shift > 12)
		shift = 9;

	v->flags = spu->ram[(addr + 1) & (SPU_RAM_SIZE - 1)];
	if (v->flags & 4)
		spu->voice_repeat_addr[index] = addr >> 3;
	spu_irq_check(spu, addr);
	spu_irq_check(spu, (addr + 8) & (SPU_RAM_SIZE - 1));

	/* Keep the previous block's last three samples for interpolation
	 * across its boundary, including when the voice loops.
	 */
	for (i = 0; i < 3; i++)
		v->decoded[i] = v->decoded[SPU_BLOCK_SAMPLES + i];

	for (i = 0; i < SPU_BLOCK_SAMPLES; i++) {
		int packed = spu->ram[(addr + 2 + i / 2) & (SPU_RAM_SIZE - 1)];
		int nibble = (packed >> ((i & 1) * 4)) & 15;
		int sample = ((nibble < 8 ? nibble : nibble - 16) * 4096) >> shift;

		sample += (v->hist1 * pos[filter] + v->hist2 * neg[filter] + 32) >> 6;
		v->hist2 = v->hist1;
		v->hist1 = psx_audio_clamp(sample);
		v->decoded[i + 3] = v->hist1;
	}
}

static void spu_key_on(struct spu *spu, unsigned int index)
{
	struct spu_voice *v = &spu->voices[index];

	memset(v, 0, sizeof(*v));
	v->block_addr = (uint32_t)spu->voice_adpcm_start_addr[index] << 3;
	v->phase = SPU_ATTACK;
	v->need_block = true;
	spu->voice_adsr_current_vol[index] = 0;
	spu->end_flags &= ~(1u << index);
}

static int spu_envelope_clock(int level, unsigned int *counter,
	unsigned int shift, unsigned int step, bool down, bool exp)
{
	int delta = down ? (int)step - 8 : 7 - (int)step;
	unsigned int increment = 0x8000u;

	if (shift <= 11)
		delta *= 1 << (11 - shift);
	else
		increment >>= shift - 11;

	if (exp && down)
		delta = (delta * level) >> 15;
	else if (exp && level > 0x6000) {
		if (shift <= 10)
			delta >>= 2;
		if (shift >= 10)
			increment >>= 2;
	}

	if (!increment && !(shift == 31 && step == 3))
		increment = 1;

	*counter += increment;
	if (*counter < 0x8000)
		return level;

	*counter = 0;
	level += delta;
	if (level < 0)
		return 0;
	return level > 0x7fff ? 0x7fff : level;
}

static void spu_clock_adsr(struct spu *spu, unsigned int index)
{
	struct spu_voice *v = &spu->voices[index];
	union voice_adsr *a = &spu->voice_adsr[index];
	int level = spu->voice_adsr_current_vol[index];
	enum spu_phase next = v->phase;

	switch (v->phase) {
	case SPU_ATTACK:
		level = spu_envelope_clock(level, &v->env_counter,
			a->attack_shift, a->attack_step, false, a->attack_mode);
		if (level == 0x7fff)
			next = SPU_DECAY;
		break;
	case SPU_DECAY:
		level = spu_envelope_clock(level, &v->env_counter,
			a->decay_shift, 0, true, true);
		if (level <= (int)(a->sustain_level + 1) * 0x800)
			next = SPU_SUSTAIN;
		break;
	case SPU_SUSTAIN:
		level = spu_envelope_clock(level, &v->env_counter,
			a->sustain_shift, a->sustain_step,
			a->sustain_dir, a->sustain_mode);
		break;
	case SPU_RELEASE:
		if (a->release_shift != 31)
			level = spu_envelope_clock(level, &v->env_counter,
				a->release_shift, 0, true, a->release_mode);
		if (!level)
			next = SPU_OFF;
		break;
	case SPU_OFF:
		break;
	}
	if (next != v->phase) {
		v->phase = next;
		v->env_counter = 0;
	}
	spu->voice_adsr_current_vol[index] = level;
}

static int spu_volume(union volume reg, struct spu_gain *gain)
{
	unsigned int w = reg.raw;

	if (!(w & 0x8000)) {
		int value = w & 0x7fff;
		gain->level = (value & 0x4000 ? value - 0x8000 : value) * 2;
		gain->counter = 0;
	} else {
		bool negative = (w & 0x1000) != 0;
		int level = gain->level;

		if (level < 0)
			level = level == -32768 ? 32767 : -level;
		gain->level = spu_envelope_clock(level, &gain->counter,
			(w >> 2) & 31, w & 3, (w & 0x2000) != 0,
			(w & 0x4000) != 0);
		if (negative)
			gain->level = -gain->level;
	}
	return gain->level;
}

static int spu_voice_sample(struct spu *spu, unsigned int index, int previous)
{
	struct spu_voice *v = &spu->voices[index];
	unsigned int sample, frac, pitch;
	const int16_t *p;
	int out;

	if (v->phase == SPU_OFF)
		return 0;
	if (v->need_block) {
		spu_decode_block(spu, index);
		v->need_block = false;
	}

	sample = v->position >> 12;
	frac = (v->position >> 4) & 255;
	p = &v->decoded[sample];
	out = ((spu_gauss[255 - frac] * p[0]) >> 15) +
		((spu_gauss[511 - frac] * p[1]) >> 15) +
		((spu_gauss[256 + frac] * p[2]) >> 15) +
		((spu_gauss[frac] * p[3]) >> 15);
	out = psx_audio_clamp(out);
	if (spu->voice_noise_mode_en.raw & (1u << index))
		out = (int16_t)spu->noise;

	out = (out * spu->voice_adsr_current_vol[index]) >> 15;
	spu_clock_adsr(spu, index);
	pitch = spu->voice_adpcm_sample_rate[index] & 0x3fff;
	if (index && (spu->voice_pitch_mode_en.raw & (1u << index))) {
		pitch = (pitch * (unsigned int)(previous + 0x8000)) >> 15;
		if (pitch > 0x3fff)
			pitch = 0x3fff;
	}
	v->position += pitch;

	if (v->position >= (SPU_BLOCK_SAMPLES << 12)) {
		v->position -= SPU_BLOCK_SAMPLES << 12;
		v->block_addr = (v->block_addr + 16) & (SPU_RAM_SIZE - 1);
		v->need_block = true;
		if (v->flags & 1) {
			spu->end_flags |= 1u << index;
			v->block_addr = (uint32_t)spu->voice_repeat_addr[index] << 3;
			if (!(v->flags & 2) &&
				!(spu->voice_noise_mode_en.raw & (1u << index))) {
				v->phase = SPU_OFF;
				spu->voice_adsr_current_vol[index] = 0;
			}
		}
	}
	return out;
}


#ifdef EMUX_PSX_FAST_TICKS
static void spu_tick(struct spu *);
void emux_spu_tick(void *data) { spu_tick(data); }
#endif
static void spu_tick(struct spu *spu)
{
	struct psx_audio_frame cd = psx_cd_audio_pop(spu->cd_audio);
	struct psx_audio_frame wet;
	int16_t pcm[2];
	int left = 0, right = 0;
	int send_l = 0, send_r = 0;
	int voice1 = 0, voice3 = 0;
	int sample = 0;
	unsigned int i, keys;
	unsigned int noise_limit = 0x20000u >> spu->cnt.noise_freq_shift;

	/* The noise generator is shared by all noise-enabled voices. */
	spu->noise_counter += 4 + spu->cnt.noise_freq_step;
	if (spu->noise_counter >= noise_limit) {
		unsigned int n = spu->noise;
		spu->noise_counter %= noise_limit;
		spu->noise = (n << 1) | (1 ^ ((n >> 15 ^ n >> 12 ^
			n >> 11 ^ n >> 10) & 1));
	}

	if (spu->cnt.enable) {
		keys = spu->key_off;
		while (keys) {
			i = __builtin_ctz(keys);
			keys &= keys - 1;
			if (spu->voices[i].phase != SPU_OFF) {
				spu->voices[i].phase = SPU_RELEASE;
				spu->voices[i].env_counter = 0;
			}
		}
		keys = spu->key_on;
		while (keys) {
			i = __builtin_ctz(keys);
			keys &= keys - 1;
			spu_key_on(spu, i);
		}

		for (i = 0; i < NUM_VOICES; i++) {
			int vl = spu_volume(spu->voice_vol_left[i], &spu->voice_gain[i][0]);
			int vr = spu_volume(spu->voice_vol_right[i], &spu->voice_gain[i][1]);

			int voice_l, voice_r;

			sample = spu_voice_sample(spu, i, sample);
			voice_l = (sample * vl) >> 15;
			voice_r = (sample * vr) >> 15;
			left += voice_l;
			right += voice_r;
			if (spu->voice_reverb_mode_en.raw & (1u << i)) {
				send_l += voice_l;
				send_r += voice_r;
			}
			if (i == 1)
				voice1 = sample;
			if (i == 3)
				voice3 = sample;
		}
	}
	spu->key_on = 0;
	spu->key_off = 0;

	if (!spu->cnt.unmute)
		left = right = send_l = send_r = 0;
	if (spu->cnt.cd_audio_en) {
		int cd_l = (cd.left * spu->cd_audio_input_vol_left) >> 15;
		int cd_r = (cd.right * spu->cd_audio_input_vol_right) >> 15;

		left += cd_l;
		right += cd_r;
		if (spu->cnt.cd_audio_reverb) {
			send_l += cd_l;
			send_r += cd_r;
		}
	}

	wet = spu_reverb_tick(&spu->reverb, spu->ram,
		spu->cnt.reverb_master_en,
		(struct psx_audio_frame) {psx_audio_clamp(send_l), psx_audio_clamp(send_r)},
		spu->reverb_output_vol_left, spu->reverb_output_vol_right,
		spu->cnt.irq_en && !spu->stat.irq ? spu_reverb_irq : NULL, spu);
	left += wet.left;
	right += wet.right;

	pcm[0] = psx_audio_clamp((psx_audio_clamp(left) *
		spu_volume(spu->main_vol_left, &spu->main_gain[0])) >> 15);
	pcm[1] = psx_audio_clamp((psx_audio_clamp(right) *
		spu_volume(spu->main_vol_right, &spu->main_gain[1])) >> 15);
	audio_enqueue(pcm, 1);

	spu_capture(spu, 0x000, cd.left);
	spu_capture(spu, 0x400, cd.right);
	spu_capture(spu, 0x800, voice1);
	spu_capture(spu, 0xc00, voice3);
	spu->capture_pos = (spu->capture_pos + 1) & 0x1ff;
	spu->stat.writing_to_second_half = (spu->capture_pos & 0x100) != 0;
	clock_consume(768);
}

uint16_t spu_readw(struct spu *spu, address_t address)
{
	uint16_t w;
	int voice;

	if (address < MAIN_VOLUME_LEFT && (address & 15) == 14)
		return spu->voice_repeat_addr[address / 16];
	if (address >= REVERB_REGS_START && address < REVERB_REGS_END)
		return spu->reverb.regs[(address - REVERB_REGS_START) / 2];

	/* Handle register read */
	switch (address) {
	case VOICE_END_LO: return spu->end_flags;
	case VOICE_END_HI: return spu->end_flags >> 16;
	case SPU_IRQ_ADDR: return spu->irq_addr;
	case VOICE_VOLUME_LEFT(0):
	case VOICE_VOLUME_LEFT(1):
	case VOICE_VOLUME_LEFT(2):
	case VOICE_VOLUME_LEFT(3):
	case VOICE_VOLUME_LEFT(4):
	case VOICE_VOLUME_LEFT(5):
	case VOICE_VOLUME_LEFT(6):
	case VOICE_VOLUME_LEFT(7):
	case VOICE_VOLUME_LEFT(8):
	case VOICE_VOLUME_LEFT(9):
	case VOICE_VOLUME_LEFT(10):
	case VOICE_VOLUME_LEFT(11):
	case VOICE_VOLUME_LEFT(12):
	case VOICE_VOLUME_LEFT(13):
	case VOICE_VOLUME_LEFT(14):
	case VOICE_VOLUME_LEFT(15):
	case VOICE_VOLUME_LEFT(16):
	case VOICE_VOLUME_LEFT(17):
	case VOICE_VOLUME_LEFT(18):
	case VOICE_VOLUME_LEFT(19):
	case VOICE_VOLUME_LEFT(20):
	case VOICE_VOLUME_LEFT(21):
	case VOICE_VOLUME_LEFT(22):
	case VOICE_VOLUME_LEFT(23):
		/* Get voice from address and read its volume left register */
		voice = VOICE_VOLUME_LEFT_INDEX(address);
		w = spu->voice_vol_left[voice].raw;
		break;
	case VOICE_VOLUME_RIGHT(0):
	case VOICE_VOLUME_RIGHT(1):
	case VOICE_VOLUME_RIGHT(2):
	case VOICE_VOLUME_RIGHT(3):
	case VOICE_VOLUME_RIGHT(4):
	case VOICE_VOLUME_RIGHT(5):
	case VOICE_VOLUME_RIGHT(6):
	case VOICE_VOLUME_RIGHT(7):
	case VOICE_VOLUME_RIGHT(8):
	case VOICE_VOLUME_RIGHT(9):
	case VOICE_VOLUME_RIGHT(10):
	case VOICE_VOLUME_RIGHT(11):
	case VOICE_VOLUME_RIGHT(12):
	case VOICE_VOLUME_RIGHT(13):
	case VOICE_VOLUME_RIGHT(14):
	case VOICE_VOLUME_RIGHT(15):
	case VOICE_VOLUME_RIGHT(16):
	case VOICE_VOLUME_RIGHT(17):
	case VOICE_VOLUME_RIGHT(18):
	case VOICE_VOLUME_RIGHT(19):
	case VOICE_VOLUME_RIGHT(20):
	case VOICE_VOLUME_RIGHT(21):
	case VOICE_VOLUME_RIGHT(22):
	case VOICE_VOLUME_RIGHT(23):
		/* Get voice from address and read its volume right register */
		voice = VOICE_VOLUME_RIGHT_INDEX(address);
		w = spu->voice_vol_right[voice].raw;
		break;
	case VOICE_ADPCM_SAMPLE_RATE(0):
	case VOICE_ADPCM_SAMPLE_RATE(1):
	case VOICE_ADPCM_SAMPLE_RATE(2):
	case VOICE_ADPCM_SAMPLE_RATE(3):
	case VOICE_ADPCM_SAMPLE_RATE(4):
	case VOICE_ADPCM_SAMPLE_RATE(5):
	case VOICE_ADPCM_SAMPLE_RATE(6):
	case VOICE_ADPCM_SAMPLE_RATE(7):
	case VOICE_ADPCM_SAMPLE_RATE(8):
	case VOICE_ADPCM_SAMPLE_RATE(9):
	case VOICE_ADPCM_SAMPLE_RATE(10):
	case VOICE_ADPCM_SAMPLE_RATE(11):
	case VOICE_ADPCM_SAMPLE_RATE(12):
	case VOICE_ADPCM_SAMPLE_RATE(13):
	case VOICE_ADPCM_SAMPLE_RATE(14):
	case VOICE_ADPCM_SAMPLE_RATE(15):
	case VOICE_ADPCM_SAMPLE_RATE(16):
	case VOICE_ADPCM_SAMPLE_RATE(17):
	case VOICE_ADPCM_SAMPLE_RATE(18):
	case VOICE_ADPCM_SAMPLE_RATE(19):
	case VOICE_ADPCM_SAMPLE_RATE(20):
	case VOICE_ADPCM_SAMPLE_RATE(21):
	case VOICE_ADPCM_SAMPLE_RATE(22):
	case VOICE_ADPCM_SAMPLE_RATE(23):
		/* Get voice from address and read its ADPCM sample rate */
		voice = VOICE_ADPCM_SAMPLE_RATE_INDEX(address);
		w = spu->voice_adpcm_sample_rate[voice];
		break;
	case VOICE_ADPCM_START_ADDR(0):
	case VOICE_ADPCM_START_ADDR(1):
	case VOICE_ADPCM_START_ADDR(2):
	case VOICE_ADPCM_START_ADDR(3):
	case VOICE_ADPCM_START_ADDR(4):
	case VOICE_ADPCM_START_ADDR(5):
	case VOICE_ADPCM_START_ADDR(6):
	case VOICE_ADPCM_START_ADDR(7):
	case VOICE_ADPCM_START_ADDR(8):
	case VOICE_ADPCM_START_ADDR(9):
	case VOICE_ADPCM_START_ADDR(10):
	case VOICE_ADPCM_START_ADDR(11):
	case VOICE_ADPCM_START_ADDR(12):
	case VOICE_ADPCM_START_ADDR(13):
	case VOICE_ADPCM_START_ADDR(14):
	case VOICE_ADPCM_START_ADDR(15):
	case VOICE_ADPCM_START_ADDR(16):
	case VOICE_ADPCM_START_ADDR(17):
	case VOICE_ADPCM_START_ADDR(18):
	case VOICE_ADPCM_START_ADDR(19):
	case VOICE_ADPCM_START_ADDR(20):
	case VOICE_ADPCM_START_ADDR(21):
	case VOICE_ADPCM_START_ADDR(22):
	case VOICE_ADPCM_START_ADDR(23):
		/* Get voice from address and read its ADPCM start address */
		voice = VOICE_ADPCM_START_ADDR_INDEX(address);
		w = spu->voice_adpcm_start_addr[voice];
		break;
	case VOICE_ADSR_LO(0):
	case VOICE_ADSR_LO(1):
	case VOICE_ADSR_LO(2):
	case VOICE_ADSR_LO(3):
	case VOICE_ADSR_LO(4):
	case VOICE_ADSR_LO(5):
	case VOICE_ADSR_LO(6):
	case VOICE_ADSR_LO(7):
	case VOICE_ADSR_LO(8):
	case VOICE_ADSR_LO(9):
	case VOICE_ADSR_LO(10):
	case VOICE_ADSR_LO(11):
	case VOICE_ADSR_LO(12):
	case VOICE_ADSR_LO(13):
	case VOICE_ADSR_LO(14):
	case VOICE_ADSR_LO(15):
	case VOICE_ADSR_LO(16):
	case VOICE_ADSR_LO(17):
	case VOICE_ADSR_LO(18):
	case VOICE_ADSR_LO(19):
	case VOICE_ADSR_LO(20):
	case VOICE_ADSR_LO(21):
	case VOICE_ADSR_LO(22):
	case VOICE_ADSR_LO(23):
		/* Get voice from address and read its ADSR low register */
		voice = VOICE_ADSR_LO_INDEX(address);
		w = spu->voice_adsr[voice].low;
		break;
	case VOICE_ADSR_HI(0):
	case VOICE_ADSR_HI(1):
	case VOICE_ADSR_HI(2):
	case VOICE_ADSR_HI(3):
	case VOICE_ADSR_HI(4):
	case VOICE_ADSR_HI(5):
	case VOICE_ADSR_HI(6):
	case VOICE_ADSR_HI(7):
	case VOICE_ADSR_HI(8):
	case VOICE_ADSR_HI(9):
	case VOICE_ADSR_HI(10):
	case VOICE_ADSR_HI(11):
	case VOICE_ADSR_HI(12):
	case VOICE_ADSR_HI(13):
	case VOICE_ADSR_HI(14):
	case VOICE_ADSR_HI(15):
	case VOICE_ADSR_HI(16):
	case VOICE_ADSR_HI(17):
	case VOICE_ADSR_HI(18):
	case VOICE_ADSR_HI(19):
	case VOICE_ADSR_HI(20):
	case VOICE_ADSR_HI(21):
	case VOICE_ADSR_HI(22):
	case VOICE_ADSR_HI(23):
		/* Get voice from address and read its ADSR high register */
		voice = VOICE_ADSR_HI_INDEX(address);
		w = spu->voice_adsr[voice].high;
		break;
	case VOICE_ADSR_CURRENT_VOLUME(0):
	case VOICE_ADSR_CURRENT_VOLUME(1):
	case VOICE_ADSR_CURRENT_VOLUME(2):
	case VOICE_ADSR_CURRENT_VOLUME(3):
	case VOICE_ADSR_CURRENT_VOLUME(4):
	case VOICE_ADSR_CURRENT_VOLUME(5):
	case VOICE_ADSR_CURRENT_VOLUME(6):
	case VOICE_ADSR_CURRENT_VOLUME(7):
	case VOICE_ADSR_CURRENT_VOLUME(8):
	case VOICE_ADSR_CURRENT_VOLUME(9):
	case VOICE_ADSR_CURRENT_VOLUME(10):
	case VOICE_ADSR_CURRENT_VOLUME(11):
	case VOICE_ADSR_CURRENT_VOLUME(12):
	case VOICE_ADSR_CURRENT_VOLUME(13):
	case VOICE_ADSR_CURRENT_VOLUME(14):
	case VOICE_ADSR_CURRENT_VOLUME(15):
	case VOICE_ADSR_CURRENT_VOLUME(16):
	case VOICE_ADSR_CURRENT_VOLUME(17):
	case VOICE_ADSR_CURRENT_VOLUME(18):
	case VOICE_ADSR_CURRENT_VOLUME(19):
	case VOICE_ADSR_CURRENT_VOLUME(20):
	case VOICE_ADSR_CURRENT_VOLUME(21):
	case VOICE_ADSR_CURRENT_VOLUME(22):
	case VOICE_ADSR_CURRENT_VOLUME(23):
		/* Get voice from address and read its current ADSR volume */
		voice = VOICE_ADSR_CURRENT_VOLUME_INDEX(address);
		w = spu->voice_adsr_current_vol[voice];
		break;
	case MAIN_VOLUME_LEFT:
		/* Read main volume left register */
		w = spu->main_vol_left.raw;
		break;
	case MAIN_VOLUME_RIGHT:
		/* Read main volume right register */
		w = spu->main_vol_right.raw;
		break;
	case REVERB_OUTPUT_VOLUME_LEFT:
		/* Read reverb output volume left register */
		w = spu->reverb_output_vol_left;
		break;
	case REVERB_OUTPUT_VOLUME_RIGHT:
		/* Read reverb output volume right register */
		w = spu->reverb_output_vol_right;
		break;
	case VOICE_PITCH_MODE_ENABLE_LO:
		/* Read voice pitch mode enable register (low) */
		w = spu->voice_pitch_mode_en.low;
		break;
	case VOICE_PITCH_MODE_ENABLE_HI:
		/* Read voice pitch mode enable register (high) */
		w = spu->voice_pitch_mode_en.high;
		break;
	case VOICE_NOISE_MODE_ENABLE_LO:
		/* Read voice noise mode enable register (low) */
		w = spu->voice_noise_mode_en.low;
		break;
	case VOICE_NOISE_MODE_ENABLE_HI:
		/* Read voice noise mode enable register (high) */
		w = spu->voice_noise_mode_en.high;
		break;
	case VOICE_REVERB_MODE_ENABLE_LO:
		/* Read voice reverb mode enable register (low) */
		w = spu->voice_reverb_mode_en.low;
		break;
	case VOICE_REVERB_MODE_ENABLE_HI:
		/* Read voice reverb mode enable register (high) */
		w = spu->voice_reverb_mode_en.high;
		break;
	case SND_RAM_REVERB_WORK_AREA_START_ADDR:
		/* Read sound RAM reverb work area start address register */
		w = spu->snd_ram_reverb_work_area_start_addr;
		break;
	case SND_RAM_DATA_TRANSFER_ADDR:
		/* Read sound RAM data transfer address register */
		w = spu->snd_ram_data_addr;
		break;
	case SPUCNT:
		/* Read control register */
		w = spu->cnt.raw;
		break;
	case SND_RAM_DATA_TRANSFER_CTRL:
		/* Read sound RAM data transfer control register */
		w = spu->snd_ram_data_transfer_ctrl.raw;
		break;
	case SPUSTAT:
		/* Read status register */
		w = spu->stat.raw;
		break;
	case CD_AUDIO_INPUT_VOL_LEFT:
		/* Read CD audio input volume left register */
		w = spu->cd_audio_input_vol_left;
		break;
	case CD_AUDIO_INPUT_VOL_RIGHT:
		/* Read CD audio input volume right register */
		w = spu->cd_audio_input_vol_right;
		break;
	case EXT_AUDIO_INPUT_VOL_LEFT:
		/* Read external audio input volume left register */
		w = spu->ext_audio_input_vol_left;
		break;
	case EXT_AUDIO_INPUT_VOL_RIGHT:
		/* Read external audio input volume right register */
		w = spu->ext_audio_input_vol_right;
		break;
	default:
		LOG_D("Unknown read at %x\n", address);
		w = 0;
		break;
	}

	/* Return word */
	return w;
}

void spu_writew(struct spu *spu, uint16_t w, address_t address)
{
	bool rreq;
	bool wreq;
	int voice;
	if (address < MAIN_VOLUME_LEFT && (address & 15) == 14) {
		spu->voice_repeat_addr[address / 16] = w;
		return;
	}
	if (address >= REVERB_REGS_START && address < REVERB_REGS_END) {
		spu->reverb.regs[(address - REVERB_REGS_START) / 2] = w;
		return;
	}


	/* Handle register write */
	switch (address) {
	case VOICE_VOLUME_LEFT(0):
	case VOICE_VOLUME_LEFT(1):
	case VOICE_VOLUME_LEFT(2):
	case VOICE_VOLUME_LEFT(3):
	case VOICE_VOLUME_LEFT(4):
	case VOICE_VOLUME_LEFT(5):
	case VOICE_VOLUME_LEFT(6):
	case VOICE_VOLUME_LEFT(7):
	case VOICE_VOLUME_LEFT(8):
	case VOICE_VOLUME_LEFT(9):
	case VOICE_VOLUME_LEFT(10):
	case VOICE_VOLUME_LEFT(11):
	case VOICE_VOLUME_LEFT(12):
	case VOICE_VOLUME_LEFT(13):
	case VOICE_VOLUME_LEFT(14):
	case VOICE_VOLUME_LEFT(15):
	case VOICE_VOLUME_LEFT(16):
	case VOICE_VOLUME_LEFT(17):
	case VOICE_VOLUME_LEFT(18):
	case VOICE_VOLUME_LEFT(19):
	case VOICE_VOLUME_LEFT(20):
	case VOICE_VOLUME_LEFT(21):
	case VOICE_VOLUME_LEFT(22):
	case VOICE_VOLUME_LEFT(23):
		/* Get voice from address and write its volume left register */
		voice = VOICE_VOLUME_LEFT_INDEX(address);
		spu->voice_vol_left[voice].raw = w;
		break;
	case VOICE_VOLUME_RIGHT(0):
	case VOICE_VOLUME_RIGHT(1):
	case VOICE_VOLUME_RIGHT(2):
	case VOICE_VOLUME_RIGHT(3):
	case VOICE_VOLUME_RIGHT(4):
	case VOICE_VOLUME_RIGHT(5):
	case VOICE_VOLUME_RIGHT(6):
	case VOICE_VOLUME_RIGHT(7):
	case VOICE_VOLUME_RIGHT(8):
	case VOICE_VOLUME_RIGHT(9):
	case VOICE_VOLUME_RIGHT(10):
	case VOICE_VOLUME_RIGHT(11):
	case VOICE_VOLUME_RIGHT(12):
	case VOICE_VOLUME_RIGHT(13):
	case VOICE_VOLUME_RIGHT(14):
	case VOICE_VOLUME_RIGHT(15):
	case VOICE_VOLUME_RIGHT(16):
	case VOICE_VOLUME_RIGHT(17):
	case VOICE_VOLUME_RIGHT(18):
	case VOICE_VOLUME_RIGHT(19):
	case VOICE_VOLUME_RIGHT(20):
	case VOICE_VOLUME_RIGHT(21):
	case VOICE_VOLUME_RIGHT(22):
	case VOICE_VOLUME_RIGHT(23):
		/* Get voice from address and write its volume right register */
		voice = VOICE_VOLUME_RIGHT_INDEX(address);
		spu->voice_vol_right[voice].raw = w;
		break;
	case VOICE_ADPCM_SAMPLE_RATE(0):
	case VOICE_ADPCM_SAMPLE_RATE(1):
	case VOICE_ADPCM_SAMPLE_RATE(2):
	case VOICE_ADPCM_SAMPLE_RATE(3):
	case VOICE_ADPCM_SAMPLE_RATE(4):
	case VOICE_ADPCM_SAMPLE_RATE(5):
	case VOICE_ADPCM_SAMPLE_RATE(6):
	case VOICE_ADPCM_SAMPLE_RATE(7):
	case VOICE_ADPCM_SAMPLE_RATE(8):
	case VOICE_ADPCM_SAMPLE_RATE(9):
	case VOICE_ADPCM_SAMPLE_RATE(10):
	case VOICE_ADPCM_SAMPLE_RATE(11):
	case VOICE_ADPCM_SAMPLE_RATE(12):
	case VOICE_ADPCM_SAMPLE_RATE(13):
	case VOICE_ADPCM_SAMPLE_RATE(14):
	case VOICE_ADPCM_SAMPLE_RATE(15):
	case VOICE_ADPCM_SAMPLE_RATE(16):
	case VOICE_ADPCM_SAMPLE_RATE(17):
	case VOICE_ADPCM_SAMPLE_RATE(18):
	case VOICE_ADPCM_SAMPLE_RATE(19):
	case VOICE_ADPCM_SAMPLE_RATE(20):
	case VOICE_ADPCM_SAMPLE_RATE(21):
	case VOICE_ADPCM_SAMPLE_RATE(22):
	case VOICE_ADPCM_SAMPLE_RATE(23):
		/* Get voice from address and write its ADPCM sample rate */
		voice = VOICE_ADPCM_SAMPLE_RATE_INDEX(address);
		spu->voice_adpcm_sample_rate[voice] = w;
		break;
	case VOICE_ADPCM_START_ADDR(0):
	case VOICE_ADPCM_START_ADDR(1):
	case VOICE_ADPCM_START_ADDR(2):
	case VOICE_ADPCM_START_ADDR(3):
	case VOICE_ADPCM_START_ADDR(4):
	case VOICE_ADPCM_START_ADDR(5):
	case VOICE_ADPCM_START_ADDR(6):
	case VOICE_ADPCM_START_ADDR(7):
	case VOICE_ADPCM_START_ADDR(8):
	case VOICE_ADPCM_START_ADDR(9):
	case VOICE_ADPCM_START_ADDR(10):
	case VOICE_ADPCM_START_ADDR(11):
	case VOICE_ADPCM_START_ADDR(12):
	case VOICE_ADPCM_START_ADDR(13):
	case VOICE_ADPCM_START_ADDR(14):
	case VOICE_ADPCM_START_ADDR(15):
	case VOICE_ADPCM_START_ADDR(16):
	case VOICE_ADPCM_START_ADDR(17):
	case VOICE_ADPCM_START_ADDR(18):
	case VOICE_ADPCM_START_ADDR(19):
	case VOICE_ADPCM_START_ADDR(20):
	case VOICE_ADPCM_START_ADDR(21):
	case VOICE_ADPCM_START_ADDR(22):
	case VOICE_ADPCM_START_ADDR(23):
		/* Get voice from address and write its ADPCM start address */
		voice = VOICE_ADPCM_START_ADDR_INDEX(address);
		spu->voice_adpcm_start_addr[voice] = w;
		break;
	case VOICE_ADSR_LO(0):
	case VOICE_ADSR_LO(1):
	case VOICE_ADSR_LO(2):
	case VOICE_ADSR_LO(3):
	case VOICE_ADSR_LO(4):
	case VOICE_ADSR_LO(5):
	case VOICE_ADSR_LO(6):
	case VOICE_ADSR_LO(7):
	case VOICE_ADSR_LO(8):
	case VOICE_ADSR_LO(9):
	case VOICE_ADSR_LO(10):
	case VOICE_ADSR_LO(11):
	case VOICE_ADSR_LO(12):
	case VOICE_ADSR_LO(13):
	case VOICE_ADSR_LO(14):
	case VOICE_ADSR_LO(15):
	case VOICE_ADSR_LO(16):
	case VOICE_ADSR_LO(17):
	case VOICE_ADSR_LO(18):
	case VOICE_ADSR_LO(19):
	case VOICE_ADSR_LO(20):
	case VOICE_ADSR_LO(21):
	case VOICE_ADSR_LO(22):
	case VOICE_ADSR_LO(23):
		/* Get voice from address and write its ADSR low register */
		voice = VOICE_ADSR_LO_INDEX(address);
		spu->voice_adsr[voice].low = w;
		break;
	case VOICE_ADSR_HI(0):
	case VOICE_ADSR_HI(1):
	case VOICE_ADSR_HI(2):
	case VOICE_ADSR_HI(3):
	case VOICE_ADSR_HI(4):
	case VOICE_ADSR_HI(5):
	case VOICE_ADSR_HI(6):
	case VOICE_ADSR_HI(7):
	case VOICE_ADSR_HI(8):
	case VOICE_ADSR_HI(9):
	case VOICE_ADSR_HI(10):
	case VOICE_ADSR_HI(11):
	case VOICE_ADSR_HI(12):
	case VOICE_ADSR_HI(13):
	case VOICE_ADSR_HI(14):
	case VOICE_ADSR_HI(15):
	case VOICE_ADSR_HI(16):
	case VOICE_ADSR_HI(17):
	case VOICE_ADSR_HI(18):
	case VOICE_ADSR_HI(19):
	case VOICE_ADSR_HI(20):
	case VOICE_ADSR_HI(21):
	case VOICE_ADSR_HI(22):
	case VOICE_ADSR_HI(23):
		/* Get voice from address and write its ADSR high register */
		voice = VOICE_ADSR_HI_INDEX(address);
		spu->voice_adsr[voice].high = w;
		break;
	case VOICE_ADSR_CURRENT_VOLUME(0):
	case VOICE_ADSR_CURRENT_VOLUME(1):
	case VOICE_ADSR_CURRENT_VOLUME(2):
	case VOICE_ADSR_CURRENT_VOLUME(3):
	case VOICE_ADSR_CURRENT_VOLUME(4):
	case VOICE_ADSR_CURRENT_VOLUME(5):
	case VOICE_ADSR_CURRENT_VOLUME(6):
	case VOICE_ADSR_CURRENT_VOLUME(7):
	case VOICE_ADSR_CURRENT_VOLUME(8):
	case VOICE_ADSR_CURRENT_VOLUME(9):
	case VOICE_ADSR_CURRENT_VOLUME(10):
	case VOICE_ADSR_CURRENT_VOLUME(11):
	case VOICE_ADSR_CURRENT_VOLUME(12):
	case VOICE_ADSR_CURRENT_VOLUME(13):
	case VOICE_ADSR_CURRENT_VOLUME(14):
	case VOICE_ADSR_CURRENT_VOLUME(15):
	case VOICE_ADSR_CURRENT_VOLUME(16):
	case VOICE_ADSR_CURRENT_VOLUME(17):
	case VOICE_ADSR_CURRENT_VOLUME(18):
	case VOICE_ADSR_CURRENT_VOLUME(19):
	case VOICE_ADSR_CURRENT_VOLUME(20):
	case VOICE_ADSR_CURRENT_VOLUME(21):
	case VOICE_ADSR_CURRENT_VOLUME(22):
	case VOICE_ADSR_CURRENT_VOLUME(23):
		/* Get voice from address and write its current ADSR volume */
		voice = VOICE_ADSR_CURRENT_VOLUME_INDEX(address);
		spu->voice_adsr_current_vol[voice] = w & 0x7fff;
		break;
	case MAIN_VOLUME_LEFT:
		/* Write main volume left register */
		spu->main_vol_left.raw = w;
		break;
	case MAIN_VOLUME_RIGHT:
		/* Write main volume right register */
		spu->main_vol_right.raw = w;
		break;
	case REVERB_OUTPUT_VOLUME_LEFT:
		/* Write reverb output volume left register */
		spu->reverb_output_vol_left = w;
		break;
	case REVERB_OUTPUT_VOLUME_RIGHT:
		/* Write reverb output volume right register */
		spu->reverb_output_vol_right = w;
		break;
	case VOICE_KEY_ON_LO:
	case VOICE_KEY_ON_HI:
		spu->key_on |= ((uint32_t)w <<
			(address == VOICE_KEY_ON_LO ? 0 : 16)) & 0xffffff;
		break;
	case VOICE_KEY_OFF_LO:
	case VOICE_KEY_OFF_HI:
		spu->key_off |= ((uint32_t)w <<
			(address == VOICE_KEY_OFF_LO ? 0 : 16)) & 0xffffff;
		break;
	case SPU_IRQ_ADDR:
		spu->irq_addr = w;
		break;
	case VOICE_END_LO:
	case VOICE_END_HI:
		break;
	case VOICE_PITCH_MODE_ENABLE_LO:
		/* Write voice pitch mode enable register (low) */
		spu->voice_pitch_mode_en.low = w;
		break;
	case VOICE_PITCH_MODE_ENABLE_HI:
		/* Write voice pitch mode enable register (high) */
		spu->voice_pitch_mode_en.high = w;
		break;
	case VOICE_NOISE_MODE_ENABLE_LO:
		/* Write voice noise mode enable register (low) */
		spu->voice_noise_mode_en.low = w;
		break;
	case VOICE_NOISE_MODE_ENABLE_HI:
		/* Write voice noise mode enable register (high) */
		spu->voice_noise_mode_en.high = w;
		break;
	case VOICE_REVERB_MODE_ENABLE_LO:
		/* Write voice reverb mode enable register (low) */
		spu->voice_reverb_mode_en.low = w;
		break;
	case VOICE_REVERB_MODE_ENABLE_HI:
		/* Write voice reverb mode enable register (high) */
		spu->voice_reverb_mode_en.high = w;
		break;
	case SND_RAM_REVERB_WORK_AREA_START_ADDR:
		/* Write sound RAM reverb work area start address register */
		spu->snd_ram_reverb_work_area_start_addr = w;
		spu_reverb_set_base(&spu->reverb, w);
		break;
	case SND_RAM_DATA_TRANSFER_ADDR:
		/* Write sound RAM data transfer address register */
		spu->snd_ram_data_addr = w;

		/* Writing to this register additionally stores the value
		(multiplied by 8) in the internal "current address" register. */
		spu->cur_snd_ram_data_addr = w * 8;
		break;
	case SND_RAM_DATA_TRANSFER_FIFO:
		/* Enqueue data into FIFO (if transfer mode is set properly) */
		if (spu->stat.snd_ram_tfer_mode == TRANSFER_MODE_MANUAL_WRITE)
			spu_fifo_enqueue(spu, w);
		break;
	case SPUCNT:
		/* Write control register */
		spu->cnt.raw = w;
		if (!spu->cnt.irq_en)
			spu->stat.irq = 0;

		/* Apply bits 0-5 to SPUSTAT */
		spu->stat.cd_audio_en = spu->cnt.cd_audio_en;
		spu->stat.ext_audio_en = spu->cnt.ext_audio_en;
		spu->stat.cd_audio_reverb = spu->cnt.cd_audio_reverb;
		spu->stat.ext_audio_reverb = spu->cnt.ext_audio_reverb;
		spu->stat.snd_ram_tfer_mode = spu->cnt.snd_ram_tfer_mode;

		/* Update DMA transfer write request bit in SPUSTAT */
		wreq = (spu->stat.snd_ram_tfer_mode == TRANSFER_MODE_DMA_WRITE);
		spu->stat.data_transfer_dma_w_req = wreq;

		/* Update DMA transfer read request bit in SPUSTAT */
		rreq = (spu->stat.snd_ram_tfer_mode == TRANSFER_MODE_DMA_READ);
		spu->stat.data_transfer_dma_r_req = rreq;

		/* Update DMA transfer read/write request bit in SPUSTAT */
		spu->stat.data_transfer_dma_rw_req = wreq | rreq;
		break;
	case SND_RAM_DATA_TRANSFER_CTRL:
		/* Write sound RAM data transfer control register */
		spu->snd_ram_data_transfer_ctrl.raw = w;
		break;
	case CD_AUDIO_INPUT_VOL_LEFT:
		/* Write CD audio input volume left register */
		spu->cd_audio_input_vol_left = w;
		break;
	case CD_AUDIO_INPUT_VOL_RIGHT:
		/* Write CD audio input volume right register */
		spu->cd_audio_input_vol_right = w;
		break;
	case EXT_AUDIO_INPUT_VOL_LEFT:
		/* Write external audio input volume left register */
		spu->ext_audio_input_vol_left = w;
		break;
	case EXT_AUDIO_INPUT_VOL_RIGHT:
		/* Write external audio input volume right register */
		spu->ext_audio_input_vol_right = w;
		break;
	default:
		LOG_D("Unknown write %x at %x\n", w, address);
		break;
	}
}

uint32_t spu_readl(struct spu *spu, address_t address)
{
	uint32_t low = spu_readw(spu, address);

	return low | ((uint32_t)spu_readw(spu, address + 2) << 16);
}

void spu_writel(struct spu *spu, uint32_t l, address_t address)
{
	spu_writew(spu, l, address);
	spu_writew(spu, l >> 16, address + 2);
}

static uint32_t spu_transfer_addr(struct spu *spu)
{
	uint32_t addr = spu->cur_snd_ram_data_addr;

	spu_irq_check(spu, addr);
	spu->cur_snd_ram_data_addr = (addr + 1) & (SPU_RAM_SIZE - 1);
	return addr;
}

uint32_t spu_dma_readl(struct spu *spu)
{
	uint32_t l;

	/* Consume 4 clks/word */
	clock_consume(4);

	/* Return already if transfer mode is not properly set */
	if (spu->stat.snd_ram_tfer_mode != TRANSFER_MODE_DMA_READ)
		return 0;

	/* Read 4 bytes from SPU RAM and return combined value */
	l = spu->ram[spu_transfer_addr(spu)];
	l |= (uint32_t)spu->ram[spu_transfer_addr(spu)] << 8;
	l |= (uint32_t)spu->ram[spu_transfer_addr(spu)] << 16;
	l |= (uint32_t)spu->ram[spu_transfer_addr(spu)] << 24;
	return l;
}

void spu_dma_writel(struct spu *spu, uint32_t l)
{
	uint16_t w;

	/* Consume 4 clks/word */
	clock_consume(4);

	/* Return already if transfer mode is not properly set */
	if (spu->stat.snd_ram_tfer_mode != TRANSFER_MODE_DMA_WRITE)
		return;

	/* Enqueue each half-word into SPU RAM FIFO */
	w = l & 0xFFFF;
	spu_fifo_enqueue(spu, w);
	w = l >> 16;
	spu_fifo_enqueue(spu, w);
}

void spu_fifo_enqueue(struct spu *spu, uint16_t data)
{
	uint16_t words[FIFO_SIZE];
	uint16_t w;
	int num;
	int index;
	int i;

	/* Add data to FIFO and handle position overflow */
	spu->fifo.data[spu->fifo.pos++] = data;
	if (spu->fifo.pos == FIFO_SIZE)
		spu->fifo.pos = 0;

	/* Increment number of elements */
	spu->fifo.num++;

	/* The transfer type selects how data is forwarded to SPU RAM:
	Transfer Type	Words in FIFO		Words written to SPU RAM
	0,1,6,7 (Fill)	A,B,C,D,E,F,G,H,...,X	X,X,X,X,X,X,X,X,...
	2 (Normal)	A,B,C,D,E,F,G,H,...,X	A,B,C,D,E,F,G,H,...
	3 (Rep2)	A,B,C,D,E,F,G,H,...,X	A,A,C,C,E,E,G,G,...
	4 (Rep4)	A,B,C,D,E,F,G,H,...,X	A,A,A,A,E,E,E,E,...
	5 (Rep8)	A,B,C,D,E,F,G,H,...,X	H,H,H,H,H,H,H,H,... */

	/* Handle FIFO to SPU RAM transfers */
	for (;;) {
		/* Handle SPU RAM transfer if possible */
		switch (spu->snd_ram_data_transfer_ctrl.transfer_type) {
		case TRANSFER_NORMAL:
			/* Normal transfer saves every word */
			num = 1;
			index = 0;
			break;
		case TRANSFER_REP2:
			/* Rep2 skips the 2nd word */
			num = 2;
			index = 0;
			break;
		case TRANSFER_REP4:
			/* Rep4 skips the 2nd..4th words */
			num = 4;
			index = 0;
			break;
		case TRANSFER_REP8:
			/* Rep8 skips the 1st..7th words */
			num = 8;
			index = 7;
			break;
		default:
			/* Fill uses only the last word in the FIFO */
			num = FIFO_SIZE;
			index = FIFO_SIZE - 1;
			break;
		}

		/* Dequeue FIFO, stopping if no further transfer is possible */
		if (!spu_fifo_dequeue(spu, words, num))
			break;

		/* Get word to transfer */
		w = words[index];

		/* Transfer words to SPU RAM, increasing transfer address */
		for (i = 0; i < num; i++) {
			spu->ram[spu_transfer_addr(spu)] = w & 0xFF;
			spu->ram[spu_transfer_addr(spu)] = w >> 8;
		}
	}
}

bool spu_fifo_dequeue(struct spu *spu, uint16_t *data, int size)
{
	int index;
	int i;

	/* Return if FIFO does not have enough elements */
	if (spu->fifo.num < size)
		return false;

	/* Remove data from FIFO */
	for (i = 0; i < size; i++) {
		index = (spu->fifo.pos - spu->fifo.num) + FIFO_SIZE;
		index %= FIFO_SIZE;
		data[i] = spu->fifo.data[index];
		spu->fifo.num--;
	}

	/* Return success */
	return true;
}

bool spu_init(struct controller_instance *instance)
{
	struct spu *spu;
	struct resource *res;
	struct audio_specs specs = {PSX_AUDIO_RATE, AUDIO_FORMAT_S16, 2};

	if (!audio_init(&specs))
		return false;

	/* Allocate SPU structure */
	instance->priv_data = calloc(1, sizeof(struct spu));
	spu = instance->priv_data;

	spu->cd_audio = instance->mach_data;
	res = resource_get("irq", RESOURCE_IRQ, instance->resources,
		instance->num_resources);
	spu->irq = res->data.irq;
	res = resource_get("clk", RESOURCE_CLK, instance->resources,
		instance->num_resources);
	spu->clock.rate = res->data.clk;
	spu->clock.tick = 
#ifdef EMUX_PSX_FAST_TICKS
		emux_spu_tick;
#else
		(clock_tick_t)spu_tick;
#endif
	spu->clock.data = spu;
	clock_add(&spu->clock);

	/* Add SPU memory region */
	res = resource_get("mem",
		RESOURCE_MEM,
		instance->resources,
		instance->num_resources);
	spu->region.area = res;
	spu->region.mops = &spu_mops;
	spu->region.data = spu;
	memory_region_add(&spu->region);

	/* Add SPU DMA channel */
	res = resource_get("dma",
		RESOURCE_DMA,
		instance->resources,
		instance->num_resources);
	spu->dma_channel.res = res;
	spu->dma_channel.ops = &spu_dma_ops;
	spu->dma_channel.data = spu;
	dma_channel_add(&spu->dma_channel);

	return true;
}

void spu_reset(struct controller_instance *instance)
{
	struct spu *spu = instance->priv_data;
	int i;

	memset(spu->voices, 0, sizeof(spu->voices));
	memset(&spu->reverb, 0, sizeof(spu->reverb));
	memset(spu->voice_gain, 0, sizeof(spu->voice_gain));
	memset(spu->main_gain, 0, sizeof(spu->main_gain));
	memset(spu->voice_repeat_addr, 0, sizeof(spu->voice_repeat_addr));
	spu->key_on = spu->key_off = 0;
	spu->end_flags = 0xffffff;
	spu->irq_addr = 0;
	spu->capture_pos = 0;
	spu->noise_counter = 0;
	spu->noise = 1;
	spu->clock.enabled = true;

	/* Reset voice registers */
	for (i = 0; i < NUM_VOICES; i++) {
		spu->voice_vol_left[i].raw = 0;
		spu->voice_vol_right[i].raw = 0;
		spu->voice_adpcm_sample_rate[i] = 0;
		spu->voice_adpcm_start_addr[i] = 0;
		spu->voice_adsr[i].raw = 0;
		spu->voice_adsr_current_vol[i] = 0;
	}

	/* Reset remaining SPU registers */
	spu->main_vol_left.raw = 0;
	spu->main_vol_right.raw = 0;
	spu->reverb_output_vol_left = 0;
	spu->reverb_output_vol_right = 0;
	spu->voice_pitch_mode_en.raw = 0;
	spu->voice_noise_mode_en.raw = 0;
	spu->voice_reverb_mode_en.raw = 0;
	spu->snd_ram_data_addr = 0;
	spu->cnt.raw = 0;
	spu->stat.raw = 0;
	spu->cd_audio_input_vol_left = 0;
	spu->cd_audio_input_vol_right = 0;
	spu->ext_audio_input_vol_left = 0;
	spu->ext_audio_input_vol_right = 0;
	spu->snd_ram_reverb_work_area_start_addr = 0;
	spu->cur_snd_ram_data_addr = 0;
	spu->fifo.pos = 0;
	spu->fifo.num = 0;

	/* Reset SPU RAM */
	memset(spu->ram, 0, SPU_RAM_SIZE);
}

void spu_deinit(struct controller_instance *instance)
{
	audio_deinit();
	free(instance->priv_data);
}

CONTROLLER_START(spu)
	.init = spu_init,
	.reset = spu_reset,
	.deinit = spu_deinit
CONTROLLER_END

