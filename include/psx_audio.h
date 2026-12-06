#ifndef _PSX_AUDIO_H
#define _PSX_AUDIO_H

#include <stdbool.h>
#include <stdint.h>

#define PSX_CD_AUDIO_CAPACITY 16384
#define PSX_AUDIO_RATE 44100

struct psx_audio_frame {
	int16_t left;
	int16_t right;
};

/* Single-threaded audio link from the drive to the SPU. SDL never sees
 * this queue; the SPU is the only writer to the host audio frontend.
 */
struct psx_cd_audio {
	struct psx_audio_frame samples[PSX_CD_AUDIO_CAPACITY];
	unsigned int read_pos;
	unsigned int count;
	uint8_t ll, lr, rl, rr;
	bool muted;
	bool xa_muted;
	bool xa;
};

static inline int16_t psx_audio_clamp(int sample)
{
	if (sample < -32768)
		return -32768;
	if (sample > 32767)
		return 32767;
	return sample;
}

static inline void psx_cd_audio_push(struct psx_cd_audio *audio,
	int16_t left, int16_t right)
{
	unsigned int pos;

	if (audio->count == PSX_CD_AUDIO_CAPACITY) {
		audio->read_pos = (audio->read_pos + 1) %
			PSX_CD_AUDIO_CAPACITY;
		audio->count--;
	}
	pos = (audio->read_pos + audio->count) % PSX_CD_AUDIO_CAPACITY;
	audio->samples[pos].left = left;
	audio->samples[pos].right = right;
	audio->count++;
}

static inline struct psx_audio_frame psx_cd_audio_pop(struct psx_cd_audio *a)
{
	struct psx_audio_frame s = {0, 0};
	struct psx_audio_frame in;

	if (!a || !a->count)
		return s;

	in = a->samples[a->read_pos];
	a->read_pos = (a->read_pos + 1) % PSX_CD_AUDIO_CAPACITY;
	a->count--;
	if (!a->muted && !(a->xa && a->xa_muted)) {
		s.left = psx_audio_clamp((in.left * a->ll + in.right * a->rl) >> 7);
		s.right = psx_audio_clamp((in.left * a->lr + in.right * a->rr) >> 7);
	}
	return s;
}

#endif
