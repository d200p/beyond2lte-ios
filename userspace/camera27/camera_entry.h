/* SPDX-License-Identifier: MIT-0 */
/*
 * camera_entry.h (S10 port, round 149): is a function of the shared cache the one known here, by its first instructions?
 *
 * The words written down beside a hook are the file's. In memory they are not always those: the kernel turns the cache's
 * arm64e code into plain arm64 as it brings a page in, and pacibsp, the first word of nearly every function, becomes a nop.
 * Boot 157: neither VideoToolbox's transfer nor Quagga's reader was taken for 24B156's (d503201f where d503237f was
 * written), so no photograph was scaled here and no code was read. The two words count as one, as in b2l-gpu.c.
 */
#ifndef CAMERA_ENTRY_H
#define CAMERA_ENTRY_H

#include <stdbool.h>
#include <stdint.h>

#define CE_PACIBSP      0xd503237fu
#define CE_NOP          0xd503201fu

static inline bool
camera_entry_is(const uint32_t *at, const uint32_t want[4])
{
	for (int i = 0; i < 4; i++) {
		const uint32_t a = at[i] == CE_PACIBSP ? CE_NOP : at[i], w = want[i] == CE_PACIBSP ? CE_NOP : want[i];

		if (a != w) {
			return false;
		}
	}
	return true;
}

#endif /* CAMERA_ENTRY_H */
