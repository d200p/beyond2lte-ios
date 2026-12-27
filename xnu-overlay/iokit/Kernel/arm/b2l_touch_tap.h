/* SPDX-License-Identifier: BSD-2-Clause
 * Two taps on the dark glass bring the display back (round 167).
 *
 * The touch chip has a program of its own for it: told which gestures to look for and put into its low power mode, it scans now
 * and then, wakes nobody for a single touch, and pulls its line for two taps. It keeps both of its supplies then, so this rest
 * takes the place of the one without power (b2l_touch_power.h), which stays for a chip that does not go to this one.
 * What is written and what comes back are facts from Samsung's published driver for the chip (sec_ts y771, GPL: nothing copied):
 * the gestures wanted at place 0 of the program's memory (0x91), "look at it" (0x93), the mode (0xe4: 1 low, 0 as ever) read
 * back 50 ms later and written again up to five times, the events waiting cleared (0x62); then an event of eight bytes with
 * kind 2 (a gesture) and type 1 (two taps).
 *
 * One step a look. Back from it the chip is set up as after its start. Until round 170 it never came back like this, in no boot:
 * asked 20 ms after the order and every 20 ms from then on, each question cut off after 3 ms, while the chip holds the bus's
 * clock as it changes over (Samsung leaves it alone for 50 ms, and its bus waits 100 ms for that clock). It was set up the slow
 * way each time, which went well, and never sent to listen again: two taps worked in the first dark after a start and in no
 * other. Now it is left alone, the driver waits for the clock, and the slow way is a way like the other. Only a chip that cannot
 * be read while it listens, or does not go, is left out for that dark, and for good after three in a row.
 *
 * Nothing but C's own types: tests/test_touch_tap.py compiles this file as it is.
 */
#ifndef B2L_TOUCH_TAP_H
#define B2L_TOUCH_TAP_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_TT_DARK_US          1000000u        /* the display off for that long */
#define B2L_TT_CHECK_US         50000u          /* from an order to the question whether it was taken */
#define B2L_TT_TRIES            5u
#define B2L_TT_BACKS            3u              /* somebody waits: so many questions, then the slow way */
#define B2L_TT_NIGHTS           3u              /* so many darks in a row in which it did not listen */
#define B2L_TT_DEAF             5u              /* so many of its events in a row that cannot be read */

#define B2L_TT_WANTED           0x20u           /* two taps to wake, among the program's gestures */

enum b2l_tt_where { B2L_TT_AWAKE, B2L_TT_GOING, B2L_TT_LISTENING, B2L_TT_COMING };
enum b2l_tt_do {
	B2L_TT_NOTHING,
	B2L_TT_GO,              /* say which gestures, and low power; no finger is down from here on, and no touch is to be read */
	B2L_TT_GONE,            /* did it take it? if so, away with the events that wait; b2l_tt_told() */
	B2L_TT_COME,            /* as ever again */
	B2L_TT_BACK,            /* did it take that? if so, set it up; b2l_tt_told(), and B2L_TT_COME when that says so */
	B2L_TT_LEAVE            /* the driver's own slow way */
};

struct b2l_touch_tap {
	uint8_t where, tries, deaf, bad;
	bool out, never, held;  /* not in this dark; not to be had; the key two taps stand for is down */
	uint32_t nights, wakes, others;
	uint64_t since, asked, key;
};

/* Whether this is what listens in the dark. */
static inline bool
b2l_tt_mine(const struct b2l_touch_tap *t, bool wanted)
{
	return t->where != B2L_TT_AWAKE || (wanted && !t->never && !t->out);
}

/* One look. `works': the chip is set up. */
static inline enum b2l_tt_do
b2l_tt_step(struct b2l_touch_tap *t, uint64_t now, bool dark, bool wanted, bool works)
{
	const uint64_t past = now - t->since;

	switch (t->where) {
	case B2L_TT_AWAKE:
		t->out = t->out && dark;
		if (!dark || !wanted || t->never || t->out || !works) {
			t->since = now;
			return B2L_TT_NOTHING;
		}
		if (past < B2L_TT_DARK_US) {
			return B2L_TT_NOTHING;
		}
		t->where = B2L_TT_GOING;
		t->since = now;
		t->tries = 1;
		t->deaf = 0;
		t->nights++;
		return B2L_TT_GO;
	case B2L_TT_GOING:
		if (dark) {
			return past < B2L_TT_CHECK_US ? B2L_TT_NOTHING : B2L_TT_GONE;
		}
		break;
	case B2L_TT_LISTENING:
		if (dark && t->deaf < B2L_TT_DEAF) {
			return B2L_TT_NOTHING;
		}
		if (t->deaf >= B2L_TT_DEAF) {
			t->out = true;
			t->never = ++t->bad >= B2L_TT_NIGHTS;
		}
		break;
	default:
		if (now - t->asked < B2L_TT_CHECK_US) {
			return B2L_TT_NOTHING;
		}
		if (t->tries > B2L_TT_BACKS) {
			t->where = B2L_TT_AWAKE;
			t->since = now;
			return B2L_TT_LEAVE;
		}
		return B2L_TT_BACK;
	}
	t->where = B2L_TT_COMING;
	t->since = t->asked = now;
	t->tries = 1;
	return B2L_TT_COME;
}

/* The answer to B2L_TT_GONE and to B2L_TT_BACK; `still': it says that it is in the mode it was to leave. The same order is wanted
 * again when this returns true. One that does not answer is not told again: that would have it change over once more. */
static inline bool
b2l_tt_told(struct b2l_touch_tap *t, uint64_t now, bool yes, bool still)
{
	if (t->where == B2L_TT_COMING) {
		t->asked = now;
		if (yes) {
			t->where = B2L_TT_AWAKE;
			t->since = now;
			return false;
		}
		return t->tries++ < B2L_TT_BACKS && still;
	}
	if (t->where != B2L_TT_GOING) {
		return false;
	}
	if (yes) {
		t->where = B2L_TT_LISTENING;
		return false;
	}
	t->since = now;
	if (t->tries < B2L_TT_TRIES) {
		t->tries++;
		return true;
	}
	t->deaf = B2L_TT_DEAF;          /* back again, at the next look, and not sent there in this dark */
	t->where = B2L_TT_LISTENING;
	return false;
}

/* An event of a chip that listens, or that it could not be read. True: two taps, the display is wanted. */
static inline bool
b2l_tt_event(struct b2l_touch_tap *t, bool read, const uint8_t event[8])
{
	uint8_t any = 0;

	if (t->where != B2L_TT_LISTENING) {
		return false;
	}
	for (unsigned i = 0; read && i < 8; i++) {
		any |= event[i];
	}
	if (any == 0) {                 /* a line that is pulled for nothing counts as well */
		t->deaf++;
		return false;
	}
	t->deaf = 0;
	if ((event[0] & 3u) == 2u && (event[0] >> 2 & 15u) == 1u) {
		t->wakes++;
		t->bad = 0;
		return true;
	}
	t->others++;
	return false;
}

/* How long until the next look; 0: as ever. */
static inline uint32_t
b2l_tt_soon_ms(const struct b2l_touch_tap *t)
{
	return t->where == B2L_TT_GOING || t->where == B2L_TT_COMING ? 10 : 0;
}
#endif
