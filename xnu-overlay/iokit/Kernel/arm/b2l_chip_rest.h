/* SPDX-License-Identifier: BSD-2-Clause
 * The whole chip at rest while every processor waits (round 177): what the stock kernel calls SICD.
 *
 * A processor without power (b2l_idle_down.h) leaves everything around it running: the interconnect, its PLLs, the memory's
 * controller and its lines. The stock kernel's last processor to go says so ("I am the last, take the rest too"), and the power
 * firmware then stops the interconnect and, when nobody else holds it, puts the memory to refreshing itself; whatever wakes a
 * processor brings all of it back first. The units keep their settings: the stock drivers write nothing again after it.
 *
 * What is written here, in which order and when it may be, are facts from the published kernel for this chip (GPL: nothing copied)
 * and from the phone's own device tree ("cpupm": the last one may be any of the first six; every timer 10 ms away at least).
 * Left out: the two words about the modem, which never runs here.
 *
 * Two things have to be so before it is asked for, and are the caller's to see to: the four larger processors are off, the last of
 * the two big ones with their shared part (the same function sees to that while it is armed), and nothing outside is in the middle of something with the
 * memory. This is only for the phone's sleep (b2l_sleep.h), when the programs stand still.
 *
 * The caller has the lock of b2l_cores.h's words, with interrupts off. Nothing but C's own types: tests/test_chip_rest.py.
 */
#ifndef B2L_CHIP_REST_H
#define B2L_CHIP_REST_H
#include <stdbool.h>
#include <stdint.h>
#include "b2l_cores.h"

#define B2L_CHIP_LEAST_US       10000u          /* no timer sooner than this, for it to pay */
#define B2L_CHIP_MAY_ASK        0x3fu           /* the processors of which the last may ask: not the two big ones */
#define B2L_CHIP_BIG            0xc0u

/* What the monitor is asked for: this processor; with its cluster's shared part; the chip */
#define B2L_ASK_CORE            0x00010000u
#define B2L_ASK_CLUSTER         0x01010000u
#define B2L_ASK_CHIP            0x00010001u

#define B2L_CORE_HINT_CLUSTER   2u              /* beside b2l_cores.h's */
#define B2L_CORE_HINT_CHIP      3u
#define B2L_CLUSTER_BIG_STATE   0x1604u         /* the PMU's: bit 0, the big ones' shared part has power */

/* the PMU's */
#define B2L_CHIP_UNITS          0x03e0u         /* four words, a bit for each unit that says it does nothing */
#define B2L_CHIP_UNITS_MASK     0x03f0u         /* and which of them do not count */
#define B2L_CHIP_DEBUG_WORD     3u
#define B2L_CHIP_DEBUG_BIT      (1u << 15)      /* the debug block's, the one that is kept by the hardware */
#define B2L_CHIP_PINS_MASK      0x060cu         /* the pins that wake: 1, this one does not */
#define B2L_CHIP_PINS_MASK2     0x061cu
#define B2L_CHIP_WAKE_ON        0x3944u         /* what else wakes: 1, it does */
#define B2L_CHIP_WAKE_WHO       0x3950u
#define B2L_CHIP_WAKE2_WHO      0x3954u
#define B2L_CHIP_WAKE2_ON       0x3964u
#define B2L_CHIP_WAKES          0x7ff81fffu     /* the pins, the clocks, the timers, the mailboxes */
#define B2L_CHIP_SEQUENCER      0x3a10u
#define B2L_CHIP_SEQUENCER_ASKED (1u << 14)

struct b2l_chip {
	bool armed;             /* it may be asked for at all */
	bool in;                /* it was, and nobody has come back yet */
	uint32_t down;          /* a bit for each processor without power, or on its way */
	uint64_t alarm[B2L_CORES_COUNT];        /* when each has to be back; UINT64_MAX: never by itself */
	uint64_t since;
	uint32_t times, cut_short, busy, soon;  /* how often; of those the monitor came straight back; not asked: a unit, a timer */
	uint64_t ticks;         /* spent in it */
};

/* The pending bits of a group, taken away. */
static inline void
b2l_chip_settle(const struct b2l_cores_io *io, uint32_t group, uint32_t mask)
{
	const uint32_t left = io->read(io->ctx, B2L_CORES_GROUPS + group + 0x8u) & mask;

	if (left != 0) {
		io->write(io->ctx, B2L_CORES_GROUPS + group + 0xcu, left);
	}
}

/*
 * `cpu' goes, and has written b2l_core_going()'s words. What to ask the monitor for. `off': for good, not a wait: then `alarm' is
 * UINT64_MAX. `least': the counter's ticks in B2L_CHIP_LEAST_US. `pins': those that somebody waits for. `quiet': nothing outside is in the
 * middle of something.
 */
static inline uint32_t
b2l_chip_going(const struct b2l_cores_io *io, struct b2l_chip *c, unsigned cpu, bool off, uint64_t now, uint64_t alarm, uint64_t least,
    uint32_t pins, bool quiet)
{
	uint64_t first = UINT64_MAX;

	c->down |= 1u << cpu;
	c->alarm[cpu] = alarm;
	if (!c->armed) {
		return B2L_ASK_CORE;
	}
	if (off) {
		/* the last of the two big ones takes their shared part with it; the other six have theirs in common, and it stays */
		if ((B2L_CHIP_BIG >> cpu & 1u) == 0 || (c->down & B2L_CHIP_BIG) != B2L_CHIP_BIG) {
			return B2L_ASK_CORE;
		}
		io->write(io->ctx, B2L_CORES_PMU + B2L_CORE_HINT + 4u * cpu, B2L_CORE_HINT_CLUSTER);
		return B2L_ASK_CLUSTER;
	}
	if (c->down != B2L_CORES_ALL || (B2L_CHIP_MAY_ASK >> cpu & 1u) == 0 || c->in) {
		return B2L_ASK_CORE;
	}
	for (unsigned i = 0; i < B2L_CORES_COUNT; i++) {
		first = c->alarm[i] < first ? c->alarm[i] : first;
	}
	if (first <= now || first - now < least) {
		c->soon++;
		return B2L_ASK_CORE;
	}
	if (!quiet || (io->read(io->ctx, B2L_CORES_PMU + B2L_CHIP_UNITS + 4u * B2L_CHIP_DEBUG_WORD) & B2L_CHIP_DEBUG_BIT) == 0 ||
	    (io->read(io->ctx, B2L_CORES_PMU + B2L_CLUSTER_BIG_STATE) & 1u) != 0) {
		c->busy++;
		return B2L_ASK_CORE;
	}
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_PINS_MASK, ~pins);
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_PINS_MASK2, 0xffffffffu);
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_WAKE_WHO, 0);
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_WAKE_ON, B2L_CHIP_WAKES);
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_WAKE2_WHO, 0);
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_WAKE2_ON, 0);
	io->write(io->ctx, B2L_CORES_PMU + B2L_CORE_HINT + 4u * cpu, B2L_CORE_HINT_CHIP);
	for (unsigned i = 0; i < 4; i++) {
		io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_UNITS_MASK + 4u * i, i == B2L_CHIP_DEBUG_WORD ? ~B2L_CHIP_DEBUG_BIT : 0xffffffffu);
	}
	c->in = true;
	c->since = now;
	c->times++;
	return B2L_ASK_CHIP;
}

/*
 * `cpu' is back, before its b2l_core_back(). `stayed': the monitor returned to it, its power never went. The first one back puts
 * away what was written for the chip; that nobody lost power says the sequence was cut short, and it is told so.
 */
static inline void
b2l_chip_back(const struct b2l_cores_io *io, struct b2l_chip *c, unsigned cpu, bool stayed, uint64_t now)
{
	c->down &= ~(1u << cpu);
	if (!c->in) {
		return;
	}
	c->in = false;
	c->ticks += now - c->since;
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_WAKE_ON, 0);
	io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_WAKE2_ON, 0);
	b2l_chip_settle(io, 0x1a00u, 1u << 6);
	b2l_chip_settle(io, 0x1b00u, 0xffffffffu);
	b2l_chip_settle(io, 0x1f00u, 0xffffffffu);
	if (stayed) {
		c->cut_short++;
		b2l_cores_bits(io, B2L_CORES_PMU + B2L_CHIP_SEQUENCER, B2L_CHIP_SEQUENCER_ASKED, 0);
		b2l_chip_settle(io, 0x0400u, 1u << 0);
	}
	for (unsigned i = 0; i < 4; i++) {
		io->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_UNITS_MASK + 4u * i, 0);
	}
}
#endif
