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
 * In order, and one at a time but for what follows. An end that is not clean,
 * a fault of the address space or a timeout starts nothing; the thread takes
 * the chains not yet started back and does what it always did. A lost
 * interrupt costs one sleep: the thread's look after it takes the same step.
 *
 * Round 170: a pass's geometry beside the pixels of the pass before it. The
 * GPU has a slot for each and does both at once. A pass is two chains, some
 * 50 us of geometry and then its pixels, and a picture has 20 to 40 passes: in
 * boots 157 to 164 a quarter of the GPU's time on the interface was geometry
 * the pixels waited for. What stood in the way is the tiler heap, one for all
 * of a process's passes: the geometry fills it from its start and the pixels
 * read it. Mesa now gives the passes parts of it in turn
 * (scripts/mesa/b2l-drm/patch_pan_beside.py) and says which geometry reads
 * nothing the GPU has drawn (B2L_MALI_REQ_BESIDE). Two chains at most: the
 * pixels of one pass and the geometry of the next, which is the next in order
 * too. The one behind counts as ended only when the one before it has, so to
 * everybody else chains end in order as ever, and a chain that goes wrong is
 * dealt with when it is the first.
 *
 * Round 171: every chain ends with a flush of all the GPU's caches, so that whoever reads next, the processor, the display or
 * another chain, finds it in memory and nobody reads an older line. What a pass's geometry writes, its triangles' places and
 * the lists of the tiles, only its own pixels read, on the same second-level cache, and their end flushes it all. So such
 * geometry (`left`) ends without a flush when its pixels are handed over already, and beside the pixels of another pass it no
 * longer throws away what those have in the caches. If its pixels do not follow after all, because somebody wants the GPU's lock
 * or a chain went wrong, whoever sees it end writes the caches back before the lock goes (b2l_chain_run): nothing of
 * a chain that has ended is ever only in the GPU's caches while its memory may go to somebody else.
 *
 * Chains are counted from 1. Everything here runs under one spin lock of
 * B2LMali.cpp's, interrupts off. Plain C: tests/test_mali_chain.py runs it on
 * a made-up GPU.
 */
#ifndef B2L_MALI_CHAIN_H
#define B2L_MALI_CHAIN_H

#include "b2l_mali_core.h"
#include "b2l_mali_uapi.h"

#define B2L_MALI_CHAIN_DEPTH    8u      /* the chain the thread is at and those handed over */

struct b2l_mali_chain_job {
	uint64_t va;
	uint32_t flush_id;
	uint8_t slot, reduce;
	uint8_t followed;               /* started when the one before it ended, and not by the thread's own hand */
	uint8_t flushed;                /* the GPU had flushed since it was queued: begun without a flush */
	uint8_t beside;                 /* begun beside the one before it */
	uint8_t over;                   /* the GPU is done with it, and perhaps not with the one before it */
	uint8_t left;                   /* its end leaves the caches to its own pixels, the next chain */
	uint8_t bad;                    /* it went wrong behind one that still runs: seen to when it is the first */
	uint32_t marks;                 /* B2L_MALI_REQ_MARKS: what may run beside what */
	int pid;                        /* whose it is */
	uint32_t status;                /* B2L_MALI_STATUS_DONE, or how it went wrong */
	uint64_t began, ended;          /* the caller's clock */
	uint64_t from, spent;           /* the GPU's time that is this one's alone: what it shared is the other's */
};

struct b2l_mali_chains {
	struct b2l_mali_chain_job job[B2L_MALI_CHAIN_DEPTH];    /* chain n at n % B2L_MALI_CHAIN_DEPTH */
	uint64_t taken;                 /* the chain the thread is at */
	uint64_t staged;                /* the last one handed over */
	uint64_t run;                   /* the last one started */
	uint64_t ended;                 /* the last one that is over with all before it; equal to `run`: the GPU has none */
	uint64_t counted;               /* the GPU's time is accounted for until then */
	uint64_t fault_at;              /* since when a fault of the address space stands with two on the GPU; 0: none */
	uint64_t fault_ns;              /* for how long it may: then it is the thread's affair, whoever's it is (0: at once) */
	int leave;                      /* geometry may leave the caches to its pixels */
	int seen_to;                    /* the thread is at a chain that went wrong: an interrupt on its way does nothing */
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
b2l_mali_chain_stage(struct b2l_mali_chains *c, unsigned slot, uint64_t va, int reduce, uint32_t flush_id, uint32_t marks, int pid)
{
	if (c->staged + 1 >= c->taken + B2L_MALI_CHAIN_DEPTH) {
		return 0;
	}
	struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, ++c->staged);
	j->va = va;
	j->slot = (uint8_t)slot;
	j->reduce = reduce != 0;
	j->flush_id = flush_id;
	j->followed = j->flushed = j->beside = j->over = j->bad = j->left = 0;
	j->marks = marks;
	j->pid = pid;
	j->status = B2L_MALI_STATUS_DONE;
	j->began = j->ended = j->from = j->spent = 0;
	return 1;
}

/*
 * May `next` be on the GPU while it draws the pixels of `j`? Geometry that reads nothing drawn, behind pixels that write
 * nothing but their picture, and the two not in the same part of one heap: another process has a heap of its own.
 */
static inline int
b2l_mali_chain_pair(const struct b2l_mali_chain_job *j, const struct b2l_mali_chain_job *next)
{
	const uint32_t heap = j->marks & B2L_MALI_REQ_HEAPS;

	return j->slot == B2L_MALI_SLOT_FRAGMENT && next->slot == B2L_MALI_SLOT_TILER && !(j->marks & B2L_MALI_REQ_ALONE) &&
	       (next->marks & B2L_MALI_REQ_BESIDE) && (next->marks & B2L_MALI_REQ_HEAPS) != 0 &&
	       (j->pid != next->pid || (heap != 0 && heap != (next->marks & B2L_MALI_REQ_HEAPS)));
}

/* Are `next` the pixels of the pass whose geometry `j` is? Of one process, with the same part of its heap, right behind it. */
static inline int
b2l_mali_chain_own(const struct b2l_mali_chain_job *j, const struct b2l_mali_chain_job *next)
{
	return j->slot == B2L_MALI_SLOT_TILER && next->slot == B2L_MALI_SLOT_FRAGMENT && j->pid == next->pid &&
	       (j->marks & B2L_MALI_REQ_BESIDE) && (j->marks & B2L_MALI_REQ_HEAPS) != 0 &&
	       (j->marks & B2L_MALI_REQ_HEAPS) == (next->marks & B2L_MALI_REQ_HEAPS);
}

static inline void
b2l_mali_chain_start(struct b2l_mali_chains *c, const struct b2l_mali_io *io, uint64_t now, int followed)
{
	const int beside = c->run != c->ended;
	struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, ++c->run);

	j->followed = followed != 0 || beside;
	j->beside = beside != 0;
	j->flushed = j->reduce && b2l_mali_r(io, B2L_MALI_LATEST_FLUSH) != j->flush_id;
	j->began = now;
	j->left = c->leave && c->staged != c->run && b2l_mali_chain_own(j, b2l_mali_chain_at(c, c->run + 1));
	const uint32_t config = (B2L_MALI_JS_CONFIG & ~(j->left ? B2L_MALI_JS_END_FLUSH : 0)) | (j->reduce ? B2L_MALI_JS_CONFIG_REDUCE : 0);
	if (beside) {
		b2l_mali_start_beside(io, j->slot, j->va, config, j->flush_id);
	} else {
		b2l_mali_start_job(io, j->slot, j->va, config, j->flush_id);
	}
}

/* The chains that are over from the first on count as ended, each with the time nobody before it has had. */
static inline void
b2l_mali_chain_settle(struct b2l_mali_chains *c)
{
	while (c->ended != c->run) {
		struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, c->ended + 1);

		if (!j->over) {
			return;
		}
		j->from = j->began > c->counted ? j->began : c->counted;
		j->spent = j->ended > j->from ? j->ended - j->from : 0;
		c->counted = j->from + j->spent;
		c->ended++;
	}
}

/* The one that runs behind the first, or NULL. */
static inline struct b2l_mali_chain_job *
b2l_mali_chain_second(struct b2l_mali_chains *c)
{
	return c->run == c->ended + 2 && !b2l_mali_chain_at(c, c->run)->over ? b2l_mali_chain_at(c, c->run) : NULL;
}

/*
 * The one step both sides take: has the running chain ended, and if it ended
 * clean, the next one is started; and the geometry behind pixels that have a
 * while to go is started beside them. B2L_MALI_CHAIN_RUNNING also when what
 * was just started is what runs now. No register is read when nothing runs or
 * waits: the GPU may be off.
 */
static inline int
b2l_mali_chain_look(struct b2l_mali_chains *c, const struct b2l_mali_io *io, uint64_t now)
{
	int followed = 0;

	if (c->seen_to) {
		return B2L_MALI_CHAIN_TROUBLE;
	}
	if (c->run != c->ended) {
		struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, c->ended + 1), *second = b2l_mali_chain_second(c);
		const uint32_t raw = b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT);
		const uint32_t done = B2L_MALI_JOB_DONE(j->slot), irq = raw & (done | B2L_MALI_JOB_FAILED(j->slot));

		if (second != NULL) {
			const uint32_t its = B2L_MALI_JOB_DONE(second->slot), up = raw & (its | B2L_MALI_JOB_FAILED(second->slot));
			second->bad = up != 0 && up != its;     /* (its bit stays up for the thread, and is not waited for) */
			if (up == its) {
				second->over = 1;
				second->ended = now;
				second = NULL;
			}
		}
		if (irq != done) {
			if (irq != 0) {
				return B2L_MALI_CHAIN_TROUBLE;
			}
			if (b2l_mali_r(io, B2L_MALI_MMU_IRQ_RAWSTAT) & B2L_MALI_MMU_AS0_FAULT) {
				/* With two there nobody says whose it is; the one that is not at fault ends soon. */
				if (second == NULL || (c->fault_at != 0 && now - c->fault_at >= c->fault_ns)) {
					return B2L_MALI_CHAIN_TROUBLE;
				}
				c->fault_at = c->fault_at != 0 ? c->fault_at : now;
			}
		} else {
			j->over = 1;
			j->ended = now;
			b2l_mali_chain_settle(c);
			c->fault_at = 0;
			followed = 1;
			if (c->run != c->ended && (b2l_mali_r(io, B2L_MALI_MMU_IRQ_RAWSTAT) & B2L_MALI_MMU_AS0_FAULT)) {
				return B2L_MALI_CHAIN_TROUBLE;  /* the second's, then */
			}
		}
	}
	while (c->staged != c->run) {
		if (c->run != c->ended && (c->run != c->ended + 1 ||
		    !b2l_mali_chain_pair(b2l_mali_chain_at(c, c->run), b2l_mali_chain_at(c, c->run + 1)))) {
			break;
		}
		b2l_mali_chain_start(c, io, now, followed);
	}
	return c->run == c->ended ? B2L_MALI_CHAIN_IDLE : B2L_MALI_CHAIN_RUNNING;
}

/* The bits of JOB_IRQ_MASK that say a running chain is over. */
static inline uint32_t
b2l_mali_chain_bits(struct b2l_mali_chains *c)
{
	uint32_t bits = 0;

	for (uint64_t n = c->ended + 1; n <= c->run; n++) {
		const struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);
		bits |= j->over || j->bad ? 0 : B2L_MALI_JOB_DONE(j->slot) | B2L_MALI_JOB_FAILED(j->slot);
	}
	return bits;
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
    uint32_t flush_id, uint32_t marks, int pid, uint64_t now)
{
	const uint64_t n = ++c->taken;

	if (c->run < n) {
		c->staged = c->run;
		(void)b2l_mali_chain_stage(c, slot, va, reduce, flush_id, marks, pid);
		b2l_mali_chain_start(c, io, now, 0);
	}
	return n;
}

/* The chains on the GPU are over some other way (b2l_mali_finish_job): nothing runs and nothing waits. */
static inline void
b2l_mali_chain_over(struct b2l_mali_chains *c, uint64_t now)
{
	for (uint64_t n = c->ended + 1; n <= c->run; n++) {
		struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);
		if (!j->over) {
			j->over = 1;
			j->ended = now;
		}
	}
	b2l_mali_chain_settle(c);
	c->staged = c->run;
	c->fault_at = 0;
	c->seen_to = 0;
}

/* Is the GPU already at a chain the thread has not come to? Then it keeps the GPU's lock. */
static inline int
b2l_mali_chain_ahead(const struct b2l_mali_chains *c)
{
	return c->run > c->taken;
}

#endif /* B2L_MALI_CHAIN_H */
