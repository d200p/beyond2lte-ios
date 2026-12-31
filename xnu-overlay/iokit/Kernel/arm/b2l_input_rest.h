/* SPDX-License-Identifier: BSD-2-Clause
 * How long the look at the keys sleeps in the dark (round 177).
 *
 * With the display off the four keys, the codec's line and the touch chip's were looked at every 30 ms, all night, though each of
 * these pins is an interrupt (B2LWakePins.h). An iPhone's and Samsung's own kernel sleep until one of them moves. So does this now,
 * once nothing has moved for four seconds and nothing is going on: then a look every two seconds, for what is not a pin's.
 *
 * It is not believed before it is seen. A press shorter than the sleep would be lost if the side key's interrupt did not get here, so
 * the first press of each start is waited for with the display on (or in the dark, at the old pace); once its interrupt has come,
 * the nights are for sleeping. A pin that is found moved three times over without a word from its interrupt ends it until the next start.
 *
 * Nothing but C's own types: tests/test_input_rest.py compiles this file as it is.
 */
#ifndef B2L_INPUT_REST_H
#define B2L_INPUT_REST_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_IR_SIDE             (1u << 20)      /* gpa2-4 */
#define B2L_IR_KEYS             (B2L_IR_SIDE | 1u << 3 | 1u << 4 | 1u << 6)     /* and gpa0-3, 0-4, 0-6: louder, quieter, Bixby's */
#define B2L_IR_JACK             (1u << 18)      /* gpa2-2 */
#define B2L_IR_TOUCH            (1u << 8)       /* gpa1-0 */
#define B2L_IR_PINS             (B2L_IR_KEYS | B2L_IR_JACK | B2L_IR_TOUCH)
#define B2L_IR_STILL_US         4000000u        /* nothing has moved for that long */
#define B2L_IR_REST_MS          2000u
#define B2L_IR_MISSES           3u

struct b2l_input_rest {
	bool on, proven, over;          /* wanted, and the pins are to be had; the side key's interrupt has come; not believed any more */
	uint8_t misses;
	uint32_t open, levels;          /* the pins the last look left open, and how the wires were then */
	uint64_t moved_us;              /* the last time anything did */
	uint32_t rests, calls;          /* sleeps of two seconds, and those that a pin ended */
};

/* A look begins. `levels' as the wires were before the pins were shut, `came' what their interrupts have told since the last look. True:
 * the one time that something is to be said (`proven' or `over' has just become so). */
static inline bool
b2l_ir_look(struct b2l_input_rest *r, uint64_t now, uint32_t levels, uint32_t came, bool dark)
{
	const uint32_t moved = (levels ^ r->levels) & r->open, silent = moved & ~came;
	bool said = false;

	if (!r->on || r->over) {
		return false;
	}
	came &= B2L_IR_PINS;
	/* (the touch chip's line only by its interrupt: without its power it may say anything) */
	if (came != 0 || ((levels ^ r->levels) & (B2L_IR_KEYS | B2L_IR_JACK)) != 0 || !dark) {
		r->moved_us = now;
	}
	if ((came & B2L_IR_SIDE) != 0 && !r->proven) {
		r->proven = said = true;
	}
	if (came != 0) {
		r->misses = 0;
	} else if (silent != 0 && ++r->misses >= B2L_IR_MISSES) {
		r->over = said = true;
	}
	r->calls += came != 0 && (r->open & B2L_IR_KEYS) == B2L_IR_KEYS;
	r->levels = levels;
	r->open = 0;
	return said;
}

/*
 * The look ends: the pins to open, and in *ms how long to sleep; 0: as ever. `busy': a key is down or being believed, the touch chip is
 * on its way somewhere. `listens': the touch chip waits for two taps, its line is to be heard.
 */
static inline uint32_t
b2l_ir_rest(struct b2l_input_rest *r, uint64_t now, bool dark, bool busy, bool listens, uint32_t *ms)
{
	*ms = 0;
	r->open = 0;
	if (!r->on || r->over) {
		return 0;
	}
	if (!r->proven) {
		r->open = B2L_IR_SIDE;
	} else if (dark && !busy && now - r->moved_us >= B2L_IR_STILL_US) {
		r->open = B2L_IR_KEYS | B2L_IR_JACK | (listens ? B2L_IR_TOUCH : 0);
		*ms = B2L_IR_REST_MS;
		r->rests++;
	}
	return r->open;
}

/* And with the pins open: has one moved since this look began? No interrupt tells of that: the sleep is off, the next look comes as ever. */
static inline bool
b2l_ir_stays(struct b2l_input_rest *r, uint64_t now, uint32_t levels)
{
	if (((levels ^ r->levels) & r->open) == 0) {
		return true;
	}
	r->levels = levels;
	r->moved_us = now;
	return false;
}
#endif
