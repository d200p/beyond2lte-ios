/* SPDX-License-Identifier: BSD-2-Clause
 * The time on a display that is off (round 167): when a picture is wanted, where it stands, and what the panel is told.
 *
 * iOS's own always-on display hands Apple's display processor a stack of pictures drawn ahead, which shows them by itself while
 * the phone sleeps; there is no such processor here, and iOS ends SpringBoard when one of those steps does not come to its end.
 * So iOS is not told that this display can do it. Instead the panel does what it does under Samsung's system: its low power
 * mode, 30 refreshes a second from its own memory, a tenth of the light. SpringBoard draws the date and the time once a minute
 * (userspace/b2l-always-on.h) and hands the picture to kern.b2l_always_on; the panel gets it, and then nothing until the next.
 *
 * The panel's bytes are facts from Samsung's published table for this panel (s6e3ha9_beyond1_a3_s0_panel.h, GPL: nothing
 * copied but the values).
 *
 * Nothing but C's own types: tests/test_always_on.py compiles this file as it is.
 */
#ifndef B2L_ALWAYS_ON_H
#define B2L_ALWAYS_ON_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_AON_AFTER_US        600000u         /* the display off for that long: its own way to sleep is over by then */
#define B2L_AON_MINUTE_US       60000000u
#define B2L_AON_LATE_US         15000u          /* a little into the new minute, so that whoever asks the time gets the new one */
#define B2L_AON_WIDTH           1440u
#define B2L_AON_ROWS_MOST       900u
#define B2L_AON_MOVES_X         24              /* pixels to each side, so that no pixel is lit for long */
#define B2L_AON_MOVES_Y         20
#define B2L_AON_FAILURES        2u              /* the panel did not take its commands: twice, and it is left dark */

/* What SpringBoard reads, and what it writes before the picture's bytes, one for a pixel. */
struct b2l_aon_ask {
	uint32_t number;                /* of this question; 0: none, ask again */
	uint32_t width;
	int32_t move_x, move_y;
};
struct b2l_aon_answer {
	uint32_t number, width, rows, top;      /* rows 0: nothing is to be shown now */
};

struct b2l_always_on {
	bool dark, asked;               /* asked: in this dark */
	uint32_t number;                /* of the last question */
	uint64_t since, minute;         /* the minute of the last question */
};

static inline void
b2l_aon_screen(struct b2l_always_on *a, bool off, uint64_t now)
{
	if (off != a->dark) {
		a->dark = off;
		a->asked = false;
		a->since = now;
	}
}

/* Whether a picture is wanted now; if not, *wait is in how many microseconds to look again, 0: not before the display changes. */
static inline bool
b2l_aon_wants(struct b2l_always_on *a, uint64_t now, uint64_t calendar, uint64_t *wait)
{
	const uint64_t minute = calendar / B2L_AON_MINUTE_US, into = calendar % B2L_AON_MINUTE_US;

	*wait = 0;
	if (!a->dark) {
		return false;
	}
	if (now - a->since < B2L_AON_AFTER_US) {
		*wait = B2L_AON_AFTER_US - (now - a->since);
		return false;
	}
	if (a->asked && (a->minute == minute || into < B2L_AON_LATE_US)) {
		*wait = (a->minute == minute ? B2L_AON_MINUTE_US : 0) + B2L_AON_LATE_US - into;
		return false;
	}
	a->asked = true;
	a->minute = minute;
	a->number = a->number == UINT32_MAX ? 1 : a->number + 1;
	return true;
}

/* Where the picture of a minute stands: every place of a 13 by 11 grid once in 143 minutes, never next to the last one. */
static inline void
b2l_aon_moves(uint64_t minute, int32_t *x, int32_t *y)
{
	*x = ((int32_t)(minute * 5 % 13) - 6) * B2L_AON_MOVES_X / 6;
	*y = ((int32_t)(minute * 4 % 11) - 5) * B2L_AON_MOVES_Y / 5;
}

static inline bool
b2l_aon_answer_is_well(const struct b2l_aon_answer *w, uint64_t bytes, uint32_t panel_rows)
{
	return w->number != 0 && w->width == B2L_AON_WIDTH && w->rows <= B2L_AON_ROWS_MOST && w->top <= panel_rows &&
	       w->rows <= panel_rows - w->top && bytes == sizeof(*w) + (uint64_t)w->rows * w->width;
}

/*
 * How bright the display was before it went off. iOS dims it on the way, down to 0 nits when it is off: what comes down within
 * ten seconds of a value does not count, what goes up does.
 */
struct b2l_aon_light {
	uint32_t nits;
	uint64_t at;
};

static inline void
b2l_aon_lit(struct b2l_aon_light *l, uint32_t nits, uint64_t now)
{
	if (nits >= 2 && (nits >= l->nits || now - l->at >= 10000000u)) {
		l->nits = nits;
		l->at = now;
	}
}

/* The panel's four levels in its low power mode, 2, 10, 30 and 60 nits, by what the display had before (nits). */
static inline unsigned
b2l_aon_level(uint32_t nits)
{
	return nits < 20 ? 0 : nits < 120 ? 1 : nits < 400 ? 2 : 3;
}

static const uint8_t b2l_aon_nit[4][7] = {
	{ 0xbb, 0x05, 0x0c, 0xbb, 0x9e, 0x9e, 0x80 }, { 0xbb, 0x05, 0x0c, 0xab, 0x21, 0x9e, 0x80 },
	{ 0xbb, 0x05, 0x0c, 0x6b, 0x3f, 0x9e, 0x80 }, { 0xbb, 0x05, 0x0c, 0x0b, 0x14, 0x9e, 0x00 },
};
static const uint8_t b2l_aon_mode[4][2] = { { 0x53, 0x03 }, { 0x53, 0x02 }, { 0x53, 0x02 }, { 0x53, 0x02 } };
static const uint8_t b2l_aon_aor[] = { 0xb1, 0x0b, 0xc8 }, b2l_aon_update[] = { 0xf7, 0x03 };      /* lit 1.6 % of the time */
static const uint8_t b2l_aon_avc_off[] = { 0xf4, 0xeb, 0x23, 0x0b, 0x17, 0x8a }, b2l_aon_avc_on[] = { 0xf4, 0xeb, 0x23, 0x0b, 0x17, 0xca };
static const uint8_t b2l_aon_nit_off[] = { 0xbb, 0x01 }, b2l_aon_mode_off[] = { 0x53, 0x00 };
#define B2L_AON_ENTER_PACKETS   10u
#define B2L_AON_LEAVE_PACKETS   5u

/* A pixel of the picture, 0 to 255, as the panel's memory has it. */
static inline uint32_t
b2l_aon_pixel(uint8_t grey)
{
	return 0xff000000u | grey * 0x010101u;
}
#endif
