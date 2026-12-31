/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 176: the GPU's clock when it has little to do. Until then it ran at 702 MHz for any work at all: a film, a small thing
 * that turns, the camera's picture. This phone's own table (the firmware's): 702 MHz 662 mV, 572 631, 433 606; the same work costs a
 * tenth to a sixth less at the lower ones, and the clock that beats between two chains less than that again.
 *
 * What must not happen is a picture late for it. So never with a finger there or lately, nor with a car's picture being made; down a step
 * only after 0.8 s of little work, up to the top at once, in the middle of a picture that turns out heavy. What went up like that waits
 * twice as long before the next try. The work is counted as it would be at the top clock, which is on the safe side: a part of it waits for
 * the memory, whose clock does not change. Plain C, tests/test_gpu_ease.py. */
#ifndef B2L_GPU_EASE_H
#define B2L_GPU_EASE_H
#include <stdint.h>

#define B2L_EASE_STEPS          3u
#define B2L_EASE_WINDOW_NS      200000000ull
#define B2L_EASE_GAP_NS         100000000ull    /* nothing asked for this long: what was counted says nothing */
#define B2L_EASE_LOOKS          4u              /* windows of little work before a step down */
#define B2L_EASE_LOOKS_MOST     64u
#define B2L_EASE_BURST_NS       3500000ull      /* work over half the time: 7 ms without a pause. A picture that will not wait */
static const uint32_t b2l_ease_khz[B2L_EASE_STEPS] = { 702000, 572000, 433000 };
/* Round 177: the memory's clock beside each, as the stock kernel pairs them. At the lowest it still moves 21.6 GB a second; the display controller
 * reads 1.05 of them, and the stock kernel changes this clock under it all the time. */
static const uint32_t b2l_ease_memory_khz[B2L_EASE_STEPS] = { 2093000, 1794000, 1352000 };
static const uint32_t b2l_ease_most[B2L_EASE_STEPS] = { 1000, 300, 200 };      /* thousandths of the top clock's time, to be there */

struct b2l_gpu_ease {
	unsigned step;                  /* of b2l_ease_khz */
	unsigned quiet, looks;          /* windows that would do with less, and how many it takes */
	uint64_t from, at;              /* this window's start; the last chain's end */
	uint64_t work, debt;            /* ns at the top clock in this window; ns of work over half the time */
	uint64_t spent[B2L_EASE_STEPS]; /* ns by step, for the line in the log */
	unsigned bursts, downs;
};

static inline void
b2l_ease_top(struct b2l_gpu_ease *e, uint64_t now)
{
	e->step = e->quiet = 0;
	e->from = now;
	e->work = e->debt = 0;
}

/* A chain is over: when, how long it ran, at what clock (0: not known), and whether less is allowed at all. True: another step. */
static inline int
b2l_ease_ran(struct b2l_gpu_ease *e, uint64_t now, uint64_t ran, uint32_t khz, int may)
{
	const unsigned was = e->step;
	const uint64_t since = now > e->at ? now - e->at : 0;

	if (since < B2L_EASE_GAP_NS) {
		e->spent[was] += since;
	}
	e->at = now;
	if (!may || khz == 0) {
		b2l_ease_top(e, now);
		e->looks = B2L_EASE_LOOKS;
		return was != 0;
	}
	if (e->looks == 0) {
		e->looks = B2L_EASE_LOOKS;
	}
	if (since >= B2L_EASE_GAP_NS) {
		e->from = now - (ran < since ? ran : since);
		e->work = e->debt = 0;
	}
	e->debt = (e->debt > since / 2 ? e->debt - since / 2 : 0) + ran;
	e->work += ran * (khz < b2l_ease_khz[0] ? khz : b2l_ease_khz[0]) / b2l_ease_khz[0];
	if (was != 0 && e->debt > B2L_EASE_BURST_NS) {
		b2l_ease_top(e, now);
		e->looks = e->looks < B2L_EASE_LOOKS_MOST ? e->looks * 2 : B2L_EASE_LOOKS_MOST;
		e->bursts++;
		return 1;
	}
	if (now - e->from >= B2L_EASE_WINDOW_NS) {
		const uint64_t share = e->work * 1000 / (now - e->from);
		unsigned want = 0;

		for (unsigned i = 1; i < B2L_EASE_STEPS; i++) {
			want = share < b2l_ease_most[i] ? i : want;
		}
		e->from = now;
		e->work = 0;
		if (want < was) {
			b2l_ease_top(e, now);
		} else if (want == was) {
			e->quiet = 0;
		} else if (++e->quiet >= e->looks) {
			e->quiet = 0;
			e->step++;
			e->downs++;
		}
	}
	return e->step != was;
}
#endif
