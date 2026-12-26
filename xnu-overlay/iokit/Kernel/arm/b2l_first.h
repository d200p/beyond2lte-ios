/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 159: the chains of the process that shows the pictures go before the
 * other programs' chains that wait.
 *
 * The queue ran chains in the order they came, whoever they were from, and the
 * GPU leaves none half way. The animated wallpaper's pass takes 10 ms, 17 at
 * the worst, a widget's 13, Weather's 10: any of them that came a moment before
 * backboardd's picture made it a refresh late. On an iPhone the display's work
 * has the highest priority.
 *
 * Only who goes first changes. A process's own chains stay in their order (a
 * pass's fragment chain needs its tiler chain, and all of them their heap). A
 * chain the GPU has begun is not disturbed. One that has waited for
 * B2L_FIRST_PATIENCE_NS is passed by no more, so that a picture that asks too
 * much of the GPU stops nobody else.
 *
 * What a picture reads of another process was drawn before the picture's chains
 * were queued: a program's commit comes back with the GPU's work done, and only
 * then does it hand its surface on (b2l_ahead.h: the one process that does not
 * wait is the one that goes first).
 *
 * No registers and no locks here: B2LMali.cpp calls all of it under queueLock;
 * tests/test_first.py, tests/test_ahead.py.
 */
#ifndef B2L_FIRST_H
#define B2L_FIRST_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_FIRST_PATIENCE_NS   33000000ull     /* two refreshes */

struct b2l_queued_chain {
	uint64_t jc, requirements, seq;
	int pid;
	uint32_t flush;                 /* round 136: the GPU's flush count when the chain was queued */
	uint64_t queuedNS;
};

struct b2l_first {
	int pid;                        /* the process that shows the pictures; 0: none yet */
	uint64_t taken, done;           /* its last chain the queue's thread has come to, and the last that is over */
};

static inline void
b2l_first_is(struct b2l_first *f, int pid)
{
	if (f->pid != pid) {
		f->pid = pid;
		f->taken = f->done = 0;
	}
}

static inline void
b2l_first_took(struct b2l_first *f, const struct b2l_queued_chain *chain)
{
	if (f->pid != 0 && chain->pid == f->pid) {
		f->taken = chain->seq;
	}
}

static inline void
b2l_first_ended(struct b2l_first *f, const struct b2l_queued_chain *chain)
{
	if (f->pid != 0 && chain->pid == f->pid) {
		f->done = chain->seq;
	}
}

/*
 * The last chain done, for process `pid`: every chain of its own up to this one is over. `done`: every chain of
 * everybody's up to that one is. (pid 0: nobody in particular, `done`.)
 */
static inline uint64_t
b2l_first_done(const struct b2l_first *f, int pid, uint64_t done)
{
	return pid != 0 && pid == f->pid && f->done > done ? f->done : done;
}

/*
 * Where in the ring (counted places, `head` the next to run, `tail` the first free one) a chain of the first process
 * goes. Behind its own last one; behind one that has waited long enough; and never more than half a ring of sequence
 * numbers ahead of one: the places by sequence number are used again after a whole one.
 */
static inline uint64_t
b2l_first_place(const struct b2l_queued_chain *ring, unsigned size, uint64_t head, uint64_t tail,
    const struct b2l_queued_chain *chain)
{
	uint64_t at = tail;

	while (at > head) {
		const struct b2l_queued_chain *before = &ring[(at - 1) % size];
		if (before->pid == chain->pid || chain->queuedNS - before->queuedNS >= B2L_FIRST_PATIENCE_NS ||
		    chain->seq - before->seq >= size / 2) {
			break;
		}
		at--;
	}
	return at;
}

/* The ring has room (tail - head < size). */
static inline void
b2l_first_put(struct b2l_queued_chain *ring, unsigned size, uint64_t at, uint64_t tail, const struct b2l_queued_chain *chain)
{
	for (uint64_t i = tail; i > at; i--) {
		ring[i % size] = ring[(i - 1) % size];
	}
	ring[at % size] = *chain;
}

/*
 * Does this chain wait for the picture whose last chain is `due` (0: none) to be on the panel (b2l_ahead.h)? One of the
 * next picture does; another program's does once the picture's last chain has had its turn, also when it was queued
 * before that one and was passed by.
 */
static inline bool
b2l_first_holds(const struct b2l_first *f, uint64_t due, const struct b2l_queued_chain *chain)
{
	return due != 0 && (chain->pid == f->pid ? chain->seq > due : f->taken >= due);
}

#endif /* B2L_FIRST_H */
