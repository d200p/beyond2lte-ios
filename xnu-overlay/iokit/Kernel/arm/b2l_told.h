/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 166: iOS is told when each picture came to the panel.
 *
 * An iPhone's display says so after every picture ("frame info"), and all of iOS's clocks hang on it: Core Animation
 * takes the time of the refresh from there, keeps it in a page it shares with every app, and its own timer and every
 * app's display link are set to that beat (CADisplayTimer's phase). This kernel said it had no such thing. The timers then
 * ran at 60 Hz each from wherever it had been started, against each other and against the panel. Boot 178, scrolling in
 * Settings: 86 of 1621 pictures a refresh late, and every one of them "begun late" - no picture waited for the GPU or
 * the processor. An app that draws at the wrong moment hands its picture over just after the server has looked.
 *
 * What iOS wants, read in 24B156's IOMobileFramebuffer and QuartzCore:
 *  - selector 74 names what can be told, one name a call, and how many there are; none, and iOS never asks again;
 *  - selector 72 takes the callback of type 3 (and its port, one for each type), selector 73 the mask of what is wanted;
 *  - the message (_FrameInfoNotifyFunc): the mask, the swap's ID, and for every bit of the mask, from the lowest, the value;
 *    in two halves, the low one first, when bit 31 of the mask says so;
 *  - times are mach_continuous_time's: the library takes the difference to mach_absolute_time off again.
 * "Requested_presentation" goes with "Presentation_time": iOS compares the two, and without it every picture would be a
 * late one, looked into at length. It is the time iOS wrote at the head of the very same swap (its timestamp of kind 1).
 *
 * When: the controller takes the picture asked for at the start of a refresh and says so with an interrupt, which is on only
 * while such a picture is awaited. Here is which picture that was and what time counts for it; the registers, the lock and
 * the messages are B2LFramebuffer.cpp's. tests/test_told.py runs it, driver functions included, on a made-up controller.
 */
#ifndef B2L_TOLD_H
#define B2L_TOLD_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include "b2l_flip.h"

#define B2L_TOLD_NAMES          2u
#define B2L_TOLD_NAME_BYTES     64u
#define B2L_TOLD_TIME           (1u << 0)
#define B2L_TOLD_REQUESTED      (1u << 1)
#define B2L_TOLD_ALL            (B2L_TOLD_TIME | B2L_TOLD_REQUESTED)
#define B2L_TOLD_HALVES         (1u << 31)
#define B2L_TOLD_VALUES         (2u + 2u * B2L_TOLD_NAMES)
#define B2L_TOLD_ROOM           8u

static const char *const b2l_told_name[B2L_TOLD_NAMES] = { "Presentation_time", "Requested_presentation" };

struct b2l_told_picture {
	uint64_t requested;             /* mach_continuous_time, 0: iOS did not say */
	uint32_t swap;
};
struct b2l_told_one {
	struct b2l_told_picture of;
	uint64_t at;                    /* mach_absolute_time */
};
/* All in ticks: one refresh of the panel, how much later than expected an interrupt's word still counts, and after how
 * long without a picture nothing is expected any more. */
struct b2l_told_clock {
	uint64_t refresh, slack, spell;
};
struct b2l_told {
	struct b2l_told_picture in[B2L_FLIP_BUFFERS];   /* what each of the panel's buffers holds */
	struct b2l_told_one ready[B2L_TOLD_ROOM];
	unsigned first, count;
	int      asked;                 /* the buffer the controller has been asked for and has not taken; -1: none */
	uint64_t last;                  /* the last refresh that brought a picture, as told */
	uint64_t late, lost;            /* interrupts that came late; pictures there was no room for */
	uint64_t due, one, more;        /* pictures at the refresh iOS had asked for (or before), one after it, later */
};

static inline void
b2l_told_start(struct b2l_told *t)
{
	memset(t, 0, sizeof(*t));
	t->asked = -1;
}

/* An interrupt is never early. One that comes later than a refresh can be is taken for what it is, a processor that was
 * asleep or busy: the beat iOS follows does not jump for it. A beat that did move is followed, a slack a refresh. */
static inline uint64_t
b2l_told_when(uint64_t last, uint64_t now, const struct b2l_told_clock *c)
{
	if (last == 0 || now <= last || now - last > c->spell) {
		return now;
	}
	const uint64_t refreshes = (now - last + c->refresh / 2) / c->refresh;
	const uint64_t latest = last + refreshes * c->refresh + c->slack;

	return refreshes != 0 && now > latest ? latest : now;
}

/* There is something to tell; true: there was room for it. */
static inline bool
b2l_told_put(struct b2l_told *t, struct b2l_told_picture of, uint64_t at)
{
	if (of.swap == 0) {             /* not one of iOS's: the panel was painted by hand, or is shown again what it had */
		return false;
	}
	if (t->count == B2L_TOLD_ROOM) {
		t->lost++;              /* iOS throws the older ones away when it hears of a newer one */
		return false;
	}
	struct b2l_told_one *one = &t->ready[(t->first + t->count++) % B2L_TOLD_ROOM];
	one->of = of;
	one->at = at;
	return true;
}

/* A refresh began at `now`; `taken`: the controller has nothing left to take. True: there is something to tell. */
static inline bool
b2l_told_refresh(struct b2l_told *t, uint64_t now, bool taken, const struct b2l_told_clock *c)
{
	if (t->asked < 0 || !taken) {
		return false;
	}
	const uint64_t at = b2l_told_when(t->last, now, c);
	const struct b2l_told_picture p = t->in[t->asked];

	t->late += at != now;
	t->last = at;
	t->in[t->asked].swap = 0;       /* once */
	t->asked = -1;
	return b2l_told_put(t, p, at);
}

/* A picture that came to its end some other way (the display is off, the processor copied it): as of the last refresh
 * there was, by the beat of the ones known. iOS keeps a record of every picture until it hears of it. */
static inline bool
b2l_told_now(struct b2l_told *t, struct b2l_told_picture of, uint64_t now, const struct b2l_told_clock *c)
{
	const bool known = t->last != 0 && now >= t->last && now - t->last <= 10 * c->spell;

	return b2l_told_put(t, of, known ? now - (now - t->last) % c->refresh : now);
}

/* The controller is asked for `buffer`, in place of what it may not have taken yet. True: as above, for the one before,
 * taken so shortly ago that its interrupt has not been heard. */
static inline bool
b2l_told_ask(struct b2l_told *t, unsigned buffer, bool taken, uint64_t now, const struct b2l_told_clock *c)
{
	const bool before = b2l_told_refresh(t, now, taken, c);

	t->asked = (int)buffer;
	return before;
}

static inline bool
b2l_told_take(struct b2l_told *t, struct b2l_told_one *one)
{
	if (t->count == 0) {
		return false;
	}
	*one = t->ready[t->first];
	t->first = (t->first + 1) % B2L_TOLD_ROOM;
	t->count--;
	return true;
}

/* How long after the refresh iOS had asked for, for the log. `ahead`: mach_continuous_time less mach_absolute_time. */
static inline void
b2l_told_count(struct b2l_told *t, const struct b2l_told_one *one, uint64_t ahead, const struct b2l_told_clock *c)
{
	const uint64_t at = one->at + ahead, wanted = one->of.requested;

	if (wanted == 0 || at < wanted + c->refresh / 2) {
		t->due++;
	} else if (at < wanted + c->refresh + c->refresh / 2) {
		t->one++;
	} else {
		t->more++;
	}
}

/* The message to a client that wants `mask`: how many values it has. */
static inline uint32_t
b2l_told_pack(uint64_t values[B2L_TOLD_VALUES], const struct b2l_told_one *one, uint64_t ahead, uint32_t mask)
{
	const uint64_t at = one->at + ahead;
	const uint64_t told[B2L_TOLD_NAMES] = { at, one->of.requested != 0 ? one->of.requested : at };
	uint32_t n = 2;

	mask &= B2L_TOLD_ALL;
	values[0] = mask | B2L_TOLD_HALVES;
	values[1] = one->of.swap;
	for (unsigned i = 0; i < B2L_TOLD_NAMES; i++) {
		if (mask & (1u << i)) {
			values[n++] = (uint32_t)told[i];
			values[n++] = told[i] >> 32;
		}
	}
	return n;
}

#endif
