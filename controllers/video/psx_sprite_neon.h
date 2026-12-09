#ifndef EMUX_PSX_SPRITE_NEON_H
#define EMUX_PSX_SPRITE_NEON_H
#include <arm_neon.h>

/* Palette layout in VRAM is [high, low] per word; index nibbles are
 * little-endian within each word. This helper assumes both sources
 * are disjoint from the destination. */
static inline void sprite4_neon_16(uint8_t *out, const uint8_t *tex,
	uint8x16x2_t palette, uint8_t forced_mask)
{
	uint8x8_t pair = vrev16_u8(vld1_u8(tex));
	uint8x8x2_t idx = vzip_u8(vand_u8(pair, vdup_n_u8(15)), vshr_n_u8(pair, 4));
	uint8x16_t indices = vcombine_u8(idx.val[0], idx.val[1]);
	uint8x16_t hi = vqtbl1q_u8(palette.val[0], indices);
	uint8x16_t lo = vqtbl1q_u8(palette.val[1], indices);
	uint8x16_t zero = vceqq_u8(vorrq_u8(hi, lo), vdupq_n_u8(0));
	hi = vorrq_u8(hi, vdupq_n_u8(forced_mask));
	uint8x16_t zero0 = vzip1q_u8(zero, zero);
	uint8x16_t zero1 = vzip2q_u8(zero, zero);
	uint8x16_t a = vzip1q_u8(hi, lo);
	uint8x16_t b = vzip2q_u8(hi, lo);
	vst1q_u8(out, vbslq_u8(zero0, vld1q_u8(out), a));
	vst1q_u8(out + 16, vbslq_u8(zero1, vld1q_u8(out + 16), b));
}
#endif
