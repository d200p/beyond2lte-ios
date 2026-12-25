/* SPDX-License-Identifier: BSD-2-Clause
 * A processor with nothing to do for a while goes without power (round 151).
 *
 * Until here one that waits only had its clock stopped; its power, and what leaks through it, stayed. The stock kernel takes
 * the power away in any wait worth it, through the secure monitor ("c2" in the device tree: one state for each kind of
 * processor, its cost and from how long on it pays), and Apple's processors do the same by themselves: what a processor loses
 * and how it comes back is therefore in this kernel already (resume_idle_cpu). What was missing is the chip's part, here:
 * when, the words of the power controller (b2l_cores.h, the same as for one that is put down for good), and a clock that
 * wakes it. The architected timer stops with the processor's power (the stock tree says so, and the stock kernel does not use
 * it for this); the chip has one timer for each processor outside of them (MCT), whose interrupt the power controller sees.
 *
 * The boot processor never goes: every device's interrupt is sent to it.
 *
 * When: the next timer has to be far enough, and the wait before this one long enough. An interrupt ends most waits before
 * their timer does, and one that ends early costs more than it spares. After a short wait the processor first waits awake for
 * as long as it would have to pay; if nothing came until then, it goes.
 *
 * Whether the idea holds on this phone was open when this was written: HakiOS's port for the S9 has the same for its chip
 * (osfmk/arm64/sweet_c2.c, never run on a phone by November 2026), read for its list of what can go wrong. The code is this
 * port's; numbers and order are the stock tree's and tables'.
 *
 * Plain C over a table of what touches the hardware: tests/test_idle_down.py.
 */
#ifndef B2L_IDLE_DOWN_H
#define B2L_IDLE_DOWN_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_IDLE_CPUS           8u
#define B2L_IDLE_HZ             26000000ull     /* the system counter's, and the MCT's own clock */
#define B2L_IDLE_MARGIN_US      30u
#define B2L_IDLE_FAILS          8u              /* so many refusals of the monitor in a row: no more for this boot */

/* The timers: one block for each processor. */
#define B2L_MCT_PA              0x10040000u
#define B2L_MCT_BYTES           0x1000u
#define B2L_MCT_INTID           502u            /* the first processor's; one after the other */
#define B2L_MCT_LOCAL(cpu)      (0x300u + 0x100u * (cpu))
#define B2L_MCT_TCNTB           0x00u           /* the tick: every (this + 1) periods of its clock */
#define B2L_MCT_ICNTB           0x08u           /* so many ticks to the interrupt; bit 31 takes it over */
#define B2L_MCT_TCON            0x20u
#define B2L_MCT_TCON_RUN        3u              /* the timer and its interrupt; 4 would repeat it */
#define B2L_MCT_CSTAT           0x30u           /* 1: it came. Written to quiet it */
#define B2L_MCT_ENB             0x34u
#define B2L_MCT_WSTAT           0x40u           /* a bit for each word that was taken over: 0 TCNTB, 1 ICNTB, 3 TCON */
#define B2L_MCT_LEAST           15u
#define B2L_MCT_MOST            0x7fffffffu

struct b2l_idle_ops {
	uint64_t (*now)(void);                          /* the system counter */
	uint64_t (*alarm)(void);                        /* this processor's own timer: when */
	void (*set_alarm)(uint64_t at);
	void (*wait)(void);                             /* until an interrupt is pending; interrupts stay off */
	bool (*pending)(void);
	uint32_t (*mct_read)(uint32_t at);
	void (*mct_write)(uint32_t at, uint32_t value);
	void (*tell)(unsigned cpu, bool going);         /* the power controller (b2l_cores.h) */
	int32_t (*away)(void);                          /* the monitor. Comes back only if the power stayed */
};

/* One for each processor, written by it alone; `allowed' by whoever decides. A line of its own. */
struct b2l_idle_cpu {
	uint64_t began;         /* this wait */
	uint64_t alarm;         /* the timer as the kernel had set it */
	uint64_t went;          /* when the power was given away */
	uint64_t away;          /* ticks without power, in all */
	uint64_t latest;        /* the most a timer came late by, in ticks */
	uint32_t times, by_reset, stayed, failed, early, looks, controller_lost;
	int32_t error;          /* the monitor's last refusal */
	uint32_t in_a_row;
	volatile uint32_t allowed;
	volatile uint32_t down;
	bool long_last;         /* the wait before was long enough */
	bool no_timer;          /* its timer does not take what it is told */
} __attribute__((aligned(128)));

/* From how long on it pays, and how long the way back takes (µs, the stock tree: small, middle, big; and a margin for setting
 * the timer outside and for this kernel's own part of the way). */
static inline uint64_t
b2l_idle_worth(unsigned cpu)
{
	return (cpu < 4 ? 2000u : cpu < 6 ? 2500u : 3500u) * (B2L_IDLE_HZ / 1000000u);
}

static inline uint64_t
b2l_idle_return(unsigned cpu)
{
	return (cpu < 4 ? 160u : cpu < 6 ? 190u : 220u) * (B2L_IDLE_HZ / 1000000u) + B2L_IDLE_MARGIN_US * (B2L_IDLE_HZ / 1000000u);
}

/* A word that the timer's slow side has to take over. False: it never did. */
static inline bool
b2l_mct_put(const struct b2l_idle_ops *o, unsigned cpu, uint32_t at, uint32_t value, uint32_t taken)
{
	const uint32_t local = B2L_MCT_LOCAL(cpu);

	o->mct_write(local + at, value);
	for (unsigned i = 0; i < 20000; i++) {
		if (o->mct_read(local + B2L_MCT_WSTAT) & taken) {
			o->mct_write(local + B2L_MCT_WSTAT, taken);
			return true;
		}
	}
	return false;
}

static inline bool
b2l_mct_quiet(const struct b2l_idle_ops *o, unsigned cpu)
{
	const uint32_t local = B2L_MCT_LOCAL(cpu);
	const bool taken = b2l_mct_put(o, cpu, B2L_MCT_TCON, o->mct_read(local + B2L_MCT_TCON) & ~7u, 1u << 3);

	o->mct_write(local + B2L_MCT_CSTAT, 1);
	return taken;
}

/* Once, before the first use. */
static inline bool
b2l_mct_begin(const struct b2l_idle_ops *o, unsigned cpu)
{
	return b2l_mct_quiet(o, cpu) && b2l_mct_put(o, cpu, B2L_MCT_TCNTB, 1, 1u << 0);
}

/* One interrupt so many ticks of the system counter from now. */
static inline bool
b2l_mct_set(const struct b2l_idle_ops *o, unsigned cpu, uint64_t ticks)
{
	uint64_t count = ticks / 2;     /* a tick every second period, as the stock kernel leaves it */

	count = count < B2L_MCT_LEAST ? B2L_MCT_LEAST : count > B2L_MCT_MOST ? B2L_MCT_MOST : count;
	if (!b2l_mct_put(o, cpu, B2L_MCT_ICNTB, 1u << 31 | (uint32_t)count, 1u << 1)) {
		return false;
	}
	o->mct_write(B2L_MCT_LOCAL(cpu) + B2L_MCT_ENB, 1);
	return b2l_mct_put(o, cpu, B2L_MCT_TCON, B2L_MCT_TCON_RUN, 1u << 3);
}

enum b2l_idle_way { B2L_IDLE_WAITS, B2L_IDLE_LOOKS, B2L_IDLE_GOES };

static inline enum b2l_idle_way
b2l_idle_decide(bool long_last, uint64_t now, uint64_t alarm, uint64_t worth, uint64_t way_back)
{
	if (alarm <= now || alarm - now < worth + way_back) {
		return B2L_IDLE_WAITS;
	}
	return long_last ? B2L_IDLE_GOES : B2L_IDLE_LOOKS;
}

/* In place of the wait, on the processor itself, interrupts off. Comes back as from a wait, or not at all: b2l_idle_resumed. */
static inline void
b2l_idle_run(const struct b2l_idle_ops *o, struct b2l_idle_cpu *c, unsigned cpu)
{
	const uint64_t worth = b2l_idle_worth(cpu), way_back = b2l_idle_return(cpu);

	c->began = o->now();
	c->alarm = o->alarm();
	uint64_t now = c->began;
	enum b2l_idle_way way = b2l_idle_decide(c->long_last, now, c->alarm, worth, way_back);
	if (way == B2L_IDLE_LOOKS) {
		o->set_alarm(c->began + worth);
		o->wait();
		now = o->now();
		o->set_alarm(c->alarm);
		if (now - c->began < worth) {
			c->long_last = false;
			return;                 /* somebody wants it */
		}
		for (unsigned i = 0; i < 64 && o->pending(); i++) {
		}
		if (o->pending()) {             /* (its own timer's line falls a moment after it is set again) */
			c->long_last = true;
			return;
		}
		c->looks++;
		way = b2l_idle_decide(true, now, c->alarm, worth, way_back);
	}
	if (way != B2L_IDLE_GOES) {
		o->wait();
	} else if (!b2l_mct_set(o, cpu, c->alarm - now - way_back)) {
		c->no_timer = true;             /* nothing would wake it in time */
		c->allowed = 0;
		(void)b2l_mct_quiet(o, cpu);
		o->wait();
	} else {
		c->went = o->now();
		c->times++;
		__atomic_store_n(&c->down, 1, __ATOMIC_RELEASE);
		o->tell(cpu, true);
		const int32_t said = o->away();
		o->tell(cpu, false);            /* something was pending already, or the monitor does not want to */
		(void)b2l_mct_quiet(o, cpu);
		__atomic_store_n(&c->down, 0, __ATOMIC_RELEASE);
		if (said == 0) {
			c->stayed++;
			c->in_a_row = 0;
		} else {
			c->failed++;
			c->error = said;
			if (++c->in_a_row >= B2L_IDLE_FAILS) {
				c->allowed = 0;
			}
		}
	}
	c->long_last = o->now() - c->began >= worth;
}

/* On the way back through the reset vector, once the kernel knows which processor this is; interrupts still off. */
static inline void
b2l_idle_resumed(const struct b2l_idle_ops *o, struct b2l_idle_cpu *c, unsigned cpu, bool controller_lost)
{
	const uint64_t now = o->now(), worth = b2l_idle_worth(cpu);

	o->tell(cpu, false);
	(void)b2l_mct_quiet(o, cpu);
	o->set_alarm(c->alarm);         /* one that is past comes at once */
	c->by_reset++;
	c->in_a_row = 0;
	c->controller_lost += controller_lost;
	c->away += now - c->went;
	c->early += now - c->went < worth;
	if (now > c->alarm && now - c->alarm > c->latest) {
		c->latest = now - c->alarm;
	}
	c->long_last = now - c->began >= worth;
	__atomic_store_n(&c->down, 0, __ATOMIC_RELEASE);
}
#endif
