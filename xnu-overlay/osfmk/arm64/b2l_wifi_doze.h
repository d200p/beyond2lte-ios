/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 148: when the radio may sleep between the network's beacons (b2l_wifi_diag.c).
 *
 * Since round 115 it listens all the time (WLC_SET_PM 0): the simplest thing while the link was being brought up, and
 * one of the larger parts of what the phone draws with its display off. A station that sleeps says so to the access
 * point, which keeps its frames and names it in the next beacon: at most some tenths of a second later they come. That
 * is what every phone does (WLC_SET_PM 2: awake again for 200 ms after each frame of its own).
 *
 * Here in the dark: the display off, next to nothing passing for ten seconds, and nothing drawn for another
 * display lately (a car's screen: its touches must not wait for a beacon). A stream of frames, and it listens again at once.
 * Round 171: and with the display on when nobody has touched it for ten seconds either (b2l_wifi_doze_quiet): somebody reads.
 * A touch, and it listens from the next pass of the loop. Never with a car: no Bluetooth link, and no picture
 * encoded lately, whichever display is on. A link the network ends while the radio may sleep, or within five seconds, counts against it: after
 * two it listens until the phone starts again.
 * Round 174: not a link on which it slept for two hours and more (most networks renew a key every hour, and that went well too): it ends
 * because the phone is carried out of its reach. That was counted, and after leaving home and work once each the chip slept no more.
 *
 * Nothing but C's own types: tests/test_wifi_doze.py compiles this file as it is.
 */
#ifndef B2L_WIFI_DOZE_H
#define B2L_WIFI_DOZE_H

#include <stdint.h>

#define B2L_DOZE_AFTER_MS       10000u
#define B2L_DOZE_FEW            20u     /* frames a second, both ways */
#define B2L_DOZE_STREAM         100u
#define B2L_DOZE_BLAME_MS       5000u
#define B2L_DOZE_LOSSES         2u
#define B2L_DOZE_PROVED_MS      7200000u

struct b2l_wifi_doze {
	uint32_t still;                 /* quiet since then */
	uint32_t began, ended;          /* the last sleep: ms */
	uint32_t slept;                 /* ms, all but the one under way */
	uint8_t waiting, on, ever, off; /* off: not on this link (the chip refused or did not answer) */
};

#define B2L_DOZE_TOUCHED_MS     10000u
#define B2L_DOZE_ENCODED_MS     300000u

/* Does nobody use the phone so that a tenth of a second more would be felt? 1 as in the dark, 2 the display on. `lit' 0: only in the dark. */
static inline int
b2l_wifi_doze_quiet(int dark, int drew_for_car, int lit, uint32_t touched_ms, int linked, uint32_t encoded_ms)
{
	if (dark) {
		return !drew_for_car;
	}
	return lit && touched_ms >= B2L_DOZE_TOUCHED_MS && !linked && encoded_ms >= B2L_DOZE_ENCODED_MS ? 2 : 0;
}

/* What the radio is to be told now: 2 it may sleep, 0 it listens, -1 as it is. Times in ms of a clock that goes round. */
static inline int
b2l_wifi_doze_step(struct b2l_wifi_doze *d, uint32_t now, int quiet, unsigned frames, unsigned losses)
{
	if (!quiet || d->off || losses >= B2L_DOZE_LOSSES || frames >= B2L_DOZE_STREAM) {
		d->waiting = 0;
		return d->on ? 0 : -1;
	}
	if (d->on) {
		return -1;
	}
	if (!d->waiting || frames > B2L_DOZE_FEW) {
		d->waiting = 1;
		d->still = now;
		return -1;
	}
	return now - d->still >= B2L_DOZE_AFTER_MS ? 2 : -1;
}

/* The chip took it. */
static inline void
b2l_wifi_doze_told(struct b2l_wifi_doze *d, uint32_t now, int pm)
{
	if (pm != 0 && !d->on) {
		d->on = d->ever = 1;
		d->began = now;
	} else if (pm == 0 && d->on) {
		d->on = 0;
		d->ended = now;
		d->slept += now - d->began;
	}
	d->waiting = 0;
}

static inline uint32_t
b2l_wifi_doze_ms(const struct b2l_wifi_doze *d, uint32_t now)
{
	return d->slept + (d->on ? now - d->began : 0);
}

/* The network ended the link by itself, or it stopped answering: was the sleep in it? */
static inline int
b2l_wifi_doze_blamed(const struct b2l_wifi_doze *d, uint32_t now)
{
	return b2l_wifi_doze_ms(d, now) < B2L_DOZE_PROVED_MS && (d->on || (d->ever && now - d->ended < B2L_DOZE_BLAME_MS));
}

#endif
