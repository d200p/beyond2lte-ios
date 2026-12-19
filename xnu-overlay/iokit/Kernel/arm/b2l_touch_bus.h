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
 */
struct b2l_touch_line {
	uint32_t low, high;             /* events read with the line low, and high */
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
	} else {
		l->high++;              /* also one that arrived between the look and the read */
	}
	if (l->low + l->high >= 1024) {
		l->low /= 2;
		l->high /= 2;
	}
}

/* Whether to ask the controller now. */
static inline bool
b2l_touch_line_read(struct b2l_touch_line *l, bool low, uint64_t now_us)
{
	if (low || !b2l_touch_line_believed(l) || now_us - l->last_read_us >= B2L_TOUCH_ANYWAY_US) {
		l->last_read_us = now_us;
		return true;
	}
	l->skipped++;
	return false;
}

static inline unsigned
b2l_touch_poll_ms(bool finger, uint64_t last_event_us, uint64_t now_us)
{
	return finger || (last_event_us != 0 && now_us - last_event_us < B2L_TOUCH_ACTIVE_US) ?
	       B2L_TOUCH_ACTIVE_MS : B2L_TOUCH_IDLE_MS;
}
#endif
