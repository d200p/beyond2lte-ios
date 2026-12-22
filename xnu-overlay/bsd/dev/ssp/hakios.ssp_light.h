/*
 * hakios.ssp_light.h: the Galaxy S9's ambient light sensor, from the sensor hub's bytes to iOS's ambient light event.
 * Plain C with no kernel in it, so tools/shub_hid_test.c checks it on a computer.
 *
 * The hub's sample (SSP sensor 9, 18 bytes on the S9's firmware; 21 on the S10's, the first eight the same): u32 lux, s32 colour temperature in K, u16 r, g, b, w,
 * u8 integration time, u8 gain, little-endian. ssp_light_sample() puts lux in v[0] (a lux above 2^31 becomes a
 * negative int32, which shub_hid_lux() refuses) and the colour temperature in v[1]; the rest is not used.
 *
 * The event (the fork's SweetHIDSensors.cpp, shub_hid=0x10): Apple's vendor page 0xFF00, usage 0x04, event type 12.
 * Valid: 0..SHUB_HID_LUX_MAX lux. Sent on the first valid sample, then on a change of more than 5 % or more than 2 lux
 * (so above 40 lux any change of 3 lux, and out of darkness any light), or once a second: iOS 16.5's
 * userland/src/inject.c did the same (CoreBrightness follows the events and asks for the last one).
 *
 * SPDX-License-Identifier: MIT-0
 */
#ifndef HAKIOS_SSP_LIGHT_H
#define HAKIOS_SSP_LIGHT_H

#include <stdbool.h>
#include <stdint.h>
#include "hakios.ssp_bytes.h"

#define SHUB_HID_USAGE_AMBIENT_LIGHT    0x04
#define SHUB_HID_LUX_MAX                200000u /* sunlight is about 100000 lux; above this the reading is not light */
#define SHUB_HID_CCT_MIN                1000    /* K; outside this the colour temperature is not reported (0) */
#define SHUB_HID_CCT_MAX                20000
#define SHUB_HID_ALS_EVERY_US           1000000u

/* the hub's sample: v[0] lux, v[1] the colour temperature */
static inline void
ssp_light_sample(const uint8_t *d, int32_t v[4])
{
	v[0] = (int32_t)ssp_u32(d);
	v[1] = (int32_t)ssp_u32(d + 4);
}

/* lux from the hub's v[0]; false: not a reading (a negative int32 is an unsigned value above any light) */
static inline bool
shub_hid_lux(int32_t v0, uint32_t *lux)
{
	if (v0 < 0 || (uint32_t)v0 > SHUB_HID_LUX_MAX) {
		return false;
	}
	*lux = (uint32_t)v0;
	return true;
}

/* the colour temperature in K, or 0 when the hub's v[1] is outside SHUB_HID_CCT_MIN..MAX (not reported) */
static inline uint32_t
shub_hid_cct(int32_t v1)
{
	return (v1 >= SHUB_HID_CCT_MIN && v1 <= SHUB_HID_CCT_MAX) ? (uint32_t)v1 : 0;
}

struct shub_hid_als {
	bool have;              /* an event was sent (and is the service's last) */
	uint32_t lux;           /* the last one sent */
	uint64_t at_us;         /* when */
};

/* whether a valid `lux` at `now_us` is to be sent */
static inline bool
shub_hid_als_due(const struct shub_hid_als *a, uint32_t lux, uint64_t now_us)
{
	uint32_t diff;

	if (!a->have) {
		return true;
	}
	diff = lux > a->lux ? lux - a->lux : a->lux - lux;
	return (uint64_t)diff * 20 > a->lux || diff > 2 || now_us - a->at_us >= SHUB_HID_ALS_EVERY_US;
}

static inline void
shub_hid_als_sent(struct shub_hid_als *a, uint32_t lux, uint64_t now_us)
{
	a->have = true;
	a->lux = lux;
	a->at_us = now_us;
}

#endif /* HAKIOS_SSP_LIGHT_H */
