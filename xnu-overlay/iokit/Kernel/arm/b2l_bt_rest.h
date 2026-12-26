/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 164: the Bluetooth chip at rest while the display is off (B2LBluetooth.cpp).
 *
 * Two things kept it from ever resting. iOS never tells it how it may sleep: an iPhone's chip has its own arrangement for that;
 * on Android the host does it, with the vendor's command 0xfc27 and a pin (BT_WAKE) that is high while the host has something to say.
 * And iOS lets it listen for Low Energy devices for 75 or 100 % of the time (boots 159 to 176: 30 ms of every 40, or of every 30, asked by
 * locationd and by the search for names), and leaves it so when the display goes off: on an iPhone that is a second, small
 * receiver's work, which the log calls LP. The S10's one receiver did it with all of its radio, all night, and the part of the
 * chip that it shares with the Wi-Fi stayed awake for it.
 *
 * So in the dark, with no link to anything (a car, headphones) and nothing drawn for a car: the scan listens for a tenth of the
 * time (30 ms of every 300, what iOS itself uses for what may wait), and the pin goes low when nothing has passed for a moment.
 * The display on again, or a link, and it is all as iOS asked within some milliseconds.
 *
 * The scan is changed with commands of our own (off, parameters, on), and iOS must not notice: they go only when no command of
 * its own is without an answer, its next ones wait meanwhile, and the answers to ours are kept from it. One that gets no answer
 * ends it all: the pin stays high until the phone starts again.
 *
 * The command's twelve bytes are the ones of Android's published vendor library (Apache-2.0), as are the pins' meanings.
 *
 * Nothing but C's own types: tests/test_bt_rest.py compiles this file as it is.
 */
#ifndef B2L_BT_REST_H
#define B2L_BT_REST_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "b2l_bt_lescan.h"

#define B2L_BT_MAY_SLEEP        0xfc27u
#define B2L_BT_WHO              0x1009u         /* Read BD_ADDR: asked to hear whether it is there */
#define B2L_BT_RESET            0x0c03u
#define B2L_BT_DARK_MS          5000u           /* the display off for so long first */
#define B2L_BT_IDLE_MS          100u            /* nothing passed, before the pin goes low */
#define B2L_BT_WAKING_MS        10u             /* from the pin's rise to the first byte */
#define B2L_BT_ANSWER_MS        500u
#define B2L_BT_STALE_MS         2000u           /* a command of iOS's without an answer for so long gets none */
#define B2L_BT_TRIAL_MS         3000u
#define B2L_BT_TRIALS           3u

enum b2l_bt_rest_answer { B2L_BT_NOT_YET, B2L_BT_IN_FORCE, B2L_BT_REFUSED };

struct b2l_bt_rest {
	uint8_t answer, wake;           /* wake: the pin */
	bool dark, told, asks;          /* told: it knows how it may sleep; asks: the trial's question is due */
	bool never;                     /* it does not know the command: the pin stays high, the scans are cut all the same */
	bool sent_low;                  /* the parameters under way are the dark's */
	uint8_t credits, waiting;       /* commands the chip takes now; iOS's without an answer */
	uint8_t scan, scan_failed, good;        /* scan: which of the three commands is next (1 off, 2 parameters, 3 on), 0 none */
	uint16_t op, late;              /* ours without an answer; one that was given up, whose answer may still come */
	uint32_t since, at, ios_at, pin_at, moved_at;
	uint32_t times, rested_ms, scans;
};

static inline void
b2l_bt_rest_begin(struct b2l_bt_rest *r, uint32_t now)
{
	memset(r, 0, sizeof(*r));
	r->wake = r->credits = 1;
	r->pin_at = now - B2L_BT_WAKING_MS;
	r->moved_at = r->since = now;
}

static inline void
b2l_bt_rest_pin(struct b2l_bt_rest *r, uint8_t up, uint32_t now)
{
	if (r->wake != up) {
		if (up) {
			r->rested_ms += now - r->pin_at;
		} else {
			r->times++;
		}
		r->wake = up;
		r->pin_at = now;
	}
}

/* No answer to one of ours, or "no": as before this file, from now on. */
static inline void
b2l_bt_rest_failed(struct b2l_bt_rest *r, uint32_t now)
{
	r->late = r->op;
	r->op = 0;
	r->answer = B2L_BT_REFUSED;
	r->asks = false;
	if (r->scan != 0) {
		/* iOS believes in its scan: with the parameters it has, or once more from the beginning */
		r->scan = ++r->scan_failed >= 3 ? 0 : r->scan == 2 ? 3 : 1;
	}
	b2l_bt_rest_pin(r, 1, now);
}

/* A command of iOS's goes to the chip. */
static inline void
b2l_bt_rest_sent(struct b2l_bt_rest *r, struct b2l_bt_lescan *s, unsigned op, uint32_t now)
{
	r->ios_at = now;
	if (op == 0x0c35u) {
		return;                 /* the one that is never answered */
	}
	r->waiting += r->waiting != 255;
	r->credits -= r->credits != 0;
	if (op == B2L_BT_RESET) {       /* it forgets all */
		r->told = false;
		r->scan = 0;
		s->on = s->chip_low = 0;
	}
}

/* A whole event of the chip's, type byte first. True: the answer to one of ours, which nobody else hears. */
static inline bool
b2l_bt_rest_heard(struct b2l_bt_rest *r, struct b2l_bt_lescan *s, const uint8_t *c, uint32_t now)
{
	unsigned op, status;

	if (c[1] == 0x0e && c[2] >= 3) {
		r->credits = c[3];
		op = c[4] | (unsigned)c[5] << 8;
		status = c[2] >= 4 ? c[6] : 0;
	} else if (c[1] == 0x0f && c[2] >= 4) {
		r->credits = c[4];
		op = c[5] | (unsigned)c[6] << 8;
		status = c[3];
	} else {
		return false;
	}
	if (op == 0) {
		return false;
	}
	if (r->op == 0 || op != r->op) {
		if (op == r->late && r->waiting == 0) {
			r->late = 0;
			return true;
		}
		r->waiting -= r->waiting != 0;
		return false;
	}
	if (status != 0 && op == B2L_BT_MAY_SLEEP) {
		r->op = 0;
		r->never = true;
		r->answer = B2L_BT_IN_FORCE;
		return true;
	}
	if (status != 0) {
		b2l_bt_rest_failed(r, now);
		r->late = 0;
		return true;
	}
	r->op = 0;
	if (op == B2L_BT_MAY_SLEEP) {
		r->told = true;
	} else if (op == B2L_BT_WHO) {
		r->asks = false;
		if (++r->good >= B2L_BT_TRIALS && r->answer == B2L_BT_NOT_YET) {
			r->answer = B2L_BT_IN_FORCE;
		}
	} else if (r->scan != 0) {
		if (op == B2L_LESCAN_PARAMETERS) {
			s->chip_low = r->sent_low;
		}
		r->scans += r->scan == 3 && s->chip_low;
		r->scan = r->scan == 3 ? 0 : r->scan + 1;
	}
	return true;
}

/* What of ours goes to the chip next; 0: nothing. */
static inline unsigned
b2l_bt_rest_next(struct b2l_bt_rest *r, struct b2l_bt_lescan *s, uint8_t out[16])
{
	static const uint8_t sleep[12] = {
		1,              /* by the UART's pins */
		1, 1,           /* idle for one unit, the host and the chip */
		1, 1,           /* both pins say "awake" when they are high */
		1, 1, 0, 0, 0, 0, 0 };

	if (r->dark && !r->told && !r->never) {
		out[0] = 1;
		out[1] = (uint8_t)B2L_BT_MAY_SLEEP;
		out[2] = (uint8_t)(B2L_BT_MAY_SLEEP >> 8);
		out[3] = sizeof(sleep);
		memcpy(out + 4, sleep, sizeof(sleep));
		return 4 + sizeof(sleep);
	}
	if (r->scan == 0 && s->on && r->scan_failed < 2 && s->chip_low != (s->low && b2l_bt_lescan_capped(s))) {
		r->scan = 1;
	}
	if (r->scan == 2) {
		r->sent_low = s->low && b2l_bt_lescan_capped(s);
		return b2l_bt_lescan_again(s, out);
	}
	if (r->scan != 0) {
		return b2l_bt_lescan_switch(s, r->scan == 3, out);
	}
	if (r->asks) {
		out[0] = 1;
		out[1] = (uint8_t)B2L_BT_WHO;
		out[2] = (uint8_t)(B2L_BT_WHO >> 8);
		out[3] = 0;
		return 4;
	}
	return 0;
}

/*
 * At each pass, between two packets of iOS's: `may' the display is off and nothing is linked, `pending' iOS has bytes for the chip,
 * `moved' some passed since the last time. Returns the length of a command of ours to send now; *hold: iOS's wait.
 */
static inline unsigned
b2l_bt_rest_step(struct b2l_bt_rest *r, struct b2l_bt_lescan *s, uint32_t now, bool may, bool pending, bool moved, uint8_t out[16], bool *hold)
{
	unsigned length;

	*hold = false;
	if (moved) {
		r->moved_at = now;
	}
	if (!may || r->answer == B2L_BT_REFUSED) {
		r->since = now;
	}
	r->dark = now - r->since >= B2L_BT_DARK_MS;
	s->low = r->dark;
	if (r->op != 0) {
		if (now - r->at < B2L_BT_ANSWER_MS) {
			*hold = true;
			return 0;
		}
		b2l_bt_rest_failed(r, now);
	}
	if (!r->dark) {
		r->asks = false;
	}
	if (!r->wake && r->answer == B2L_BT_NOT_YET && now - r->pin_at >= B2L_BT_TRIAL_MS) {
		r->asks = true;
	}
	length = b2l_bt_rest_next(r, s, out);
	if (length == 0 && !pending) {
		if (r->dark && r->told && (r->waiting == 0 || now - r->ios_at >= B2L_BT_STALE_MS) && now - r->moved_at >= B2L_BT_IDLE_MS && now - r->pin_at >= B2L_BT_IDLE_MS) {
			b2l_bt_rest_pin(r, 0, now);
		} else if (!r->dark) {
			b2l_bt_rest_pin(r, 1, now);
		}
		return 0;
	}
	if (!r->wake) {
		b2l_bt_rest_pin(r, 1, now);
	}
	if (now - r->pin_at < B2L_BT_WAKING_MS) {
		*hold = true;
		return 0;
	}
	/* The chip took one of ours and takes no other yet: iOS cannot know. */
	const bool full = r->credits == 0 && r->waiting == 0 && now - r->at < B2L_BT_STALE_MS;
	if (length == 0) {
		*hold = full;
		return 0;
	}
	if (full || (r->waiting != 0 && now - r->ios_at < B2L_BT_STALE_MS)) {
		*hold = full;           /* (before the first of ours iOS's go on, and ours waits) */
		return 0;
	}
	r->waiting = 0;
	r->op = (uint16_t)(out[1] | (unsigned)out[2] << 8);
	r->at = now;
	*hold = true;
	return length;
}
#endif
