/* SPDX-License-Identifier: BSD-2-Clause
 * How much the charger may ask of the cable and give the battery (round 171).
 *
 * Nothing set the MAX77705's two limits since the boot loader: with a cable in the battery was never seen to take more than 560 mA,
 * whatever charger was at the other end (boots 140 to 183), and nothing but the chip's own protection stopped a charge in the heat
 * or in the cold. The stock kernel does both, and what it does by which port, in which order, at which temperature, is a table of
 * facts in its battery driver and in the phone's device tree (GPL: nothing copied).
 *
 * By the port: the chip's USB block says what is at the other end two seconds after the voltage comes. A computer 475 mA from the
 * cable and 550 to the battery; a port that says it is a charging one, or a USB-C one that offers 1.5 A, 1500 and 1500; a wall
 * charger, or a USB-C one that offers 3 A, 1800 and 2100; one that says nothing 500 and 500. b2l_charge_most lowers the last ones:
 * 1500 to begin with, two thirds of what this phone's old battery holds. Only 5 volts are ever asked for.
 *
 * By the temperature, the lower always wins: under 15 degrees 750 mA, under 5 330, at 0 none; from 39 with the display on 1200 and
 * 1000 (stock's part of Android does that by the skin's warmth); from 41 none over 4.0 V and 1150 under it; from 50 none. The socket
 * at 70 degrees, or at 61 and 20 more than the battery: none until the cable is pulled. No temperature known, or an old one: the
 * computer's. A cell over 4.4 V twice: none until the cable is pulled.
 *
 * A charger or a cable too weak for it: when the chip says that the voltage gives way, 100 mA less every tenth of a second, and what
 * was found is kept until the cable goes. When it goes both limits go back to the computer's, for the next one.
 *
 * Every write is read back, and changes only its own bits. Three that do not take: the computer's again, and hands off this cable.
 * The float voltage, the one number here that can harm a battery, is never touched.
 *
 * Nothing here knows the kernel: tests/test_charge.py runs it against a made-up chip.
 */
#ifndef B2L_CHARGE_H
#define B2L_CHARGE_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_CHARGE_CHIP         0x69u
#define B2L_CHARGE_USB          0x25u
#define B2L_CHARGE_MODE         0xb7u   /* 3:0: 5 the phone and the battery, 4 the phone alone */
#define B2L_CHARGE_BATTERY      0xb9u   /* 5:0, 50 mA each; 7:6 are the current given out */
#define B2L_CHARGE_LOCK         0xbdu   /* 3:2: 3 lets the others be written */
#define B2L_CHARGE_CABLE        0xc0u   /* 6:0, 25 mA each, one less; 7 lets it charge */

#define B2L_CHARGE_PC_CABLE     475u
#define B2L_CHARGE_PC_BATTERY   550u
#define B2L_CHARGE_MOST         1500u   /* unless b2l_charge_most says another, 2100 at most */
#define B2L_CHARGE_LEAST        300u    /* a weak charger is not brought under this */
#define B2L_CHARGE_PORT_MS      2000u   /* from the voltage to the question what is there */
#define B2L_CHARGE_GIVE_UP_MS   8000u   /* one that says nothing by then has nothing to say */
#define B2L_CHARGE_WEAK_MS      100u
#define B2L_CHARGE_CHECK_MS     20000u  /* are the limits still as they were written */

enum b2l_charge_port { B2L_PORT_UNKNOWN = 0, B2L_PORT_SILENT, B2L_PORT_PC, B2L_PORT_CDP, B2L_PORT_C15, B2L_PORT_WALL, B2L_PORT_C30, B2L_PORT_WET };

static inline const char *
b2l_charge_port_name(enum b2l_charge_port p)
{
	static const char *const names[] = { "not known yet", "nothing it says", "a computer", "a computer's charging port", "USB-C, 1.5 A", "a wall charger",
		                             "USB-C, 3 A", "WATER OR A SHORT IN THE SOCKET" };
	return names[p];
}

/* The USB block's registers 0x06 (what voltage), 0x08 (what the data wires say), 0x0a (what a USB-C port offers), 0x0b (its pins). */
static inline enum b2l_charge_port
b2l_charge_port(uint8_t volts, uint8_t wires, uint8_t offers, uint8_t pins, bool pc)
{
	const unsigned kind = wires & 3u, special = wires >> 3 & 7u, amps = offers >> 4 & 3u;
	const bool sink = (offers & 7u) == 1u;

	if (volts >> 4 != 2) {
		return B2L_PORT_UNKNOWN;        /* not five volts: nothing is raised for it */
	}
	if ((pins & 2u) || (pins & 0xc0u)) {
		return B2L_PORT_WET;
	}
	if (sink && amps == 3) {
		return B2L_PORT_C30;
	}
	if (sink && amps == 2) {
		return B2L_PORT_C15;
	}
	if (kind == 3 && !pc) {
		return B2L_PORT_WALL;
	}
	if (kind == 2) {
		return B2L_PORT_CDP;
	}
	if (special >= 1 && special <= 5 && kind != 0 && !pc) {
		return B2L_PORT_WALL;           /* the older ways of a wall charger to say it: Samsung's, Apple's */
	}
	return kind == 1 || pc ? B2L_PORT_PC : B2L_PORT_SILENT;
}

struct b2l_charge_io {
	void *ctx;
	bool (*read)(void *ctx, uint8_t chip, uint8_t reg, uint8_t *to);
	bool (*write)(void *ctx, uint8_t chip, uint8_t reg, uint8_t value);
	bool (*keep)(void *ctx);        /* tells the USB block to leave the cable's limit alone; false: not now */
	void (*wait_ms)(void *ctx, unsigned ms);
};

struct b2l_charge_seen {
	uint64_t now_ms;
	uint8_t ok, cable, doing;       /* 0xb2, 0xb3, 0xb4 as just read */
	bool pc, lit;                   /* a computer spoke on it; the display is on */
	bool warmth;                    /* the next three are readings of the last minute */
	int battery_c100, charger_c100, socket_c100;
	int cell_mv, percent;           /* 0, -1: not known */
	bool cell_new;                  /* read since the last step */
	int until;                      /* charge no further than this percentage; 100: all of it */
};

struct b2l_charge {
	bool on, asked, gave_up, over, scorched;        /* a cable is there; its port was read; hands off; cell too high; socket too hot */
	bool frozen, cold, cool, warm, hot, mild, full; /* each on at its mark and off a little before it */
	bool stopped;                                   /* the charge was stopped by us */
	uint8_t port, failed, high;
	uint16_t cable, battery;                        /* as written; 0: not by us */
	uint16_t weak;                                  /* what a weak charger was found to give; 0: not weak */
	uint32_t most;
	uint64_t since_ms, weak_ms, check_ms, asked_ms, kept_ms;
	unsigned kept;
	const char *why;                                /* what holds it down, for the log */
};

static inline bool
b2l_charge_mark(bool was, int value, int on, int off)
{
	return on > off ? (was ? value > off : value >= on) : (was ? value < off : value <= on);
}

struct b2l_charge_want {
	uint16_t cable, battery;
	bool charge;
	const char *why;
};

/* The whole rule, from what is known now. */
static inline struct b2l_charge_want
b2l_charge_want(struct b2l_charge *c, const struct b2l_charge_seen *s)
{
	struct b2l_charge_want w = { B2L_CHARGE_PC_CABLE, B2L_CHARGE_PC_BATTERY, true, "the port" };
#define B2L_CHARGE_CAP(line, cell, what) do { \
		if ((line) < w.cable) { w.cable = (line); w.why = (what); } \
		if ((cell) < w.battery) { w.battery = (cell); w.why = (what); } } while (0)

	switch (c->port) {
	case B2L_PORT_UNKNOWN: case B2L_PORT_SILENT:
		w.cable = w.battery = 500;
		break;
	case B2L_PORT_CDP: case B2L_PORT_C15:
		w.cable = w.battery = 1500;
		break;
	case B2L_PORT_WALL: case B2L_PORT_C30:
		w.cable = 1800;
		w.battery = 2100;
		break;
	default:
		break;
	}
	if (c->port != B2L_PORT_PC && c->port != B2L_PORT_WET && c->most >= B2L_CHARGE_PC_BATTERY) {
		B2L_CHARGE_CAP(c->most, c->most, "the most it is let");
	}
	if (!s->warmth) {
		B2L_CHARGE_CAP(B2L_CHARGE_PC_CABLE, B2L_CHARGE_PC_BATTERY, "no temperature known");
	} else {
		c->frozen = b2l_charge_mark(c->frozen, s->battery_c100, 0, 200);
		c->cold = b2l_charge_mark(c->cold, s->battery_c100, 500, 700);
		c->cool = b2l_charge_mark(c->cool, s->battery_c100, 1500, 1700);
		c->mild = b2l_charge_mark(c->mild, s->battery_c100, 3900, 3750);
		c->warm = b2l_charge_mark(c->warm, s->battery_c100, 4100, 3900);
		c->hot = b2l_charge_mark(c->hot, s->battery_c100, 5000, 4800);
		if (s->socket_c100 >= 7000 || (s->socket_c100 >= 6100 && s->socket_c100 - s->battery_c100 >= 2000)) {
			c->scorched = true;
		}
		if (c->cool) {
			B2L_CHARGE_CAP(w.cable, 750, "a cool battery");
		}
		if (c->cold) {
			B2L_CHARGE_CAP(w.cable, 330, "a cold battery");
		}
		if (c->mild && s->lit) {
			B2L_CHARGE_CAP(1200, 1000, "warm with the display on");
		}
		if (c->warm) {
			B2L_CHARGE_CAP(w.cable, 1150, "a warm battery");
			if (s->cell_mv == 0 || s->cell_mv >= 4000) {
				w.charge = false;
				w.why = "a warm battery";
			}
		}
		if (c->hot || c->frozen) {
			w.charge = false;
			w.why = c->hot ? "a hot battery" : "a frozen battery";
		}
	}
	if (s->percent >= 0 && s->until >= 50 && s->until < 100) {
		c->full = b2l_charge_mark(c->full, s->percent, s->until, s->until - 2);
		if (c->full) {
			w.charge = false;
			w.why = "as full as it was asked to be";
		}
	} else {
		c->full = false;
	}
	if (c->weak != 0) {
		B2L_CHARGE_CAP(c->weak, w.battery, "a weak charger or cable");
	}
	if (c->over || c->scorched) {
		w.cable = 100;
		w.charge = false;
		w.why = c->over ? "THE CELL'S VOLTAGE IS TOO HIGH" : "THE SOCKET IS TOO HOT";
	}
#undef B2L_CHARGE_CAP
	return w;
}

static inline uint8_t
b2l_charge_cable_code(unsigned ma)
{
	return (uint8_t)(ma < 100 ? 3 : ma > 1800 ? 1800 / 25 - 1 : ma / 25 - 1);
}
static inline uint8_t
b2l_charge_battery_code(unsigned ma)
{
	return (uint8_t)(ma < 100 ? 2 : ma > 2100 ? 2100 / 50 : ma / 50);
}

/* Only the bits of mask; true when they read back as they were written. */
static inline bool
b2l_charge_put(const struct b2l_charge_io *io, uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t v = 0;

	if (!io->read(io->ctx, B2L_CHARGE_CHIP, reg, &v)) {
		return false;
	}
	if ((v & mask) == value) {
		return true;
	}
	v = (uint8_t)((v & ~mask) | value);
	return io->write(io->ctx, B2L_CHARGE_CHIP, reg, v) && io->read(io->ctx, B2L_CHARGE_CHIP, reg, &v) && (v & mask) == value;
}

static inline bool
b2l_charge_unlock(const struct b2l_charge_io *io)
{
	for (unsigned i = 0; i < 4; i++) {
		if (b2l_charge_put(io, B2L_CHARGE_LOCK, 0x0c, 0x0c)) {
			return true;
		}
		io->wait_ms(io->ctx, 20);
	}
	return false;
}

/* Both limits. What is lowered goes first, so that the battery is never asked for more than the cable's new number for longer than it
 * was before. */
static inline bool
b2l_charge_limits(const struct b2l_charge_io *io, unsigned cable, unsigned battery)
{
	return b2l_charge_unlock(io) && b2l_charge_put(io, B2L_CHARGE_CABLE, 0x7f, b2l_charge_cable_code(cable)) &&
	       b2l_charge_put(io, B2L_CHARGE_BATTERY, 0x3f, b2l_charge_battery_code(battery));
}

/* The phone goes off, or this driver does: as it is for a computer, and charging. */
static inline void
b2l_charge_leave(struct b2l_charge *c, const struct b2l_charge_io *io)
{
	if (c->cable != 0 || c->stopped) {
		(void)b2l_charge_limits(io, B2L_CHARGE_PC_CABLE, B2L_CHARGE_PC_BATTERY);
		if (c->stopped && !c->over && !c->scorched && !c->hot && !c->frozen) {
			(void)b2l_charge_put(io, B2L_CHARGE_MODE, 0x0f, 5);
			c->stopped = false;
		}
		c->cable = c->battery = 0;
	}
}

/*
 * A step, from the battery driver's timer, with the charger's three words as just read. Returns the milliseconds after which it wants to
 * be called again, 0: whenever the timer comes by. *told: something is worth a line in the log.
 */
static inline unsigned
b2l_charge_step(struct b2l_charge *c, const struct b2l_charge_io *io, const struct b2l_charge_seen *s, bool act, bool *told)
{
	const bool volts = (s->ok & 0x40u) && (s->cable >> 5 & 3u) == 3u;
	unsigned next = 0;

	*told = false;
	if (!volts) {
		if (c->on) {
			const uint32_t most = c->most;
			const uint16_t was = c->cable;
			const bool stopped = c->stopped;

			*c = (struct b2l_charge){ .most = most };
			if (act && (was != 0 || stopped)) {
				(void)b2l_charge_limits(io, B2L_CHARGE_PC_CABLE, B2L_CHARGE_PC_BATTERY);
				(void)b2l_charge_put(io, B2L_CHARGE_MODE, 0x0f, 5);
			}
		}
		return 0;
	}
	if (!c->on) {
		c->on = true;
		c->since_ms = s->now_ms;
		c->check_ms = s->now_ms;
	}
	if (!c->asked) {
		const uint64_t waited = s->now_ms - c->since_ms;

		if (waited < B2L_CHARGE_PORT_MS) {
			next = 250;
		} else if (waited - c->asked_ms >= 1000 || c->asked_ms == 0) {
			uint8_t r[4] = { 0, 0, 0, 0 };
			static const uint8_t at[4] = { 0x06, 0x08, 0x0a, 0x0b };
			bool heard = true;

			c->asked_ms = waited;
			for (unsigned i = 0; i < 4 && heard; i++) {
				heard = io->read(io->ctx, B2L_CHARGE_USB, at[i], &r[i]);
			}
			const enum b2l_charge_port p = heard ? b2l_charge_port(r[0], r[1], r[2], r[3], s->pc) : B2L_PORT_UNKNOWN;
			if (p != B2L_PORT_UNKNOWN && (p != B2L_PORT_SILENT || waited >= B2L_CHARGE_GIVE_UP_MS)) {
				c->port = (uint8_t)p;
				c->asked = true;
				*told = true;
			} else if (waited >= B2L_CHARGE_GIVE_UP_MS) {
				c->asked = true;
				*told = true;
			}
			next = c->asked ? 100 : 500;
		} else {
			next = 500;
		}
	} else if (s->pc && c->port == B2L_PORT_SILENT) {
		c->port = B2L_PORT_PC;          /* it spoke later than that */
		*told = true;
	}
	if (!s->cell_new) {
		/* the reading of before */
	} else if (s->cell_mv > 4400) {
		c->high = c->high < 2 ? c->high + 1 : 2;
		if (c->high == 2 && !c->over) {
			c->over = *told = true;
		}
	} else if (s->cell_mv != 0) {
		c->high = 0;
	}
	/* the voltage gives way: a tenth of an ampere less at each look, a tenth of a second apart */
	if (!(s->ok & 0x80u) && c->cable > B2L_CHARGE_LEAST) {
		if (c->weak_ms == 0) {
			c->weak_ms = s->now_ms;
		} else if (s->now_ms - c->weak_ms >= B2L_CHARGE_WEAK_MS) {
			c->weak = (uint16_t)(c->cable - 100 > B2L_CHARGE_LEAST ? c->cable - 100 : B2L_CHARGE_LEAST);
			c->weak_ms = s->now_ms;
		}
		next = B2L_CHARGE_WEAK_MS;
	} else {
		c->weak_ms = 0;
	}
	const struct b2l_charge_want w = b2l_charge_want(c, s);
	const char *const why = w.why;
	if (!act) {
		if (w.cable != c->cable || w.battery != c->battery || why != c->why) {
			c->cable = w.cable;
			c->battery = w.battery;
			c->why = why;
			*told = true;
		}
		return next;
	}
	if (c->gave_up) {
		/* what harms is stopped all the same */
		if (w.charge == c->stopped && b2l_charge_put(io, B2L_CHARGE_MODE, 0x0f, w.charge ? 5 : 4)) {
			c->stopped = !w.charge;
			*told = true;
		}
		return next;
	}
	const bool check = s->now_ms - c->check_ms >= B2L_CHARGE_CHECK_MS;
	bool failed = false;
	if (w.charge == c->stopped) {
		if (b2l_charge_unlock(io) && b2l_charge_put(io, B2L_CHARGE_MODE, 0x0f, w.charge ? 5 : 4)) {
			c->stopped = !w.charge;
			*told = true;
		} else {
			failed = true;
		}
	}
	if (w.cable != c->cable || w.battery != c->battery || check) {
		c->check_ms = s->now_ms;
		if (b2l_charge_limits(io, w.cable, w.battery)) {
			*told = *told || w.cable != c->cable || w.battery != c->battery;
			c->cable = w.cable;
			c->battery = w.battery;
		} else {
			failed = true;
		}
	}
	c->why = why;
	if (failed && ++c->failed >= 3) {
		(void)b2l_charge_limits(io, B2L_CHARGE_PC_CABLE, B2L_CHARGE_PC_BATTERY);
		c->cable = B2L_CHARGE_PC_CABLE;
		c->battery = B2L_CHARGE_PC_BATTERY;
		c->gave_up = *told = true;
		return next;
	}
	/* The USB block's own program sets the cable's limit too, unless it is told not to; bit 7 of 0xb3 says that it was. */
	if (!(s->cable & 0x80u) && c->kept < 8 && s->now_ms - c->kept_ms >= 3000 && io->keep(io->ctx)) {
		c->kept++;
		c->kept_ms = s->now_ms;
		c->check_ms = s->now_ms - B2L_CHARGE_CHECK_MS;  /* and look at the limit once more */
		next = 100;
	}
	return next;
}
#endif
