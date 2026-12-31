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
 * Round 177: further ahead. A slot has a second set of registers: a chain written there begins when the one before it on that slot has
 * ended, with nobody awake, and the pixels of the next pass begin the moment these end. With them on their way the geometry of the pass
 * after that may begin too, beside both. A small pass has as much geometry as pixels, so with one pass of lead the pixels waited for the
 * geometry over and over; with two they do not. Only for the process that shows the pictures (`ahead'): what waits in the
 * registers cannot be passed by any more, and another program's chain may take 10 ms.
 *
 * Chains are begun in order as ever, four on the GPU at most. ARM's and Linux's drivers say what the hardware does: the second begins by
 * itself only behind one that ended clean; behind one that failed it waits until that one's bit is cleared, and can be taken back
 * until then (B2L_MALI_JS_NOP; its address stays in the registers if it was in time). One bit in the raw status stands for one end or for two:
 * JOB_IRQ_JS_STATE, taken when the bit is cleared, says whether anything is left on the slot. A chain taken back is one that the thread
 * begins itself when it comes to it; one behind it may be over by then.
 *
 * And the address caches (`keep'): every start emptied them, also under the chain that ran beside. The tables change only under
 * runtimeLock with no chain on the GPU, so only the first one started after that has to; ARM's driver never does it.
 *
 * Chains are counted from 1. Everything here runs under one spin lock of
 * B2LMali.cpp's, interrupts off. Plain C: tests/test_mali_chain.py runs it on
 * a made-up GPU.
 */
#ifndef B2L_MALI_CHAIN_H
#define B2L_MALI_CHAIN_H

#include "b2l_mali_core.h"
#include "b2l_mali_uapi.h"

#define B2L_MALI_CHAIN_DEPTH    16u     /* the chain the thread is at and those handed over: with less the small ones are over before it hands over more */
#define B2L_MALI_SLOTS          2u      /* that chains run on */

struct b2l_mali_chain_job {
	uint64_t va;
	uint32_t flush_id;
	uint8_t slot, reduce;
	uint8_t followed;               /* started when the one before it ended, and not by the thread's own hand */
	uint8_t flushed;                /* the GPU had flushed since it was queued: begun without a flush */
	uint8_t beside;                 /* begun beside the one before it */
	uint8_t begun;                  /* the GPU has it. 0 also: it had, in the registers only, and it was taken back */
	uint8_t waits;                  /* in the slot's second registers, behind another */
	uint8_t next;                   /* it was put there */
	uint8_t over;                   /* the GPU is done with it, and perhaps not with the one before it */
	uint8_t bad;                    /* it went wrong: seen to when it is the first */
	uint32_t marks;                 /* B2L_MALI_REQ_MARKS: what may run beside what */
	int pid;                        /* whose it is */
	uint32_t status;                /* B2L_MALI_STATUS_DONE, or how it went wrong */
	uint64_t began, ended;          /* the caller's clock; one that waited began when the one before it ended */
	uint64_t from, spent;           /* the GPU's time that is this one's alone: what it shared is the other's */
};

struct b2l_mali_chains {
	struct b2l_mali_chain_job job[B2L_MALI_CHAIN_DEPTH];    /* chain n at n % B2L_MALI_CHAIN_DEPTH */
	uint64_t taken;                 /* the chain the thread is at */
	uint64_t staged;                /* the last one handed over */
	uint64_t run;                   /* the last one started */
	uint64_t ended;                 /* the last one that is over with all before it; equal to `run`: the GPU has none */
	uint64_t counted;               /* the GPU's time is accounted for until then */
	uint64_t fault_at;              /* since when a fault of the address space stands with several on the GPU; 0: none */
	uint64_t fault_ns;              /* for how long it may: then it is the thread's affair, whoever's it is (0: at once) */
	int seen_to;                    /* the thread is at a chain that went wrong: an interrupt on its way does nothing */
	uint64_t ill;                   /* the last one known to have gone wrong: nothing begins behind it until the thread is there */
	int ahead;                      /* whose chains may wait in the slots' second registers; 0: nobody's */
	int keep;                       /* a chain started behind or beside another leaves the address caches as they are */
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
	j->followed = j->flushed = j->beside = j->begun = j->waits = j->next = j->over = j->bad = 0;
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

/* Is chain n on the GPU, or in its registers? */
static inline int
b2l_mali_chain_on(struct b2l_mali_chains *c, uint64_t n)
{
	const struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);

	return n > c->ended && n <= c->run && j->begun && !j->over;
}

/* How many are: 0, and no register may be touched, for the GPU may be off. */
static inline unsigned
b2l_mali_chain_live(struct b2l_mali_chains *c)
{
	unsigned live = 0;

	for (uint64_t n = c->ended + 1; n <= c->run; n++) {
		live += b2l_mali_chain_on(c, n);
	}
	return live;
}

/*
 * May the next in order begin now? Nothing runs; or it is geometry that may be beside every chain on the other slot, and on its own
 * slot there is nothing, or the second registers are free and it is the process's that may use them. Pixels only behind pixels: their
 * geometry is on the other slot until it is over.
 */
static inline int
b2l_mali_chain_may(struct b2l_mali_chains *c)
{
	const struct b2l_mali_chain_job *next = b2l_mali_chain_at(c, c->run + 1);
	const int ahead = c->ahead != 0 && next->pid == c->ahead;
	unsigned same = 0, live = 0;

	if (c->staged == c->run || c->ill > c->taken) {
		return 0;
	}
	for (uint64_t n = c->ended + 1; n <= c->run; n++) {
		const struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);

		if (j->over) {
			continue;
		}
		if (!j->begun || j->bad || c->fault_at != 0) {
			return 0;
		}
		live++;
		if (j->slot == next->slot) {
			same++;
		} else if (!b2l_mali_chain_pair(j, next)) {
			return 0;
		}
	}
	return live == 0 || (ahead ? same < 2 : same == 0 && c->run == c->ended + 1);
}

/* Chain n to the GPU. `followed': the end of another is what starts it. */
static inline void
b2l_mali_chain_begin(struct b2l_mali_chains *c, const struct b2l_mali_io *io, uint64_t n, uint64_t now, int followed)
{
	struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);
	int beside = 0, behind = 0;

	for (uint64_t k = c->ended + 1; k < n; k++) {
		if (b2l_mali_chain_on(c, k)) {
			*(b2l_mali_chain_at(c, k)->slot == j->slot ? &behind : &beside) = 1;
		}
	}
	j->followed = followed || beside || behind;
	j->beside = beside != 0;
	j->begun = 1;
	j->waits = j->next = behind != 0;
	j->flushed = j->reduce && b2l_mali_r(io, B2L_MALI_LATEST_FLUSH) != j->flush_id;
	j->began = now;
	const uint32_t config = (B2L_MALI_JS_CONFIG & ~(c->keep && j->followed ? B2L_MALI_JS_START_MMU : 0)) |
	    (j->reduce ? B2L_MALI_JS_CONFIG_REDUCE : 0);
	if (behind) {
		b2l_mali_slot_start(io, j->slot, j->va, config, j->flush_id);   /* (what the slot's bit says is the other's still) */
	} else if (beside) {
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

static inline void
b2l_mali_chain_end(struct b2l_mali_chain_job *j, uint64_t now)
{
	j->over = 1;
	j->waits = 0;
	j->ended = now;
}

/* What has ended on one slot, `raw' the raw status read just now. */
static inline void
b2l_mali_chain_slot(struct b2l_mali_chains *c, const struct b2l_mali_io *io, unsigned slot, uint32_t raw, uint64_t now)
{
	const uint32_t done = B2L_MALI_JOB_DONE(slot), failed = B2L_MALI_JOB_FAILED(slot);
	struct b2l_mali_chain_job *on[2] = { NULL, NULL };
	unsigned count = 0;

	for (uint64_t n = c->ended + 1; n <= c->run && count < 2; n++) {
		if (b2l_mali_chain_on(c, n) && b2l_mali_chain_at(c, n)->slot == slot) {
			on[count++] = b2l_mali_chain_at(c, n);
		}
	}
	if (count == 0 || (raw & (done | failed)) == 0) {
		return;
	}
	if (count == 1 || !(raw & done)) {
		/* (the bit stays up: until something starts here, or for the thread to ask why) */
		if (raw & failed) {
			on[0]->bad = 1;
		} else {
			b2l_mali_chain_end(on[0], now);
		}
		return;
	}
	/* The first of two has ended clean, and the second began. Has it ended too? The state is taken as the bit goes. */
	b2l_mali_chain_end(on[0], now);
	on[1]->waits = 0;
	on[1]->began = now;
	b2l_mali_w(io, B2L_MALI_JOB_IRQ_CLEAR, done);
	const uint32_t left = b2l_mali_r(io, B2L_MALI_JOB_IRQ_JS_STATE) & (done | failed);
	if (b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT) & failed) {
		on[1]->bad = 1;         /* also when it failed only after the raw status was read, with nothing left on the slot */
	} else if (left == 0) {
		b2l_mali_chain_end(on[1], now);
	}
}

/*
 * The one step both sides take: what has ended, and if it ended clean, the next ones are started: behind it, in the registers behind
 * one that still runs, and geometry beside pixels. B2L_MALI_CHAIN_RUNNING also when what was just started is what runs now. No
 * register is read when nothing runs or waits: the GPU may be off.
 */
static inline int
b2l_mali_chain_look(struct b2l_mali_chains *c, const struct b2l_mali_io *io, uint64_t now)
{
	const uint64_t before = c->ended;

	if (c->seen_to) {
		return B2L_MALI_CHAIN_TROUBLE;
	}
	if (b2l_mali_chain_live(c) != 0) {
		const uint32_t raw = b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT);
		unsigned running = 0;

		for (unsigned slot = 0; slot < B2L_MALI_SLOTS; slot++) {
			b2l_mali_chain_slot(c, io, slot, raw, now);
		}
		b2l_mali_chain_settle(c);
		for (uint64_t n = c->ended + 1; n <= c->run; n++) {
			running += b2l_mali_chain_on(c, n) && !b2l_mali_chain_at(c, n)->waits;
		}
		if (running != 0) {
			if (b2l_mali_chain_at(c, c->ended + 1)->bad) {
				return B2L_MALI_CHAIN_TROUBLE;
			}
			if (c->ended != before) {
				c->fault_at = 0;
			}
			if (b2l_mali_r(io, B2L_MALI_MMU_IRQ_RAWSTAT) & B2L_MALI_MMU_AS0_FAULT) {
				/* With several there nobody says whose it is; those that are not at fault end soon. */
				if (running == 1 || (c->fault_at != 0 && now - c->fault_at >= c->fault_ns)) {
					return B2L_MALI_CHAIN_TROUBLE;
				}
				c->fault_at = c->fault_at != 0 ? c->fault_at : now;
			}
		} else {
			c->fault_at = 0;
		}
	}
	while (b2l_mali_chain_may(c)) {
		c->run++;
		b2l_mali_chain_begin(c, io, c->run, now, c->ended != before);
	}
	return b2l_mali_chain_live(c) == 0 ? B2L_MALI_CHAIN_IDLE : B2L_MALI_CHAIN_RUNNING;
}

/* The bits of JOB_IRQ_MASK that say a running chain is over. */
static inline uint32_t
b2l_mali_chain_bits(struct b2l_mali_chains *c)
{
	uint32_t bits = 0, not_these = 0;

	for (uint64_t n = c->ended + 1; n <= c->run; n++) {
		const struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);
		if (b2l_mali_chain_on(c, n)) {
			/* (one that failed keeps its bit up, and holds what waits behind it) */
			*(j->bad ? &not_these : &bits) |= B2L_MALI_JOB_DONE(j->slot) | B2L_MALI_JOB_FAILED(j->slot);
		}
	}
	return bits & ~not_these;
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
 * is started here; so is one that was taken back from the registers. Returns its number.
 */
static inline uint64_t
b2l_mali_chain_take(struct b2l_mali_chains *c, const struct b2l_mali_io *io, unsigned slot, uint64_t va, int reduce,
    uint32_t flush_id, uint32_t marks, int pid, uint64_t now)
{
	const uint64_t n = ++c->taken;

	if (c->run < n) {
		c->staged = c->run;
		(void)b2l_mali_chain_stage(c, slot, va, reduce, flush_id, marks, pid);
		c->run++;
		b2l_mali_chain_begin(c, io, n, now, 0);
	} else if (!b2l_mali_chain_at(c, n)->begun) {
		b2l_mali_chain_begin(c, io, n, now, 0);
	}
	return n;
}

/*
 * The thread's, with `seen_to' set and nothing handed over any more: the first chain went wrong or takes too long. What waits in the
 * registers is taken back, the first is stopped and asked why, and the others get `others_us' to end, for they are not at fault. Then
 * nothing runs, and b2l_mali_chain_over() under the lock says so. 1: the GPU has to be reset before anything else is started on it.
 */
static inline int
b2l_mali_chain_stop(struct b2l_mali_chains *c, const struct b2l_mali_io *io, uint32_t others_us, uint64_t (*clock)(void))
{
	int reset = 0;

	for (uint64_t n = c->ended + 1; n <= c->run; n++) {
		struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);
		const uint32_t js = B2L_MALI_JS0 + j->slot * B2L_MALI_JS_STRIDE;

		if (!b2l_mali_chain_on(c, n) || !j->waits) {
			continue;
		}
		b2l_mali_w(io, js + B2L_MALI_JS_COMMAND_NEXT, B2L_MALI_JS_NOP);
		if ((b2l_mali_r(io, js + B2L_MALI_JS_HEAD_NEXT_LO) | b2l_mali_r(io, js + B2L_MALI_JS_HEAD_NEXT_HI)) != 0) {
			j->begun = j->waits = 0;
		} else {                /* it had begun: the one before it has ended, and that is seen here */
			b2l_mali_chain_slot(c, io, j->slot, b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT), clock());
		}
	}
	for (uint64_t n = c->ended + 1; n <= c->run; n++) {
		struct b2l_mali_chain_job *j = b2l_mali_chain_at(c, n);

		if (b2l_mali_chain_on(c, n)) {
			j->status = b2l_mali_finish_job(io, j->slot, n == c->ended + 1 ? 0 : others_us);
			if (j->status != B2L_MALI_STATUS_DONE) {
				reset = 1;
				c->ill = n;
			}
			b2l_mali_chain_end(j, clock());
		}
	}
	return reset;
}

static inline void
b2l_mali_chain_over(struct b2l_mali_chains *c)
{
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
