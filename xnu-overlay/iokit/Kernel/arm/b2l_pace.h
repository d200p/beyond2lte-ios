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
 * What the panel itself showed (round 151). A picture that comes a refresh late may find the one before it still queued
 * (b2l_flip.h), and nobody sees that it was late; the classes above count it all the same. Here the panel's own refreshes
 * are counted between two pictures it was asked to show: one, and every refresh had a picture of its own; each one more
 * showed the last picture again. As above, a longer stop than B2L_PACE_STILL_NS is the screen at rest.
 */
struct b2l_pace_panel {
	uint64_t fresh, again;
};

/* since_ns: from one asking to the next. (The panel's refreshes are not counted while it is let show the same: b2l_still.h.) */
static inline void
b2l_pace_shown(struct b2l_pace_panel *p, uint32_t refreshes, uint64_t since_ns)
{
	if (refreshes != 0 && since_ns <= B2L_PACE_STILL_NS) {
		p->fresh++;
		p->again += refreshes - 1;
	}
}

/* Tenths of a new picture a second, on a panel that refreshes 60 times. */
static inline uint64_t
b2l_pace_seen10(uint64_t fresh, uint64_t again)
{
	return fresh + again == 0 ? 0 : (600 * fresh + (fresh + again) / 2) / (fresh + again);
}

/*
 * What a late picture was late for (round 144). The classes above count every gap under 250 ms as movement: a clock's
 * hand that moves twenty times a second, a finger that rests a moment, an animation whose app is slow to say what
 * comes next, all pull the figure down and no work on the drawing can mend them. The time from where the process that
 * shows the pictures begins one (b2l_pace_began) to its SwapEnd is the drawing's own. When that fits in a refresh, the
 * picture was begun late; when not, the GPU or the processor was.
 *
 * Round 159: a picture that takes 19 ms and comes 215 ms after the last one was not late for the processor, as boot 175's
 * log had it 5 to 14 times in every half minute: nobody had asked for it until then. When a refresh and more had gone by
 * before it was begun, it was begun late, however long it took.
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

/* gap_ns: from the last picture to this one. drawing_ns: 0 when no chain was queued for it. */
static inline unsigned
b2l_pace_cause(uint64_t gap_ns, uint64_t drawing_ns, uint64_t gpu_ns)
{
	return drawing_ns <= B2L_PACE_REFRESH_NS || gap_ns > drawing_ns + B2L_PACE_REFRESH_NS ? B2L_PACE_BEGUN_LATE :
	    2 * gpu_ns >= drawing_ns ? B2L_PACE_BY_GPU : B2L_PACE_BY_CPU;
}

/*
 * Round 170: was a picture begun late because a finger had just come to the glass, or left it? A list that is caught stands still
 * until the finger has moved a little, and the app has nothing new to say: no picture is missing. Boot 181, scrolling in Settings: 67
 * begun late in 24 gestures, and nobody could say whether anything was wrong. `at_ns`: when the finger came or left, 0 never;
 * it counts from a refresh before the gap to the end of it.
 */
static inline int
b2l_pace_finger(uint64_t now_ns, uint64_t gap_ns, uint64_t at_ns)
{
	return at_ns != 0 && at_ns <= now_ns && now_ns - at_ns <= gap_ns + B2L_PACE_REFRESH_NS;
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
