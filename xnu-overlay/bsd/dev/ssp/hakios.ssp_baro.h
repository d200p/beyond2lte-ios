/*
 * hakios.ssp_baro.h: the Galaxy S9's barometer, the whole way from the sensor hub's bytes to the event iOS reads.
 * Plain C with no kernel in it and no floating point, so tools/shub_hid_test.c checks every step on a computer against
 * lines the hub really logged (tools/shub-hid/recorded.txt).
 *
 * 1. The hub's sample (SSP sensor 5, 6 bytes): s32 pressure, s16 temperature, little-endian. ssp_baro_sample() puts
 *    them in the sample's v[0] and v[1] (sys/hakios.sensors.h).
 * 2. Compensation: none here. The pressure is already corrected for temperature by the hub: every one of its own
 *    "Sensor_Baro-<raw>,<hPa>" log lines agrees with raw / 4096 to the hundredth (shub_hid_hpa_centi()). The
 *    temperature's unit is not known and nothing uses it.
 * 3. The unit: raw is 1/4096 hPa. Valid: SHUB_HID_HPA_MIN..MAX hPa; anything else is not a reading and gives no event.
 * 4. The event (the fork's SweetHIDSensors.cpp, shub_hid=0x80): HID sensor page 0x20, usage 0x31 (atmospheric
 *    pressure), event type 31, its level the pressure in kPa as 16.16 (shub_hid_pressure()): raw / 4096 / 10 * 65536
 *    = raw * 8 / 5, rounded. A 1013.25 hPa sea-level reading is 101.325 kPa. iOS 27's reader is locationd's
 *    CLPressure: it opens page 0x20 / usage 0x31, takes the event's level as a float and uses it as kilopascals (the
 *    same buffers its other sources fill in kPa; CoreMotion's CMAltitudeData.pressure is kPa).
 *
 * SPDX-License-Identifier: MIT-0
 */
#ifndef HAKIOS_SSP_BARO_H
#define HAKIOS_SSP_BARO_H

#include <stdbool.h>
#include <stdint.h>
#include "hakios.ssp_bytes.h"

#define SHUB_HID_PAGE_SENSOR            0x20    /* the barometer's page and usage: what locationd opens (above) */
#define SHUB_HID_USAGE_PRESSURE         0x31
#define SHUB_HID_HPA_MIN                300     /* lower than anywhere a phone is carried (Everest's top: ~330) */
#define SHUB_HID_HPA_MAX                1100

/* the hub's sample: v[0] the pressure in 1/4096 hPa, v[1] the temperature (unit unknown) */
static inline void
ssp_baro_sample(const uint8_t *d, int32_t v[4])
{
	v[0] = (int32_t)ssp_u32(d);
	v[1] = (int16_t)ssp_u16(d + 4);
}

/* hundredths of a hPa, rounded: what the hub prints after "Sensor_Baro-<raw>," */
static inline int32_t
shub_hid_hpa_centi(int32_t raw)
{
	return (int32_t)(((int64_t)raw * 100 + 2048) / 4096);
}

/* the event's level: the pressure in kPa, 16.16 (raw / 40960 * 65536 = raw * 8 / 5, rounded); false: outside
 * SHUB_HID_HPA_MIN..MAX hPa, which also keeps raw * 8 far inside an int32 */
static inline bool
shub_hid_pressure(int32_t raw, int32_t *kpa_fixed)
{
	if (raw < SHUB_HID_HPA_MIN * 4096 || raw > SHUB_HID_HPA_MAX * 4096) {
		return false;
	}
	*kpa_fixed = (raw * 8 + 2) / 5;
	return true;
}

#endif /* HAKIOS_SSP_BARO_H */
