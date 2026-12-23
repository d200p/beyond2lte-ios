/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 144: when to ask ACPM again after a reply that did not come.
 *
 * One lost reply used to end the port's clock management until the next start:
 * the GPU stayed at the clock it had, and so did the CPUs, whose thread ended,
 * with nobody left to bring them down when the phone gets hot. A lost reply
 * says little about the next one. The questions go on after a pause that
 * doubles each time (a question that is not answered holds the GPU's lock for
 * 50 ms, so not at every job), and end only after B2L_ASK_LOST_MAX in a row.
 * Plain C over nanoseconds: B2LMali.cpp uses it, tests/test_mali_ask.py runs it.
 */
#ifndef B2L_MALI_ASK_H
#define B2L_MALI_ASK_H

#include <stdint.h>

#define B2L_ASK_LOST_MAX        8u
#define B2L_ASK_PAUSE_NS        1000000000ull   /* after the first; then 2, 4 ... 64 s */

struct b2l_ask {
	uint32_t lost;          /* in a row */
	uint64_t again_ns;      /* not before this */
};

/* Eight lost in a row: nobody is there. */
static inline int
b2l_ask_over(const struct b2l_ask *a)
{
	return a->lost >= B2L_ASK_LOST_MAX;
}

static inline int
b2l_ask_due(const struct b2l_ask *a, uint64_t now_ns)
{
	return !b2l_ask_over(a) && now_ns >= a->again_ns;
}

/* What became of a question. Returns `answered`. */
static inline int
b2l_ask_heard(struct b2l_ask *a, int answered, uint64_t now_ns)
{
	if (answered) {
		a->lost = 0;
		a->again_ns = 0;
	} else if (!b2l_ask_over(a)) {
		a->again_ns = now_ns + (B2L_ASK_PAUSE_NS << a->lost);
		a->lost++;
	}
	return answered;
}

#endif /* B2L_MALI_ASK_H */
