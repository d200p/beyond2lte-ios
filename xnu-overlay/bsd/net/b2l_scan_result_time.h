/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 132: when a network of a scan's result was heard.
 *
 * Boot 132, in the car: with the primary channel right (round 131) iOS still dropped every result of its scans for
 * CarPlay's network, 77 times, and never asked for a join. Read in iOS 27.2.1's own code:
 *
 *   - a scan's result has, after its elements, 64 bits at 0x8d0 that the Wi-Fi framework hands on untouched as the
 *     result's timestamp; this port gave zeroes there;
 *   - the Wi-Fi daemon's library takes that number as nanoseconds of the clock that keeps counting through sleep
 *     (userland's CLOCK_MONOTONIC_RAW): a result's age is that clock now less the timestamp;
 *   - an auto-join scan keeps a result only if its timestamp is not before the moment the scan was asked for, and
 *     a look into what an earlier scan heard keeps it only if its age is not above the one allowed. With a
 *     timestamp of zero every network was heard "at boot": too old for both, whatever its channel and signal.
 *     A scan for Settings' list has neither limit, which is why the list was always full.
 *
 * So each network carries the moment it was last heard, and the result gives it where iOS reads it, with the age
 * in milliseconds (0x84, which was always 0) worked out from the same two numbers.
 *
 * Nothing but C's own types: the host test (tests/test_wifi_result_time.py) compiles this file as it is.
 */
#ifndef B2L_SCAN_RESULT_TIME_H
#define B2L_SCAN_RESULT_TIME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* where the timestamp is in a scan's result, and how long that is: iOS 26 asks for 2272 bytes, 27 for 2280 */
#define B2L_SCAN_RESULT_TIMESTAMP_AT    0x8d0u
#define B2L_SCAN_RESULT_TIMESTAMP_END   0x8d8u

/*
 * The moment to give for a network: when it was heard, or now for one whose moment is not known (the network that
 * is joined is heard all the time) or lies ahead of the clock (never, with one clock; not given to iOS if so).
 */
static inline uint64_t
b2l_scan_result_heard(uint64_t now_ns, uint64_t heard_ns)
{
	return heard_ns == 0 || heard_ns > now_ns ? now_ns : heard_ns;
}

/* How long ago that was, in milliseconds; a network not heard for 49 days stays at the most the field holds. */
static inline uint32_t
b2l_scan_result_age_ms(uint64_t now_ns, uint64_t heard_ns)
{
	const uint64_t ms = (now_ns - b2l_scan_result_heard(now_ns, heard_ns)) / 1000000u;

	return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

/*
 * The timestamp into a result of `size` bytes, low byte first. false: the caller's result is the short one of
 * older systems, which has no such field, and nothing is written.
 */
static inline bool
b2l_scan_result_stamp(uint8_t *result, size_t size, uint64_t heard_ns)
{
	if (result == NULL || size < B2L_SCAN_RESULT_TIMESTAMP_END) {
		return false;
	}
	for (unsigned i = 0; i < 8; i++) {
		result[B2L_SCAN_RESULT_TIMESTAMP_AT + i] = (uint8_t)(heard_ns >> (8 * i));
	}
	return true;
}

#endif /* B2L_SCAN_RESULT_TIME_H */
