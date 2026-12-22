/*
 * hakios.ssp_bytes.h: the sensor hub's little-endian fields, for the headers of its sensors (hakios.ssp_motion.h,
 * hakios.ssp_mag.h, hakios.ssp_baro.h, hakios.ssp_light.h, hakios.ssp_prox.h). Plain C; the same reads as
 * hakios.bcm_shub.h's shub_le16() and shub_le32(), which the sensors' headers do not include because the iOS 27 tree
 * also takes them into iokit/Kernel/arm/hid/, where nothing else of the hub's is.
 *
 * SPDX-License-Identifier: MIT-0
 */
#ifndef HAKIOS_SSP_BYTES_H
#define HAKIOS_SSP_BYTES_H

#include <stdint.h>

static inline uint16_t
ssp_u16(const uint8_t *d)
{
	return (uint16_t)(d[0] | d[1] << 8);
}

static inline uint32_t
ssp_u32(const uint8_t *d)
{
	return (uint32_t)d[0] | (uint32_t)d[1] << 8 | (uint32_t)d[2] << 16 | (uint32_t)d[3] << 24;
}

#endif /* HAKIOS_SSP_BYTES_H */
