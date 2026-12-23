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

/*
 * What a late picture was late for (round 144). The classes above count every gap under 250 ms as movement: a clock's
 * hand that moves twenty times a second, a finger that rests a moment, an animation whose app is slow to say what
 * comes next, all pull the figure down and no work on the drawing can mend them. The time from where the process that
 * shows the pictures begins one (b2l_pace_began) to its SwapEnd is the drawing's own. When that fits in a refresh, the
 * picture was begun late; when not, the GPU or the processor was.
 */
#define B2L_PACE_REFRESH_NS 16666667ull

enum { B2L_PACE_BEGUN_LATE, B2L_PACE_BY_GPU, B2L_PACE_BY_CPU, B2L_PACE_CAUSES };

/* A picture begins when iOS asks for the page it is going to draw into (SwapWait), then it is encoded, and only then does
 * its first chain come: counted from that chain, a picture of 18 ms of which 3 are encoding would pass for one begun
 * late. An asking more than a refresh before the chain was not for this picture, or nothing was drawn then. */
static inline uint64_t
b2l_pace_began(uint64_t asked_ns, uint64_t chain_ns)
{
	return asked_ns != 0 && asked_ns < chain_ns && chain_ns - asked_ns <= B2L_PACE_REFRESH_NS ? asked_ns : chain_ns;
}

/* drawing_ns: 0 when no chain was queued for it. */
static inline unsigned
b2l_pace_cause(uint64_t drawing_ns, uint64_t gpu_ns)
{
	return drawing_ns <= B2L_PACE_REFRESH_NS ? B2L_PACE_BEGUN_LATE : 2 * gpu_ns >= drawing_ns ? B2L_PACE_BY_GPU : B2L_PACE_BY_CPU;
}

/* A late picture in one word, the longest gap the largest: milliseconds of the gap, of the drawing and of the GPU, and
 * the chains. */
static inline uint64_t
b2l_pace_pack(uint64_t gap_ns, uint64_t drawing_ns, uint64_t gpu_ns, uint64_t chains)
{
	const uint64_t ms[3] = { gap_ns / 1000000, drawing_ns / 1000000, gpu_ns / 1000000 };

	return (ms[0] < 0xffff ? ms[0] : 0xffff) << 48 | (ms[1] < 0xffff ? ms[1] : 0xffff) << 32 |
	    (ms[2] < 0xffff ? ms[2] : 0xffff) << 16 | (chains < 0xffff ? chains : 0xffff);
}

#endif
