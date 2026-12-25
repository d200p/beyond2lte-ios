/* SPDX-License-Identifier: BSD-2-Clause
 * What the phone does less of in the dark, one measure after the other, so that the log says what each is worth (round 149).
 * A dark stretch is measured first as it is; then the first measure is put in force, the current is let settle and measured
 * again; and so on. The display coming on, a charger, or a picture drawn for a car start the running stretch over, never the
 * list. A measure once in force stays so for the rest of the boot (the ones that belong to the dark follow the display).
 *
 * One at a time for a second reason: each new one has a mark of its own on the disk (b2l_try.h), and a phone that stops under
 * one of them leaves the others alone at its next start.
 */
#ifndef B2L_DARK_H
#define B2L_DARK_H
#include <stdbool.h>
#include <stdint.h>

enum b2l_dark_measure {
	B2L_DARK_USB,           /* the USB's analogue part off while nothing is plugged in */
	B2L_DARK_GATES,         /* the clocks that stop by themselves (b2l_clock_gates.h) */
	B2L_DARK_BUS,           /* the interconnect at 200 MHz, not 400 */
	B2L_DARK_CORES,         /* the four larger processors without power (b2l_cores.h) */
	B2L_DARK_DISK,          /* the disk's link asleep between two requests (bsd/dev/b2l_ufs_link.h) */
	B2L_DARK_WIFI,          /* the radio's link asleep between two looks at the chip (osfmk/arm64/b2l_wifi_link_rest.h) */
	B2L_DARK_IDLE,          /* a processor that waits goes without power (b2l_idle_down.h); with the display on too */
	B2L_DARK_MEASURES
};

#define B2L_DARK_SETTLE         4u      /* readings (one each 20 s) let go by after a change: what it started is over */
#define B2L_DARK_READINGS       6u      /* and then this many are the measure */

struct b2l_dark {
	unsigned in_force;      /* the first so many measures are */
	bool waits;             /* the next one was asked for and is not in force yet */
	bool over;              /* the last stretch was measured too */
	unsigned let_go, readings;
	int32_t sum, lowest, highest;
};

struct b2l_dark_said {
	unsigned in_force;
	int32_t mean, lowest, highest;
	bool next;              /* put the next one in force, then b2l_dark_done() */
};

/* A reading of the battery's mean current, negative out of it. True when a stretch is measured: `said' has it. */
static inline bool
b2l_dark_feed(struct b2l_dark *d, bool rest, int32_t milliamps, struct b2l_dark_said *said)
{
	if (d->over || d->waits) {
		return false;
	}
	if (!rest) {
		d->let_go = d->readings = 0;
		return false;
	}
	if (d->let_go < B2L_DARK_SETTLE) {
		d->let_go++;
		return false;
	}
	if (d->readings == 0) {
		d->sum = 0;
		d->lowest = d->highest = milliamps;
	}
	d->sum += milliamps;
	d->lowest = milliamps < d->lowest ? milliamps : d->lowest;
	d->highest = milliamps > d->highest ? milliamps : d->highest;
	if (++d->readings < B2L_DARK_READINGS) {
		return false;
	}
	said->in_force = d->in_force;
	said->mean = d->sum / (int32_t)B2L_DARK_READINGS;
	said->lowest = d->lowest;
	said->highest = d->highest;
	said->next = d->in_force < B2L_DARK_MEASURES;
	d->let_go = d->readings = 0;
	d->waits = said->next;
	d->over = !said->next;
	return true;
}

/* The measure asked for is in force, or was tried and is not to be: the next stretch begins. */
static inline void
b2l_dark_done(struct b2l_dark *d)
{
	if (d->waits) {
		d->in_force++;
		d->let_go = d->readings = 0;
		d->waits = false;
	}
}
#endif
