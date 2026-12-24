/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 148: against burnt-in pictures. An OLED's points fade with the light they give, so what always stands in the same
 * place (the clock, the battery, the bar at the bottom) leaves its shape in time. An iPhone counts what each point has given
 * and evens it out in Apple's display processor; here there is neither. What can be done here is to spread the wear of the
 * edges: the whole picture stands up to two of the panel's points away from its place, one point further every three minutes.
 *
 * The last copy to the panel is the GPU's (presentScaled): it reads the same picture so many points beside. The rows and
 * columns that come in from outside repeat the edge. No picture is drawn for it: the next one iOS makes is moved.
 *
 * Twenty-five places, a square of five by five walked row by row, there and back, so each step is one point.
 */
#ifndef B2L_PIXEL_SHIFT_H
#define B2L_PIXEL_SHIFT_H
#include <stdint.h>

#define B2L_SHIFT_MOST  2
#define B2L_SHIFT_SIDE  (2 * B2L_SHIFT_MOST + 1)
#define B2L_SHIFT_STEP_NS 180000000000ull

struct b2l_shift { int x, y; };

static inline struct b2l_shift
b2l_pixel_shift(uint64_t ns)
{
	const unsigned places = B2L_SHIFT_SIDE * B2L_SHIFT_SIDE, middle = places / 2;
	/* from the middle, so that a phone just started shows it where it was */
	unsigned at = (unsigned)((ns / B2L_SHIFT_STEP_NS + middle) % (2 * places - 2));
	if (at >= places) {
		at = 2 * places - 2 - at;
	}
	const int row = (int)(at / B2L_SHIFT_SIDE), column = (int)(at % B2L_SHIFT_SIDE);
	const struct b2l_shift s = {
		(row & 1 ? B2L_SHIFT_SIDE - 1 - column : column) - B2L_SHIFT_MOST,
		row - B2L_SHIFT_MOST,
	};
	return s;
}

/* N / D as a float's bits, to the nearest: the kernel has no floating point of its own. Both under 16384, D not 0. */
static inline uint32_t
b2l_ratio_float(int n, unsigned d)
{
	const uint64_t v = ((uint64_t)(n < 0 ? -n : n) << 40) / d;
	if (v == 0) {
		return 0;
	}
	const unsigned top = 63 - (unsigned)__builtin_clzll(v);         /* 26 at least */
	const uint32_t bits = (uint32_t)((v + (1ull << (top - 24))) >> (top - 23));    /* a carry out goes to the exponent */
	return (n < 0 ? 1u << 31 : 0) + ((top + 127 - 40 - 1) << 23) + bits;
}
#endif
