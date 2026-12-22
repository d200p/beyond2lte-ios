/*
 * hakios.ssp_prox.h: the Galaxy S9's proximity sensor, from the sensor hub's bytes to iOS's proximity event. Plain C
 * with no kernel in it, so tools/shub_hid_test.c checks it on a computer.
 *
 * The hub's sample (SSP sensor 7, 3 bytes; 7 on the S10's firmware, the first three the same): u8 1 when something is near, 0 when not; u16 the ADC's reading,
 * little-endian. ssp_prox_sample() puts them in v[0] and v[1].
 *
 * The event (the fork's SweetHIDSensors.cpp, shub_hid=0x20): Apple's vendor page 0xFF00, usage 0x08, event type 14.
 * Near sets the Receiver bit (0x40) of the detection mask; a byte other than 0 or 1 is not a reading. Sent on a change
 * only.
 *
 * SPDX-License-Identifier: MIT-0
 */
#ifndef HAKIOS_SSP_PROX_H
#define HAKIOS_SSP_PROX_H

#include <stdbool.h>
#include <stdint.h>
#include "hakios.ssp_bytes.h"

#define SHUB_HID_USAGE_PROXIMITY        0x08
#define SHUB_HID_PROX_RECEIVER          0x40u   /* kIOHIDProximityDetectionReceiver */

/* the hub's sample: v[0] near (1) or not (0), v[1] the ADC */
static inline void
ssp_prox_sample(const uint8_t *d, int32_t v[4])
{
	v[0] = d[0];
	v[1] = ssp_u16(d + 1);
}

/* the detection mask from the hub's v[0]; false: neither near nor far */
static inline bool
shub_hid_proximity(int32_t v0, uint32_t *mask)
{
	if (v0 != 0 && v0 != 1) {
		return false;
	}
	*mask = v0 ? SHUB_HID_PROX_RECEIVER : 0;
	return true;
}

struct shub_hid_prox {
	bool have;
	uint32_t mask;
};

static inline bool
shub_hid_prox_due(const struct shub_hid_prox *p, uint32_t mask)
{
	return !p->have || p->mask != mask;
}

static inline void
shub_hid_prox_sent(struct shub_hid_prox *p, uint32_t mask)
{
	p->have = true;
	p->mask = mask;
}

#endif /* HAKIOS_SSP_PROX_H */
