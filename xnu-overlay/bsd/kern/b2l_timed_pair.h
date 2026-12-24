/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 149: may timed go on from the pair (its clock, the date) that it kept on the disk at the last start?
 *
 * On an iPhone that clock is the power chip's counter, which goes on through a restart: timed reads its file, knows the
 * time at once and nobody asks again. Here the clock began again with each start, so the file was emptied each time
 * (round 145), and without a network iOS had a date but no time it was sure of: in boot 157, away from home, locationd
 * asked timed for it once a second for 3 h 48 min with the display off, 26265 times, each a wake of the phone.
 *
 * kern.monotonicclock_usecs counts from the S2MPS19's clock now, which goes on with the phone off. That clock is set
 * when iOS finds it wrong, which moves the next start's count: a mark on the disk says so, and the file is emptied that
 * once. And a pair of a kernel that counted from the start says a few hundred seconds: this looks for the time of the
 * pair in the file (a binary property list, TMLastRtcTime) and takes it only from the same count, not after now and not
 * older than most of a year.
 *
 * Pure: the bytes and the count are given. Nothing outside the bytes is read, whatever they say.
 */
#ifndef B2L_TIMED_PAIR_H
#define B2L_TIMED_PAIR_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define B2L_TIMED_FILE_MOST     4096u           /* it is 1084 bytes */
#define B2L_TIMED_KEY           "TMLastRtcTime"
#define B2L_TIMED_OLDEST_S      (300u * 86400u)

/* The big-endian number of SIZE bytes at AT, which the caller has found to be inside. */
static inline uint64_t
b2l_pl_number(const uint8_t bytes[B2L_TIMED_FILE_MOST], uint64_t at, unsigned size)
{
	uint64_t v = 0;

	for (unsigned i = 0; i < size; i++) {
		v = v << 8 | bytes[at + i];
	}
	return v;
}

/* The whole seconds of a double, from its bits (the kernel uses no floating point); 0 for a negative one or less than 1. */
static inline uint64_t
b2l_double_seconds(uint64_t bits)
{
	const int64_t exponent = (int64_t)(bits >> 52 & 0x7ff) - 1023;

	if (bits >> 63 != 0 || exponent < 0) {
		return 0;
	}
	return exponent > 52 ? UINT64_MAX : ((bits & ((1ull << 52) - 1)) | 1ull << 52) >> (52 - exponent);
}

/* The seconds the property list of N bytes has under TMLastRtcTime; 0 when it is none, or has none. */
static inline uint64_t
b2l_timed_pair_seconds(const uint8_t bytes[B2L_TIMED_FILE_MOST], size_t n)
{
	const size_t len = sizeof(B2L_TIMED_KEY) - 1;

	if (n < 8 + 32 || n > B2L_TIMED_FILE_MOST || memcmp(bytes, "bplist00", 8) != 0) {
		return 0;
	}
	const uint64_t end = n - 32;                    /* where the trailer begins */
	const unsigned wide = bytes[end + 6], ref = bytes[end + 7];
	const uint64_t count = b2l_pl_number(bytes, end + 8, 8), top = b2l_pl_number(bytes, end + 16, 8);
	const uint64_t table = b2l_pl_number(bytes, end + 24, 8);
	if (wide < 1 || wide > 8 || ref < 1 || ref > 8 || top >= count || count > n || table > end || count * wide > end - table) {
		return 0;
	}
	const uint64_t dict = b2l_pl_number(bytes, table + top * wide, wide);
	if (dict >= table || bytes[dict] >> 4 != 0xd || (bytes[dict] & 0xf) == 0xf) {   /* (fifteen names and more: not timed's) */
		return 0;
	}
	const uint64_t names = bytes[dict] & 0xf, refs = dict + 1;
	if (2 * names * ref > table - refs) {
		return 0;
	}
	for (uint64_t k = 0; k < names; k++) {
		const uint64_t name = b2l_pl_number(bytes, refs + k * ref, ref);
		const uint64_t value = b2l_pl_number(bytes, refs + (names + k) * ref, ref);
		if (name >= count || value >= count) {
			return 0;
		}
		const uint64_t text = b2l_pl_number(bytes, table + name * wide, wide);
		const uint64_t real = b2l_pl_number(bytes, table + value * wide, wide);
		if (text >= table || real >= table) {
			return 0;
		}
		if (table - text > len && bytes[text] == (0x50 | len) && memcmp(bytes + text + 1, B2L_TIMED_KEY, len) == 0) {
			return table - real > 8 && bytes[real] == 0x23 ? b2l_double_seconds(b2l_pl_number(bytes, real + 1, 8)) : 0;
		}
	}
	return 0;
}

/* Is a pair made at THEN one of the count that is at NOW? */
static inline bool
b2l_timed_pair_good(uint64_t then, uint64_t now)
{
	return then != 0 && then <= now && now - then < B2L_TIMED_OLDEST_S;
}
#endif
