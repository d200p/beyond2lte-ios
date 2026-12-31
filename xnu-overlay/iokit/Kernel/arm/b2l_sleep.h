/* SPDX-License-Identifier: BSD-2-Clause
 * The phone's sleep (round 177): when it may, for how long, and what ends it.
 *
 * On an iPhone the whole system goes to sleep when nothing holds it awake: the programs are told, stopped, and the processors
 * switched off. Here iOS was always refused it. malthiscode/ios-b1lte went all the way on this phone (its s10_sleep.c and the notes
 * beside it, read for what happens): it works, writes some 200 MB each time before the processors go, and its sensor hub was mute
 * afterwards. This one stops where the programs stand still (B2LSleep.h). The kernel goes on: its threads feed the watchdog, keep
 * the network's keys, look after the battery; the memory and every device keep what they have, so there is nothing to write first
 * and nothing to set up again. What is saved is what the programs did all night, a tenth of one processor and a hundred wakes a
 * second; and, asked for with b2l_sleep=2, the chip around the processors (b2l_chip_rest.h), which those hundred wakes kept awake.
 *
 * Nothing but C's own types: tests/test_sleep.py compiles this file as it is.
 */
#ifndef B2L_SLEEP_H
#define B2L_SLEEP_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_SLEEP_DARK_S        60u             /* the display off for so long first */
#define B2L_SLEEP_AFTER_START_S 300u
#define B2L_SLEEP_APART_S       60u             /* between two sleeps, and twice that after each short one, up to: */
#define B2L_SLEEP_APART_MOST_S  900u
#define B2L_SLEEP_SHORT_S       600u            /* less than this was a short one */
#define B2L_SLEEP_MOST_S        3600u           /* never longer at a time */
#define B2L_SLEEP_BLIND_S       900u            /* nor than this when iOS did not say when it wants to be woken */
#define B2L_SLEEP_EARLY_S       2u              /* awake so long before that */
#define B2L_SLEEP_LEAST_S       10u             /* for less it does not begin */
#define B2L_SLEEP_LOW_PERCENT   5u              /* below, iOS itself has to watch the battery */
#define B2L_SLEEP_ASKED_FOR_S   600u            /* a console's `sleep' waits so long for the dark and no cable */

struct b2l_sleep_state {
	bool on;                /* b2l_sleep=1 or 2 */
	bool asked;             /* on the console, just once */
	bool lit, car, linked, sound, camera, low;
	int cable;              /* 1, 0, or -1: not known */
	uint32_t up_s, dark_s;
	uint32_t since_s, apart_s;      /* since the last one ended; how long that has to be. since_s UINT32_MAX: there was none */
};

/* NULL: it may. Else the first thing against it, in words. */
static inline const char *
b2l_sleep_not(const struct b2l_sleep_state *s)
{
	if (!s->on && !s->asked) {
		return "it is not switched on";
	}
	if (s->lit) {
		return "the display is on";
	}
	if (s->car) {
		return "a car's screen is drawn";
	}
	if (s->cable != 0) {
		return s->cable > 0 ? "a cable is in" : "whether a cable is in is not known";
	}
	if (s->linked) {
		return "something is linked over Bluetooth";
	}
	if (s->sound) {
		return "sound is played or recorded";
	}
	if (s->camera) {
		return "a camera is on";
	}
	if (s->low) {
		return "the battery is nearly empty";
	}
	if (s->asked) {
		return 0;
	}
	if (s->up_s < B2L_SLEEP_AFTER_START_S) {
		return "the phone has only just started";
	}
	if (s->dark_s < B2L_SLEEP_DARK_S) {
		return "the display has only just gone off";
	}
	if (s->since_s != UINT32_MAX && s->since_s < s->apart_s) {
		return "the last one is too recent";
	}
	return 0;
}

/* How long the next one has to wait, after one of `lasted' seconds. */
static inline uint32_t
b2l_sleep_apart(uint32_t before, uint32_t lasted)
{
	if (lasted >= B2L_SLEEP_SHORT_S || before < B2L_SLEEP_APART_S) {
		return B2L_SLEEP_APART_S;
	}
	return before * 2 > B2L_SLEEP_APART_MOST_S ? B2L_SLEEP_APART_MOST_S : before * 2;
}

/*
 * When iOS wants to be woken: an iPhone has a clock for it that runs while all else is off, with a register for each of these, and powerd
 * writes them before every sleep: alarms and timers that must ring, its own maintenance, the mail's. Seconds since 1970, 0: none.
 */
enum b2l_sleep_wake { B2L_WAKE_ALARM, B2L_WAKE_MAINTENANCE, B2L_WAKE_SERVICE, B2L_WAKES };

/* A date (UTC) in seconds since 1970; 0: none, or not a date. The usual sums of the Gregorian calendar, the year begun in March. */
static inline int64_t
b2l_sleep_date(uint32_t year, unsigned month, unsigned day, unsigned hour, unsigned minute, unsigned second)
{
	if (year < 1970 || year > 9999 || month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) {
		return 0;
	}
	const int64_t y = (int64_t)year - (month <= 2), m = month > 2 ? month - 3 : month + 9;
	const int64_t days = y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + (int64_t)day - 1 - 719468;

	return days * 86400 + hour * 3600 + minute * 60 + second;
}

/*
 * For how many seconds from `now'; 0: not at all, one is due. `after': so many seconds after it began, 0 none (iOS's own tests). `most': the
 * console's, 0 none. `first' says which of them it is, B2L_WAKES: none, it is only for the longest there is.
 * One that is a minute past was served, or belongs to a clock that was set since: nobody tells the kernel when it is over.
 */
static inline uint32_t
b2l_sleep_for(int64_t now, const int64_t wake[B2L_WAKES], uint32_t after, uint32_t most, unsigned *first)
{
	int64_t left = 0;
	bool known = false;

	*first = B2L_WAKES;
	for (unsigned i = 0; i < B2L_WAKES; i++) {
		if (wake[i] == 0 || wake[i] < now - 60) {
			continue;
		}
		const int64_t to = wake[i] - now - (int64_t)B2L_SLEEP_EARLY_S;
		if (!known || to < left) {
			left = to;
			*first = i;
		}
		known = true;
	}
	if (after != 0 && (!known || (int64_t)after < left)) {
		left = after;
		known = true;
		*first = B2L_WAKES;
	}
	if (known && left < (int64_t)B2L_SLEEP_LEAST_S) {
		return 0;
	}
	const uint32_t longest = known ? B2L_SLEEP_MOST_S : B2L_SLEEP_BLIND_S;
	if (!known || left > (int64_t)longest) {
		left = longest;
		*first = B2L_WAKES;
	}
	if (most != 0 && (int64_t)most < left) {
		left = most;
		*first = B2L_WAKES;
	}
	return (uint32_t)left;
}

/*
 * A frame from the network: is it for a program? What the kernel answers by itself (who has this address, neighbours, a word that something
 * was heard) is not, nor what is for everybody.
 */
static inline bool
b2l_sleep_frame_counts(const uint8_t *f, uint32_t length)
{
	uint32_t at, end, proto;

	if (length < 14 + 20 || (f[0] & 1u) != 0) {
		return false;
	}
	const uint32_t type = (uint32_t)f[12] << 8 | f[13];
	if (type == 0x0800u) {
		at = 14 + (f[14] & 15u) * 4u;
		end = 14 + ((uint32_t)f[16] << 8 | f[17]);
		proto = f[14 + 9];
		if ((((uint32_t)f[20] << 8 | f[21]) & 0x1fffu) != 0) {
			return true;            /* the rest of a datagram */
		}
	} else if (type == 0x86ddu && length >= 14 + 40) {
		at = 14 + 40;
		end = at + ((uint32_t)f[18] << 8 | f[19]);
		proto = f[14 + 6];
	} else {
		return false;
	}
	end = end > length ? length : end;
	if (proto == 17) {
		return true;
	}
	if (proto != 6 || at + 20 > end) {
		return false;
	}
	/* TCP: something in it, or a beginning, an end, a break. A bare acknowledgement is the kernel's. */
	return (f[at + 13] & 7u) != 0 || at + (uint32_t)(f[at + 12] >> 4) * 4u < end;
}

/* What Bluetooth's chip says that a program has to hear now: somebody wants a link, or there is one. An event as it comes, from its type on. */
static inline bool
b2l_sleep_bt_counts(const uint8_t *e, uint32_t length)
{
	if (length < 3 || e[0] != 4) {
		return false;
	}
	return e[1] == 0x03 || e[1] == 0x04 || (e[1] == 0x3e && length > 3 && (e[3] == 0x01 || e[3] == 0x0a || e[3] == 0x29));
}

/* And what is old by the time a program could read it: who was heard nearby. */
static inline bool
b2l_sleep_bt_stale(const uint8_t *e, uint32_t length)
{
	return length > 3 && e[0] == 4 && e[1] == 0x3e && (e[3] == 0x02 || e[3] == 0x0b || e[3] == 0x0d || e[3] == 0x0f);
}
#endif
