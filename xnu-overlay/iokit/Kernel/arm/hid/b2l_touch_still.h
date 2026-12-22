/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * A finger that has just come down stays where it is (round 139).
 *
 * Boot 142: YouTube's controls came up at one tap in many. While they are
 * hidden its page prevents every touchmove whose position is not the one of the
 * touchstart, and WebKit then makes no click of the tap. The panel tells every
 * tremble. The two taps that brought the controls up were the shortest two of
 * that page, 17 and 26 ms, down and up at the same place; most of those longer
 * than 90 ms were not even tried as a click. (One tap of 42 ms that ended where
 * it began was refused as well: what lay between is not in the log.)
 *
 * So a finger stays at the place it came down until it has gone further than
 * B2L_TOUCH_STILL_UM from it; from there on it is where the panel says, to the
 * end of the touch. Of the 64 taps of that boot shorter than 350 ms that ended
 * within 10 points (402 across), 63 ended within 4: 0.7 mm. UIKit asks for ten
 * points before it scrolls, so a swipe starts no later than it did.
 *
 * The digitizer's 0..4095 cover 68 x 151 mm (B2LHIDTouch's surface). Tested on
 * the host by tests/test_touch_still.py.
 */
#ifndef B2L_TOUCH_STILL_H
#define B2L_TOUCH_STILL_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_TOUCH_WIDTH_MM   68
#define B2L_TOUCH_HEIGHT_MM  151
#define B2L_TOUCH_STILL_UM   700

struct b2l_touch_still {
	bool held;                      /* the finger has not left the place it came down at */
	int x, y;                       /* that place */
};

/*
 * A finger's report: *x, *y (0..4095) become what iOS is told. `down` now and
 * `was` at the report before; `um` how far still reaches, 0 for nowhere.
 */
static inline void
b2l_touch_still_report(struct b2l_touch_still *s, bool was, bool down, int um, int *x, int *y)
{
	if (down && !was) {
		s->held = um > 0;
		s->x = *x;
		s->y = *y;
		return;
	}
	if (!s->held) {
		return;
	}
	const int64_t dx = (int64_t)(*x - s->x) * (B2L_TOUCH_WIDTH_MM * 1000) / 4095;
	const int64_t dy = (int64_t)(*y - s->y) * (B2L_TOUCH_HEIGHT_MM * 1000) / 4095;
	if (dx * dx + dy * dy > (int64_t)um * um) {
		s->held = false;                /* also a touch whose last report is already far away */
		return;
	}
	*x = s->x;
	*y = s->y;
	if (!down) {
		s->held = false;
	}
}

#endif
