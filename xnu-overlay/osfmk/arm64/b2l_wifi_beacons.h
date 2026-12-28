/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 171: fewer of the network's beacons in the dark, and what the chip says of its own rest (b2l_wifi_diag.c).
 *
 * A radio that may sleep still wakes for every beacon that announces frames for everybody (the DTIM): with a router that makes each one
 * such, ten times a second, all night. The stock driver tells the chip, with the display off, how many of them it may leave out, by a
 * plain sum: half a second over the time between two. Here a third of a second: what is sent to everybody goes out right after such a
 * beacon and once, and among it are the questions "who has this address?" that a router asks before it hands a message over; three
 * tries a second apart are heard with one in three and are often not with one in five.
 *
 * The chip's own account ("pwrstats", version 2): records of a type and a length (its upper four bits are not the length's), each on
 * four bytes. Type 6 is about its link and its deep sleep, 32 words.
 *
 * The names and the numbers are Broadcom's published driver's (GPL: facts only). Nothing but C's own types: tests/test_wifi_beacons.py.
 */
#ifndef B2L_WIFI_BEACONS_H
#define B2L_WIFI_BEACONS_H

#include <stdint.h>

#define B2L_BEACONS_APART_MS    310u

/* How many of the network's DTIMs are one heard; 0: its numbers make no sense, nothing is to be told. (A beacon's unit is 1.024 ms.) */
static inline uint32_t
b2l_wifi_dtims_apart(uint32_t beacon, uint32_t dtim)
{
	if (beacon < 20 || beacon > 2000 || dtim < 1 || dtim > 20) {
		return 0;
	}
	const uint32_t n = B2L_BEACONS_APART_MS / (beacon * dtim * 1024 / 1000);
	return n != 0 ? n : 1;
}

struct b2l_wifi_rest_account {
	uint32_t sleeps, asleep_ms;             /* the chip's deep sleep */
	uint32_t l12_ms, l1_ms, l0_ms;          /* its link */
	uint32_t active_ms, d3_ms;
};

/* 0 when the answer is not one, or has no such record. */
static inline int
b2l_wifi_rest_read(const uint8_t *a, unsigned bytes, struct b2l_wifi_rest_account *out)
{
	unsigned at = 4;

	if (a == 0 || bytes < 8 || (a[0] | a[1] << 8) != 2) {
		return 0;
	}
	const unsigned all = (unsigned)(a[2] | a[3] << 8);
	if (all < bytes) {
		bytes = all;
	}
	while (at + 4 <= bytes) {
		const unsigned type = (unsigned)(a[at] | a[at + 1] << 8), length = (unsigned)(a[at + 2] | a[at + 3] << 8) & 0xfffu;
		if (length < 4 || length > bytes - at) {
			return 0;
		}
		if (type == 6 && length >= 4 + 28 * 4) {
			uint32_t w[28];
			for (unsigned i = 0; i < 28; i++) {
				const uint8_t *p = a + at + 4 + 4 * i;
				w[i] = p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24;
			}
			*out = (struct b2l_wifi_rest_account){ .sleeps = w[26], .asleep_ms = w[27], .l12_ms = w[14] / 1000, .l1_ms = w[10] / 1000,
				                               .l0_ms = w[8] / 1000, .active_ms = w[4], .d3_ms = w[5] };
			return 1;
		}
		at += (length + 3) & ~3u;
	}
	return 0;
}

#endif
