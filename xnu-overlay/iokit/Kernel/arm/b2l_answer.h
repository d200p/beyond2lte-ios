/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * How the screen answers a finger (round 141).
 *
 * "To open the page of the widgets the phone is half a second behind the swipe":
 * B2L FRAMES counts such a stop as a screen at rest, since nothing tells it that
 * somebody waits. So the second after the last finger left is looked at by
 * itself: when the first picture came, and the longest time without one that a
 * picture ended. For a hole of a tenth of a second or more the log says who had
 * the processors meanwhile (b2l_use_snapshot): the UI's main thread busy for all
 * of it is work to make shorter, idle is something waited for, and its share
 * inside the kernel is ours.
 *
 * No IOKit here: tests/test_answer.py runs it on the host.
 */
#ifndef B2L_ANSWER_H
#define B2L_ANSWER_H

#include <stdint.h>

#define B2L_ANSWER_WINDOW_NS    1000000000ull   /* looked at so long after the finger left */
#define B2L_ANSWER_HOLE_NS      100000000ull    /* a line of its own from here on */
#define B2L_ANSWER_LINES        400u            /* of these, in a boot */

/* What the processors did since the boot: a difference of two says it of the time between. Times in ns. */
struct b2l_use {
	uint64_t main_user, main_system;        /* SpringBoard's main thread */
	uint64_t main_kind[2];                  /* the same time by processor: the fast ones, the others (recount.h knows two kinds) */
	uint64_t ui, server;                    /* SpringBoard, backboardd */
	uint64_t all;                           /* all eight processors, to 10 ms */
	uint64_t faults, mach, bsd;             /* SpringBoard's page faults and system calls */
};

enum { B2L_ANSWER_SMOOTH, B2L_ANSWER_SHORT, B2L_ANSWER_LONG, B2L_ANSWER_STUCK, B2L_ANSWER_CLASSES };

struct b2l_answer {
	uint64_t from;          /* when the last finger left, 0 while nothing is looked at */
	uint64_t last;          /* the last picture since then, or `from` */
	uint64_t first, hole;   /* until the first picture; the longest time without one */
	uint32_t pictures;
	/* since they were last told */
	uint32_t looked, classes[B2L_ANSWER_CLASSES];
	uint64_t first_sum, first_worst, hole_worst;
};

static inline unsigned
b2l_answer_class(uint64_t hole_ns)
{
	return hole_ns < 41666667ull ? B2L_ANSWER_SMOOTH : hole_ns < B2L_ANSWER_HOLE_NS ? B2L_ANSWER_SHORT :
	    hole_ns < 250000000ull ? B2L_ANSWER_LONG : B2L_ANSWER_STUCK;
}

/* The second is over, or a finger is back: it counts if the screen changed at all. */
static inline void
b2l_answer_close(struct b2l_answer *a)
{
	if (a->from != 0 && a->pictures != 0) {
		a->looked++;
		a->classes[b2l_answer_class(a->hole)]++;
		a->first_sum += a->first;
		a->first_worst = a->first > a->first_worst ? a->first : a->first_worst;
		a->hole_worst = a->hole > a->hole_worst ? a->hole : a->hole_worst;
	}
	a->from = 0;
}

/* iOS was told that a finger is down, or that none is any more. */
static inline void
b2l_answer_finger(struct b2l_answer *a, int down, uint64_t now)
{
	b2l_answer_close(a);
	if (!down) {
		a->from = a->last = now;
		a->first = a->hole = 0;
		a->pictures = 0;
	}
}

/* A picture. How long there was none before it, if that is a hole; *at: how long after the finger left it began. */
static inline uint64_t
b2l_answer_picture(struct b2l_answer *a, uint64_t now, uint64_t *at)
{
	if (a->from == 0 || now < a->last) {
		return 0;
	}
	if (now - a->from > B2L_ANSWER_WINDOW_NS) {
		b2l_answer_close(a);
		return 0;
	}
	const uint64_t gap = now - a->last;

	*at = a->last - a->from;
	a->last = now;
	if (a->pictures++ == 0) {
		a->first = gap;
	}
	a->hole = gap > a->hole ? gap : a->hole;
	return gap >= B2L_ANSWER_HOLE_NS ? gap : 0;
}

/* How long the picture stands still already, 1 ns at least; 0 when nothing is looked at any more. */
static inline uint64_t
b2l_answer_still(const struct b2l_answer *a, uint64_t now)
{
	if (a->from == 0 || (now > a->from && now - a->from > B2L_ANSWER_WINDOW_NS)) {
		return 0;
	}
	return now > a->last ? now - a->last : 1;
}

/* What was counted since the last time, in *told; the second being looked at stays. */
static inline void
b2l_answer_tell(struct b2l_answer *a, struct b2l_answer *told)
{
	*told = *a;
	a->looked = 0;
	a->first_sum = a->first_worst = a->hole_worst = 0;
	for (unsigned i = 0; i < B2L_ANSWER_CLASSES; i++) {
		a->classes[i] = 0;
	}
}

/* Milliseconds from one snapshot to the next; a program that ended took its time with it. */
static inline uint64_t
b2l_use_ms(uint64_t before, uint64_t after)
{
	return after > before ? (after - before + 500000) / 1000000 : 0;
}

#endif
