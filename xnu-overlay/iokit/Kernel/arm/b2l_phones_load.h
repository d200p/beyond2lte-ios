/* SPDX-License-Identifier: BSD-2-Clause
 * Round 171. How many ohm the headphones have, from what the codec (Cirrus CS47L93) measures, and what Samsung makes of it:
 * the level and one of three settings of the output stage. Until now every pair got the level and the setting of 14 to 25 ohm:
 * a pair of 80 ohm played 4.5 dB under what the same phone gives it with Android, one of 8 ohm 2.5 dB over.
 *
 * The codec drives a known current through the plug and says the voltage it needed (DACVAL), in one of four ranges; the numbers below
 * are Cirrus's for this chip and its factory's two words of corrections. 33 ohm of resistor lie between the chip and the plug.
 */
#ifndef B2L_PHONES_LOAD_H
#define B2L_PHONES_LOAD_H
#include <stdint.h>
#include <stdbool.h>

#define B2L_LOAD_OPEN           1000000 /* hundredths of an ohm: nothing there, or 10 kohm and more */
#define B2L_LOAD_SHORT          200     /* so little is a plug that is broken, or half in: the output stays off */
#define B2L_LOAD_BEFORE         3300
#define B2L_LOAD_RANGES         4u
#define B2L_LOAD_FIRST          1u      /* the range it begins with */

static const struct b2l_load_range { int32_t most; int64_t c0, c1, c2, c3, c4, c5; } b2l_load_ranges[B2L_LOAD_RANGES] = {
	{ 30, 1007000, -7200, 4005, 69300000, 381150, 600000 },
	{ 100, 1007000, -7200, 7975, 69600000, 382800, 600000 },
	{ 1000, 9744000, -79500, 7300, 62900000, 345950, 600000 },
	{ 10000, 100684000, -949400, 7300, 63200000, 347600, 600000 },
};
/* offsets: a byte a range; slopes: one for the first two ranges, one for the others. All 0 or all 1: the factory wrote none */
static inline bool
b2l_load_trimmed(uint32_t offsets, uint32_t slopes)
{
	return !(offsets == 0 && slopes == 0) && !(offsets == 0xffffffffu && slopes == 0xffffffffu);
}
/* Hundredths of an ohm at the plug. `level`: the chip's own rough answer, in half ohms. */
static inline int32_t
b2l_load_ohms(unsigned range, uint16_t dacval, uint16_t level, uint32_t offsets, uint32_t slopes)
{
	const struct b2l_load_range *r = &b2l_load_ranges[range % B2L_LOAD_RANGES];
	int64_t v;

	if (b2l_load_trimmed(offsets, slopes)) {
		const int64_t offset = 128 - (int64_t)(offsets >> (8 * (range % B2L_LOAD_RANGES)) & 0xffu);
		const int64_t slope = 128 - (int64_t)(slopes >> (range % B2L_LOAD_RANGES < 2 ? 0 : 8) & 0xffu);

		v = ((int64_t)(dacval & 0x3ffu) * 1000000 + 500000) / r->c2 - 1000000000000ll / (r->c3 + r->c4 * slope / 4);
		if (v <= 0) {
			return B2L_LOAD_OPEN;
		}
		v = ((r->c0 + r->c1 * offset / 4) * 1000000 / v - r->c5 + 500000) / 10000;
	} else {
		v = (int64_t)(level & 0x7fffu) * 50;
	}
	if (v >= B2L_LOAD_OPEN) {
		return B2L_LOAD_OPEN;
	}
	return v <= B2L_LOAD_BEFORE ? 0 : (int32_t)(v - B2L_LOAD_BEFORE);
}
/* half dB over the lowest level (0x70), as Samsung's sound driver has them */
static inline uint8_t
b2l_load_level(int32_t hundredths)
{
	static const struct { uint16_t ohms; uint8_t steps; } table[] = { { 13, 0 }, { 25, 5 }, { 42, 7 }, { 100, 14 }, { 200, 18 }, { 1000, 20 } };

	for (unsigned i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		if (hundredths / 100 <= table[i].ohms) {
			return (uint8_t)(0x70u + table[i].steps);
		}
	}
	return 0x70u + 16u;
}
/* 0 up to 14 ohm, 1 up to 24, 2 the others */
static inline unsigned
b2l_load_stage(int32_t hundredths)
{
	return hundredths <= 1400 ? 0 : hundredths <= 2400 ? 1 : 2;
}
/* what the other two settings change in the middle one (B2LJack.h's b2l_jack_fix, 0x460 to 0x47e) */
static const uint16_t b2l_load_low[][2] = {
	{ 0x046b, 0x5ad5 }, { 0x046c, 0x0c21 }, { 0x046d, 0x50f4 }, { 0x046e, 0x0c21 }, { 0x046f, 0x4827 }, { 0x0470, 0x0c21 }, { 0x0471, 0x404e },
	{ 0x0472, 0x0020 }, { 0x0473, 0x3950 }, { 0x0475, 0x3314 }, { 0x0476, 0x0021 }, { 0x0477, 0x2893 }, { 0x0478, 0x0021 }, { 0x0479, 0x2429 },
	{ 0x047a, 0x0821 }, { 0x047b, 0x203a }, { 0x047c, 0x0420 }, { 0x047d, 0x1027 },
};
static const uint16_t b2l_load_high[][2] = {
	{ 0x0466, 0x0021 }, { 0x0468, 0x0021 }, { 0x046a, 0x0021 }, { 0x0472, 0x0821 }, { 0x0474, 0x0821 }, { 0x0476, 0x0420 }, { 0x0478, 0x0421 },
};
#endif /* B2L_PHONES_LOAD_H */
