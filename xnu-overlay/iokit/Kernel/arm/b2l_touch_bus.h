/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 124: how fast and how often the touch controller is read.
 *
 * Boot 123 read it at 52 kHz. The reset values of the HSI2C timing registers
 * divide the 200 MHz input clock by 256 * 15, and every controller reset brings
 * them back; Android, whose device tree names no rate, runs this bus at 400 kHz.
 * One event took 2 ms and the 31 of a bulk read 44 ms, with the CPU waiting, so
 * a moving finger was up to 34 events behind and its movement arrived in bursts
 * 40 to 67 ms apart.
 */
#ifndef B2L_TOUCH_BUS_H
#define B2L_TOUCH_BUS_H

#include <stdbool.h>
#include <stdint.h>
#include "b2l_hsi2c.h"

#define B2L_TOUCH_CLOCK         200000000u      /* the device tree's default-clk; 52 kHz measured agrees */
#define B2L_TOUCH_ACTIVE_MS     8u              /* a finger down, or one within the last second */
#define B2L_TOUCH_IDLE_MS       16u
#define B2L_TOUCH_ACTIVE_US     1000000u
#define B2L_TOUCH_ANYWAY_US     250000u         /* a read even when the line says nothing is pending */
#define B2L_TOUCH_LEARN_US      12000u          /* the line is high, and may be alive: a whole look of the panel, and more */
#define B2L_TOUCH_DEAF_US       7000u           /* the line says nothing: as often as the panel may have something */
#define B2L_TOUCH_AGAIN_US      2000u           /* after a read the line may take a moment to rise */
#define B2L_TOUCH_EMPTY_LOW     8u              /* so many more empty reads than events, with the line low: it is stuck */

/* The three timing registers (0x60, 0x64, 0x68) for 400 kHz, the other fields as they are. */
static inline void
b2l_touch_fast_timing(const uint32_t now[3], uint32_t fast[3])
{
	uint32_t div, t, t1;
	b2l_hsi2c_fast_timing(B2L_TOUCH_CLOCK, &div, &t, &t1);
	fast[0] = (now[0] & ~0x00ff0000u) | (t1 << 16);
	fast[1] = (now[1] & ~0x000000ffu) | t;
	fast[2] = (now[2] & ~0x00ff0000u) | (div << 16);
}

/*
 * The controller holds its interrupt line (GPA1.0) low while events wait. Whether
 * that pin can be read was never checked on this phone, so it is learned: the line
 * is believed only once it was low at nearly every event read. A line that is
 * always low, or never, changes nothing.
 *
 * Round 141: an event can be read a millisecond or two before the line drops for
 * it. Boot 145, which asked the controller every 7 ms until the line was believed,
 * met one event in five that way, and so never believed a line that works (boots
 * 139 to 143 did, and skipped 20,000 reads): every finger was sampled by the
 * driver's clock instead of the panel's. So while the line may still turn out to
 * be alive it is given the time to drop first. A line that was high at event after
 * event is not waited for; one that is low and has nothing is not run after.
 */
struct b2l_touch_line {
	uint32_t low, high;             /* events read with the line low, and high */
	uint32_t empty;                 /* reads with the line low that found nothing, less those that found something */
	uint64_t last_read_us;
	uint64_t skipped;
};

static inline bool
b2l_touch_line_believed(const struct b2l_touch_line *l)
{
	return l->low >= 16 && l->high <= l->low / 8;
}

static inline void
b2l_touch_line_event(struct b2l_touch_line *l, bool low)
{
	if (low) {
		l->low++;
		l->empty -= l->empty != 0;
	} else {
		l->high++;              /* also one that arrived between the look and the read */
	}
	if (l->low + l->high >= 1024) {
		l->low /= 2;
		l->high /= 2;
	}
}

/* A read with the line low that found nothing. */
static inline void
b2l_touch_line_nothing(struct b2l_touch_line *l)
{
	l->empty += l->empty < 8 * B2L_TOUCH_EMPTY_LOW;
}

static inline bool
b2l_touch_line_stuck(const struct b2l_touch_line *l)
{
	return l->empty >= B2L_TOUCH_EMPTY_LOW;
}

/* High at event after event: it is not connected, or not to this. */
static inline bool
b2l_touch_line_deaf(const struct b2l_touch_line *l)
{
	return l->high >= 16 && l->low <= l->high / 8;
}

/*
 * Whether to ask the controller now. `often`: the line is looked at every
 * millisecond (b2l_touch_pace.h) and a read at each look would be too many;
 * otherwise a line that is not believed is read at every look, 8 ms or more apart.
 */
static inline bool
b2l_touch_line_read(struct b2l_touch_line *l, bool low, bool often, uint64_t now_us)
{
	const uint64_t since = now_us - l->last_read_us;
	uint64_t wait;

	if (low) {
		wait = !often ? 0 : b2l_touch_line_stuck(l) ? B2L_TOUCH_DEAF_US : B2L_TOUCH_AGAIN_US;
	} else if (b2l_touch_line_believed(l)) {
		wait = B2L_TOUCH_ANYWAY_US;
	} else {
		wait = !often ? 0 : b2l_touch_line_deaf(l) ? B2L_TOUCH_DEAF_US : B2L_TOUCH_LEARN_US;
	}
	if (since >= wait) {
		l->last_read_us = now_us;
		return true;
	}
	l->skipped++;
	return false;
}

/*
 * The time to the next look with no finger down. Of a line that is believed it is
 * one load, so a press is seen 4 ms after it, or 8, instead of 8 or 16.
 */
static inline unsigned
b2l_touch_poll_ms(const struct b2l_touch_line *l, bool finger, uint64_t last_event_us, uint64_t now_us)
{
	const unsigned ms = finger || (last_event_us != 0 && now_us - last_event_us < B2L_TOUCH_ACTIVE_US) ?
	    B2L_TOUCH_ACTIVE_MS : B2L_TOUCH_IDLE_MS;

	return b2l_touch_line_believed(l) && !b2l_touch_line_stuck(l) ? ms / 2 : ms;
}

/*
 * How long one transfer may take, `usual` being what the driver allows a short one.
 * At 400 kHz a byte takes 23 us; a controller that does not begin is asked again at
 * the next look instead of being waited for (boot 145: 25 reads in 15 minutes never
 * began, 8 ms each with the finger moving on, and the next one worked).
 */
#define B2L_TOUCH_SETUP_US      100000u         /* while it is set up, and at the firmware's 52 kHz */
#define B2L_TOUCH_SHORT_US      3000u

static inline unsigned
b2l_touch_budget_us(unsigned usual, bool slow, unsigned bytes)
{
	if (bytes <= 8 || usual >= B2L_TOUCH_SETUP_US) {
		return usual;
	}
	return slow ? B2L_TOUCH_SETUP_US : usual + 50 * bytes;
}

/* Failed transfers in a row: when to set the controller up again. The short ones above say nothing by their number. */
#define B2L_TOUCH_GIVE_UP_US    60000u

static inline bool
b2l_touch_give_up(unsigned failures, uint64_t first_us, uint64_t now_us)
{
	return failures >= 3 && now_us - first_us >= B2L_TOUCH_GIVE_UP_US;
}
#endif
