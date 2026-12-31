/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 144: the queue's thread and the interrupt's handler at the
 * chains of b2l_mali_chain.h. Part of B2LMali.cpp, in a file of its own so
 * that tests/test_mali_chain.py can run it against a made-up GPU, interrupts
 * and thread_block included.
 *
 * What it uses of B2LMali.cpp: gB2LGpuIrq and its counters, gB2LGpuPollSleep.
 */
#ifndef B2L_MALI_RUNNER_H
#define B2L_MALI_RUNNER_H

#include "b2l_mali_chain.h"

/* gB2LGpuIrqArmed: who waits. One job (B2LMali::ioJobWait), or the chains. */
#define B2L_GPU_ARMED_JOB       1u
#define B2L_GPU_ARMED_CHAINS    2u

static IOSimpleLock *gB2LChainLock;             /* everything of gB2LChains, and the masks while chains run */
static struct b2l_mali_chains gB2LChains;
static uint32_t gB2LChainOn;                    /* chains are handed over (b2l_gpu_chain, and not before the trial begins) */
static uint32_t gB2LChainWanted;                /* threads that wait for runtimeLock */
/* since the last log line: chains the interrupt started, those taken back; how long a chain that waited saw the GPU idle */
static uint64_t gB2LChainFollowed, gB2LChainFollowedEver, gB2LChainBack, gB2LStillNS, gB2LStillMaxNS;
static uint64_t gB2LChainEndNS;                 /* when the GPU ended the last chain, or a present */
/* Round 170: geometry beside pixels: allowed (B2LMali::chainTrial); since the last log line how often, and the time saved */
static uint32_t gB2LChainBeside;
static uint64_t gB2LBesideRuns, gB2LBesideNS, gB2LBesideEver;
/* Round 177: chains that wait in the slots' second registers: allowed (nextTrial), and since the last log line how many; and starts that
 * leave the address caches as they are (tablesTrial) */
static uint32_t gB2LChainNext, gB2LChainKeep;
static uint64_t gB2LNextRuns, gB2LNextEver, gB2LKeepRuns, gB2LKeepEver;
#define B2L_CHAIN_FAULT_NS      50000000ull     /* a fault that stands with several chains on the GPU */
#define B2L_CHAIN_SECOND_US     50000u          /* for the second to end when the first has gone wrong */

/* What a queued chain says of itself; nothing while geometry stays behind the pixels before it. */
static uint32_t
b2l_chain_marks(uint64_t requirements)
{
	return __atomic_load_n(&gB2LChainBeside, __ATOMIC_ACQUIRE) != 0 ? (uint32_t)requirements & B2L_MALI_REQ_MARKS : 0;
}

static uint64_t
b2l_chain_now(void)
{
	uint64_t ns = 0;
	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns;
}

/* Under the lock, with a chain running. */
static void
b2l_chain_arm(const struct b2l_mali_io *io)
{
	__atomic_store_n(&gB2LGpuIrqArmed, B2L_GPU_ARMED_CHAINS, __ATOMIC_RELEASE);
	/* (a fault that waits for one of two chains to end keeps its line up: not asked for again) */
	b2l_mali_w(io, B2L_MALI_MMU_IRQ_MASK, gB2LChains.fault_at != 0 ? 0 : B2L_MALI_MMU_AS0_FAULT);
	b2l_mali_w(io, B2L_MALI_JOB_IRQ_MASK, b2l_mali_chain_bits(&gB2LChains));
}

/* The masks first: a line that is up with nobody armed is taken down by nobody. */
static void
b2l_chain_disarm(const struct b2l_mali_io *io)
{
	b2l_mali_w(io, B2L_MALI_JOB_IRQ_MASK, 0);
	b2l_mali_w(io, B2L_MALI_MMU_IRQ_MASK, 0);
	(void)b2l_mali_r(io, B2L_MALI_JOB_IRQ_MASK);
	__atomic_store_n(&gB2LGpuIrqArmed, 0, __ATOMIC_RELEASE);
}

/*
 * Round 148: the thread's look, under the lock with the GPU on, and with it
 * what the interrupt needs afterwards. The end of the last chain leaves its
 * bit up in the raw status until another chain starts, so the masks go in the
 * same step.
 *
 * They did not until boot 156: the thread saw the end first and left them for
 * its next step. The handler then took the armed word, found nothing running
 * and touched nothing (the GPU might be off), and the level came again at
 * once, a thousand times. The thread that would have taken it down sat on the
 * same processor. The line was turned off at the GIC, for good: from the
 * 86 000th chain of 352 000 on every end was found by looking, some 100 us
 * late, in pictures of 30 to 76 chains.
 *
 * A chain started here gets its interrupt here too: it may be on the other
 * slot, and the thread has the last one's figures to see to before it sleeps.
 */
static int
b2l_chain_look(const struct b2l_mali_io *io)
{
	const uint64_t run = gB2LChains.run, ended = gB2LChains.ended;
	const int state = b2l_mali_chain_look(&gB2LChains, io, b2l_chain_now());

	if (state == B2L_MALI_CHAIN_IDLE && gB2LChains.ended != ended) {
		b2l_chain_disarm(io);
	} else if (state == B2L_MALI_CHAIN_RUNNING && gB2LChains.run != run && gB2LGpuIrq.live && gB2LGpuPollSleep) {
		b2l_chain_arm(io);
	}
	return state;
}

/*
 * The interrupt has rested and is tried again: also at the GIC, which turns a
 * line off that came unasked. Until boot 156 only this side tried again, and a
 * line turned off once stayed so until the next boot.
 */
static void
b2l_irq_again(const struct b2l_mali_io *io)
{
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
	b2l_chain_disarm(io);
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
	const bool jobs = b2l_spi_again(B2L_GPU_IRQ_JOB), faults = b2l_spi_again(B2L_GPU_IRQ_MMU);
	b2l_diag_record("B2L GPU IRQ: the interrupt is tried again (time %u)%s%s\n", gB2LGpuIrq.recovers,
	    jobs ? "; the jobs' line was turned off and is on again" : "", faults ? "; the faults' line too" : "");
}

/*
 * Interrupt context, with the armed word taken. Chains that end one after the
 * other are followed up here with nobody awake; the line comes down either
 * because the masks go or because the next start clears what raised it.
 */
static void
b2l_chain_interrupt(const struct b2l_mali_io *io)
{
	IOSimpleLockLock(gB2LChainLock);
	if (b2l_mali_chain_live(&gB2LChains) != 0) {    /* else the thread has been here, and the GPU may be off */
		b2l_mali_w(io, B2L_MALI_JOB_IRQ_MASK, 0);
		b2l_mali_w(io, B2L_MALI_MMU_IRQ_MASK, 0);
		if (b2l_mali_chain_look(&gB2LChains, io, b2l_chain_now()) == B2L_MALI_CHAIN_RUNNING) {
			b2l_chain_arm(io);
		}
		(void)b2l_mali_r(io, B2L_MALI_JOB_IRQ_MASK);    /* the line is down before the interrupt is ended */
	}
	IOSimpleLockUnlock(gB2LChainLock);
}

/* What the end of a sleep says, for ioJobWait and for the chains (b2l_mali_irq.h). `at`: when the interrupt came. */
static void
b2l_irq_waited(int how, uint64_t at)
{
	uint64_t lag = 0;

	if (how == B2L_MALI_WAIT_IRQ) {
		absolutetime_to_nanoseconds(mach_absolute_time() - at, &lag);
		gB2LIrqWoken++;
		gB2LIrqLagNS += lag;
		if (lag > gB2LIrqLagMaxNS) {
			gB2LIrqLagMaxNS = lag;
		}
	} else if (how == B2L_MALI_WAIT_NAP) {
		gB2LIrqRanOut++;                /* a long job: looked at, and asleep again */
	} else {
		gB2LIrqMissed++;
		if (how == B2L_MALI_WAIT_LOST) {
			b2l_diag_record("B2L GPU IRQ: %u jobs in a row ended and no interrupt came (%llu taken so far): %s\n",
			    B2L_MALI_IRQ_MISS_LIMIT, __atomic_load_n(&gB2LGpuIrqCount, __ATOMIC_ACQUIRE),
			    gB2LGpuIrq.given_up ? "sleeping and looking from now on" : "sleeping and looking for a while");
		}
	}
}

/* Until something happens to chain n, B2L_GPU_IRQ_SLEEP_US at most. */
static void
b2l_chain_sleep(const struct b2l_mali_io *io, uint64_t n)
{
	uint64_t deadline = 0;

	if (!gB2LGpuIrq.live && b2l_mali_irq_should_recover(&gB2LGpuIrq, b2l_chain_now())) {
		b2l_irq_again(io);
	}
	if (!gB2LGpuIrq.live || !gB2LGpuPollSleep) {
		io->delay_us(io->ctx, 10);
		return;
	}
	const uint64_t before = __atomic_load_n(&gB2LGpuIrqCount, __ATOMIC_ACQUIRE);
	clock_interval_to_deadline(B2L_GPU_IRQ_SLEEP_US, NSEC_PER_USEC, &deadline);
	assert_wait_deadline((event_t)&gB2LGpuIrqEvent, THREAD_UNINT, deadline);
	/* The wait is there: an end from here on wakes it. One that came before it is seen now, and there is no sleep. */
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
	const bool over = b2l_chain_look(io) == B2L_MALI_CHAIN_TROUBLE || gB2LChains.ended >= n;
	if (b2l_mali_chain_live(&gB2LChains) != 0 && !over) {
		b2l_chain_arm(io);
	}
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
	if (over) {
		thread_wakeup((event_t)&gB2LGpuIrqEvent);
	}
	const wait_result_t woke = thread_block(THREAD_CONTINUE_NULL);
	if (over) {
		return;
	}
	/* A chain the GPU has ended with no interrupt taken for it is a lost one. */
	s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
	const bool pending = gB2LChains.ended >= n || (b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT) & b2l_mali_chain_bits(&gB2LChains)) ||
	    (b2l_mali_r(io, B2L_MALI_MMU_IRQ_RAWSTAT) & B2L_MALI_MMU_AS0_FAULT);
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
	const uint64_t after = __atomic_load_n(&gB2LGpuIrqCount, __ATOMIC_ACQUIRE);
	b2l_irq_waited(b2l_mali_irq_on_wait(&gB2LGpuIrq, woke == THREAD_AWAKENED, after != before, pending, b2l_chain_now()),
	    __atomic_load_n(&gB2LGpuIrqAt, __ATOMIC_RELAXED));
}

/*
 * One chain of the queue, from its start (here, or already behind the one
 * before it) to its end: its status as b2l_mali_run_job_from gives it, and the
 * GPU's own times for it. `more` hands over the chains that wait behind it. `ahead`: whose chains may wait in the registers. `reset`: a
 * chain behind this one went wrong while one before that was taken back: the caller resets the GPU before the next.
 */
static uint32_t
b2l_chain_run(const struct b2l_mali_io *io, unsigned slot, uint64_t va, int reduce, uint32_t flush_id, uint32_t marks, int pid,
    int ahead, uint32_t timeout_us, void (*more)(void *), void *ctx, struct b2l_mali_chain_job *record, bool *reset)
{
	*reset = false;
	IOInterruptState s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
	gB2LChains.fault_ns = B2L_CHAIN_FAULT_NS;
	gB2LChains.ahead = __atomic_load_n(&gB2LChainNext, __ATOMIC_ACQUIRE) != 0 ? ahead : 0;
	gB2LChains.keep = __atomic_load_n(&gB2LChainKeep, __ATOMIC_ACQUIRE) != 0;
	const uint64_t n = b2l_mali_chain_take(&gB2LChains, io, slot, va, reduce, flush_id, marks, pid, b2l_chain_now());
	*record = *b2l_mali_chain_at(&gB2LChains, n);
	const bool known = gB2LChains.ended >= n && record->status != B2L_MALI_STATUS_DONE;
	if (known) {
		b2l_mali_chain_withdraw(&gB2LChains);
	}
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);

	if (known) {
		return record->status;  /* it went wrong with the one before it: nothing is started until the caller has seen to it */
	}
	more(ctx);
	const uint64_t from = io->now_us(io->ctx);
	for (;;) {
		s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
		const int state = b2l_chain_look(io);
		if (gB2LChains.ended >= n) {
			if (b2l_mali_chain_live(&gB2LChains) == 0) {
				b2l_chain_disarm(io);           /* nothing follows: the lock goes, and the GPU's power may */
			}
			break;
		}
		const bool late = io->now_us(io->ctx) - from > timeout_us;
		if (state == B2L_MALI_CHAIN_TROUBLE || late) {
			gB2LChainBack += gB2LChains.staged - gB2LChains.run;
			b2l_mali_chain_withdraw(&gB2LChains);
			b2l_chain_disarm(io);
			gB2LChains.seen_to = 1;                 /* nobody else touches the chains or the slots until it is over */
			IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
			*reset = b2l_mali_chain_stop(&gB2LChains, io, B2L_CHAIN_SECOND_US, b2l_chain_now) != 0;
			s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
			b2l_mali_chain_over(&gB2LChains);
			break;
		}
		IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
		b2l_chain_sleep(io, n);
	}
	*record = *b2l_mali_chain_at(&gB2LChains, n);
	IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
	gB2LNextRuns += record->next;
	gB2LKeepRuns += gB2LChains.keep && record->followed;
	if (record->beside) {
		gB2LBesideRuns++;
		gB2LBesideNS += record->ended - record->began - record->spent;
	}
	return record->status;
}

/* Somebody waits for runtimeLock: the thread lets go of it after the chain that runs, as it always did. */
static void
b2l_chain_ask(void)
{
	__atomic_add_fetch(&gB2LChainWanted, 1, __ATOMIC_SEQ_CST);
	if (gB2LChainLock != NULL) {
		IOInterruptState s = IOSimpleLockLockDisableInterrupt(gB2LChainLock);
		gB2LChainBack += gB2LChains.staged - gB2LChains.run;
		b2l_mali_chain_withdraw(&gB2LChains);
		IOSimpleLockUnlockEnableInterrupt(gB2LChainLock, s);
	}
}

static void
b2l_chain_got(void)
{
	__atomic_sub_fetch(&gB2LChainWanted, 1, __ATOMIC_SEQ_CST);
}

/* runtimeLock's holder: the time a chain that waited saw the GPU do nothing. */
static void
b2l_chain_still(uint64_t queued_ns, uint64_t began_ns, uint64_t ended_ns)
{
	const uint64_t from = queued_ns > gB2LChainEndNS ? queued_ns : gB2LChainEndNS;

	if (began_ns > from) {
		gB2LStillNS += began_ns - from;
		if (began_ns - from > gB2LStillMaxNS) {
			gB2LStillMaxNS = began_ns - from;
		}
	}
	gB2LChainEndNS = ended_ns;
}

#endif /* B2L_MALI_RUNNER_H */
