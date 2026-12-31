/* SPDX-License-Identifier: BSD-2-Clause
 * The panel without power while the display is off (round 171, docs/power.md).
 *
 * Until now "off" was the panel's own sleep: display off, sleep in. Its controller stayed on three supplies of a power chip of its
 * own (S2DOS05: 1.6 V, 1.8 V and 3.0 V, straight from the battery and past every meter of the other two), its reset was held up,
 * and the link's clock ran for a panel that did not listen. The stock kernel takes all of it away (read for its facts, GPL:
 * nothing copied; seen in the recovery with the display off: the three supplies disabled): the link goes to its lowest state,
 * the reset down, the supplies off.
 *
 * A panel that lost its power has lost its setup. What a wake sends (panelOn(), 22 packets, and 3 for its light) is the setup of Samsung's own start,
 * except for what the boot loader wrote for the brightness: gamma, the lit part of a line, supplies' levels, and the like. Those
 * are nobody's tables here: they are read out of the panel once, while it still has them (b2l_pp_keep), and written back after every
 * return (b2l_pp_give). They stay in memory: no log has them, only how many there were. Two pieces of 0xb1 are not read (round 174):
 * the second needs 155 bytes in one answer, which the panel does not give (boot 187), and both are the same on every panel of this kind.
 *
 * It is tried before it counts, one step after the other (round 175): the link down and up again with the panel's power on; the power off,
 * 0.4 s, and back; then with the link's PLL off as well. After each the panel is set up, everything is read again and compared. The first
 * step that does not come back equal ends it, for this build and not only for this boot; one that fails later is given its power anew,
 * and after the second time it is never cut again.
 *
 * Build 163 left the owner with a dark display in a phone that worked (boot 189): the link's way out took its two requests back in the
 * wrong order, the way out's first, and with the way in's still standing the link went down again at once. The trial saw that the panel
 * did not come back, and went, leaving it so. Whoever finds a panel that does not answer now brings it back (b2l_pp_revive), in the trial
 * and in every wake: supplies, clock, link, reset, in the order of the stock kernel's own start of a panel.
 *
 * Build 165 (boot 192) said no at the first step, the link down and up with the panel's power on: 2 of the 112 bytes were gone. That was the
 * trial's own fault. The panel's sleep alone costs it the lit part of a line, two bytes; every wake sends that again (panelRestore), and the
 * trial's first step did not. Now each step is given what a wake gives, and the registers that lost something are named (round 177).
 *
 * The supply chip hangs on two wires (GPM10-0 clock, GPM11-0 data) that nobody else uses; they are moved by hand here, and only
 * while a byte is said. Of its switches only the enable register is ever written, and only the three bits
 * of the panel's supplies; the other register written is its meter's (b2l_panel_meter.h).
 *
 * Nothing but C's own types: tests/test_panel_power.py compiles this file as it is.
 */
#ifndef B2L_PANEL_POWER_H
#define B2L_PANEL_POWER_H
#include <stdbool.h>
#include <stdint.h>

/* The supply chip. */
#define B2L_PP_CHIP             0x60u   /* on its bus, seven bits */
#define B2L_PP_EN               0x03u
#define B2L_PP_LDO1             0x04u   /* 1.8 V: the panel's logic wires */
#define B2L_PP_LDO4             0x07u   /* 3.0 V: its analogue part */
#define B2L_PP_BUCK             0x09u   /* 1.6 V: its controller */
#define B2L_PP_LDO1_1V8         12u     /* 25 mV a step from 1.5 V */
#define B2L_PP_LDO4_3V0         12u     /* 25 mV a step from 2.7 V */
#define B2L_PP_BUCK_1V5         0x9fu   /* 6.25 mV a step from 506.25 mV; 1.5 to 1.6 V are right for it */
#define B2L_PP_BUCK_1V6         0xafu
#define B2L_PP_ON_LDO1          0x01u
#define B2L_PP_ON_LDO4          0x08u
#define B2L_PP_ON_BUCK          0x10u
#define B2L_PP_ON               (B2L_PP_ON_LDO1 | B2L_PP_ON_LDO4 | B2L_PP_ON_BUCK)

/* The link (DSIM) and the clock source of its wires. */
#define B2L_PP_LINK_STATE       0x1cu   /* [3:0] data wires at rest, [7:4] in the lowest state; 8, 9 the same of the clock's */
#define B2L_PP_LINK_CLOCK       0x20u
#define B2L_PP_LINK_ESCAPE      0x2cu
#define B2L_PP_REST_CLOCK       (1u << 8)
#define B2L_PP_LOW_ALL          (1u << 9 | 0xfu << 4)
#define B2L_PP_CLOCK_PLL        (1u << 26)      /* else the oscillator */
#define B2L_PP_CLOCK_FAST       (1u << 20)      /* the clock wire runs */
#define B2L_PP_CLOCK_WORD       (1u << 17)
#define B2L_PP_CLOCK_SLOW       (1u << 16)
#define B2L_PP_ESCAPE_ENTER     (1u << 3 | 1u << 1)
#define B2L_PP_ESCAPE_LEAVE     (1u << 2 | 1u << 0)
#define B2L_PP_PLL_CONTROL      0x100u
#define B2L_PP_PLL_ON           (1u << 12)
#define B2L_PP_PLL_STATE        0x140u
#define B2L_PP_PLL_LOCKED       (1u << 0)

#define B2L_PP_HALF_US          2u              /* half a clock on the wires: 250 kHz at most */
#define B2L_PP_CUT_US           400000u         /* the trial's */
#define B2L_PP_POLLS            1000u           /* of 10 us each */
#define B2L_PP_FAILURES         2u              /* and it keeps its power for the rest of the boot */

static const uint8_t b2l_pp_line[] = { 0x01, 0xaf, 0x00, 0x54, 0x68, 0xcc, 0x78, 0x30, 0xcc, 0x64, 0xff };     /* with every brightness */
static const uint8_t b2l_pp_gamma_mode[] = { 0x00, 0x01, 0x00, 0x01, 0x00, 0x00 };                              /* once, at its start */

/* What a wake does not send and the boot loader set: register, first byte, how many, and what, where it is known and not read. In the
 * order they are written. */
struct b2l_pp_window { uint8_t reg, from, bytes; const uint8_t *told; };
static const struct b2l_pp_window b2l_pp_windows[] = {
	{ 0xca, 0x00, 34, 0 },  /* gamma */
	{ 0xb1, 0x00, 2, 0 }, { 0xb1, 0x06, 11, b2l_pp_line }, { 0xb1, 0x95, 6, b2l_pp_gamma_mode },    /* the lit part of a line, its
	                                                                 * corrections, the gamma's mode */
	{ 0xb5, 0x00, 3, 0 }, { 0xb5, 0x38, 1, 0 },                     /* the emission supply, by temperature */
	{ 0xf4, 0x00, 2, 0 },                                           /* the gates' and the pixels' first supply */
	{ 0x95, 0x00, 28, 0 },                                          /* the correction for the supply's drop */
	{ 0x96, 0x02, 2, 0 },
	{ 0xf6, 0x04, 1, 0 }, { 0xf6, 0x0b, 1, 0 },
	{ 0x86, 0x00, 15, 0 },
	{ 0xb4, 0x00, 6, 0 },                                           /* the current limit's control */
};
#define B2L_PP_WINDOWS          (sizeof(b2l_pp_windows) / sizeof(b2l_pp_windows[0]))
#define B2L_PP_KEPT             112u            /* the sum of `bytes' */
#define B2L_PP_LONGEST          57u             /* the furthest end of one that is read: from its register's first byte on */

enum b2l_pp_answer { B2L_PP_NOT_TRIED, B2L_PP_DEEP, B2L_PP_PLAIN, B2L_PP_NEVER };     /* DEEP: the link's PLL off too */

struct b2l_panel_power {
	uint8_t answer;
	bool cut, known, kept, deep;
	uint8_t enable;                 /* the supply chip's register as it was found */
	uint32_t clock;                 /* the link's */
	uint32_t times, bad;
	const char *why;                /* of the last thing that went wrong; NULL: nothing did */
	uint32_t gone;                  /* the registers of the last b2l_pp_missing() that differed, the first four, 8 bits each */
	uint32_t unread;                /* the window that did not come whole: its register << 16 | how many bytes did; 0: all did */
	uint8_t keep[B2L_PP_KEPT];
};

struct b2l_pp_io {
	void *ctx;
	void (*wire)(void *ctx, unsigned which, bool free);     /* 0 the clock, 1 the data: let go (it rises), or pulled down */
	bool (*high)(void *ctx, unsigned which);
	void (*bus)(void *ctx, bool ours);                      /* the two wires taken from the bus's own block, or given back */
	uint32_t (*read)(void *ctx, bool pll, uint32_t at);     /* the link's registers, or its clock source's */
	void (*write)(void *ctx, bool pll, uint32_t at, uint32_t value);
	void (*reset)(void *ctx, bool up);
	void (*wait)(void *ctx, uint32_t us);
	bool (*send)(void *ctx, const uint8_t *bytes, uint32_t n);              /* a packet to the panel */
	uint32_t (*ask)(void *ctx, uint8_t reg, uint8_t *bytes, uint32_t n);    /* how many came */
};

/* ---- the two wires ---- */

static inline void
b2l_pp_half(const struct b2l_pp_io *io)
{
	io->wait(io->ctx, B2L_PP_HALF_US);
}

/* The clock let go, and up: a chip may hold it down for a while. */
static inline bool
b2l_pp_clock_up(const struct b2l_pp_io *io)
{
	io->wire(io->ctx, 0, true);
	for (unsigned i = 0; i < 100; i++) {
		b2l_pp_half(io);
		if (io->high(io->ctx, 0)) {
			return true;
		}
	}
	return false;
}

static inline bool
b2l_pp_start(const struct b2l_pp_io *io)
{
	io->wire(io->ctx, 1, true);
	b2l_pp_half(io);
	if (!b2l_pp_clock_up(io) || !io->high(io->ctx, 1)) {
		return false;
	}
	io->wire(io->ctx, 1, false);
	b2l_pp_half(io);
	io->wire(io->ctx, 0, false);
	return true;
}

static inline void
b2l_pp_stop(const struct b2l_pp_io *io)
{
	io->wire(io->ctx, 1, false);
	b2l_pp_half(io);
	(void)b2l_pp_clock_up(io);
	io->wire(io->ctx, 1, true);
	b2l_pp_half(io);
}

static inline bool
b2l_pp_bit(const struct b2l_pp_io *io, bool out, bool *in)
{
	io->wire(io->ctx, 1, out);
	b2l_pp_half(io);
	if (!b2l_pp_clock_up(io)) {
		return false;
	}
	*in = io->high(io->ctx, 1);
	io->wire(io->ctx, 0, false);
	return true;
}

/* A byte out; true: it was taken. */
static inline bool
b2l_pp_say(const struct b2l_pp_io *io, uint8_t byte)
{
	bool in = true;

	for (unsigned i = 0; i < 8; i++) {
		if (!b2l_pp_bit(io, (byte >> (7 - i) & 1u) != 0, &in)) {
			return false;
		}
	}
	return b2l_pp_bit(io, true, &in) && !in;
}

/* One question to the supply chip: `value' written (`put') or read. The bus is free again whatever happens. */
static inline bool
b2l_pp_supply(const struct b2l_pp_io *io, uint8_t reg, uint8_t *value, bool put)
{
	bool good, in = false;

	io->bus(io->ctx, true);
	/* (a chip left in the middle of a byte by whoever spoke last lets go of the data within nine clocks) */
	for (unsigned i = 0; i < 9 && !io->high(io->ctx, 1); i++) {
		io->wire(io->ctx, 0, false);
		b2l_pp_half(io);
		(void)b2l_pp_clock_up(io);
	}
	good = b2l_pp_start(io) && b2l_pp_say(io, B2L_PP_CHIP << 1) && b2l_pp_say(io, reg);
	if (good && put) {
		good = b2l_pp_say(io, *value);
	} else if (good) {
		uint8_t byte = 0;
		good = b2l_pp_start(io) && b2l_pp_say(io, B2L_PP_CHIP << 1 | 1u);
		for (unsigned i = 0; i < 8 && good; i++) {
			good = b2l_pp_bit(io, true, &in);
			byte = (uint8_t)(byte << 1 | (in ? 1u : 0u));
		}
		good = good && b2l_pp_bit(io, true, &in);       /* no more, thank you */
		if (good) {
			*value = byte;
		}
	}
	b2l_pp_stop(io);
	io->bus(io->ctx, false);
	return good;
}

/* Is it the chip, and are the panel's supplies what they are made for? Asked once; nothing is written before. */
static inline bool
b2l_pp_find(struct b2l_panel_power *p, const struct b2l_pp_io *io)
{
	uint8_t on = 0, ldo1 = 0, ldo4 = 0, buck = 0;

	if (p->known) {
		return true;
	}
	if (!b2l_pp_supply(io, B2L_PP_EN, &on, false) || !b2l_pp_supply(io, B2L_PP_LDO1, &ldo1, false) ||
	    !b2l_pp_supply(io, B2L_PP_LDO4, &ldo4, false) || !b2l_pp_supply(io, B2L_PP_BUCK, &buck, false)) {
		p->why = "the panel's supply chip does not answer";
		return false;
	}
	if ((on & B2L_PP_ON) != B2L_PP_ON || (ldo1 & 0x7fu) != B2L_PP_LDO1_1V8 || (ldo4 & 0x7fu) != B2L_PP_LDO4_3V0 ||
	    buck < B2L_PP_BUCK_1V5 || buck > B2L_PP_BUCK_1V6) {
		p->why = "the panel's supplies are not as the device tree has them";
		return false;
	}
	p->enable = on;
	p->known = true;
	return true;
}

/* One supply on or off, and read back. The other bits stay as they were found. */
static inline bool
b2l_pp_turn(struct b2l_panel_power *p, const struct b2l_pp_io *io, uint8_t which, bool on)
{
	uint8_t now = 0, want;

	for (unsigned tries = 0; tries < 3; tries++) {
		if (!b2l_pp_supply(io, B2L_PP_EN, &now, false)) {
			continue;
		}
		want = (uint8_t)((p->enable & ~B2L_PP_ON) | (now & B2L_PP_ON & ~which) | (on ? which : 0));
		if (now == want) {
			return true;
		}
		(void)b2l_pp_supply(io, B2L_PP_EN, &want, true);
		if (b2l_pp_supply(io, B2L_PP_EN, &now, false) && now == want) {
			return true;
		}
	}
	return false;
}

/* ---- the link ---- */

static inline bool
b2l_pp_until(const struct b2l_pp_io *io, bool pll, uint32_t at, uint32_t mask, uint32_t want)
{
	for (unsigned i = 0; i < B2L_PP_POLLS; i++) {
		if ((io->read(io->ctx, pll, at) & mask) == want) {
			return true;
		}
		io->wait(io->ctx, 10);
	}
	return false;
}

static inline void
b2l_pp_change(const struct b2l_pp_io *io, bool pll, uint32_t at, uint32_t mask, uint32_t value)
{
	io->write(io->ctx, pll, at, (io->read(io->ctx, pll, at) & ~mask) | value);
}

/* All five pairs of wires to their lowest state, both of each at 0 V: nothing flows into a panel without power. */
static inline bool
b2l_pp_link_down(struct b2l_panel_power *p, const struct b2l_pp_io *io, bool deep)
{
	const uint32_t clock = io->read(io->ctx, false, B2L_PP_LINK_CLOCK);

	if (p->clock == 0 || (clock & B2L_PP_CLOCK_FAST) != 0) {        /* never the one of a link that was left half way */
		p->clock = clock;
	}
	b2l_pp_change(io, false, B2L_PP_LINK_CLOCK, B2L_PP_CLOCK_FAST, 0);
	if (!b2l_pp_until(io, false, B2L_PP_LINK_STATE, B2L_PP_REST_CLOCK, B2L_PP_REST_CLOCK)) {
		p->why = "the link's clock does not come to rest";
		io->write(io->ctx, false, B2L_PP_LINK_CLOCK, p->clock);
		return false;
	}
	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_ENTER | B2L_PP_ESCAPE_LEAVE, B2L_PP_ESCAPE_ENTER);
	const bool low = b2l_pp_until(io, false, B2L_PP_LINK_STATE, B2L_PP_LOW_ALL, B2L_PP_LOW_ALL);
	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_ENTER, 0);   /* it stays there until it is told to leave */
	if (!low) {
		p->why = "the link does not go to its lowest state";
		io->write(io->ctx, false, B2L_PP_LINK_CLOCK, p->clock);
		return false;
	}
	p->deep = deep;
	if (deep) {
		b2l_pp_change(io, false, B2L_PP_LINK_CLOCK, B2L_PP_CLOCK_PLL, 0);
		b2l_pp_change(io, false, B2L_PP_LINK_CLOCK, B2L_PP_CLOCK_WORD | B2L_PP_CLOCK_SLOW, 0);
		b2l_pp_change(io, true, B2L_PP_PLL_CONTROL, B2L_PP_PLL_ON, 0);
	}
	return true;
}

/* Out of it again: asked down once more, then out, then the request to go down is taken back FIRST. The other way round it falls back. */
static inline bool
b2l_pp_link_leave(const struct b2l_pp_io *io)
{
	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_ENTER | B2L_PP_ESCAPE_LEAVE, B2L_PP_ESCAPE_ENTER);
	(void)b2l_pp_until(io, false, B2L_PP_LINK_STATE, B2L_PP_LOW_ALL, B2L_PP_LOW_ALL);
	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_LEAVE, B2L_PP_ESCAPE_LEAVE);
	(void)b2l_pp_until(io, false, B2L_PP_LINK_STATE, B2L_PP_LOW_ALL, 0);
	io->wait(io->ctx, 1000);                /* the wires' own time to wake */
	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_ENTER, 0);
	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_LEAVE, 0);
	io->wait(io->ctx, 100);
	/* and it is looked at after both are gone, not between them */
	return (io->read(io->ctx, false, B2L_PP_LINK_STATE) & B2L_PP_LOW_ALL) == 0;
}

static inline bool
b2l_pp_link_up(struct b2l_panel_power *p, const struct b2l_pp_io *io)
{
	bool good = true;

	if (p->deep) {
		b2l_pp_change(io, true, B2L_PP_PLL_CONTROL, B2L_PP_PLL_ON, B2L_PP_PLL_ON);
		if (!b2l_pp_until(io, true, B2L_PP_PLL_STATE, B2L_PP_PLL_LOCKED, B2L_PP_PLL_LOCKED)) {
			p->why = "the link's PLL does not lock again";
			good = false;
		}
		io->write(io->ctx, false, B2L_PP_LINK_CLOCK, p->clock & ~B2L_PP_CLOCK_FAST);
		p->deep = false;
	}
	/* (one that is awake already is left alone; and it can only be asked down, to be let out, with its clock wire at rest) */
	if ((io->read(io->ctx, false, B2L_PP_LINK_STATE) & B2L_PP_LOW_ALL) != 0) {
		b2l_pp_change(io, false, B2L_PP_LINK_CLOCK, B2L_PP_CLOCK_FAST, 0);
		if (!b2l_pp_link_leave(io)) {
			(void)b2l_pp_link_leave(io);
		}
	}
	if ((io->read(io->ctx, false, B2L_PP_LINK_STATE) & B2L_PP_LOW_ALL) != 0) {
		p->why = "the link does not leave its lowest state";
		good = false;
	}
	io->write(io->ctx, false, B2L_PP_LINK_CLOCK, p->clock);
	return good;
}

/* ---- the panel ---- */

static inline bool
b2l_pp_supplies(struct b2l_panel_power *p, const struct b2l_pp_io *io)
{
	bool good = b2l_pp_turn(p, io, B2L_PP_ON_LDO4, true);

	good = b2l_pp_turn(p, io, B2L_PP_ON_LDO1, true) && good;
	good = b2l_pp_turn(p, io, B2L_PP_ON_BUCK, true) && good;
	if (!good) {
		p->why = "a supply of the panel's did not take its order";
	}
	return good;
}

/* Its supplies up, its link awake, then its reset: it starts with the wires as it wants to find them. It is asleep then, as after its own
 * sleep, with none of its setup. */
static inline bool
b2l_pp_back(struct b2l_panel_power *p, const struct b2l_pp_io *io)
{
	bool good = b2l_pp_supplies(p, io);

	io->wait(io->ctx, 10000);
	good = b2l_pp_link_up(p, io) && good;
	io->reset(io->ctx, true);
	io->wait(io->ctx, 10000);
	p->cut = false;
	return good;
}

/* The link down and up, the panel's power and reset as they are: what there is to it besides the power. */
static inline bool
b2l_pp_link_trial(struct b2l_panel_power *p, const struct b2l_pp_io *io)
{
	if (!b2l_pp_link_down(p, io, false)) {
		return false;
	}
	io->wait(io->ctx, 20000);
	return b2l_pp_link_up(p, io);
}

/*
 * A panel that does not answer, from whatever was left of it: nothing is taken for granted but `clock', the link's as it was found.
 * `way' 0: its reset and the link. From 1 on its supplies go off first, for as long as they need to be empty. 2: the reset goes up before
 * the link wakes, as the stock kernel has it (its link wakes in the 5 ms after that). As after b2l_pp_back() it has none of its setup then.
 */
static inline bool
b2l_pp_revive(struct b2l_panel_power *p, const struct b2l_pp_io *io, unsigned way)
{
	bool good = true;

	if (!p->known || p->clock == 0) {
		return false;
	}
	io->reset(io->ctx, false);
	if (way != 0) {
		if ((io->read(io->ctx, false, B2L_PP_LINK_STATE) & B2L_PP_LOW_ALL) != B2L_PP_LOW_ALL) {
			(void)b2l_pp_link_down(p, io, false);   /* nothing flows into a panel without power, if it can be had */
		}
		(void)b2l_pp_turn(p, io, B2L_PP_ON_BUCK, false);
		(void)b2l_pp_turn(p, io, B2L_PP_ON_LDO1, false);
		(void)b2l_pp_turn(p, io, B2L_PP_ON_LDO4, false);
		io->wait(io->ctx, 200000);
	}
	good = b2l_pp_supplies(p, io);
	io->wait(io->ctx, 10000);
	if (way == 2) {
		io->reset(io->ctx, true);
		io->wait(io->ctx, 5000);
	}
	p->deep = (io->read(io->ctx, true, B2L_PP_PLL_CONTROL) & B2L_PP_PLL_ON) == 0;
	if (!p->deep) {                         /* else b2l_pp_link_up() starts it and gives the clock back */
		io->write(io->ctx, false, B2L_PP_LINK_CLOCK, p->clock & ~B2L_PP_CLOCK_FAST);
	}
	good = b2l_pp_link_up(p, io) && good;
	io->reset(io->ctx, true);
	io->wait(io->ctx, 10000);
	p->cut = false;
	return good;
}

/* The panel is asleep and nothing is sent to it. False: it has its power, as before. */
static inline bool
b2l_pp_cut(struct b2l_panel_power *p, const struct b2l_pp_io *io, bool deep)
{
	if (p->cut || !p->known || !p->kept) {
		return p->cut;
	}
	if (!b2l_pp_link_down(p, io, deep)) {
		return false;
	}
	io->reset(io->ctx, false);
	io->wait(io->ctx, 1000);
	p->cut = true;
	if (!b2l_pp_turn(p, io, B2L_PP_ON_BUCK, false) || !b2l_pp_turn(p, io, B2L_PP_ON_LDO1, false) ||
	    !b2l_pp_turn(p, io, B2L_PP_ON_LDO4, false)) {
		(void)b2l_pp_back(p, io);
		p->why = "a supply of the panel's did not go off";
		p->cut = true;                  /* it has its power, but not its setup: whoever wakes it gives it that */
		return false;
	}
	p->times++;
	return true;
}

static const uint8_t b2l_pp_open[] = { 0xf0, 0x5a, 0x5a }, b2l_pp_shut[] = { 0xf0, 0xa5, 0xa5 }, b2l_pp_latch[] = { 0xf7, 0x03 };

/* The windows as the panel has them, into `to'; those that are known as they are known. The registers are read from their first byte:
 * this panel knows no other way. */
static inline bool
b2l_pp_windows_read(struct b2l_panel_power *p, const struct b2l_pp_io *io, uint8_t to[B2L_PP_KEPT])
{
	uint8_t all[B2L_PP_LONGEST];
	bool good = io->send(io->ctx, b2l_pp_open, sizeof(b2l_pp_open));
	uint32_t at = 0;

	for (unsigned w = 0; w < B2L_PP_WINDOWS && good; w++) {
		if (b2l_pp_windows[w].told != 0) {
			for (uint32_t i = 0; i < b2l_pp_windows[w].bytes; i++) {
				to[at++] = b2l_pp_windows[w].told[i];
			}
			continue;
		}
		const uint32_t most = b2l_pp_windows[w].from + (uint32_t)b2l_pp_windows[w].bytes;
		const uint32_t came = io->ask(io->ctx, b2l_pp_windows[w].reg, all, most);
		good = came == most;
		if (!good) {
			p->unread = (uint32_t)b2l_pp_windows[w].reg << 16 | (came & 0xffffu);
		}
		for (uint32_t i = 0; i < b2l_pp_windows[w].bytes && good; i++) {
			to[at + i] = all[b2l_pp_windows[w].from + i];
		}
		at += b2l_pp_windows[w].bytes;
	}
	return io->send(io->ctx, b2l_pp_shut, sizeof(b2l_pp_shut)) && good;
}

/* Once, from a panel that has all of it. `line': the lit part of a line that is known to be there (0xb1's first two bytes). */
static inline bool
b2l_pp_keep(struct b2l_panel_power *p, const struct b2l_pp_io *io, uint32_t line)
{
	uint8_t again[B2L_PP_KEPT];

	if (p->kept) {
		return true;
	}
	if (!b2l_pp_windows_read(p, io, p->keep) || !b2l_pp_windows_read(p, io, again)) {
		p->why = "the panel's own setup cannot be read";
		return false;
	}
	for (uint32_t i = 0; i < B2L_PP_KEPT; i++) {
		if (again[i] != p->keep[i]) {
			p->why = "the panel's own setup reads differently each time";
			return false;
		}
	}
	const uint32_t at = b2l_pp_windows[0].bytes;    /* 0xb1 is the second */
	if (((uint32_t)p->keep[at] << 8 | p->keep[at + 1]) != line) {
		p->why = "the panel's own setup is not what was sent to it";
		return false;
	}
	p->kept = true;
	return true;
}

/* How many of the kept bytes the panel does not have now; more than there are: it does not answer. */
static inline uint32_t
b2l_pp_missing(struct b2l_panel_power *p, const struct b2l_pp_io *io)
{
	uint8_t now[B2L_PP_KEPT];
	uint32_t n = 0, at = 0;

	p->gone = 0;
	if (!b2l_pp_windows_read(p, io, now)) {
		return B2L_PP_KEPT + 1;
	}
	for (unsigned w = 0; w < B2L_PP_WINDOWS; w++) {
		const uint32_t before = n;
		for (uint32_t i = 0; i < b2l_pp_windows[w].bytes; i++, at++) {
			n += now[at] != p->keep[at];
		}
		if (n != before && p->gone >> 24 == 0 && (p->gone & 0xffu) != b2l_pp_windows[w].reg) {
			p->gone = p->gone << 8 | b2l_pp_windows[w].reg;
		}
	}
	return n;
}

/* The kept bytes into a panel that is awake: each window by "from this byte on, in that register", then the register. */
static inline bool
b2l_pp_give(const struct b2l_panel_power *p, const struct b2l_pp_io *io)
{
	uint8_t packet[1 + 34];
	bool good = io->send(io->ctx, b2l_pp_open, sizeof(b2l_pp_open));
	uint32_t at = 0;

	for (unsigned w = 0; w < B2L_PP_WINDOWS; w++) {
		const struct b2l_pp_window *const v = &b2l_pp_windows[w];
		const uint8_t from[] = { 0xb0, v->from, v->reg };
		packet[0] = v->reg;
		for (uint32_t i = 0; i < v->bytes; i++) {
			packet[1 + i] = p->keep[at + i];
		}
		at += v->bytes;
		if (v->from != 0) {
			good = io->send(io->ctx, from, sizeof(from)) && good;
		}
		good = io->send(io->ctx, packet, 1u + v->bytes) && good;
	}
	good = io->send(io->ctx, b2l_pp_latch, sizeof(b2l_pp_latch)) && good;
	return io->send(io->ctx, b2l_pp_shut, sizeof(b2l_pp_shut)) && good;
}
#endif
