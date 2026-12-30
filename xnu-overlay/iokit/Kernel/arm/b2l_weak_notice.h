/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 175, asked for by the phone's owner: a notice on the display when the processors are slowed because the cell is about to
 * give way (b2l_battery_model.h, b2l_battery_weak_step: 2). iOS has notices of its own for 20 and 10 percent left; for a voltage
 * that falls at 26 percent it has none, and a phone that is slow all of a sudden looks broken.
 *
 * When: with the display on, once for each time it happens, and no more than every half hour, since a worn cell comes and
 * goes. One that happens in the dark is told when the display comes on, if it still holds then.
 */
#ifndef B2L_WEAK_NOTICE_H
#define B2L_WEAK_NOTICE_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_WEAK_NOTICE_EVERY_US (30ull * 60 * 1000 * 1000)

struct b2l_weak_notice {
	uint64_t told_at;                       /* 0: never */
	bool holds, told;                       /* the cell is that weak now; and this time it has been said */
};

static inline void
b2l_weak_notice_level(struct b2l_weak_notice *n, int level)
{
	n->holds = level >= 2;
	n->told = n->told && n->holds;
}

/* Is it to be said now? True once: it counts as said. */
static inline bool
b2l_weak_notice_due(struct b2l_weak_notice *n, bool dark, uint64_t now_us)
{
	if (!n->holds || n->told || dark || (n->told_at != 0 && now_us - n->told_at < B2L_WEAK_NOTICE_EVERY_US)) {
		return false;
	}
	n->told = true;
	n->told_at = now_us != 0 ? now_us : 1;
	return true;
}
#endif
