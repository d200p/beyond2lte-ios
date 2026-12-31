/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Which of the panel's buffers the next picture is drawn into, and when it is shown (rounds 139 and 140).
 *
 * Until round 139 every picture was drawn into the one buffer the display controller reads, whenever iOS had it
 * ready: when the drawing met the reading, the panel showed the top of one picture and the bottom of the other. With
 * more buffers a picture is drawn where the controller is not reading and then shown whole.
 *
 * The controller takes the address asked for at its next refresh, and its request register reads empty from then on
 * (`taken`): there is room for one request. Round 139 let a picture that was ready while another still waited take its
 * place, and the one replaced was never seen. Boot 143, scrolling: one picture in ten came a refresh late and the one
 * after it on time, so both fell inside one refresh: the panel repeated a picture and then skipped one, two jerks for
 * one delay. Round 140: the second one queues behind the first and is shown a refresh later. From then on a picture is
 * ready ahead of time, and the next late one is not seen at all. Only a third one, ready while one waits and one
 * queues, replaces the one that queues (`unseen`): iOS makes 60.00 pictures a second and the panel shows 59.90, so
 * one in ten seconds has to go.
 *
 * Shown, waiting, queued and being drawn: four buffers, and nobody ever waits. With three, the round-139 way.
 *
 * Buffer 0 is the boot loader's, the one the CPU's paths, the console and a panic write to. No registers here:
 * tests/test_flip.py runs it on the host against a model of the controller.
 */
#ifndef B2L_FLIP_H
#define B2L_FLIP_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_FLIP_BUFFERS 4
#define B2L_FLIP_ALL (B2L_FLIP_BUFFERS + 4)      /* with iOS's own pages (round 176, b2l_pages.h): the numbers from 4 on */
/* So many requests in a row found untaken after two refreshes: the controller does not take them. */
#define B2L_FLIP_STUCK 8

/* b2l_fb_flip and the console's `flip`: one buffer, drawn into while it is read; the newest picture; the queue */
enum { B2L_FLIP_ONE, B2L_FLIP_NEWEST, B2L_FLIP_QUEUE, B2L_FLIP_MODES };

struct b2l_flip {
	bool     on;
	bool     queue;
	unsigned buffers;
	unsigned shown;         /* what the controller reads */
	int      waiting;       /* asked for and not taken yet; -1: none */
	int      next;          /* ready, to be asked for once the one before it is taken; -1: none */
	unsigned untaken;       /* requests in a row that were not taken in time */
	uint64_t shows, unseen, queued;
};

static inline void
b2l_flip_start(struct b2l_flip *f, unsigned buffers, unsigned mode)
{
	f->buffers = buffers;
	f->on = buffers >= 3 && mode != B2L_FLIP_ONE;
	f->queue = buffers >= 4 && mode == B2L_FLIP_QUEUE;
	f->shown = 0;
	f->waiting = f->next = -1;
	f->untaken = 0;
	f->shows = f->unseen = f->queued = 0;
}

static inline void
b2l_flip_settle(struct b2l_flip *f, bool taken)
{
	if (f->waiting >= 0 && taken) {
		f->shown = (unsigned)f->waiting;
		f->waiting = -1;
		f->untaken = 0;
	}
}

/* `taken`: the request register is empty. `late`: the last request is more than two refreshes old and nothing keeps
 * the controller from taking it. False: it never will, and flipping has to end. */
static inline bool
b2l_flip_look(struct b2l_flip *f, bool taken, bool late)
{
	b2l_flip_settle(f, taken);
	if (f->waiting >= 0 && late) {
		f->untaken++;
	}
	return f->untaken < B2L_FLIP_STUCK;
}

/* A buffer that is neither shown nor waiting nor queued. */
static inline unsigned
b2l_flip_free(const struct b2l_flip *f)
{
	unsigned b = 0;

	if (f->on) {
		b = f->shown;
		do {
			b = (b + 1) % f->buffers;
		} while ((int)b == f->waiting || (int)b == f->next);
	}
	return b;
}

/* `buffer` holds a picture: what to ask the controller for right now, or -1 when it queues. */
static inline int
b2l_flip_ready(struct b2l_flip *f, unsigned buffer, bool taken)
{
	b2l_flip_settle(f, taken);
	f->shows++;
	if (f->waiting < 0) {
		f->waiting = f->next >= 0 ? f->next : (int)buffer;
		f->next = f->next >= 0 ? (int)buffer : -1;
		return f->waiting;
	}
	if (f->queue) {
		if (f->next >= 0) {
			f->unseen++;
		} else {
			f->queued++;
		}
		f->next = (int)buffer;
		return -1;
	}
	f->unseen++;
	if (f->next >= 0) {             /* the queue was switched off with a picture in it */
		f->unseen++;
		f->next = -1;
	}
	return f->waiting = (int)buffer;
}

/* The queue's turn: what to ask for now, or -1. `held`: the request before has waited too long (the controller's
 * frames are held), so the newest picture takes its place and is there when they go on. */
static inline int
b2l_flip_pump(struct b2l_flip *f, bool taken, bool held)
{
	b2l_flip_settle(f, taken);
	if (f->next < 0 || (f->waiting >= 0 && !held)) {
		return -1;
	}
	if (f->waiting >= 0) {
		f->unseen++;
	}
	f->waiting = f->next;
	f->next = -1;
	return f->waiting;
}

/* `buffer` before everything that waits: for what the CPU drew. */
static inline int
b2l_flip_now(struct b2l_flip *f, unsigned buffer, bool taken)
{
	b2l_flip_settle(f, taken);
	f->unseen += (f->waiting >= 0) + (f->next >= 0);
	f->shows++;
	f->next = -1;
	return f->waiting = (int)buffer;
}

/* Is `buffer` what the panel shows in the end, once what waits is taken? */
static inline bool
b2l_flip_shows(const struct b2l_flip *f, unsigned buffer)
{
	return f->next >= 0 ? f->next == (int)buffer : f->waiting >= 0 ? f->waiting == (int)buffer : f->shown == buffer;
}

#endif
