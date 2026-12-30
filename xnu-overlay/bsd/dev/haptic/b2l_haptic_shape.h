/* SPDX-License-Identifier: BSD-2-Clause
 * Round 171. The shape of what iOS plays on the actuator, kept, where before only that it played was.
 *
 * iOS writes a waveform, a cycle at a time. The driver took its loudest sample and ran the motor for 30 ms from the write, so a
 * keyboard's click of 8 ms was a buzz of 30 with a tail, and two clicks 25 ms apart were one. Now a write is cut in windows of
 * 2 ms, each at the moment it is to be felt, and the motor follows them. When it stops it is stopped: Samsung's driver (sec_haptic.c)
 * takes strengths under zero, the same duty on the other side of a half, which push against the weight that is still swinging.
 * How long is not in the kernel (Android's files say it): here six tenths of the run, 8 ms at most, about what a weight with 12 ms of
 * its own takes to come to rest. Never more than the strength of the run itself, so never outside what the motor is driven with anyway.
 */
#ifndef B2L_HAPTIC_SHAPE_H
#define B2L_HAPTIC_SHAPE_H
#include "hakios.haptic_request.h"

#define B2L_SHAPE_US            2000u   /* a window; the thread's step too */
#define B2L_SHAPE_SAMPLES       96u     /* of 48 kHz */
#define B2L_SHAPE_WINDOWS       128u    /* a quarter of a second: more than a cycle of the HAL's largest (4096 frames, 85 ms) */
#define B2L_SHAPE_LEAD          4u      /* a write that begins is felt so many windows later: the next may be that late */
#define B2L_SHAPE_HOLD          3u      /* the loudest of so many: a window is shorter than half a turn of a low note */
#define B2L_SHAPE_BRAKE_US      8000u
#define B2L_SHAPE_FAINT         12u     /* a level under this part of the last ones' is the tail of a tap, not something to feel */

struct b2l_shape {
	uint16_t level[B2L_SHAPE_WINDOWS];
	uint32_t window[B2L_SHAPE_WINDOWS];     /* whose level it is: 0 none */
	uint32_t next, taken, peak;             /* the window being filled, its samples so far */
	uint32_t loud;                          /* the last window with something to be felt */
	/* the motor's thread */
	uint64_t since, brake_until;
	uint32_t top, stepped;                  /* the loudest of late, and the window it was of when looked at last */
	int32_t last;
};

/* what iOS wrote at `now`: true when something in it is to be felt. One writer at a time (the audio server's thread). */
static inline bool
b2l_shape_put(struct b2l_shape *s, const struct haptic_limits *l, uint64_t now, const int16_t *samples, size_t n)
{
	const uint32_t at = (uint32_t)(now / B2L_SHAPE_US);
	uint32_t next = s->next, taken = s->taken, peak = s->peak;
	bool heard = false;

	if ((int32_t)(next - at) <= 0) {
		next = at + B2L_SHAPE_LEAD;
		taken = peak = 0;
	}
	for (size_t i = 0; i < n; i++) {
		const uint32_t v = samples[i] < 0 ? (uint32_t)(-(int32_t)samples[i]) : (uint32_t)samples[i];

		peak = v > peak ? v : peak;
		if (++taken < B2L_SHAPE_SAMPLES) {
			continue;
		}
		if (next - at < B2L_SHAPE_WINDOWS - B2L_SHAPE_HOLD) {   /* else there is no room, and nothing is that late */
			s->level[next % B2L_SHAPE_WINDOWS] = (uint16_t)(peak > 0xffff ? 0xffff : peak);
			__atomic_store_n(&s->window[next % B2L_SHAPE_WINDOWS], next, __ATOMIC_RELEASE);
			__atomic_store_n(&s->next, ++next, __ATOMIC_RELEASE);
			if (peak > l->silent_below) {
				__atomic_store_n(&s->loud, next - 1, __ATOMIC_RELEASE);
				heard = true;
			}
		}
		taken = peak = 0;
	}
	s->taken = taken;
	s->peak = peak;
	__atomic_store_n(&s->next, next, __ATOMIC_RELEASE);
	return heard;
}

static inline uint32_t
b2l_shape_level(const struct b2l_shape *s, uint64_t now)
{
	const uint32_t at = (uint32_t)(now / B2L_SHAPE_US);
	uint32_t level = 0;

	for (uint32_t w = at; at - w < B2L_SHAPE_HOLD && w != 0; w--) {
		if (__atomic_load_n(&s->window[w % B2L_SHAPE_WINDOWS], __ATOMIC_ACQUIRE) == w && s->level[w % B2L_SHAPE_WINDOWS] > level) {
			level = s->level[w % B2L_SHAPE_WINDOWS];
		}
	}
	return level;
}

/* what the motor does at `now`: over 0 it runs that strong, under 0 it is held back, 0 it is still */
static inline int32_t
b2l_shape_step(struct b2l_shape *s, const struct haptic_limits *l, struct haptic_run *run, uint64_t now)
{
	const uint32_t at = (uint32_t)(now / B2L_SHAPE_US);
	uint32_t level = b2l_shape_level(s, now), strength = 0;

	/* (the thread sleeps while there is nothing: the windows it did not see count as well. After a second nothing is left) */
	for (uint32_t n = at - s->stepped < 512 ? at - s->stepped : 512; n != 0; n--) {
		s->top -= s->top / 64;
	}
	s->stepped = at;
	s->top = level > s->top ? level : s->top;
	if (level * B2L_SHAPE_FAINT < s->top) {
		level = 0;
	}
	if (haptic_step(l, run, now, level > l->silent_below ? now : 0, level, &strength) == HAPTIC_GO) {
		if (s->last <= 0) {
			s->since = now;
		}
		s->last = (int32_t)strength;
		s->brake_until = 0;
		return s->last;
	}
	if (s->last > 0) {
		const uint64_t for_us = (now - s->since) * 6 / 10;

		s->brake_until = now + (for_us > B2L_SHAPE_BRAKE_US ? B2L_SHAPE_BRAKE_US : for_us);
		s->last = -s->last;
	}
	if (now >= s->brake_until) {
		s->last = 0;
	}
	return s->last;
}

/* whether something is still to come, or to be ended. Silence is neither: iOS goes on writing it, and it had the thread up every 2 ms */
static inline bool
b2l_shape_more(const struct b2l_shape *s, uint64_t now)
{
	return s->last != 0 || (int32_t)(__atomic_load_n(&s->loud, __ATOMIC_ACQUIRE) + B2L_SHAPE_HOLD - (uint32_t)(now / B2L_SHAPE_US)) > 0;
}
#endif /* B2L_HAPTIC_SHAPE_H */
