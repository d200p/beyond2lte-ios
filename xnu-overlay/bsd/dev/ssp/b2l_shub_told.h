/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 171: what Samsung's driver tells the sensor hub at each start, and this port did not. Facts from LineageOS's beyond1lte
 * kernel (drivers/sensorhub/brcm: ssp.h's commands, factory/light_colorid.c's table for this family, factory/gyro_lsm6dsl.c,
 * factory/magnetic_common.c) and from this phone's boot line (androidboot.revision=26).
 *
 * No kernel types: tests/test_shub.py compiles this file as it is.
 */
#ifndef B2L_SHUB_TOLD_H
#define B2L_SHUB_TOLD_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SSP_SET_MAG_CAL         0x46    /* write 13: what the hub gave in its record 0x09 */
#define SSP_SET_LIGHT_COEF      0x49    /* write 28 */
#define SSP_GET_LIGHT_COEF      0x50    /* read 28 */
#define SSP_GET_PANEL_LEVEL     0x90    /* read 2: the mean of the picture above the light sensor, by the panel's own count */
#define SSP_PANEL_INFORMATION   0x91    /* write 8: s32 brightness, s32 the part of a picture's time the panel is dark, in 1/10000 */
#define SSP_PROX_THRESHOLD      0xF2    /* write 8, high byte first: high, low, high and low for the first look */

/* The light sensor's: red, green, blue, clear; the glass; the colour's temperature, factor and offset (table of 10/6/2019). */
static const int32_t b2l_shub_light_coef[7] = { -888, 217, -444, 1115, 3673, 1112, 1370 };
/* For a board of revision 25 and more: 0, 0 = the hub's own. */
static const uint8_t b2l_shub_prox_limits[8] = { 0, 0, 0, 0, 0x3f, 0xf0, 0, 0 };

static inline void
b2l_shub_coef_bytes(uint8_t out[28])
{
	for (unsigned i = 0; i < 28; i++) {
		out[i] = (uint8_t)((uint32_t)b2l_shub_light_coef[i / 4] >> (8 * (i % 4)));
	}
}

/*
 * What the hub learned of its gyroscope's zero and of the iron around its magnetometer. It says so when it knows better, forgets it
 * with its supply, and wants it back at each start; without it the compass has to be waved about and the horizon drifts. Kept here
 * for the hub's next start, and on the disk for the phone's.
 */
#define B2L_SHUB_CAL_PATH       "/usr/local/lib/.b2l-shub-cal"
#define B2L_SHUB_CAL_BYTES      40u     /* 8 name, 1 what there is, 12 gyroscope, 13 magnetometer, 2 nought, 4 sum */
#define B2L_SHUB_CAL_FIRST_MS   60000u          /* not in the start's rush */
#define B2L_SHUB_CAL_EVERY_MS   1800000u        /* and seldom: a compass learns all the time */
struct b2l_shub_cal {
	uint8_t gyro[12], mag[13];
	bool has_gyro, has_mag;
};

static inline bool
b2l_shub_cal_same(const uint8_t *a, const uint8_t *b, size_t n)
{
	uint8_t other = 0;

	for (size_t i = 0; i < n; i++) {
		other |= (uint8_t)(a[i] ^ b[i]);
	}
	return other == 0;
}

/* a record taken in; true: it says something new */
static inline bool
b2l_shub_cal_learn(uint8_t *mine, bool *has, const uint8_t *said, size_t n)
{
	if (said == NULL || (*has && b2l_shub_cal_same(mine, said, n))) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		mine[i] = said[i];
	}
	*has = true;
	return true;
}

static inline uint32_t
b2l_shub_cal_sum(const uint8_t *p, size_t n)
{
	uint32_t h = 2166136261u;

	for (size_t i = 0; i < n; i++) {
		h = (h ^ p[i]) * 16777619u;
	}
	return h;
}

static inline void
b2l_shub_cal_write(uint8_t out[B2L_SHUB_CAL_BYTES], const struct b2l_shub_cal *c)
{
	static const uint8_t name[8] = { 'B', '2', 'L', 'S', 'C', 'A', 'L', '1' };
	uint32_t sum;

	for (unsigned i = 0; i < 36; i++) {
		out[i] = i < 8 ? name[i] : i == 8 ? (uint8_t)((c->has_gyro ? 1 : 0) | (c->has_mag ? 2 : 0)) :
		    i < 21 ? (c->has_gyro ? c->gyro[i - 9] : 0) : i < 34 ? (c->has_mag ? c->mag[i - 21] : 0) : 0;
	}
	sum = b2l_shub_cal_sum(out, 36);
	for (unsigned i = 0; i < 4; i++) {
		out[36 + i] = (uint8_t)(sum >> (8 * i));
	}
}

/* a file of another length, name or sum is as good as none */
static inline bool
b2l_shub_cal_read(struct b2l_shub_cal *c, const uint8_t *p, size_t n)
{
	struct b2l_shub_cal in = { { 0 }, { 0 }, false, false };
	uint8_t again[B2L_SHUB_CAL_BYTES];

	if (n != B2L_SHUB_CAL_BYTES || (p[8] & ~3u) != 0) {
		return false;
	}
	in.has_gyro = (p[8] & 1) != 0;
	in.has_mag = (p[8] & 2) != 0;
	for (unsigned i = 0; i < 12; i++) {
		in.gyro[i] = p[9 + i];
	}
	for (unsigned i = 0; i < 13; i++) {
		in.mag[i] = p[21 + i];
	}
	b2l_shub_cal_write(again, &in);
	if (!b2l_shub_cal_same(again, p, B2L_SHUB_CAL_BYTES)) {
		return false;
	}
	*c = in;
	return true;
}

#endif
