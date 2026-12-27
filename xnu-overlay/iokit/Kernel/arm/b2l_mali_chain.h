/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 144: the next job chain is started by the interrupt that
 * ends the one before it.
 *
 * Boot 150: a chain's end was known 50 to 64 us after the interrupt, when the
 * thread that waited for it ran again, and only then was the next one started.
 * With 500 chains taking 54 to 58 ms while an app opens, that is near half of
 * the time the GPU was busy for, and the picture waits for all of it. Now the
 * thread hands over the chains that already wait behind the running one, and
 * whoever sees a clean end first, the interrupt's handler nearly always,
 * starts the next. The thread's own work for a chain that has ended goes on
 * while the GPU is at the following one.
 *
 * One chain at a time and in order, as before: Panfrost's chains are written
 * for that (they share one tiler heap). An end that is not clean, a fault of
 * the address space or a timeout starts nothing; the thread takes the chains
 * not yet started back and does what it always did. A lost interrupt costs one
 * sleep: the thread's look after it takes the same step.
 *
 * Round 166. Every job ends with a flush of all the GPU's caches, and the next one reads back from memory what the last one
 * had just written: a picture of the Control Center is a hundred jobs of 0.1 ms. Two chains of one process that both allow
 * it (`keep`) run with the caches left alone between them, when the second waits already as the first starts. What the
 * processor wrote before the second was queued must be behind a flush all the same (`flushed`), or the second makes one;
 * the shader cores' own caches are emptied in any case. Whoever else comes after a chain that left the caches starts with the
 * whole flush. ARM's own driver has this for its library (SKIP_CACHE_START and _END). Here the bench asks for it, and
 * nobody else: whether a picture comes out the same, and what it saves, is for the phone to say.
 *
 * Chains are counted from 1. Everything here runs under one spin lock of
 * B2LMali.cpp's, interrupts off. Plain C: tests/test_mali_chain.py runs it on
 * a made-up GPU.
 */
#ifndef B2L_MALI_CHAIN_H
#define B2L_MALI_CHAIN_H

#include "b2l_mali_core.h"

#define B2L_MALI_CHAIN_DEPTH    8u      /* the chain the thread is at and those handed over */

struct b2l_mali_chain_job {
	uint64_t va;
	uint32_t flush_id;
	uint8_t slot, reduce;
	uint8_t followed;               /* started when the one before it ended, and not by the thread's own hand */
	uint8_t flushed;                /* the GPU had flushed since it was queued: begun without a flush */
	uint8_t kept;                   /* its end left the caches to the next one */
	int keep;                       /* the process that allows it; 0: it does not */
	uint64_t began, ended;          /* the caller's clock */
};

struct b2l_mali_chains {
	struct b2l_mali_chain_job job[B2L_MALI_CHAIN_DEPTH];    /* chain n at n % B2L_MALI_CHAIN_DEPTH */
	uint64_t taken;                 /* the chain the thread is at */
	uint64_t staged;                /* the last one handed over */
	uint64_t run;                   /* the last one started */
	uint64_t ended;                 /* the last one that is over; equal to `run`: the GPU has none */
	int kept;                       /* whose last chain left the caches as they were; 0: they are flushed */
};

enum {
	B2L_MALI_CHAIN_IDLE,            /* nothing runs */
	B2L_MALI_CHAIN_RUNNING,
	B2L_MALI_CHAIN_TROUBLE,         /* the running one failed or waits on a page fault: the thread's affair */
};

static inline struct b2l_mali_chain_job *
b2l_mali_chain_at(struct b2l_mali_chains *c, uint64_t n)
{
	return &c->job[n % B2L_MALI_CHAIN_DEPTH];
}

/* Hand a chain over. 0: no room (the record of the chain the thread is at is still wanted). */
static inline int
b2l_mali_chain_stage(struct b2l_mali_chains *c, unsigned slot, uint64_t va, int reduce, uint32_t flush_id)
{
	if (c->staged + 1 >= c->taken + B2L_MALI_CHAIN_DEPTH) {
		return 0;
	}
	struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, ++c->staged);
	j->va = va;
	j->slot = (uint8_t)slot;
	j->reduce = reduce != 0;
	j->flush_id = flush_id;
	j->followed = j->flushed = j->kept = 0;
	j->keep = 0;
	j->began = j->ended = 0;
	return 1;
}

/* The chain just handed over allows the caches to be kept between it and the next of the same process. */
static inline void
b2l_mali_chain_keeps(struct b2l_mali_chains *c, int process)
{
	b2l_mali_chain_at(c, c->staged)->keep = process;
}

static inline void
b2l_mali_chain_start(struct b2l_mali_chains *c, const struct b2l_mali_io *io, uint64_t now, int followed)
{
	struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, ++c->run);

	j->followed = followed != 0;
	j->flushed = j->reduce && b2l_mali_r(io, B2L_MALI_LATEST_FLUSH) != j->flush_id;
	j->began = now;

	uint32_t config = B2L_MALI_JS_CONFIG | (j->reduce ? B2L_MALI_JS_CONFIG_REDUCE : 0);
	if (c->kept != 0) {             /* the caches are as the last chain left them: no count says so, it is decided here */
		config = B2L_MALI_JS_CONFIG;
		if (c->kept == j->keep && j->flushed) {
			config = (config & ~B2L_MALI_JS_START_FLUSH) | B2L_MALI_JS_START_SHADERS;
		}
	}
	c->kept = j->keep != 0 && c->staged > c->run && b2l_mali_chain_at(c, c->run + 1)->keep == j->keep ? j->keep : 0;
	if (c->kept != 0) {
		config &= ~B2L_MALI_JS_END_FLUSH;
	}
	j->kept = c->kept != 0;
	b2l_mali_start_job_with(io, j->slot, j->va, config, j->flush_id);
}

/*
 * The one step both sides take: has the running chain ended, and if it ended
 * clean, the next one is started. B2L_MALI_CHAIN_RUNNING also when that next
 * one is what runs now. No register is read when nothing runs or waits: the
 * GPU may be off.
 */
static inline int
b2l_mali_chain_look(struct b2l_mali_chains *c, const struct b2l_mali_io *io, uint64_t now)
{
	int followed = 0;

	if (c->run != c->ended) {
		struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, c->run);
		const uint32_t done = B2L_MALI_JOB_DONE(j->slot);
		const uint32_t irq = b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT) & (done | B2L_MALI_JOB_FAILED(j->slot));

		if (irq != done) {
			return irq != 0 || (b2l_mali_r(io, B2L_MALI_MMU_IRQ_RAWSTAT) & B2L_MALI_MMU_AS0_FAULT) ?
			       B2L_MALI_CHAIN_TROUBLE : B2L_MALI_CHAIN_RUNNING;
		}
		j->ended = now;
		c->ended = c->run;
		followed = 1;
	}
	if (c->staged == c->run) {
		return B2L_MALI_CHAIN_IDLE;
	}
	b2l_mali_chain_start(c, io, now, followed);
	return B2L_MALI_CHAIN_RUNNING;
}

/* The bits of JOB_IRQ_MASK that say the running chain is over. */
static inline uint32_t
b2l_mali_chain_bits(struct b2l_mali_chains *c)
{
	const unsigned slot = b2l_mali_chain_at(c, c->run)->slot;

	return B2L_MALI_JOB_DONE(slot) | B2L_MALI_JOB_FAILED(slot);
}

/* Take back what the GPU has not begun: somebody else wants it, or the running chain is in trouble. */
static inline void
b2l_mali_chain_withdraw(struct b2l_mali_chains *c)
{
	c->staged = c->run;
}

/*
 * The thread comes to its next chain. Either it was handed over and started
 * before (then `va` is what was handed over) or nothing of it is there, and it
 * is started here. Returns its number.
 */
static inline uint64_t
b2l_mali_chain_take(struct b2l_mali_chains *c, const struct b2l_mali_io *io, unsigned slot, uint64_t va, int reduce,
    uint32_t flush_id, uint64_t now)
{
	const uint64_t n = ++c->taken;

	if (c->run < n) {
		c->staged = c->run;
		(void)b2l_mali_chain_stage(c, slot, va, reduce, flush_id);
		b2l_mali_chain_start(c, io, now, 0);
	}
	return n;
}

/* The chain the thread is at is over some other way (b2l_mali_finish_job): nothing runs and nothing waits. */
static inline void
b2l_mali_chain_over(struct b2l_mali_chains *c, uint64_t now)
{
	b2l_mali_chain_at(c, c->run)->ended = now;
	c->ended = c->staged = c->run;
}

/* Is the GPU already at a chain the thread has not come to? Then it keeps the GPU's lock. */
static inline int
b2l_mali_chain_ahead(const struct b2l_mali_chains *c)
{
	return c->run > c->taken;
}

#endif /* B2L_MALI_CHAIN_H */
