/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: raise to wake, plain C (tests/test_raise.py): which of the hub's own gestures are listened to, when,
 * and which of their reports count. bsd/dev/b2l_shub.c has the hub, userspace/b2l-raise.h iOS's side, docs/raise-to-wake.md why.
 *
 * The hub's program knows two gestures that fit: the "wake up motion" Samsung's own Lift to wake uses, and the older "pick up". It
 * looks for them by itself and speaks once, when one was made: the processors sleep meanwhile, and no accelerometer is read here.
 *   - The first is a phone brought before the eyes: it counts at once.
 *   - The second is a phone that was taken up, to whatever end: the accelerometer is read for a moment after it, and it counts
 *     only if the phone is then held as one looks at it.
 * Both are asked for, because which of the two this program tells was never seen on this phone before; the log says it.
 *
 * As Android does with such a sensor, it is switched off when it has spoken, and on again if the display stayed off.
 */
#ifndef B2L_RAISE_H
#define B2L_RAISE_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_RAISE_MOTION        1u              /* b2l_raise= */
#define B2L_RAISE_PICK_UP       2u
#define B2L_RAISE_KINDS         2u
#define B2L_RAISE_DEFAULT       (B2L_RAISE_MOTION | B2L_RAISE_PICK_UP)

static const uint8_t b2l_raise_ssp[B2L_RAISE_KINDS] = { 36, 27 };       /* the hub's numbers, as in Samsung's sensor_list.h */

#define B2L_RAISE_PERIOD_MS     200u            /* what such a sensor is asked with; it has no samples of its own */
#define B2L_RAISE_AGAIN_MS      3000u           /* the display did not come on: listened to again after this */
#define B2L_RAISE_HASTY_MS      400u            /* nobody raises a phone this soon after the hub was asked: its state, no gesture */
#define B2L_RAISE_HASTY_MOST    4u              /* so many of those in a row, and that gesture is left alone until the next boot */
#define B2L_RAISE_POSE_MS       50u             /* the accelerometer's period while the pose is looked at */
#define B2L_RAISE_POSE_LASTS_MS 1000u           /* and for how long */
#define B2L_RAISE_POSES         2u              /* readings in a row that have to be right */

struct b2l_raise {
	uint32_t may;                           /* the gestures the argument allows and the hub has */
	uint32_t on;                            /* those the hub was told to look for */
	uint32_t given_up;
	uint32_t hasty[B2L_RAISE_KINDS];
	uint64_t on_ms[B2L_RAISE_KINDS];
	uint64_t quiet_until_ms;
	uint64_t pose_ms;                       /* the pose is looked at since then; 0: it is not */
	uint32_t poses;
};

/* the gestures the hub is to look for now */
static inline uint32_t
b2l_raise_wants(const struct b2l_raise *r, bool asked, bool dark, uint64_t now_ms)
{
	return asked && dark && r->pose_ms == 0 && now_ms >= r->quiet_until_ms ? r->may & ~r->given_up : 0;
}

/* when the thread that sleeps until `at' has to look again, for a gesture that is quiet or a pose that is looked at too long */
static inline uint64_t
b2l_raise_next(const struct b2l_raise *r, bool asked, uint64_t now_ms, uint64_t at)
{
	if (r->pose_ms != 0 && r->pose_ms + B2L_RAISE_POSE_LASTS_MS + 1 < at) {
		at = r->pose_ms + B2L_RAISE_POSE_LASTS_MS + 1;
	}
	if (asked && now_ms < r->quiet_until_ms && r->quiet_until_ms < at) {
		at = r->quiet_until_ms;
	}
	return at;
}

static inline void
b2l_raise_told(struct b2l_raise *r, unsigned kind, bool on, uint64_t now_ms)
{
	r->on = on ? r->on | 1u << kind : r->on & ~(1u << kind);
	r->on_ms[kind] = now_ms;
}

/* the hub's program was started again: it looks for nothing */
static inline void
b2l_raise_forget(struct b2l_raise *r)
{
	r->on = 0;
	r->pose_ms = 0;
}

/* the hub speaks of a gesture. True: the phone was raised */
static inline bool
b2l_raise_event(struct b2l_raise *r, unsigned kind, uint8_t value, bool dark, uint64_t now_ms)
{
	if (kind >= B2L_RAISE_KINDS || (r->on & (1u << kind)) == 0 || value == 0 || !dark || r->pose_ms != 0) {
		return false;                   /* (one that was on its way when the display came on, or was switched off) */
	}
	r->quiet_until_ms = now_ms + B2L_RAISE_AGAIN_MS;
	if (now_ms - r->on_ms[kind] < B2L_RAISE_HASTY_MS) {
		if (++r->hasty[kind] >= B2L_RAISE_HASTY_MOST) {
			r->given_up |= 1u << kind;
		}
		return false;
	}
	r->hasty[kind] = 0;
	if (kind == 0) {
		return true;
	}
	r->pose_ms = now_ms != 0 ? now_ms : 1;
	r->poses = 0;
	return false;
}

/* is the accelerometer read for the pose? */
static inline bool
b2l_raise_looks(struct b2l_raise *r, bool dark, uint64_t now_ms)
{
	if (r->pose_ms != 0 && (!dark || now_ms - r->pose_ms > B2L_RAISE_POSE_LASTS_MS)) {
		r->pose_ms = 0;
	}
	return r->pose_ms != 0;
}

/*
 * One reading of the accelerometer, as iOS has it: 65536 a g, y is -1 g for a phone that stands upright, z for one that lies on its
 * back. Held to be looked at: its top is higher than its bottom by a third of its length or more, it does not lie on a side, and
 * its glass does not look down. True: the phone was raised.
 */
static inline bool
b2l_raise_pose(struct b2l_raise *r, const int32_t v[3], uint64_t now_ms)
{
	if (!b2l_raise_looks(r, true, now_ms)) {
		return false;
	}
	const bool held = v[1] <= -65536 * 32 / 100 && v[0] < 65536 * 7 / 10 && v[0] > -65536 * 7 / 10 && v[2] < 65536 * 3 / 10;

	r->poses = held ? r->poses + 1 : 0;
	if (r->poses < B2L_RAISE_POSES) {
		return false;
	}
	r->pose_ms = 0;
	r->quiet_until_ms = now_ms + B2L_RAISE_AGAIN_MS;
	return true;
}
#endif
