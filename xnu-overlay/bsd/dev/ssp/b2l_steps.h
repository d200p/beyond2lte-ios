/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 159: the steps the sensor hub counts, as the message iOS's locationd expects of Apple's motion
 * coprocessor. Plain C, no floating point (tests/test_steps.py).
 *
 * The hub counts by itself and says how many steps there were since it last spoke. iOS 27.2.1's locationd takes steps
 * from a HID service of page 0xFF0C, usage 1, whose events carry messages told apart by their first byte; the fourth
 * kind is the pedometer's, 64 bytes (read in locationd's own code: visitStepCountUpdate, and the made-up steps it can
 * give itself for its tests). It keeps the count, works the distance out from the length of a step corrected by its own
 * calibration, and hands both to Health. Nothing is said of floors: this hub does not count them.
 *
 *    0  u8  4               1  u8  length of a step, cm     4  u32 steps since the start    8..23 floors and climbs, 0
 *   28  f32 pace, s/m      32  f32 time spent walking, s   36  u8  steps in this message
 *   40  f32 steps a second 44  u32 us since the first step of this message                  48  u32 us it covers
 *
 * The length of a step is worked out from the pace, which is what the hub gives: 17 cm and 30 more for each step a
 * second. That is 0.7 m at a walk (1.8 a second) and 1 m at a run (2.8), an ordinary grown person's.
 */
#ifndef B2L_STEPS_H
#define B2L_STEPS_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define B2L_STEPS_MESSAGE       4u
#define B2L_STEPS_BYTES         64u
#define B2L_STEPS_TELL_MS       2560u           /* how often a coprocessor speaks while one walks */
#define B2L_STEP_LEAST_MS       250u            /* a step faster or slower than these is none: the time between two reports */
#define B2L_STEP_MOST_MS        1500u           /* was not all spent walking, and an ordinary step is taken in its place */
#define B2L_STEP_MS             550u
#define B2L_STEPS_MOST          100000u         /* more at once than a day has: not a count */

struct b2l_steps {
	uint32_t total;                         /* since the phone started; the hub may start again meanwhile */
	uint32_t waiting;                       /* of them, not told yet */
	uint64_t active_ms, waiting_ms;         /* the time they took: all, and those not told */
	uint64_t last_ms, first_ms;             /* when the hub last spoke of steps, and when first of those not told */
};

/* the hub says there were `steps` more */
static inline void
b2l_steps_add(struct b2l_steps *s, uint32_t steps, uint64_t now_ms)
{
	uint64_t took = now_ms - s->last_ms;

	if (steps == 0 || steps > B2L_STEPS_MOST) {
		return;
	}
	if (s->last_ms == 0 || took < (uint64_t)steps * B2L_STEP_LEAST_MS || took > (uint64_t)steps * B2L_STEP_MOST_MS) {
		took = (uint64_t)steps * B2L_STEP_MS;
	}
	if (s->waiting == 0) {
		s->first_ms = now_ms;
	}
	s->last_ms = now_ms;
	s->total += steps;
	s->waiting += steps;
	s->active_ms += took;
	s->waiting_ms += took;
}

/* is there a message to send? */
static inline bool
b2l_steps_due(const struct b2l_steps *s, uint64_t now_ms)
{
	return s->waiting != 0 && now_ms - s->first_ms >= B2L_STEPS_TELL_MS;
}

/* num / den as the bits of a float; both below 2^40 */
static inline uint32_t
b2l_float_bits(uint64_t num, uint64_t den)
{
	int32_t power = 0;

	if (num == 0 || den == 0) {
		return 0;
	}
	while (num < den) {
		num <<= 1;
		power--;
	}
	while (num >= den << 1) {
		den <<= 1;
		power++;
	}
	return (uint32_t)(127 + power) << 23 | (uint32_t)((num << 23) / den & 0x7fffffu);
}

static inline void
b2l_steps_u32(uint8_t *p, uint64_t v)
{
	const uint32_t is = v > UINT32_MAX ? UINT32_MAX : (uint32_t)v;

	memcpy(p, &is, sizeof(is));
}

/* the message for the steps that wait; none does afterwards */
static inline void
b2l_steps_message(struct b2l_steps *s, uint8_t m[B2L_STEPS_BYTES])
{
	/* thousandths of a step a second, cm */
	const uint64_t rate = s->waiting_ms != 0 ? (uint64_t)s->waiting * 1000000u / s->waiting_ms : 0;
	const uint64_t length = 17 + 30 * rate / 1000;

	memset(m, 0, B2L_STEPS_BYTES);
	m[0] = B2L_STEPS_MESSAGE;
	m[1] = (uint8_t)length;                                         /* 37 to 137: the rate is of 250 to 1500 ms a step */
	b2l_steps_u32(m + 4, s->total);
	b2l_steps_u32(m + 28, b2l_float_bits(100000, length * rate));
	b2l_steps_u32(m + 32, b2l_float_bits(s->active_ms, 1000));
	m[36] = (uint8_t)(s->waiting > 255 ? 255 : s->waiting);
	b2l_steps_u32(m + 40, b2l_float_bits(rate, 1000));
	b2l_steps_u32(m + 44, s->waiting_ms * 1000);
	b2l_steps_u32(m + 48, s->waiting_ms * 1000);
	s->waiting = 0;
	s->waiting_ms = 0;
}
#endif
