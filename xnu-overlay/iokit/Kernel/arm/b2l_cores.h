/* SPDX-License-Identifier: BSD-2-Clause
 * The four larger processors without power while the phone lies in the dark (round 149).
 *
 * Until here a processor with nothing to do only waited, its clock stopped and its power on. The stock kernel takes the power
 * away through the secure monitor; Apple's has a way of its own to put processors down while the system runs (its scheduler
 * moves the threads and the timers off, waits for the processor to be gone, and starts it again like at boot), which every
 * iPhone uses and which was closed here for want of the chip's part. This is the chip's part: what the stock kernel writes
 * beside the monitor's call, and when the phone wants fewer. The addresses and the order are facts of the chip.
 *
 * One processor's words are at `b2l_core_at' in the PMU: its power's state 4 further, what tells the power controller of an
 * interrupt 0x44 further. The group words of the second page are shared by all eight: the caller has a lock.
 */
#ifndef B2L_CORES_H
#define B2L_CORES_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_CORES_PMU           0x15860000u
#define B2L_CORES_GROUPS        0x15870000u     /* the power controller's interrupt groups */
#define B2L_CORES_COUNT         8u
#define B2L_CORES_FIRST         4u              /* the ones that may go: two middle, two big. The boot processor never */
#define B2L_CORES_ALL           0xffu
#define B2L_CORES_DARK          0x0fu
#define B2L_CORES_QUIET         20u             /* looks in a row with nothing to do (250 ms each) before they go */

#define B2L_CORE_STATUS         0x04u
#define B2L_CORE_INT_EN         0x44u
#define B2L_CORE_INT_EN_BIT     (1u << 3)
#define B2L_CORE_HINT           0x0860u         /* a word each: what the processor is about to do */
#define B2L_CORE_HINT_RUNS      0u
#define B2L_CORE_HINT_OFF       1u
#define B2L_GROUP1_PENDING      0x0108u
#define B2L_GROUP1_CLEAR        0x010cu
#define B2L_GROUP2_ENABLE       0x0200u
#define B2L_GROUP2_PENDING      0x0208u
#define B2L_GROUP2_CLEAR        0x020cu

static const uint16_t b2l_core_at[B2L_CORES_COUNT] = { 0x1000, 0x1080, 0x1100, 0x1180, 0x1300, 0x1380, 0x1500, 0x1580 };

struct b2l_cores_io {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t at);
	void (*write)(void *ctx, uint32_t at, uint32_t value);
};

static inline void
b2l_cores_bits(const struct b2l_cores_io *io, uint32_t at, uint32_t mask, uint32_t value)
{
	io->write(io->ctx, at, (io->read(io->ctx, at) & ~mask) | value);
}

/* On the processor itself, the last thing before the monitor is asked to take its power. */
static inline void
b2l_core_going(const struct b2l_cores_io *io, unsigned cpu)
{
	const uint32_t bit = 1u << cpu;

	io->write(io->ctx, B2L_CORES_PMU + B2L_CORE_HINT + 4u * cpu, B2L_CORE_HINT_OFF);
	b2l_cores_bits(io, B2L_CORES_GROUPS + B2L_GROUP2_ENABLE, bit, bit);
	const uint32_t left = io->read(io->ctx, B2L_CORES_GROUPS + B2L_GROUP1_PENDING) & (bit | bit << 8);
	if (left != 0) {
		io->write(io->ctx, B2L_CORES_GROUPS + B2L_GROUP1_CLEAR, left);
	}
	b2l_cores_bits(io, B2L_CORES_PMU + b2l_core_at[cpu] + B2L_CORE_INT_EN, B2L_CORE_INT_EN_BIT, B2L_CORE_INT_EN_BIT);
}

/* On the processor itself, one of the first things once it runs again. */
static inline void
b2l_core_back(const struct b2l_cores_io *io, unsigned cpu)
{
	const uint32_t bit = 1u << cpu;

	io->write(io->ctx, B2L_CORES_PMU + B2L_CORE_HINT + 4u * cpu, B2L_CORE_HINT_RUNS);
	b2l_cores_bits(io, B2L_CORES_GROUPS + B2L_GROUP2_ENABLE, bit, 0);
	const uint32_t left = io->read(io->ctx, B2L_CORES_GROUPS + B2L_GROUP2_PENDING) & bit;
	if (left != 0) {
		io->write(io->ctx, B2L_CORES_GROUPS + B2L_GROUP2_CLEAR, left);
	}
	b2l_cores_bits(io, B2L_CORES_PMU + b2l_core_at[cpu] + B2L_CORE_INT_EN, B2L_CORE_INT_EN_BIT, 0);
}

static inline bool
b2l_core_has_power(const struct b2l_cores_io *io, unsigned cpu)
{
	return (io->read(io->ctx, B2L_CORES_PMU + b2l_core_at[cpu] + B2L_CORE_STATUS) & 1u) != 0;
}

/*
 * How many are wanted. They go after a while with nothing to do and come back at once: at the first look that finds work, and
 * before the panel wakes. The while grows, up to a minute, when they were not long gone: coming and going costs too.
 */
struct b2l_cores_rule {
	unsigned quiet, gone, wait;
	bool less;
};
#define B2L_CORES_SHORT         40u             /* gone for fewer looks than this (10 s) was not worth it */
#define B2L_CORES_WAIT_MOST     240u            /* a minute */

static inline bool
b2l_cores_step(struct b2l_cores_rule *r, bool rest)
{
	if (r->wait == 0) {
		r->wait = B2L_CORES_QUIET;
	}
	if (!rest) {
		if (r->less) {
			r->wait = r->gone >= B2L_CORES_SHORT ? B2L_CORES_QUIET :
			    r->wait * 2 > B2L_CORES_WAIT_MOST ? B2L_CORES_WAIT_MOST : r->wait * 2;
		}
		r->quiet = r->gone = 0;
		r->less = false;
	} else if (r->less) {
		r->gone++;
	} else if (++r->quiet >= r->wait) {
		r->less = true;
		r->gone = 0;
	}
	return r->less;
}
#endif
