/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * How evenly pictures reach the panel (round 139).
 *
 * "swaps" in B2L FRAMES counts the pictures of 30 s, the still moments between
 * two gestures included: boot 142's best line was 54 a second and its middle
 * one 22, and nothing said how many a second an animation had while it moved.
 * Here every gap between two pictures falls in a class by the refreshes of a
 * 60 Hz panel it took; one longer than B2L_PACE_STILL_NS is the screen at
 * rest and counts for nothing. Tested on the host by tests/test_pace.py.
 */
#ifndef B2L_PACE_H
#define B2L_PACE_H

#include <stdint.h>

#define B2L_PACE_STILL_NS 250000000ull

/* on time; one refresh late; two or three late; more than that; the screen at rest */
enum { B2L_PACE_ON_TIME, B2L_PACE_ONE_LATE, B2L_PACE_FEW_LATE, B2L_PACE_STUCK, B2L_PACE_CLASSES, B2L_PACE_STILL = B2L_PACE_CLASSES };

/* The class of a gap: a refresh is 16.67 ms, and a picture shown n refreshes after the last may come half a one
 * earlier or later than that. */
static inline unsigned
b2l_pace_class(uint64_t gap_ns)
{
	return gap_ns < 25000000ull ? B2L_PACE_ON_TIME : gap_ns < 41666667ull ? B2L_PACE_ONE_LATE :
	    gap_ns < 75000000ull ? B2L_PACE_FEW_LATE : gap_ns <= B2L_PACE_STILL_NS ? B2L_PACE_STUCK : B2L_PACE_STILL;
}

/* Tenths of a picture a second over the time something moved. */
static inline uint64_t
b2l_pace_rate10(uint64_t pictures, uint64_t moving_ns)
{
	return moving_ns == 0 ? 0 : (pictures * 10000000000ull + moving_ns / 2) / moving_ns;
}

#endif
