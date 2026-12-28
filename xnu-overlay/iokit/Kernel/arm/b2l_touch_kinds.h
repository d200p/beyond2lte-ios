/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * What the touch controller's events are (round 140): counted for the log, which said how many were read and nothing
 * of the most of them. In boot 143 a press or a release had 27 more behind it. An event's first byte holds its kind
 * (0 coordinate, 1 status, 2 gesture) and, for a coordinate, the action; an event of zeroes is an empty place.
 */
#ifndef B2L_TOUCH_KINDS_H
#define B2L_TOUCH_KINDS_H

#include <stdint.h>

enum {
	B2L_TOUCH_KIND_NONE, B2L_TOUCH_KIND_PRESS, B2L_TOUCH_KIND_MOVE, B2L_TOUCH_KIND_RELEASE,
	B2L_TOUCH_KIND_STATUS, B2L_TOUCH_KIND_GESTURE, B2L_TOUCH_KIND_OTHER, B2L_TOUCH_KIND_EMPTY, B2L_TOUCH_KINDS
};

struct b2l_touch_kinds {
	uint32_t n[B2L_TOUCH_KINDS];
	uint32_t bursts;
	uint8_t  odd;           /* the first byte of the first event that is not a coordinate, nor empty */
	/* Round 171: how large a finger is to the chip (bytes 4 and 5, its long and its short side), by fives to 25 and over: iOS has a
	 * place for it in millimetres, and what the chip's numbers are has to be seen first. */
	uint32_t sides[2][6];
};

static inline unsigned
b2l_touch_kind(const uint8_t event[8])
{
	uint8_t any = 0;

	for (unsigned i = 0; i < 8; i++) {
		any |= event[i];
	}
	if (any == 0) {
		return B2L_TOUCH_KIND_EMPTY;
	}
	switch (event[0] & 3) {
	case 0:
		return B2L_TOUCH_KIND_NONE + (event[0] >> 6);
	case 1:
		return B2L_TOUCH_KIND_STATUS;
	case 2:
		return B2L_TOUCH_KIND_GESTURE;
	default:
		return B2L_TOUCH_KIND_OTHER;
	}
}

static inline void
b2l_touch_kinds_add(struct b2l_touch_kinds *k, const uint8_t event[8])
{
	const unsigned kind = b2l_touch_kind(event);

	k->n[kind]++;
	if (kind == B2L_TOUCH_KIND_MOVE) {
		for (unsigned i = 0; i < 2; i++) {
			k->sides[i][event[4 + i] / 5 < 5 ? event[4 + i] / 5 : 5]++;
		}
	}
	if (k->odd == 0 && kind >= B2L_TOUCH_KIND_STATUS && kind != B2L_TOUCH_KIND_EMPTY) {
		k->odd = event[0];
	}
}

/*
 * Round 171: what the chip says of itself that is not to be passed over. Its watchdog started it again: it looks for no finger until
 * it is told to. Its queue was full: a lift may be among what was lost. A shock on the glass: it wants its power taken and given.
 */
enum b2l_touch_says { B2L_TOUCH_SAYS_NOTHING, B2L_TOUCH_SAYS_RESTARTED, B2L_TOUCH_SAYS_LOST, B2L_TOUCH_SAYS_SHOCK };

static inline enum b2l_touch_says
b2l_touch_says(const uint8_t event[8])
{
	const unsigned type = event[0] >> 2 & 0xfu;

	if ((event[0] & 3u) != 1u) {
		return B2L_TOUCH_SAYS_NOTHING;
	}
	if (type == 2u && event[1] == 0 && event[2] == 0x20u) {
		return B2L_TOUCH_SAYS_RESTARTED;
	}
	return type != 1u ? B2L_TOUCH_SAYS_NOTHING : event[1] == 1u ? B2L_TOUCH_SAYS_LOST : event[1] == 2u ? B2L_TOUCH_SAYS_SHOCK : B2L_TOUCH_SAYS_NOTHING;
}

static inline const char *
b2l_touch_kind_name(const uint8_t event[8])
{
	static const char *const names[B2L_TOUCH_KINDS] = {
		"touch without an action", "press", "move", "release", "status", "gesture", "event of another kind", "nothing",
	};
	return names[b2l_touch_kind(event)];
}

#endif
