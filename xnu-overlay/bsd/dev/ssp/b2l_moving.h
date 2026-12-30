/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 176: that whoever carries the phone walks or runs, as the message iOS's locationd expects of Apple's
 * motion coprocessor. Plain C, no floating point (tests/test_moving.py).
 *
 * The energy of a day, Fitness's Move ring, is worked out from the steps and the kind of motion together: with the steps
 * alone (b2l_steps.h) its model has no input. The coprocessor's third kind of message says what one does: 105 bytes, read
 * in locationd of iOS 27.2.1 (visitMotionStateUpdate, and the line it logs each of them with).
 *
 *    0  u8  3        1  u8  how sure, 0 to 2     2, 3  in a holder, and how sure     4  u32 the kind
 *    8  u8  a turn   9  u8  in a vehicle        10  u8  moving      11  u8  0       12  u32 the message's number
 *   16  u64 now, us 24  u64 since when, us      32  u32 the kind as first seen      36  u8  how sure of that
 *   91  u16 the light around, 0xffff: not known; the rest is of vehicles, machines and workouts: 0
 *
 * Kinds: 0 not known, 2 still, 0x10 walking, 0x40 running, 0x80 cycling, 0x1000 driving.
 *
 * WHAT IS NOT SAID, and why. This hub counts steps and knows nothing else. A phone that counts none may lie on a table or
 * be in a car: called still, locationd would let its satellites rest on a motorway. So where the steps end it is told
 * "not known", which is what it has always heard here.
 */
#ifndef B2L_MOVING_H
#define B2L_MOVING_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define B2L_MOVING_MESSAGE      3u
#define B2L_MOVING_BYTES        105u
#define B2L_MOVING_UNKNOWN      0u
#define B2L_MOVING_WALKS        0x10u
#define B2L_MOVING_RUNS         0x40u
#define B2L_MOVING_STEPS        8u              /* in a row, before it is a walk and not a shaken hand */
#define B2L_MOVING_SURE         30u
#define B2L_MOVING_RUN_MS       415u            /* a step in less: a run (2.4 a second; a brisk walk has 2.1) */
#define B2L_MOVING_END_MS       10000u          /* without a step: it is over */
#define B2L_MOVING_AGAIN_MS     10000u          /* the same thing said again while it lasts */

struct b2l_moving {
	uint32_t kind, number, steps;           /* what was said last, messages so far, steps in a row */
	uint32_t other;                         /* times in a row that the pace was the other kind's */
	uint64_t first_ms, last_ms;             /* of these steps */
	uint64_t since_ms, said_ms;             /* of what was said */
};

/* `steps' more, that took `took_ms' and ended now. True: there is something to say. */
static inline bool
b2l_moving_steps(struct b2l_moving *w, uint32_t steps, uint64_t took_ms, uint64_t now_ms)
{
	if (steps == 0) {
		return false;
	}
	if (w->steps == 0 || now_ms - w->last_ms >= B2L_MOVING_END_MS) {
		w->steps = 0;
		w->first_ms = took_ms < now_ms ? now_ms - took_ms : 0;
	}
	w->steps = steps > UINT32_MAX - w->steps ? UINT32_MAX : w->steps + steps;
	w->last_ms = now_ms;
	if (w->steps < B2L_MOVING_STEPS) {
		return false;
	}
	const uint32_t kind = took_ms != 0 && took_ms < (uint64_t)steps * B2L_MOVING_RUN_MS ? B2L_MOVING_RUNS : B2L_MOVING_WALKS;
	if (w->kind == B2L_MOVING_UNKNOWN) {
		w->kind = kind;
		w->since_ms = w->first_ms;
		w->other = 0;
		return true;
	}
	if (kind != w->kind) {
		if (++w->other >= 2) {          /* one quick stretch is no run, one slow one no walk */
			w->kind = kind;
			w->since_ms = now_ms;
			w->other = 0;
			return true;
		}
	} else {
		w->other = 0;
	}
	return now_ms - w->said_ms >= B2L_MOVING_AGAIN_MS;
}

/* Looked at every now and then: the steps have ended. True: that is to be said. */
static inline bool
b2l_moving_ended(struct b2l_moving *w, uint64_t now_ms)
{
	if (w->kind == B2L_MOVING_UNKNOWN || now_ms < w->last_ms || now_ms - w->last_ms < B2L_MOVING_END_MS) {
		return false;
	}
	w->kind = B2L_MOVING_UNKNOWN;
	w->since_ms = w->last_ms;
	w->steps = 0;
	return true;
}

static inline void
b2l_moving_message(struct b2l_moving *w, uint64_t now_ms, uint8_t m[B2L_MOVING_BYTES])
{
	const uint8_t sure = w->kind == B2L_MOVING_UNKNOWN ? 0 : w->steps >= B2L_MOVING_SURE ? 2 : 1;
	const uint64_t now_us = now_ms * 1000, since_us = w->since_ms * 1000;

	w->number++;
	w->said_ms = now_ms;
	memset(m, 0, B2L_MOVING_BYTES);
	m[0] = B2L_MOVING_MESSAGE;
	m[1] = sure;
	memcpy(m + 4, &w->kind, 4);
	m[10] = w->kind != B2L_MOVING_UNKNOWN;
	memcpy(m + 12, &w->number, 4);
	memcpy(m + 16, &now_us, 8);
	memcpy(m + 24, &since_us, 8);
	memcpy(m + 32, &w->kind, 4);
	m[36] = sure;
	m[91] = m[92] = 0xff;
}
#endif
