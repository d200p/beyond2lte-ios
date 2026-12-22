/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Where a moving finger is told to be, and when (round 140).
 *
 * The panel looks at the finger every 8.33 ms by its own clock, the driver looked at the panel every 8.5 to 9 ms by
 * another, and at each of its frames iOS takes the newest position it was given: made for a digitizer that is locked
 * to the display. Here one frame got the way of one look, the next that of three. With a finger at a constant 1500
 * points a second, one frame in seven moved a scrolled page by a quarter too much or too little (tests/
 * test_touch_pace.py computes both ways), on a panel that shows every picture on time.
 *
 * So a finger's reports are kept with the time they were seen at (the driver looks at the controller's interrupt line
 * every millisecond while a finger is down), and iOS is told where the finger was B2L_TOUCH_BEHIND_US ago, on the
 * line between two reports or a little past the newest one, at even steps: `hz` a second, 240 without asking, four a
 * frame. A press is told at once. A release is told once the finger has been told where it left; it came with no new
 * position in every touch looked at, and then waits for nothing.
 *
 * hz 0: every report as it comes, as before. No IOKit here: tests/test_touch_pace.py runs it on the host.
 */
#ifndef B2L_TOUCH_PACE_H
#define B2L_TOUCH_PACE_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_TOUCH_TRACKS        10u
#define B2L_TOUCH_HZ            240u
#define B2L_TOUCH_SCAN_US       8333u           /* the panel's own look */
#define B2L_TOUCH_BEHIND_US     5000u
#define B2L_TOUCH_AHEAD_US      4500u           /* no further than this past the newest report */
#define B2L_TOUCH_STOPPED_US    20000u          /* no report for so long: the finger is where the last one says */
#define B2L_TOUCH_LOOK_US       1000u           /* a finger is down: the interrupt line, this often */

struct b2l_touch_track {
	bool     down;          /* iOS knows of it */
	bool     lifting;       /* the panel said it left; iOS does not know yet */
	unsigned count;
	struct { uint64_t us; int x, y; } s[3]; /* the newest first */
	uint64_t at;            /* the moment last told: that of x, y */
	int      x, y;
};

struct b2l_touch_pace {
	unsigned hz;
	uint64_t step;          /* the last step told, counted from the clock's zero */
	uint64_t told;
	struct b2l_touch_track t[B2L_TOUCH_TRACKS];
};

typedef void (*b2l_touch_tell_t)(int finger, int down, int x, int y);

static inline bool
b2l_touch_pace_any(const struct b2l_touch_pace *p)
{
	for (unsigned i = 0; i < B2L_TOUCH_TRACKS; i++) {
		if (p->t[i].down) {
			return true;
		}
	}
	return false;
}

/* iOS is told now that this finger is gone, where it was last. False: it knew of none. */
static inline bool
b2l_touch_pace_off(struct b2l_touch_pace *p, unsigned finger, b2l_touch_tell_t tell)
{
	struct b2l_touch_track *t = &p->t[finger];

	if (!t->down) {
		return false;
	}
	t->down = t->lifting = false;
	p->told++;
	tell((int)finger, 0, t->x, t->y);
	return true;
}

static inline void
b2l_touch_pace_keep(struct b2l_touch_track *t, int x, int y, uint64_t us)
{
	/* two reports of one read: the later one holds */
	if (t->count == 0 || us - t->s[0].us >= B2L_TOUCH_SCAN_US / 4) {
		t->s[2] = t->s[1];
		t->s[1] = t->s[0];
		t->count += t->count < 3;
		/* a finger that did not move was not reported: it stayed there until a look ago */
		if (t->count > 1 && us - t->s[1].us > B2L_TOUCH_STOPPED_US) {
			t->s[1].us = us - B2L_TOUCH_SCAN_US;
		}
	}
	t->s[0].us = us;
	t->s[0].x = x;
	t->s[0].y = y;
}

/* A report of the panel, seen at `us`: `down` 0 for a release. */
static inline void
b2l_touch_pace_report(struct b2l_touch_pace *p, unsigned finger, bool down, int x, int y, uint64_t us, b2l_touch_tell_t tell)
{
	if (finger >= B2L_TOUCH_TRACKS) {
		return;
	}
	struct b2l_touch_track *t = &p->t[finger];

	if (down && (!t->down || t->lifting)) {
		(void)b2l_touch_pace_off(p, finger, tell);      /* pressed again before the release was told */
		t->down = true;
		t->count = 0;
		b2l_touch_pace_keep(t, x, y, us);
		t->at = us;
		t->x = x;
		t->y = y;
		p->told++;
		tell((int)finger, 1, x, y);
		return;
	}
	if (!t->down || t->lifting) {
		return;
	}
	if (p->hz == 0) {
		t->x = x;
		t->y = y;
		p->told++;
		t->down = down;
		tell((int)finger, down, x, y);
		return;
	}
	if (down || x != t->s[0].x || y != t->s[0].y) {
		b2l_touch_pace_keep(t, x, y, us);
	}
	if (!down) {
		t->lifting = true;
		if (t->at >= t->s[0].us || t->count == 1) {
			(void)b2l_touch_pace_off(p, finger, tell);
		}
	}
}

/* From a to b, `part` of `whole` of the way, or past b; to the nearest unit. */
static inline int
b2l_touch_pace_between(int a, int b, int64_t part, int64_t whole)
{
	const int64_t way = (int64_t)(b - a) * part;
	const int v = a + (int)((way >= 0 ? way + whole / 2 : way - whole / 2) / whole);

	return v < 0 ? 0 : v > 4095 ? 4095 : v;
}

static inline void
b2l_touch_pace_place(const struct b2l_touch_track *t, uint64_t now, uint64_t want, int *x, int *y)
{
	unsigned a = 1;         /* between report a and the one after it */

	*x = t->s[0].x;
	*y = t->s[0].y;
	if (t->count < 2 || (want >= t->s[0].us && (t->lifting || now - t->s[0].us > B2L_TOUCH_STOPPED_US))) {
		return;
	}
	if (want < t->s[1].us) {
		if (t->count < 3 || want <= t->s[2].us) {
			*x = t->s[t->count - 1].x;
			*y = t->s[t->count - 1].y;
			return;
		}
		a = 2;
	}
	const uint64_t last = t->s[0].us + B2L_TOUCH_AHEAD_US;
	const int64_t part = (int64_t)((want < last ? want : last) - t->s[a].us), whole = (int64_t)(t->s[a - 1].us - t->s[a].us);
	*x = b2l_touch_pace_between(t->s[a].x, t->s[a - 1].x, part, whole);
	*y = b2l_touch_pace_between(t->s[a].y, t->s[a - 1].y, part, whole);
}

/* The step due at `now`, if one is: every finger that is somewhere else than iOS thinks. */
static inline void
b2l_touch_pace_step(struct b2l_touch_pace *p, uint64_t now, b2l_touch_tell_t tell)
{
	if (p->hz == 0 || now * p->hz / 1000000u == p->step) {
		return;
	}
	p->step = now * p->hz / 1000000u;
	for (unsigned i = 0; i < B2L_TOUCH_TRACKS; i++) {
		struct b2l_touch_track *t = &p->t[i];
		const uint64_t want = now - B2L_TOUCH_BEHIND_US;
		int x, y;

		if (!t->down || want <= t->at) {
			continue;
		}
		b2l_touch_pace_place(t, now, want, &x, &y);
		t->at = want;
		if (x != t->x || y != t->y) {
			t->x = x;
			t->y = y;
			p->told++;
			tell((int)i, 1, x, y);
		}
		if (t->lifting && want >= t->s[0].us) {
			(void)b2l_touch_pace_off(p, i, tell);
		}
	}
}

/* How long until something may be due, with a finger down: the next look at the line or the next step. */
static inline unsigned
b2l_touch_pace_wait(const struct b2l_touch_pace *p, uint64_t now)
{
	const uint64_t next = ((now * p->hz / 1000000u + 1) * 1000000u + p->hz - 1) / p->hz - now;

	return next < 200 ? 200 : next < B2L_TOUCH_LOOK_US ? (unsigned)next : B2L_TOUCH_LOOK_US;
}

#endif
