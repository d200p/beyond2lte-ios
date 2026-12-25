/* SPDX-License-Identifier: BSD-2-Clause
 * Round 151: how hot the phone is, in iOS's own words.
 *
 * On the iPhone this phone says it is, the level of heat is made by the SMC chip and iOS only reads it: thermalmonitord opens
 * the service AppleSMCSensorDispatcher, asks which values it has (four letters each) and reads them again and again; the one
 * called "mTPL" is posted as it is as the system's thermal pressure level (iOS 27.2.1's own program read for this; no code of
 * it here). The levels are the system's: 0 nominal, 10 light, 20 moderate, 30 heavy (the camera's log names 30 as the one it
 * gives way at), 40 trapping, 50 sleeping. Nobody answered here, so iOS thought the phone cool whatever happened.
 *
 * This is the rule that makes the level, from the two things that are really measured: the battery's thermistor, which is what a
 * hand and the cell feel, and the hottest of the chip's own sensors. Every trip is above all that was seen in three weeks of
 * use (battery 39.3 C, chip 85 C), and the battery's last ones are where Samsung's own limits are (45 to 47 C, charging
 * stops). The chip alone gives 20 at most: it is hot for a moment and cools in a moment. 50 is never given: at that iOS shuts
 * itself off from its user. The kernel's own guards (B2LMali.cpp's clocks, the charger's) do not depend on any of this.
 */
#ifndef B2L_HEAT_H
#define B2L_HEAT_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_HEAT_LEVELS         4       /* 10, 20, 30, 40 */
#define B2L_HEAT_BATTERY_LESS   150     /* centidegrees under its trip before a level is left */
#define B2L_HEAT_CHIP_LESS      8       /* degrees */
#define B2L_HEAT_CHIP_READINGS  2       /* in a row over a trip: a burst is not heat */
#define B2L_HEAT_CALM_READINGS  6       /* in a row before a level is left: half a minute, two in the dark */
#define B2L_HEAT_LOST_READINGS  24      /* nothing measured for so long: nothing is known, and nothing is said */

static const int b2l_heat_battery[B2L_HEAT_LEVELS] = { 4100, 4300, 4500, 4700 };     /* centidegrees */
static const int b2l_heat_chip[2] = { 90, 96 };

struct b2l_heat {
	unsigned step;                  /* 0 to B2L_HEAT_LEVELS */
	unsigned chip_over, calm, lost;
};

/* One reading of each; -1 for a chip that did not answer. The level for iOS. */
static inline unsigned
b2l_heat_step(struct b2l_heat *h, bool battery_known, int battery_centi, int chip)
{
	unsigned up = 0, stay = 0, over = 0;

	if (!battery_known && chip < 0) {
		h->calm = 0;
		if (h->lost < B2L_HEAT_LOST_READINGS && ++h->lost == B2L_HEAT_LOST_READINGS) {
			h->step = 0;
		}
		return h->step * 10;
	}
	h->lost = 0;
	for (unsigned i = 0; i < 2 && chip >= 0; i++) {
		over = chip >= b2l_heat_chip[i] ? i + 1 : over;
		stay = chip > b2l_heat_chip[i] - B2L_HEAT_CHIP_LESS ? i + 1 : stay;
	}
	h->chip_over = over == 0 ? 0 : h->chip_over + (h->chip_over < B2L_HEAT_CHIP_READINGS);
	up = h->chip_over >= B2L_HEAT_CHIP_READINGS ? over : 0;
	for (unsigned i = 0; i < B2L_HEAT_LEVELS && battery_known; i++) {
		up = battery_centi >= b2l_heat_battery[i] && up < i + 1 ? i + 1 : up;
		stay = battery_centi > b2l_heat_battery[i] - B2L_HEAT_BATTERY_LESS && stay < i + 1 ? i + 1 : stay;
	}
	if (up > h->step) {
		h->step = up;
		h->calm = 0;
	} else if (stay >= h->step) {
		h->calm = 0;
	} else if (++h->calm >= B2L_HEAT_CALM_READINGS) {
		h->step--;                      /* one at a time */
		h->calm = 0;
	}
	return h->step * 10;
}

/* The dispatcher's calls: 0 how many values there are, 1 their names, 2 the values, fifteen words each. */
#define B2L_SMC_WORDS           15
#define B2L_SMC_LETTERS(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
#define B2L_SMC_LEVEL           B2L_SMC_LETTERS('m', 'T', 'P', 'L')

/* The sensors' values are 16.16. */
static inline int32_t
b2l_heat_fixed(int centi)
{
	return (int32_t)((int64_t)centi * 65536 / 100);
}
#endif
