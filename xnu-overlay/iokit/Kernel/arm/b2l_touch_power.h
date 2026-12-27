/* SPDX-License-Identifier: BSD-2-Clause
 * The touch chip without power while the display is off (round 164).
 *
 * Since boot 62 it is not asked anything in the dark, but it was never told: it looked for fingers all night, on 3.0 V that come
 * from the battery and pass none of the power chips' meters. The stock kernel takes both of its supplies away when the display
 * goes off and nothing is to wake it by a finger (read for its facts, GPL: nothing copied): the 3.0 V first, the 1.8 V 4 ms
 * later; back the other way round, 1 ms apart, and the chip answers after 70 ms, set up again from nothing.
 *
 * Here the driver's poll, every 30 ms in the dark, takes one step at a time: nothing waits. Before the first night it is tried in
 * the dark, off and on again, with the time the chip takes to answer measured; one that does not come back is given its power
 * again, and after three such it keeps it for the rest of the boot, as it always had. The power key counts as the display: the
 * chip is on its way before the picture is.
 *
 * Round 165 (boot 178): asked every 10 ms and cut off after 3, for 0.7 s, it answered nothing three times; left alone for a second
 * it answered at once. The stock kernel lets a question end, asks 20 ms after the last, and waits 2 s. So does the trial now. One
 * that needs longer than B2L_TP_SOON_US would miss the first touch after the display: it keeps its power, and is told to stop
 * looking for fingers instead (its "sense off"), from which the set-up of every start brings it back. That is tried first too.
 *
 * Nothing but C's own types: tests/test_touch_power.py compiles this file as it is.
 */
#ifndef B2L_TOUCH_POWER_H
#define B2L_TOUCH_POWER_H
#include <stdbool.h>
#include <stdint.h>

/* The main power chip's registers: on in bits 7:6, the voltage below, 25 mV a step from 0.7 V and from 1.8 V. */
#define B2L_TP_IO               0x58u   /* LDO19M, "tsp_io" */
#define B2L_TP_ANALOG           0x60u   /* LDO27M, "tsp_avdd" */
#define B2L_TP_IO_1V8           44u
#define B2L_TP_ANALOG_3V0       48u
#define B2L_TP_ON               0xc0u
#define B2L_TP_VOLTS            0x3fu

#define B2L_TP_DARK_US          2000000u        /* the display off for that long */
#define B2L_TP_APART_OFF_US     4000u
#define B2L_TP_APART_ON_US      1000u
#define B2L_TP_BOOT_US          70000u
#define B2L_TP_ASK_US           20000u          /* then asked that often */
#define B2L_TP_LATE_US          700000u         /* and not for longer: off and on once more */
#define B2L_TP_TRIAL_LATE_US    2500000u        /* in the trial nobody waits for it: what it needs is to be learnt */
#define B2L_TP_AGAIN_OFF_US     100000u         /* off for that long before it is given its power once more */
#define B2L_TP_SOON_US          300000u         /* back within that, or it is not worth its power */
#define B2L_TP_TRIAL_OFF_US     1000000u
#define B2L_TP_LOSSES           3u

enum b2l_tp_where { B2L_TP_POWERED, B2L_TP_ANALOG_OFF, B2L_TP_DARK, B2L_TP_IO_ON, B2L_TP_STARTING, B2L_TP_HUSHED };
/* GOOD: without its power in the dark. HUSH: with it, but looking for no finger (HUSH_ASKED: to be tried). BAD: neither. */
enum b2l_tp_answer { B2L_TP_NOT_ASKED, B2L_TP_ASKED, B2L_TP_GOOD, B2L_TP_BAD, B2L_TP_HUSH_ASKED, B2L_TP_HUSH };
enum b2l_tp_do {
	B2L_TP_NOTHING,
	B2L_TP_FORGET,          /* the chip loses its power now: nothing of it is to be read, no finger is down */
	B2L_TP_SET_UP,          /* it may answer: set it up, and say how it went with b2l_tp_set_up() */
	B2L_TP_QUIET,           /* tell it to stop looking for fingers: nothing of it is to be read, no finger is down */
	B2L_TP_LEAVE            /* it has its power and will keep it, but did not answer: the driver's own slow way */
};

struct b2l_touch_power {
	uint8_t where, answer;          /* answer: of the trial */
	uint8_t io, analog;             /* both registers as they were found */
	bool known, trial;
	unsigned losses, nights;
	uint64_t since, asked, back;    /* us; back: since when it is to look for fingers again */
	uint32_t took, power_took;      /* us to the last good set-up; from the power to the last one after it */
	unsigned questions;             /* since it has its power again */
};

struct b2l_tp_io {
	void *ctx;
	bool (*read)(void *ctx, uint8_t reg, uint8_t *v);
	bool (*write)(void *ctx, uint8_t reg, uint8_t v);
};

/* The only values that may be written there: the voltage it is made for, on or off. */
static inline bool
b2l_tp_may_write(uint32_t reg, uint8_t v)
{
	const uint8_t on = v & B2L_TP_ON;

	return ((reg == B2L_TP_IO && (v & B2L_TP_VOLTS) == B2L_TP_IO_1V8) || (reg == B2L_TP_ANALOG && (v & B2L_TP_VOLTS) == B2L_TP_ANALOG_3V0)) &&
	    (on == 0 || on == 0x40u || on == 0x80u || on == B2L_TP_ON);
}

static inline bool
b2l_tp_find(struct b2l_touch_power *p, const struct b2l_tp_io *io)
{
	if (!p->known) {
		uint8_t a = 0, b = 0;
		if (!io->read(io->ctx, B2L_TP_IO, &a) || !io->read(io->ctx, B2L_TP_ANALOG, &b)) {
			return false;
		}
		p->io = a;
		p->analog = b;
		p->known = true;
	}
	return true;
}

/* On and at the voltages the device tree has: else they are somebody else's business. */
static inline bool
b2l_tp_fit(const struct b2l_touch_power *p)
{
	return p->known && b2l_tp_may_write(B2L_TP_IO, p->io) && b2l_tp_may_write(B2L_TP_ANALOG, p->analog) && (p->io & B2L_TP_ON) != 0 &&
	    (p->analog & B2L_TP_ON) != 0;
}

/* It did not come back in time, or a supply did not take its order. */
static inline enum b2l_tp_do
b2l_tp_lost(struct b2l_touch_power *p, const struct b2l_tp_io *io, uint64_t now)
{
	p->since = now;
	if (++p->losses >= B2L_TP_LOSSES) {
		/* both on, whatever they are: with its power it is the driver's again */
		/* (it was asked, so it has both supplies: they stay as they are) */
		p->where = B2L_TP_POWERED;
		p->answer = B2L_TP_HUSH_ASKED;
		p->trial = false;
		p->losses = 0;
		return B2L_TP_LEAVE;
	}
	p->where = io->write(io->ctx, B2L_TP_ANALOG, p->analog & B2L_TP_VOLTS) ? B2L_TP_ANALOG_OFF : B2L_TP_STARTING;
	p->asked = now;
	return B2L_TP_NOTHING;
}

/*
 * One look. `dark': the display is off and no key was pressed lately; `may': this rest is allowed (the trial was good, or asks);
 * `works': the chip is set up. In the dark it is taken away, else given back, whatever step it was at.
 */
static inline enum b2l_tp_do
b2l_tp_step(struct b2l_touch_power *p, const struct b2l_tp_io *io, uint64_t now, bool dark, bool may, bool works)
{
	const uint64_t past = now - p->since;

	switch (p->where) {
	case B2L_TP_POWERED:
		if (!dark || !may || !works || p->answer == B2L_TP_BAD || p->answer == B2L_TP_NOT_ASKED) {
			p->since = now;
			return B2L_TP_NOTHING;
		}
		if (past < B2L_TP_DARK_US) {
			return B2L_TP_NOTHING;
		}
		if (p->answer == B2L_TP_HUSH_ASKED || p->answer == B2L_TP_HUSH) {
			p->trial = p->answer == B2L_TP_HUSH_ASKED;
			p->where = B2L_TP_HUSHED;
			p->since = now;
			p->back = p->asked = 0;
			p->nights++;
			return B2L_TP_QUIET;
		}
		if (!b2l_tp_find(p, io)) {
			return B2L_TP_NOTHING;          /* the channel is busy: at the next look */
		}
		if (!b2l_tp_fit(p)) {
			p->answer = B2L_TP_HUSH_ASKED;  /* its supplies are left alone */
			return B2L_TP_NOTHING;
		}
		if (!io->write(io->ctx, B2L_TP_ANALOG, p->analog & B2L_TP_VOLTS)) {
			return B2L_TP_NOTHING;
		}
		p->trial = p->answer == B2L_TP_ASKED;
		p->where = B2L_TP_ANALOG_OFF;
		p->since = now;
		p->nights++;
		return B2L_TP_FORGET;
	case B2L_TP_ANALOG_OFF:
		/* (both go off before either comes back: a chip with half its power is in no state one knows) */
		if (past >= B2L_TP_APART_OFF_US && io->write(io->ctx, B2L_TP_IO, p->io & B2L_TP_VOLTS)) {
			p->where = B2L_TP_DARK;
			p->since = now;
		}
		return B2L_TP_NOTHING;
	case B2L_TP_DARK:
		if (past < (p->losses ? B2L_TP_AGAIN_OFF_US : B2L_TP_APART_OFF_US) || (dark && !(p->trial && past >= B2L_TP_TRIAL_OFF_US) && p->losses == 0)) {
			return B2L_TP_NOTHING;
		}
		if (io->write(io->ctx, B2L_TP_IO, p->io)) {
			p->where = B2L_TP_IO_ON;
			p->since = now;
		}
		return B2L_TP_NOTHING;
	case B2L_TP_IO_ON:
		if (past >= B2L_TP_APART_ON_US && io->write(io->ctx, B2L_TP_ANALOG, p->analog)) {
			p->where = B2L_TP_STARTING;
			p->since = now;
			p->asked = 0;
			p->questions = 0;
		}
		return B2L_TP_NOTHING;
	case B2L_TP_HUSHED:
		if (p->back == 0) {
			if (dark && !(p->trial && past >= B2L_TP_TRIAL_OFF_US)) {
				return B2L_TP_NOTHING;
			}
			p->back = now;
		}
		if (now - p->back >= B2L_TP_LATE_US) {
			p->where = B2L_TP_POWERED;
			p->since = now;
			p->answer = B2L_TP_BAD;
			p->trial = false;
			return B2L_TP_LEAVE;
		}
		if (p->asked != 0 && now - p->asked < B2L_TP_ASK_US) {
			return B2L_TP_NOTHING;
		}
		p->asked = now;
		return B2L_TP_SET_UP;
	default:
		if (past >= (p->trial && dark ? B2L_TP_TRIAL_LATE_US : B2L_TP_LATE_US)) {
			return b2l_tp_lost(p, io, now);
		}
		if (past < B2L_TP_BOOT_US || (p->asked != 0 && now - p->asked < B2L_TP_ASK_US)) {
			return B2L_TP_NOTHING;
		}
		p->asked = now;
		p->questions++;
		return B2L_TP_SET_UP;
	}
}

/* After B2L_TP_SET_UP: it answered and is set up, or not yet. */
static inline void
b2l_tp_set_up(struct b2l_touch_power *p, uint64_t now, bool good)
{
	if ((p->where != B2L_TP_STARTING && p->where != B2L_TP_HUSHED) || !good) {
		return;
	}
	const bool hushed = p->where == B2L_TP_HUSHED;

	p->took = (uint32_t)(now - (hushed ? p->back : p->since));
	p->where = B2L_TP_POWERED;
	p->since = now;
	p->losses = 0;
	/* (one that needed a second power cycle counts from the last: it came back, and the next time is measured again) */
	if (!hushed) {
		p->power_took = p->took;
	}
	p->answer = hushed ? B2L_TP_HUSH : p->took <= B2L_TP_SOON_US ? B2L_TP_GOOD : B2L_TP_HUSH_ASKED;
	p->trial = false;
}

/* How long until the next look is worth it; 0: as ever. */
static inline uint32_t
b2l_tp_soon_ms(const struct b2l_touch_power *p, bool dark)
{
	return p->where == B2L_TP_POWERED || ((p->where == B2L_TP_DARK || p->where == B2L_TP_HUSHED) && dark && !p->trial) ? 0 :
	    p->where == B2L_TP_STARTING ? 10 : 4;
}
#endif
