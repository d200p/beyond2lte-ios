/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * The colour of the light around the phone, for True Tone (round 171).
 *
 * The hub gives lux and a colour temperature. iOS wants the light's X, Y and Z: with a light sensor that has them (its property
 * "crgb"), True Tone is in Settings (24B156's CoreBrightness, 0x22cbffad8 and 0x22cb9b1e4). A temperature is one point of a known
 * curve, daylight's from 4000 K up (CIE 15) and the glowing body's below (Kim and others, 2002); between 3500 and 4500 one passes
 * into the other. Y is the lux; X and Z follow from the point.
 *
 * The sensor lies under the panel: in a dim room the picture is a part of what it sees, and a coloured lamp has no temperature at
 * all. So below 60 lux, and outside 2700 to 8000 K, the last good colour stays; before the first one it is the panel's own white,
 * which changes nothing. Whole numbers only: this is the kernel. tests/test_light_colour.py.
 */
#ifndef B2L_LIGHT_COLOUR_H
#define B2L_LIGHT_COLOUR_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_LIGHT_LEAST_LUX     60
#define B2L_LIGHT_COLDEST       2700    /* K: as low as it is believed */
#define B2L_LIGHT_HOTTEST       8000
#define B2L_LIGHT_WHITE         6504

struct b2l_light_colour { int32_t kelvin; };    /* the last that was believed; 0: none yet */

/* A temperature's point on the curve, in millionths. */
static inline void
b2l_light_point(int32_t kelvin, int32_t *x, int32_t *y)
{
	const int64_t t = kelvin, t2 = t * t, t3 = t2 * t, million = 1000000;
	int64_t dx = 0, dy = 0, bx = 0, by = 0, weight;

	if (t > 3500) {
		dx = t <= 7000 ? -4607000000000000ll / t3 + 2967800000000ll / t2 + 99110000ll / t + 244063 :
		    -2006400000000000ll / t3 + 1901800000000ll / t2 + 247480000ll / t + 237040;
		dy = -3 * dx * dx / million + 2870 * dx / 1000 - 275000;
	}
	if (t < 4500) {
		bx = -266123900000000ll / t3 - 234358900000ll / t2 + 877695600ll / t + 179910;
		const int64_t x2 = bx * bx / million, x3 = x2 * bx / million;
		by = (-9549476 * x3 - 13741859 * x2 + 20913702 * bx) / 10000000 - 167489;
	}
	weight = t <= 3500 ? 0 : t >= 4500 ? 1000 : t - 3500;
	*x = (int32_t)((dx * weight + bx * (1000 - weight)) / 1000);
	*y = (int32_t)((dy * weight + by * (1000 - weight)) / 1000);
}

/* One reading: X, Y and Z with sixteen bits of fraction, and the temperature they stand for. */
static inline int32_t
b2l_light_xyz(struct b2l_light_colour *c, int32_t lux, int32_t kelvin, int64_t xyz[3])
{
	int32_t x, y;

	if (lux >= B2L_LIGHT_LEAST_LUX && kelvin >= B2L_LIGHT_COLDEST && kelvin <= B2L_LIGHT_HOTTEST) {
		c->kelvin = kelvin;
	}
	const int32_t now = c->kelvin != 0 ? c->kelvin : B2L_LIGHT_WHITE;
	b2l_light_point(now, &x, &y);
	/* Round 172: a sixteenth of a lux when the sensor says none. Three zeros have no colour, and iOS went to a warm white of its
	 * own at each of them, and back at the next reading. */
	xyz[1] = lux > 0 ? (int64_t)lux * 65536 : 4096;
	xyz[0] = xyz[1] * x / y;
	xyz[2] = xyz[1] * (1000000 - x - y) / y;
	return now;
}

#endif /* B2L_LIGHT_COLOUR_H */
