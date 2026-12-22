/*
 * hakios.ssp_motion.h: the Galaxy S9's accelerometer and gyroscope, from the sensor hub's bytes to the counts that
 * /dev/hakios-sensors and the HID tap carry (sys/hakios.sensors.h), and what a count is. Plain C with no kernel in it,
 * so tools/shub_hid_test.c checks it on a computer.
 *
 *   accelerometer  SSP sensor 0, 6 bytes: s16 x, y, z, little-endian, in Android's axes (the hub turns the chip's axes
 *                  into them with the position it is sent when SSP starts). 32768 counts are the range in g: the
 *                  range the hub reports when SSP starts, 8 if it reported none, so at 8 g a count is 1/4096 g.
 *                  The sample's v[0..2] are the counts and its scale the range.
 *   gyroscope      SSP sensor 1, 12 bytes: s32 x, y, z, little-endian. A count is a thousandth of the chip's 35 mdps
 *                  step at its 1000 dps range, so 28571 counts are a degree a second (the hub's own log lines give
 *                  both: "Sensor_Gyro" in steps and rad/s, "SSP Gyro Send" in counts). v[0..2] are the counts.
 *
 * SPDX-License-Identifier: MIT-0
 */
#ifndef HAKIOS_SSP_MOTION_H
#define HAKIOS_SSP_MOTION_H

#include <stdint.h>
#include "hakios.ssp_bytes.h"

#define SSP_ACCEL_RANGE_DEFAULT         8       /* g, when the hub reported no range */
#define SSP_ACCEL_COUNTS_FULL           32768   /* counts that are the whole range */
#define SSP_GRAVITY_MM_S2               9807
#define SSP_GYRO_STEP_MDPS              35      /* the chip's step at 1000 dps; a count is a thousandth of it */

/* the accelerometer's sample: v[0..2] the counts */
static inline void
ssp_accel_sample(const uint8_t *d, int32_t v[4])
{
	v[0] = (int16_t)ssp_u16(d);
	v[1] = (int16_t)ssp_u16(d + 2);
	v[2] = (int16_t)ssp_u16(d + 4);
}

/* counts at a range of `range_g` in mm/s2 */
static inline int64_t
ssp_accel_mm_s2(int64_t counts, int32_t range_g)
{
	return counts * SSP_GRAVITY_MM_S2 * range_g / SSP_ACCEL_COUNTS_FULL;
}

/* the gyroscope's sample: v[0..2] the counts */
static inline void
ssp_gyro_sample(const uint8_t *d, int32_t v[4])
{
	v[0] = (int32_t)ssp_u32(d);
	v[1] = (int32_t)ssp_u32(d + 4);
	v[2] = (int32_t)ssp_u32(d + 8);
}

/* the gyroscope's counts in mdps (thousandths of a degree a second) */
static inline int64_t
ssp_gyro_mdps(int64_t counts)
{
	return counts * SSP_GYRO_STEP_MDPS / 1000;
}

/* a sum of counts x ms (a turn in the hub's units) in thousandths of a degree */
static inline int64_t
ssp_gyro_mdeg(int64_t count_ms)
{
	return count_ms * SSP_GYRO_STEP_MDPS / 1000000;
}

#endif /* HAKIOS_SSP_MOTION_H */
