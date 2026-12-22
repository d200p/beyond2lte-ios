/*
 * hakios.ssp_mag.h: the Galaxy S9's magnetometer, from the sensor hub's bytes to iOS's compass event. Plain C with no
 * kernel in it, so tools/shub_hid_test.c checks it on a computer.
 *
 * The hub's sample (SSP sensor 4, 8 bytes on the S9's firmware): s16 x, y, z, little-endian, calibrated counts; u8 the
 * accuracy, 0-3; u8 an overflow flag, not used. ssp_mag_sample() puts the counts in v[0..2] and the accuracy in v[3].
 *
 * The event (the fork's SweetHIDSensors.cpp, shub_hid=0x40): Apple's vendor page 0xFF00, usage 0x0A, event type 21,
 * the field in uT as 16.16. A count is 0.015 uT: inferred, not measured with a reference. The recorded console line
 * (x 1870 y 333 z -3079) gives 54.3 uT, inside the earth's 25-65 uT; 16.5's notes had 3404 counts, 51 uT. At 0.15 uT a
 * count (the AK09916's own step) the same line would be 543 uT, which no place on earth has.
 *
 * SPDX-License-Identifier: MIT-0
 */
#ifndef HAKIOS_SSP_MAG_H
#define HAKIOS_SSP_MAG_H

#include <stdbool.h>
#include <stdint.h>
#include "hakios.ssp_bytes.h"

#define SHUB_HID_USAGE_COMPASS          0x0A
#define SHUB_HID_MAG_UT_MAX             4900    /* the magnetometer's own full range is about +-4900 uT */
#define SHUB_HID_MAG_ACCURACY_MAX       3

/* the hub's sample: v[0..2] the counts, v[3] the accuracy */
static inline void
ssp_mag_sample(const uint8_t *d, int32_t v[4])
{
	v[0] = (int16_t)ssp_u16(d);
	v[1] = (int16_t)ssp_u16(d + 2);
	v[2] = (int16_t)ssp_u16(d + 4);
	v[3] = d[6];
}

/* one axis: counts * 0.015 uT in 16.16 (0.015 * 65536 = 983.04), rounded toward zero */
static inline int32_t
shub_hid_mag_fixed(int32_t count)
{
	return (int32_t)((int64_t)count * 98304 / 100);
}

/* v[0..2] counts, v[3] the accuracy; false: an axis beyond the chip's range or an accuracy that is not 0-3 */
static inline bool
shub_hid_mag(const int32_t v[4], int32_t ut_fixed[3], uint32_t *accuracy)
{
	for (int i = 0; i < 3; i++) {
		int64_t c = v[i] < 0 ? -(int64_t)v[i] : (int64_t)v[i];

		if (c * 15 > (int64_t)SHUB_HID_MAG_UT_MAX * 1000) {
			return false;
		}
	}
	if (v[3] < 0 || v[3] > SHUB_HID_MAG_ACCURACY_MAX) {
		return false;
	}
	for (int i = 0; i < 3; i++) {
		ut_fixed[i] = shub_hid_mag_fixed(v[i]);
	}
	*accuracy = (uint32_t)v[3];
	return true;
}

#endif /* HAKIOS_SSP_MAG_H */
