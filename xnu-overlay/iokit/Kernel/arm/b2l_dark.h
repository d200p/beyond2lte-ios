/* SPDX-License-Identifier: BSD-2-Clause
 * What the phone does less of when nobody uses it, one measure after the other, so that the log says what each is worth.
 *
 * Round 149 had them wait for a phone in the dark without a cable, because the battery's current was all there was to judge
 * them by; on a phone that lies on its charger none of them ever came into force. Since round 161 the judge is what the power
 * chips themselves measure (b2l_power_meter.h), cable or not, and the battery's current is said beside it when it means
 * something. A dark stretch is measured as it is; then the first measure is put in force, what is drawn is let settle and
 * measured again; and so on. The display coming on, a cable that comes or goes, or a picture drawn for a car start the running
 * stretch over, never the list. A measure once in force stays so for the rest of the boot (the ones that belong to the dark
 * follow the display).
 *
 * Round 164: with the first seven in force the phone drew 633 mW of its battery and its power chips told of 316. What hangs on
 * the battery itself, the radios, the touch chip, the display's supplies, passes none of their meters; the gauge has a figure for the
 * whole phone, cable or not, and that is said first now.
 *
 * One at a time for a second reason: each new one has a mark of its own on the disk (b2l_try.h), and a phone that stops under
 * one of them leaves the others alone at its next start. One that this very kernel has come to the end of in an earlier start
 * is proven: it is put in force without being measured again, and the disk's even with the display on. The disk's also when it was
 * another kernel (round 171): then it has its trial all the same, with its own mark, only not in the dark.
 */
#ifndef B2L_DARK_H
#define B2L_DARK_H
#include <stdbool.h>
#include <stdint.h>

/* In this order. First what is worth most: with the link awake the disk's supply draws some 460 mW all night, 40 asleep. */
enum b2l_dark_measure {
	B2L_DARK_DISK,          /* the disk's link asleep between two requests (bsd/dev/b2l_ufs_link.h) */
	B2L_DARK_GATES,         /* the clocks that stop by themselves (b2l_clock_gates.h) */
	B2L_DARK_BUS,           /* the interconnect at 200 MHz, not 400 */
	B2L_DARK_CORES,         /* the four larger processors without power (b2l_cores.h) */
	B2L_DARK_IDLE,          /* a processor that waits goes without power (b2l_idle_down.h); with the display on too */
	B2L_DARK_TOUCH,         /* the touch chip without power, or looking for no finger, while the display is off (b2l_touch_power.h) */
	B2L_DARK_GPU,           /* the GPU's block without power while the display is off (b2l_gpu_power.h) */
	B2L_DARK_WIFI,          /* the radio's chip told that the phone sleeps (osfmk/arm64/b2l_wifi_sleep.h) */
	B2L_DARK_BT,            /* the Bluetooth one's too, between two messages (b2l_bt_rest.h) */
	B2L_DARK_PANEL,         /* the panel's supplies off, not only the panel asleep (b2l_panel_power.h) */
	B2L_DARK_USB,           /* the USB's analogue part off while nothing is plugged in: not tried with a cable in */
	B2L_DARK_MEASURES,
	B2L_DARK_LOOK = B2L_DARK_MEASURES,      /* not a measure: which of them are proven is read from the disk */
	B2L_DARK_NONE
};

#define B2L_DARK_SETTLE         2u      /* readings (one each 20 s) let go by after a change: the meters go round in 16 s */
#define B2L_DARK_READINGS       4u      /* and then this many are the measure */

struct b2l_dark_reading {
	uint32_t whole, disk;   /* mW: all that the power chips follow, and the supply the disk is on. 0: not known */
	uint32_t phone;         /* mW: the whole phone, by the battery's gauge (round 164): what hangs on the battery itself too */
	int32_t battery;        /* mA, negative out of it */
};

struct b2l_dark {
	uint32_t tried, proven; /* a bit for each */
	bool looked;            /* `proven' was read */
	bool waits;             /* one was asked for and is not in force yet */
	bool measured;          /* the stretch since the last change was */
	bool cable;
	uint8_t last;           /* the last one tried, when `tried' is not 0 */
	unsigned let_go, readings;
	uint64_t whole, disk, phone;
	int64_t battery;
};

struct b2l_dark_said {
	bool measured;          /* a stretch was: `mean' has it, after `last' (B2L_DARK_NONE: as it was) */
	bool cable;
	uint8_t last, next;     /* next: to be put in force, then b2l_dark_done(). B2L_DARK_NONE: none now */
	struct b2l_dark_reading mean;
};

/* The first one that was not tried and may be now. */
static inline uint8_t
b2l_dark_next(const struct b2l_dark *d, bool cable)
{
	for (unsigned m = 0; m < B2L_DARK_MEASURES; m++) {
		if ((d->tried >> m & 1u) == 0 && !(m == B2L_DARK_USB && cable)) {
			return (uint8_t)m;
		}
	}
	return B2L_DARK_NONE;
}

static inline void
b2l_dark_over(struct b2l_dark *d)
{
	d->let_go = d->readings = 0;
	d->whole = d->disk = d->phone = 0;
	d->battery = 0;
}

/* A reading, every 20 s; `rest': the display is off and nothing is drawn for a car. True: `said' has something to do or say. */
static inline bool
b2l_dark_feed(struct b2l_dark *d, bool rest, bool cable, const struct b2l_dark_reading *now, struct b2l_dark_said *said)
{
	const uint8_t next = b2l_dark_next(d, cable);

	if (d->waits) {
		return false;
	}
	said->measured = false;
	said->cable = cable;
	said->last = d->tried != 0 ? d->last : (uint8_t)B2L_DARK_NONE;
	said->next = B2L_DARK_NONE;
	said->mean.whole = said->mean.disk = said->mean.phone = 0;
	said->mean.battery = 0;
	if (!d->looked) {
		said->next = B2L_DARK_LOOK;
		d->waits = true;
		return true;
	}
	if (!rest || cable != d->cable) {
		d->cable = cable;
		b2l_dark_over(d);
	}
	if (next != B2L_DARK_NONE && (d->proven >> next & 1u) != 0 && (rest || next == B2L_DARK_DISK)) {
		said->next = next;
		d->waits = true;
		return true;
	}
	if (!rest || (next == B2L_DARK_NONE && d->measured)) {
		return false;
	}
	if (d->let_go < B2L_DARK_SETTLE) {
		d->let_go++;
		return false;
	}
	d->whole += now->whole;
	d->disk += now->disk;
	d->phone += now->phone;
	d->battery += now->battery;
	if (++d->readings < B2L_DARK_READINGS) {
		return false;
	}
	said->measured = d->measured = true;
	said->mean.whole = (uint32_t)(d->whole / B2L_DARK_READINGS);
	said->mean.disk = (uint32_t)(d->disk / B2L_DARK_READINGS);
	said->mean.phone = (uint32_t)(d->phone / B2L_DARK_READINGS);
	said->mean.battery = (int32_t)(d->battery / (int32_t)B2L_DARK_READINGS);
	said->next = next;
	d->waits = next != B2L_DARK_NONE;
	b2l_dark_over(d);
	return true;
}

/* What was asked for is in force, or was tried and is not to be: the next stretch begins. After a look: which are proven. */
static inline void
b2l_dark_done(struct b2l_dark *d, uint8_t which, uint32_t proven)
{
	if (!d->waits) {
		return;
	}
	d->waits = false;
	b2l_dark_over(d);
	if (which == B2L_DARK_LOOK) {
		d->looked = true;
		d->proven = proven;
	} else {
		d->tried |= 1u << which;
		d->last = which;
		d->measured = false;
	}
}
#endif
