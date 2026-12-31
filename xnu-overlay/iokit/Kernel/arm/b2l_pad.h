/* SPDX-License-Identifier: BSD-2-Clause
 * A wireless charging pad under the phone (round 177).
 *
 * The receiver (IDT P9320, the coil's chip) speaks Qi by itself, with no driver and even with an empty battery: it gives the MAX77705's
 * second input 5 volts. That input has been open all along, as the boot loader leaves it, 525 mA at most. So a pad did charge, but
 * nobody looked at the battery's temperature or at iOS's limit meanwhile, and what is received was reported to the pad without this
 * phone's own correction, by which a pad tells a coin from a phone.
 *
 * Here: the second input's limit, a ramp from 475 mA by 100 each second to the 800 a plain pad of 5 W is asked for (Samsung's class
 * for it, 5.5 V: 4.4 W), and what the battery is given, by the temperature: stock's rows of the pad. Under 15 degrees 750 mA, under 5
 * 330, at 0 none; from 38 600 of the pad (450 with the display on) and 1000 to the battery; from 41 750, and none over 4.0 V; from 45
 * none. Stop at iOS's limit, at a cell over 4.4 V, and 100 mA less when the voltage gives way, as with a cable (b2l_charge.h).
 * More than 525 mA only when the receiver has said who it is and taken its twelve figures (from this phone's device tree): without
 * them the pad may take the phone for a coin, or a coin for the phone.
 *
 * A cable wins: with volts in the socket the pad's limit goes back to rest and b2l_charge.h has the word. The fast ways of pads (9 V and more, which
 * want Samsung's own words to the pad) are not asked for. Giving power away (the receiver as a pad) is never switched on.
 *
 * Facts from the stock kernel's charger and receiver drivers and the phone's device tree (GPL: nothing copied). Nothing here knows the
 * kernel: tests/test_pad.py.
 */
#ifndef B2L_PAD_H
#define B2L_PAD_H
#include "b2l_charge.h"

#define B2L_PAD_LIMIT           0xc1u   /* the charger's: 5:0, 25 mA each, one less */
#define B2L_PAD_LIMIT_BITS      0x3fu
#define B2L_PAD_REST            425u    /* stock's when there is no pad */
#define B2L_PAD_FIRST           475u
#define B2L_PAD_PLAIN           525u    /* as the boot loader leaves it: a receiver that says nothing */
#define B2L_PAD_MOST            800u
#define B2L_PAD_RAMP_MS         1000u
#define B2L_PAD_MEET_MS         1500u   /* from the voltage to the first word with the receiver */
#define B2L_PAD_MEETINGS        3u

/* the receiver's registers (16 bits of address, one byte each) */
#define B2L_PAD_RX_WHO          0x0000u /* 0x20: IDT's; 0x04 would be Samsung's own, whose figures these are not */
#define B2L_PAD_RX_IDT          0x20u
#define B2L_PAD_RX_MODE         0x002bu /* 7:5: the kind of pad */
#define B2L_PAD_RX_VOUT_READ    0x003cu
#define B2L_PAD_RX_VOUT         0x003eu /* 0.1 V each, from 3.5 */
#define B2L_PAD_RX_VRECT_READ   0x0040u
#define B2L_PAD_RX_FIGURES      0x0070u
#define B2L_PAD_RX_FIGURES_N    12u
#define B2L_PAD_RX_5V5          0x14u
/* gain and offset for six steps of power; the second row from 85 % on, when the battery takes less and less */
static const uint8_t b2l_pad_figures[2][B2L_PAD_RX_FIGURES_N] = {
	{ 0x96, 0x3a, 0x8e, 0x30, 0x96, 0x20, 0x96, 0x1b, 0x9b, 0x09, 0x9c, 0x07 },
	{ 0x96, 0x58, 0x8e, 0x4e, 0x96, 0x3e, 0x96, 0x39, 0x9b, 0x27, 0x9c, 0x25 },
};

struct b2l_pad_io {
	struct b2l_charge_io charger;
	bool (*rx)(void *ctx, uint16_t reg, uint8_t *v, bool write);    /* NULL: the receiver is not to be spoken to */
};

struct b2l_pad {
	bool on, met, late, stopped, gave_up, over;     /* late: the figures of the last fifteen percent are in */
	bool frozen, cold, cool, mild, warm, hot, full;
	uint8_t meetings, failed, high;
	uint8_t who[2], mode;
	uint16_t vout_mv, vrect_mv;
	uint16_t line, battery, weak;                   /* as written, 0: not by us */
	uint32_t most;                                  /* b2l_charge_most's: of what goes to the battery */
	uint64_t since_ms, meet_ms, ramp_ms, weak_ms, check_ms;
	const char *why;
};

/* The three bytes at 0xb2: the pad's input is good, and nothing is in the socket. */
static inline bool
b2l_pad_there(uint8_t ok, uint8_t inputs)
{
	return (ok & 0x20u) != 0 && (inputs >> 3 & 3u) == 3u && (ok & 0x40u) == 0 && (inputs >> 5 & 3u) == 0;
}

static inline uint8_t
b2l_pad_code(unsigned ma)
{
	return (uint8_t)(ma < 100 ? 3 : ma > B2L_PAD_MOST ? B2L_PAD_MOST / 25 - 1 : ma / 25 - 1);
}

static inline bool
b2l_pad_limits(const struct b2l_charge_io *io, unsigned line, unsigned battery)
{
	return b2l_charge_unlock(io) && b2l_charge_put(io, B2L_PAD_LIMIT, B2L_PAD_LIMIT_BITS, b2l_pad_code(line)) &&
	       b2l_charge_put(io, B2L_CHARGE_BATTERY, 0x3f, b2l_charge_battery_code(battery));
}

static inline bool
b2l_pad_figures_in(const struct b2l_pad_io *io, bool late)
{
	for (unsigned i = 0; i < B2L_PAD_RX_FIGURES_N; i++) {
		uint8_t v = b2l_pad_figures[late][i], back = (uint8_t)~v;

		if (!io->rx(io->charger.ctx, (uint16_t)(B2L_PAD_RX_FIGURES + i), &v, true) ||
		    !io->rx(io->charger.ctx, (uint16_t)(B2L_PAD_RX_FIGURES + i), &back, false) || back != v) {
			return false;
		}
	}
	return true;
}

static inline bool
b2l_pad_word(const struct b2l_pad_io *io, uint16_t reg, uint16_t *to)
{
	uint8_t b[2];

	if (!io->rx(io->charger.ctx, reg, &b[0], false) || !io->rx(io->charger.ctx, (uint16_t)(reg + 1), &b[1], false)) {
		return false;
	}
	*to = (uint16_t)(b[0] | b[1] << 8);
	return true;
}

/* Who it is, what lies under it, and what it has to know. Nothing is written to a chip that is not the one these figures are for. */
static inline bool
b2l_pad_meet(struct b2l_pad *p, const struct b2l_pad_io *io, bool late)
{
	uint8_t v = B2L_PAD_RX_5V5;

	if (io->rx == NULL || !io->rx(io->charger.ctx, B2L_PAD_RX_WHO, &p->who[0], false) ||
	    !io->rx(io->charger.ctx, B2L_PAD_RX_WHO + 1, &p->who[1], false) || p->who[0] != B2L_PAD_RX_IDT ||
	    !io->rx(io->charger.ctx, B2L_PAD_RX_MODE, &p->mode, false)) {
		return false;
	}
	if (!b2l_pad_figures_in(io, late) || !io->rx(io->charger.ctx, B2L_PAD_RX_VOUT, &v, true)) {
		return false;
	}
	io->charger.wait_ms(io->charger.ctx, 100);
	return b2l_pad_word(io, B2L_PAD_RX_VOUT_READ, &p->vout_mv) && b2l_pad_word(io, B2L_PAD_RX_VRECT_READ, &p->vrect_mv);
}

static inline struct b2l_charge_want
b2l_pad_want(struct b2l_pad *p, const struct b2l_charge_seen *s)
{
	struct b2l_charge_want w = { (uint16_t)(p->met ? B2L_PAD_MOST : B2L_PAD_PLAIN), B2L_CHARGE_MOST, true, p->met ? "a plain pad" : "the receiver says nothing" };
#define B2L_PAD_CAP(pad, cell, what) do { \
		if ((pad) < w.cable) { w.cable = (uint16_t)(pad); w.why = (what); } \
		if ((cell) < w.battery) { w.battery = (uint16_t)(cell); w.why = (what); } } while (0)

	if (p->most >= B2L_CHARGE_LEAST) {
		B2L_PAD_CAP(w.cable, p->most, "the most it is let");
	}
	if (!s->warmth) {
		B2L_PAD_CAP(B2L_PAD_PLAIN, B2L_CHARGE_PC_BATTERY, "no temperature known");
	} else {
		p->frozen = b2l_charge_mark(p->frozen, s->battery_c100, 0, 200);
		p->cold = b2l_charge_mark(p->cold, s->battery_c100, 500, 700);
		p->cool = b2l_charge_mark(p->cool, s->battery_c100, 1500, 1700);
		p->mild = b2l_charge_mark(p->mild, s->battery_c100, 3800, 3600);
		p->warm = b2l_charge_mark(p->warm, s->battery_c100, 4100, 3900);
		p->hot = b2l_charge_mark(p->hot, s->battery_c100, 4500, 4300);
		if (p->cool) {
			B2L_PAD_CAP(w.cable, 750, "a cool battery");
		}
		if (p->cold) {
			B2L_PAD_CAP(w.cable, 330, "a cold battery");
		}
		if (p->mild) {
			B2L_PAD_CAP(s->lit ? 450 : 600, 1000, "warm on the pad");
		}
		if (p->warm) {
			B2L_PAD_CAP(w.cable, 750, "a warm battery");
			if (s->cell_mv == 0 || s->cell_mv >= 4000) {
				w.charge = false;
				w.why = "a warm battery";
			}
		}
		if (p->hot || p->frozen) {
			w.charge = false;
			w.why = p->hot ? "a hot battery" : "a frozen battery";
		}
	}
	if (s->percent >= 0 && s->until >= 50 && s->until < 100) {
		p->full = b2l_charge_mark(p->full, s->percent, s->until, s->until - 2);
		if (p->full) {
			w.charge = false;
			w.why = "as full as it was asked to be";
		}
	} else {
		p->full = false;
	}
	if (!w.charge && w.cable > B2L_PAD_PLAIN) {
		w.cable = B2L_PAD_PLAIN;        /* the phone alone */
	}
	if (p->weak != 0) {
		B2L_PAD_CAP(p->weak, w.battery, "badly placed, or a weak pad");
	}
	if (p->over) {
		w.cable = 100;
		w.charge = false;
		w.why = "THE CELL'S VOLTAGE IS TOO HIGH";
	}
#undef B2L_PAD_CAP
	return w;
}

/* As it is for the next one, with a cable or without: what the pad may give at rest, the battery's limit a computer's, charging. */
static inline void
b2l_pad_leave(struct b2l_pad *p, const struct b2l_charge_io *io)
{
	if (p->line != 0 || p->stopped) {
		(void)b2l_pad_limits(io, B2L_PAD_REST, B2L_CHARGE_PC_BATTERY);
		if (p->stopped) {
			(void)b2l_charge_put(io, B2L_CHARGE_MODE, 0x0f, 5);
		}
	}
	*p = (struct b2l_pad){ .most = p->most };
}

/*
 * A step beside b2l_charge_step's, with the same three bytes. Returns after how many milliseconds it wants the next one, 0: no hurry. *told: worth a
 * line. Call it before the cable's when the pad has just gone: what it leaves behind is what the cable's begins from.
 */
static inline unsigned
b2l_pad_step(struct b2l_pad *p, const struct b2l_pad_io *io, const struct b2l_charge_seen *s, bool *told)
{
	unsigned next = 0;

	*told = false;
	if (!b2l_pad_there(s->ok, s->cable)) {
		if (p->on) {
			b2l_pad_leave(p, &io->charger);
			*told = true;
		}
		return 0;
	}
	if (!p->on) {
		p->on = true;
		p->since_ms = p->meet_ms = p->ramp_ms = p->check_ms = s->now_ms;
	}
	/* its figures first: the pad begins to weigh what it gives against what is received as soon as more is drawn */
	if (!p->met && p->meetings < B2L_PAD_MEETINGS) {
		if (s->now_ms - p->meet_ms >= B2L_PAD_MEET_MS) {
			p->meet_ms = s->now_ms;
			p->meetings++;
			p->late = s->percent >= 85;
			p->met = b2l_pad_meet(p, io, p->late);
			p->ramp_ms = s->now_ms;
			*told = p->met || p->meetings == B2L_PAD_MEETINGS;
		}
		next = 500;
	} else if (p->met && s->percent >= 0 && p->late != (s->percent >= (p->late ? 83 : 85))) {
		p->late = !p->late;
		if (!b2l_pad_figures_in(io, p->late)) {
			p->met = false;         /* down to what needs no figures, and asked again */
			p->meetings = 0;
			p->meet_ms = s->now_ms;
		}
	}
	if (s->cell_new && s->cell_mv > 4400) {
		p->high = p->high < 2 ? p->high + 1 : 2;
		if (p->high == 2 && !p->over) {
			p->over = *told = true;
		}
	} else if (s->cell_new && s->cell_mv != 0) {
		p->high = 0;
	}
	if (!(s->ok & 0x80u) && p->line > B2L_CHARGE_LEAST) {
		if (p->weak_ms == 0) {
			p->weak_ms = s->now_ms;
		} else if (s->now_ms - p->weak_ms >= B2L_CHARGE_WEAK_MS) {
			p->weak = (uint16_t)(p->line - 100 > B2L_CHARGE_LEAST ? p->line - 100 : B2L_CHARGE_LEAST);
			p->weak_ms = s->now_ms;
		}
		next = B2L_CHARGE_WEAK_MS;
	} else {
		p->weak_ms = 0;
	}
	struct b2l_charge_want w = b2l_pad_want(p, s);
	const uint16_t goal = w.cable;

	/* down at once, up by steps: a pad answers a jump by going away */
	if (p->line == 0) {
		w.cable = goal < B2L_PAD_FIRST ? goal : B2L_PAD_FIRST;
		p->ramp_ms = s->now_ms;
	} else if (goal > p->line) {
		if (s->now_ms - p->ramp_ms >= B2L_PAD_RAMP_MS) {
			w.cable = (uint16_t)(goal - p->line > 100 ? p->line + 100 : goal);
			p->ramp_ms = s->now_ms;
		} else {
			w.cable = p->line;
		}
		next = next != 0 && next < 500 ? next : 500;
	}
	bool failed = false;
	if (w.charge == p->stopped) {
		if (b2l_charge_unlock(&io->charger) && b2l_charge_put(&io->charger, B2L_CHARGE_MODE, 0x0f, w.charge ? 5 : 4)) {
			p->stopped = !w.charge;
			*told = true;
		} else {
			failed = true;
		}
	}
	if (p->gave_up) {
		return next;            /* what harms is stopped all the same */
	}
	if (w.cable != p->line || w.battery != p->battery || s->now_ms - p->check_ms >= B2L_CHARGE_CHECK_MS) {
		p->check_ms = s->now_ms;
		if (b2l_pad_limits(&io->charger, w.cable, w.battery)) {
			*told = *told || w.battery != p->battery || (w.cable != p->line && w.cable == goal);
			p->line = w.cable;
			p->battery = w.battery;
		} else {
			failed = true;
		}
	}
	p->why = w.why;
	if (failed && ++p->failed >= 3) {
		(void)b2l_pad_limits(&io->charger, B2L_PAD_REST, B2L_CHARGE_PC_BATTERY);
		p->line = B2L_PAD_REST;
		p->battery = B2L_CHARGE_PC_BATTERY;
		p->gave_up = *told = true;
	}
	return next;
}
#endif
