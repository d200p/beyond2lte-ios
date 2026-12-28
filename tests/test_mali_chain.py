#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the interrupt that ends a job chain starts the next one (b2l_mali_chain.h, b2l_mali_runner.h).

The queue's thread, the handler and chainStage as they are in the kernel, on a made-up GPU: chains of random lengths, some
that fail, fault or never end, interrupts that get lost, others that want the GPU's lock. Held to: in order, each once, each
with its own status; none after a bad one until the thread has reset the GPU; no register touched without the lock (the GPU's
power may be off); whoever asks for the lock waits for what is on the GPU only; and the time the GPU stands still with chains
waiting, which is what all of this is for.
Round 170: two on the GPU only when the second is the geometry that may, right behind pixels that let it, in another part of the
heap; a chain counts as ended when all before it have; and the time the two share is counted once."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
mali = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def body(start, end):
    a = mali.index(start)
    return mali[a:mali.index(end, a)]


stage = body("void\nB2LMali::chainStage(void *owner)", "/*\n * Round 170: geometry beside pixels (b2l_mali_chain.h), when")
handler = body("int\nB2LMali::gpuInterrupt(void *ctx", "void\nB2LMali::ioJobWait")
runner = body("B2LMali::queueMain(void *owner", "IOReturn\nB2LMali::jobQueue")
submit = body("B2LMali::jobSubmit(uint64_t jc", "/* The drawing client's buffers")
trial = body("B2LMali::chainTrial(void *owner", "/* Boot 97: the queue's runner")
# the lock stays with the thread while the GPU is at the next chain, and what is done with the GPU still is left out then
assert runner.index("if (!kept) {\n\t\t\tself->lockRuntime();") < runner.index("self->jobSubmit(") < \
    runner.index("kept = b2l_mali_chain_ahead(&gB2LChains) != 0;") < runner.index("IOLockUnlock(self->runtimeLock);")
assert "if (!begun) {\n\t\tcheckTemperature();" in submit and "if (!begun) {\n\t\tboSurfacesClean(true);" in submit
# not while iOS starts, not with b2l_gpu_chain=0, and behind the mark of a try
order = [trial.index(x) for x in ('"b2l_gpu_chain"', "boJobs < B2L_EARLY_CHAINS", "wanted && b2l_early()", "!early && self->boJobs < B2L_CHAIN_AFTER_JOBS",
                                  "!early && !b2l_try_begin(", "&gB2LChainOn, 1", "if (!early) {", "b2l_try_end(")]
assert order == sorted(order) and mali.count("&gB2LChainOn, 1") == 1
beside = body("static void\nbesideTrial(void)", "/*\n * Round 171: geometry that leaves the caches to its own pixels")
order = [beside.index(x) for x in ('"b2l_gpu_beside"', "!b2l_try_begin(B2L_BESIDE_MARK_PATH)", "&gB2LChainBeside, 1", "b2l_try_end(B2L_BESIDE_MARK_PATH)")]
assert order == sorted(order) and mali.count("&gB2LChainBeside, 1") == 1 and trial.index("the trial is over") < trial.index("besideTrial();")
# a chain that goes wrong with another beside it is the last to have one
assert "status != B2L_MALI_STATUS_DONE && (record.beside || b2l_mali_chain_ahead(&gB2LChains)) &&\n\t\t    __atomic_exchange_n(&gB2LChainBeside, 0," in submit
# round 171: only where the self-test's picture was right without the flush and the job shorter; off with the first chain that goes wrong
leave = body("static void\nleaveTrial(void)", "/*\n * Round 144: chains are not handed over while iOS starts")
order = [leave.index(x) for x in ('"b2l_gpu_leave"', "gB2LFlushSpare < B2L_LEAVE_LEAST", "&gB2LChainBeside, __ATOMIC_ACQUIRE) == 0", "!b2l_try_begin(B2L_LEAVE_MARK_PATH)",
                                  "&gB2LChainLeave, 1", "b2l_try_end(B2L_LEAVE_MARK_PATH)")]
assert order == sorted(order) and mali.count("&gB2LChainLeave, 1") == 1 and trial.index("besideTrial();") < trial.index("leaveTrial();")
assert "gB2LFlushSpare = (wrong & ~0x30u) == 0 && " in mali and mali.count("gB2LFlushSpare =") == 1
assert "(record.marks & B2L_MALI_REQ_HEAPS) != 0 &&\n\t\t    __atomic_exchange_n(&gB2LChainLeave, 0," in submit
SRC = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_mali_core.h"
#include "b2l_mali_irq.h"
#include "b2l_mali_uapi.h"
#include "b2l_ahead.h"
#include "b2l_first.h"

/* ---- the kernel, as far as these files see it; the clock is in ns */
typedef int IOInterruptState, wait_result_t;
typedef const void *event_t;
struct IOSimpleLock { int held; };
struct IOLock { int held; };
enum { THREAD_AWAKENED, THREAD_TIMED_OUT, THREAD_UNINT };
#define THREAD_CONTINUE_NULL    NULL
#define NSEC_PER_USEC           1000ull
#ifndef __unused                /* macOS has it */
#define __unused                __attribute__((unused))
#endif
#define __builtin_arm_dsb(x)    ((void)0)
#define b2l_diag_record(...)    ((void)snprintf(said, sizeof(said), __VA_ARGS__))
static char said[400];
static uint64_t now;
static int off_depth, woken, asleep_until_set;
static uint64_t asleep_until;
static void advance(uint64_t by);
static uint64_t mach_absolute_time(void) { return now; }
static void absolutetime_to_nanoseconds(uint64_t a, uint64_t *ns) { *ns = a; }
static void clock_interval_to_deadline(uint32_t n, uint64_t unit, uint64_t *d) { *d = now + n * unit; }
static void IOSimpleLockLock(IOSimpleLock *l) { assert(!l->held); l->held = 1; }
static void IOSimpleLockUnlock(IOSimpleLock *l) { assert(l->held); l->held = 0; }
static IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { off_depth++; IOSimpleLockLock(l); return 1; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, IOInterruptState s) { (void)s; IOSimpleLockUnlock(l); off_depth--; advance(100); }
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = 1; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = 0; }
static void assert_wait_deadline(event_t, int, uint64_t d) { asleep_until = d; asleep_until_set = 1; woken = 0; }
static void thread_wakeup(event_t) { if (asleep_until_set) { woken = 1; } }
static wait_result_t thread_block(void *);

/* ---- what the runner uses of B2LMali.cpp */
#define B2L_GPU_IRQ_SLEEP_US    2000
#define B2L_GPU_IRQ_JOB         320u
#define B2L_GPU_IRQ_MMU         319u
static int line_off;                            /* the jobs' line, turned off at the GIC */
static bool b2l_spi_again(unsigned intid) { const bool was = intid == B2L_GPU_IRQ_JOB && line_off; if (was) { line_off = 0; } return was; }
static int gB2LGpuPollSleep = 1, gB2LGpuIrqEvent;
static struct b2l_mali_irq gB2LGpuIrq;
static uint32_t gB2LGpuIrqArmed, gB2LFlushReduce = 1;
static uint64_t gB2LGpuIrqCount, gB2LGpuIrqAt;
static uint64_t gB2LIrqWoken, gB2LIrqLagNS, gB2LIrqLagMaxNS, gB2LIrqRanOut, gB2LIrqMissed;
#include "b2l_mali_runner.h"
#define B2L_JOB_QUEUE           256
#define B2L_CHAIN_GROUP         128u
static unsigned gB2LChainGroup;
static uint64_t gB2LChainOrder;                 /* tests/test_first.py */
class B2LMali {
public:
	volatile uint32_t *base;
	struct b2l_mali_io io;
	IOLock *queueLock;
	typedef struct b2l_queued_chain queuedJob;
	struct jobQueueMemory { queuedJob ring[B2L_JOB_QUEUE]; } *jobs;
	struct b2l_first first;
	uint64_t queueHead, queueTail, presentDue;      /* the last: round 148, tests/test_ahead.py */
	unsigned cleaned;
	void boSurfacesClean(bool before) { assert(before); cleaned++; advance(2000); }
	static void chainStage(void *owner);
	static int gpuInterrupt(void *ctx, unsigned intid);
};
STAGE
HANDLER

/* ---- the GPU: a slot for pixels and one for geometry; how each chain ends is the script's */
enum { GOOD, FAILS, FAULTS, HANGS, LOST };      /* LOST: ends well and its interrupt never comes */
#define VA(n)   (0x100000ull + 64ull * (n))
#define MOST    4000
static struct { int how; unsigned us; int slot; uint32_t marks; int pid; } script[MOST];
static uint32_t reg[0x4000 / 4], base_words[0x4000 / 4];
static int held, broken, running[2] = { -1, -1 }, lose_irq, stopped[2];
static int started, latency_us = 2, wake_us = 50, pairs, spoilt[MOST];
static uint64_t ends_at[2], line_since, still_ns, last_end;
static B2LMali gpu;
static int busy(void) { return running[0] >= 0 || running[1] >= 0; }
/* round 171: does the chain on this slot leave its work in the GPU's caches; the chains whose work is only there; those whose work a reset took */
static int leaves[2], left_runs, cleans, dirty[MOST], lost[MOST];
static int unsaved(void) { int n = 0; for (int i = 0; i < started; i++) { n += dirty[i]; } return n; }
static void job_event(int slot);
static unsigned events;
static uint32_t rd(void *, uint32_t o)
{
	assert(held);
	const uint32_t v = reg[o / 4];
	now += 150;                     /* the GPU goes on while its registers are read: a chain may end between a look and what is done of it */
	for (int i = 0; i < 2; i++) { if (running[i] >= 0 && ends_at[i] <= now) { job_event(i); } }
	return v;
}
static void wr(void *, uint32_t o, uint32_t v)
{
	assert(held);
	if (o == B2L_MALI_JOB_IRQ_CLEAR) { reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_MMU_IRQ_CLEAR) { assert(!busy()); reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_GPU_IRQ_CLEAR) { reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_GPU_COMMAND) {
		assert(v == B2L_MALI_CMD_CLEAN_INV_CACHES && !busy());
		reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] |= B2L_MALI_IRQ_CLEAN_CACHES_DONE; memset(dirty, 0, sizeof(dirty)); cleans++;
		return;
	}
	reg[o / 4] = v;
	for (int slot = 0; slot < 2; slot++) {
		const uint32_t js = B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE;
		if (o == js + B2L_MALI_JS_COMMAND_NEXT && v == B2L_MALI_JS_START) {
			/* in order, each once, with nothing broken, and what the one before raised is cleared */
			assert(running[slot] < 0 && reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] == VA(started));
			assert(script[started].slot == slot && !(reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] & (B2L_MALI_JOB_DONE(slot) | B2L_MALI_JOB_FAILED(slot))));
			assert(reg[(js + B2L_MALI_JS_FLUSH_ID_NEXT) / 4] == (uint32_t)started + 7);
			if (gB2LChains.run == gB2LChains.ended + 1) {   /* nothing else is there */
				assert(!broken && running[!slot] < 0 && reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] == 0 && reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] == 0);
				if (last_end != 0) { still_ns += now - last_end; }
			} else {                /* beside the pixels right before it, and only where it may */
				const auto &pixels = script[started - 1], &mine = script[started];
				assert(gB2LChainBeside && slot == B2L_MALI_SLOT_TILER && pixels.slot == B2L_MALI_SLOT_FRAGMENT);
				assert(running[!slot] == started - 1 || running[!slot] < 0);    /* (they may have ended this moment) */
				assert((mine.marks & B2L_MALI_REQ_BESIDE) && !(pixels.marks & B2L_MALI_REQ_ALONE));
				assert(pixels.pid != mine.pid || ((pixels.marks ^ mine.marks) & B2L_MALI_REQ_HEAPS));
				pairs++;
			}
			/* round 171: the flush at the start is the same for all; none at the end only for geometry whose pixels wait right behind it */
			const uint32_t config = reg[(js + B2L_MALI_JS_CONFIG_NEXT) / 4], end = config & B2L_MALI_JS_END_FLUSH;
			assert((config & ~B2L_MALI_JS_END_FLUSH) == ((B2L_MALI_JS_CONFIG & ~B2L_MALI_JS_END_FLUSH) | B2L_MALI_JS_CONFIG_REDUCE));
			assert(end == B2L_MALI_JS_END_FLUSH || end == 0);
			leaves[slot] = end == 0;
			assert(slot != B2L_MALI_SLOT_FRAGMENT || started == 0 || !lost[started - 1]);   /* its geometry is there to be read */
			if (end == 0) {
				const auto &mine = script[started], &pixels = script[started + 1];
				assert(gB2LChainLeave && gB2LChainBeside && slot == B2L_MALI_SLOT_TILER && gB2LChains.staged > gB2LChains.run && pixels.slot == B2L_MALI_SLOT_FRAGMENT);
				assert(pixels.pid == mine.pid && (mine.marks & B2L_MALI_REQ_BESIDE) && (mine.marks & B2L_MALI_REQ_HEAPS) && !((mine.marks ^ pixels.marks) & B2L_MALI_REQ_HEAPS));
				left_runs++;
			}
			running[slot] = started++;
			stopped[slot] = 0;
			ends_at[slot] = now + script[running[slot]].us * 1000ull;
		}
		if (o == js + B2L_MALI_JS_COMMAND && v == B2L_MALI_JS_HARD_STOP && running[slot] >= 0) {
			stopped[slot] = 1;
			ends_at[slot] = now + 5000;
		}
	}
}
static void job_event(int slot)
{
	const int n = running[slot], how = script[n].how;
	events++;
	if (stopped[slot] || how == FAILS) {
		reg[(B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE + B2L_MALI_JS_STATUS) / 4] = 0x40 + slot;
		reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] |= B2L_MALI_JOB_FAILED(slot);
		spoilt[n] = how == GOOD || how == LOST;         /* stopped for the other one's fault */
		broken = 1;
	} else if (how == FAULTS || how == HANGS) {
		if (how == FAULTS) {
			reg[(B2L_MALI_AS0 + B2L_MALI_AS_FAULTSTATUS) / 4] = 0xc1;
			reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] |= 1;
		}
		ends_at[slot] = ~0ull;          /* it stays on the GPU until it is stopped */
		return;
	} else {
		reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] |= B2L_MALI_JOB_DONE(slot);
		lose_irq = how == LOST;
		if (leaves[slot]) { dirty[n] = 1; } else { memset(dirty, 0, sizeof(dirty)); }   /* a flush at any chain's end is everybody's */
	}
	last_end = now;
	running[slot] = -1;
}
static int line(void)
{
	return ((reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] & reg[B2L_MALI_JOB_IRQ_MASK / 4]) ||
	    (reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] & reg[B2L_MALI_MMU_IRQ_MASK / 4])) && !lose_irq && !line_off;
}
static uint64_t asks_at;                        /* somebody else will want runtimeLock */
static int asked, started_when_asked;
/* time passes: the GPU, the interrupt when interrupts are on, and the other thread */
static void advance(uint64_t by)
{
	const uint64_t to = now + by;
	static int inside;
	if (inside) { now = to; return; }
	inside = 1;
	for (;;) {
		uint64_t next = to;
		for (int i = 0; i < 2; i++) { if (running[i] >= 0 && ends_at[i] < next) { next = ends_at[i]; } }
		if (line() && !off_depth && line_since + latency_us * 1000ull < next) { next = line_since + latency_us * 1000ull; }
		if (asks_at != 0 && !off_depth && asks_at < next) { next = asks_at; }
		if (next > now) { now = next; }
		const int over = running[0] >= 0 && ends_at[0] <= now ? 0 : running[1] >= 0 && ends_at[1] <= now ? 1 : -1;
		if (over >= 0) { const int up = line(); job_event(over); line_since = up ? line_since : now; continue; }
		if (line() && !off_depth && line_since + latency_us * 1000ull <= now) {
			base_words[B2L_MALI_JOB_IRQ_MASK / 4] = 1;
			const unsigned before = events;
			B2LMali::gpuInterrupt(&gpu, 320);
			if (base_words[B2L_MALI_JOB_IRQ_MASK / 4] == 0) {
				reg[B2L_MALI_JOB_IRQ_MASK / 4] = reg[B2L_MALI_MMU_IRQ_MASK / 4] = 0;
			}
			/* Boot 156: a level nobody takes down comes again at once, and if the queue's thread sits on the processor
			 * that takes it, that thread never runs again; after a thousand the line was turned off for good. */
			assert(!line() || events != before);
			line_since = now;
			continue;
		}
		if (asks_at != 0 && !off_depth && asks_at <= now) {
			asks_at = 0;
			b2l_chain_ask();
			asked = 1;
			started_when_asked = started;
			continue;
		}
		if (now >= to) { break; }
	}
	inside = 0;
}
static wait_result_t thread_block(void *)
{
	assert(asleep_until_set && !gB2LChainLock->held);
	while (!woken && now < asleep_until) {
		advance(1000);
	}
	const int r = woken ? THREAD_AWAKENED : THREAD_TIMED_OUT;
	asleep_until_set = woken = 0;
	advance(wake_us * 1000ull);
	return r;
}
static void delay(void *, uint32_t us) { advance((us > 25 ? us : 25) * 1000ull); }
static uint64_t us_now(void *) { return now / 1000; }
/* the old wait for one job: what b2l_mali_finish_job sleeps with */
static void job_wait(void *, uint32_t) { advance(500000); }

static uint32_t expected(int n)
{
	return script[n].how == FAILS ? 0x40u + script[n].slot : script[n].how == FAULTS ? 0x1c1u : script[n].how == HANGS ? 0u : 1u;
}
/* the queue's thread over n chains queued `gap_us` apart (0: all there at once). Returns the time it took. */
static uint64_t run(int n, unsigned gap_us, int chain, unsigned *followed)
{
	const uint64_t begin = now;
	uint64_t due = now;
	bool kept = false;
	int put = 0;
	uint64_t spent = 0;
	left_runs = cleans = 0; memset(dirty, 0, sizeof(dirty)); memset(lost, 0, sizeof(lost));
	started = 0; still_ns = last_end = 0; *followed = 0; running[0] = running[1] = -1; gpu.queueHead = gpu.queueTail = 0;
	pairs = 0; memset(spoilt, 0, sizeof(spoilt));
	gpu.first = { 1, 0, 0 };                /* all of them the display's */
	memset(&gB2LChains, 0, sizeof(gB2LChains));
	gB2LStillNS = gB2LStillMaxNS = 0; gB2LChainEndNS = now;
	for (int i = 0; i < n; i++) {
		for (;;) {
			while (put < n && put - i < B2L_JOB_QUEUE - 1 && now >= due) {
				gpu.jobs->ring[gpu.queueTail++ % B2L_JOB_QUEUE] = { VA(put), script[put].marks |
				    (script[put].slot == B2L_MALI_SLOT_FRAGMENT ? 1ull : 0ull), (uint64_t)put, script[put].pid, (uint32_t)put + 7, now };
				put++;
				due += gap_us * 1000ull;
			}
			if (gpu.queueHead != gpu.queueTail) { break; }
			assert(!kept);          /* nothing waits: the GPU is not at a chain nobody knows of */
			advance(1000);
		}
		const B2LMali::queuedJob job = gpu.jobs->ring[gpu.queueHead++ % B2L_JOB_QUEUE];
		b2l_first_took(&gpu.first, &job);
		if (!kept) {
			assert(!held && !busy());
			if (gpu.presentDue != 0 && job.seq > gpu.presentDue) { gpu.presentDue = 0; }  /* the picture is there */
			if (asked) {            /* the other thread's turn: the GPU is its own, and nothing began since it asked */
				assert(started == started_when_asked && gB2LChains.run == gB2LChains.ended);
				advance(30000);
				b2l_chain_got();
				asked = 0;
			}
			held = 1;
			gB2LChainGroup = 0;
		}
		gB2LChainGroup++;
		assert(held && job.jc == VA(i) && !b2l_first_holds(&gpu.first, gpu.presentDue, &job));
		struct b2l_mali_chain_job record;
		const uint32_t status = b2l_chain_run(&gpu.io, script[i].slot, job.jc, 1, job.flush, b2l_chain_marks(job.requirements), job.pid,
		    120000, chain ? B2LMali::chainStage : [](void *) {}, &gpu, &record);
		assert(record.va == VA(i) && record.ended >= record.began && record.from >= record.began && record.pid == job.pid);
		/* it is over, and so are all before it; one that was stopped with the other's fault says so and not that it is done */
		assert(started > i && !(running[0] >= 0 && running[0] <= i) && !(running[1] >= 0 && running[1] <= i));
		assert(spoilt[i] ? status != 1 : script[i].how == GOOD || script[i].how == LOST ? status == 1 : status != 1);
		assert(spoilt[i] || status == expected(i) || record.beside || started > i + 1);
		spent += record.spent;
		if (status == 1) {
			assert(record.ended - record.began >= script[i].us * 1000ull);
			/* seen at once, when no interrupt was lost here or right beside it */
			if (script[i].how == GOOD && (i == 0 || script[i - 1].how == GOOD) && (i + 1 == n || script[i + 1].how == GOOD) && chain &&
			    gB2LGpuIrq.live && !line_off) { assert(record.ended - record.began < script[i].us * 1000ull + 110000); }
		} else {                        /* the thread's reset; nothing began in between */
			assert(!busy() && started <= i + 2 && gB2LChains.run == (uint64_t)started && gB2LChains.staged == gB2LChains.run);
			if (started == i + 1) { assert(!b2l_mali_chain_ahead(&gB2LChains)); }
			broken = 0;
			for (int k = 0; k < started; k++) { lost[k] |= dirty[k]; dirty[k] = 0; }        /* the reset forgets what is only in the caches */
			reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] = reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] = 0;
		}
		*followed += record.followed;
		b2l_chain_still(job.queuedNS, record.from, record.from + record.spent);
		advance(20000);                 /* the line of figures, whoever waits is told */
		kept = b2l_mali_chain_ahead(&gB2LChains) != 0;
		if (!kept) {
			assert(!busy() && gB2LGpuIrqArmed == 0 && reg[B2L_MALI_JOB_IRQ_MASK / 4] == 0);
			assert(unsaved() == 0); /* the lock goes, and with it perhaps the memory of what has ended */
			held = 0;
		}
	}
	assert(started == n && !kept && !held && spent <= now - begin);         /* no time is counted twice */
	return now - begin;
}
static void fresh(void)
{
	memset(reg, 0, sizeof(reg));
	b2l_mali_irq_init(&gB2LGpuIrq, 1);
	lose_irq = broken = 0;
}
int main(void)
{
	static B2LMali::jobQueueMemory memory;
	static IOLock queue_lock;
	static IOSimpleLock chain_lock;
	unsigned followed = 0;
	gpu.base = base_words; gpu.jobs = &memory; gpu.queueLock = &queue_lock; gB2LChainLock = &chain_lock;
	gpu.io = { NULL, rd, wr, delay, us_now, job_wait };
	now = 1000000000ull;

	/* boot 150's app switch: sixty chains of 58 us each, all queued. Without the change each costs the thread's wake-up too. */
	for (int i = 0; i < 60; i++) { script[i] = { GOOD, 58, i % 2 ? 0 : 1, 0, 1 }; }
	fresh();
	const uint64_t before = run(60, 0, 0, &followed);
	const uint64_t before_still = still_ns;
	assert(followed == 0 && before_still >= 59ull * 70000);
	fresh();
	const uint64_t after = run(60, 0, 1, &followed);
	assert(followed == 59 && still_ns < 59ull * 4000 && gpu.cleaned > 0 && gpu.cleaned < 60);
	assert(after * 2 < before && gB2LStillNS <= 60 * 3000 && gB2LStillMaxNS <= 3000);       /* the log's figures say so too */
	assert(gB2LIrqWoken > 0 && gB2LIrqLagMaxNS <= gB2LIrqLagNS);
	printf("sixty chains of 58 us: %llu us, the GPU still for %llu; before %llu us, still for %llu\n",
	    (unsigned long long)after / 1000, (unsigned long long)still_ns / 1000, (unsigned long long)before / 1000,
	    (unsigned long long)before_still / 1000);

	/* round 148: the picture that ends with chain 30 goes onto the panel first: no interrupt starts the one after it */
	fresh();
	gpu.presentDue = 30;
	run(60, 0, 1, &followed);
	assert(followed == 58 && gpu.presentDue == 0);

	/* one at a time (each is queued after the one before it ended): as ever, none is started by another's end */
	fresh();
	run(20, 1000, 1, &followed);
	assert(followed == 0);

	/* the interrupt never comes: every chain runs all the same, looked at after a sleep, and later without one */
	for (int i = 0; i < 60; i++) { script[i].how = LOST; }
	fresh();
	run(60, 0, 1, &followed);
	assert(!gB2LGpuIrq.live && gB2LIrqMissed >= 16 && gB2LIrqRanOut < 60);

	/* boot 156: the line turned off at the GIC. The ends are looked for, and after the pause it is on again and in use */
	for (int i = 0; i < 60; i++) { script[i] = { GOOD, 58, i % 2 ? 0 : 1, 0, 1 }; }
	fresh();
	line_off = 1;
	run(60, 0, 1, &followed);
	assert(!gB2LGpuIrq.live && line_off);
	now += B2L_MALI_IRQ_RECOVER_BASE_NS;
	run(60, 0, 1, &followed);
	assert(gB2LGpuIrq.live && !line_off && strstr(said, "the jobs' line was turned off and is on again") && followed >= 58);

	/* round 170: thirty passes of 50 us of geometry and 60 of pixels, as a picture of the Control Center has them. In turns 3.3 ms;
	 * beside each other the geometry of all but the first costs nothing. The marks alone change nothing: it has to be on. */
	const auto passes = [](uint32_t geometry, uint32_t pixels, unsigned parts) {
		for (int i = 0; i < 60; i++) {
			const uint32_t heap = B2L_MALI_REQ_HEAP(1 + (i / 2) % parts);
			script[i] = { GOOD, i % 2 ? 60u : 50u, i % 2 ? 0 : 1, heap | (i % 2 ? pixels : geometry), 1 };
		}
		fresh();
	};
	passes(B2L_MALI_REQ_BESIDE, 0, 4);
	const uint64_t turns = run(60, 0, 1, &followed);
	assert(pairs == 0 && gB2LBesideRuns == 0);
	gB2LChainBeside = 1;
	passes(B2L_MALI_REQ_BESIDE, 0, 4);
	const uint64_t both = run(60, 0, 1, &followed);
	printf("thirty passes: %llu us in turns, %llu with the geometry beside (%d, %llu us shared)\n", (unsigned long long)turns / 1000,
	    (unsigned long long)both / 1000, pairs, (unsigned long long)gB2LBesideNS / 1000);
	assert(pairs == 29 && gB2LBesideRuns == 29 && gB2LBesideNS >= 29ull * 50000 && gB2LBesideNS < 29ull * 54000 && followed == 59);
	assert(turns - both > 29ull * 45000);
	/* nor where it may not: geometry that reads what is drawn, pixels that write buffers, one part of the heap for all */
	passes(0, 0, 4);
	run(60, 0, 1, &followed);
	assert(pairs == 0);
	passes(B2L_MALI_REQ_BESIDE, B2L_MALI_REQ_ALONE, 4);
	run(60, 0, 1, &followed);
	assert(pairs == 0);
	passes(B2L_MALI_REQ_BESIDE, 0, 1);
	run(60, 0, 1, &followed);
	assert(pairs == 0);
	/* geometry that takes longer than the pixels it began beside: the rest of it is its own time */
	passes(B2L_MALI_REQ_BESIDE, 0, 2);
	for (int i = 0; i < 60; i += 2) { script[i].us = 200; }
	run(60, 0, 1, &followed);
	assert(pairs == 29 && gB2LBesideNS > 0);
	/* the picture that ends with chain 30 goes onto the panel first: the next one's geometry does not begin either */
	passes(B2L_MALI_REQ_BESIDE, 0, 4);
	gpu.presentDue = 29;
	run(60, 0, 1, &followed);
	assert(pairs == 28 && gpu.presentDue == 0);

	/* round 171: the same thirty passes, each geometry leaving the caches to its pixels: the flushes are half as many, and nothing is
	 * left when the GPU is let go. The first one is started by the thread's own hand, with nothing handed over behind it yet. */
	passes(B2L_MALI_REQ_BESIDE, 0, 4);
	run(60, 0, 1, &followed);
	assert(left_runs == 0);
	gB2LChainLeave = 1;
	gB2LLeftRuns = gB2LLeftAlone = 0;
	passes(B2L_MALI_REQ_BESIDE, 0, 4);
	run(60, 0, 1, &followed);
	assert(left_runs == 29 && gB2LLeftRuns == 29 && cleans == 0 && gB2LLeftAlone == 0);
	/* somebody asks for the lock while such geometry runs alone: its pixels are taken back, and it is written back before the lock goes */
	passes(B2L_MALI_REQ_BESIDE, 0, 4);
	for (int i = 0; i < 60; i += 2) { script[i].us = 400; }
	asks_at = now + 5 * 400000 + 200000;
	run(60, 0, 1, &followed);
	assert(asks_at == 0 && !asked && cleans == 1 && gB2LLeftAlone == 1 && left_runs == 29);
	/* pixels that write buffers, or geometry that reads what is drawn: that one ends with its flush (the marks say it of a pass) */
	passes(0, 0, 4);
	run(60, 0, 1, &followed);
	assert(left_runs == 0);

	/* everything at once, many times over */
	unsigned long asks = 0, bad = 0, two = 0, victims = 0, lefts = 0, cleaned = 0;
	for (unsigned seed = 1; seed <= 900; seed++) {
		srand(seed);
		gB2LChainBeside = seed % 3 != 0;
		gB2LChainLeave = seed % 7 != 0;
		const int n = 50 + rand() % 300, trouble = seed % 3 ? 40 : 1000000;
		for (int i = 0; i < n; i++) {
			const int r = rand() % trouble;
			script[i] = { r == 0 ? FAILS : r == 1 ? FAULTS : r == 2 ? HANGS : r == 3 || r == 4 ? LOST : GOOD,
			    rand() % 300 == 0 ? 80000u : rand() % 20 == 0 ? 0u : 5u + (unsigned)rand() % (rand() % 8 ? 200u : 3000u), seed % 4 ? !(i % 2) : rand() % 2,
			    B2L_MALI_REQ_HEAP(rand() % 12 ? 1 + (i / 2) % 4 : rand() % 8), 1 + (rand() % 10 == 0) };
			script[i].marks |= script[i].slot ? (rand() % 5 ? B2L_MALI_REQ_BESIDE : 0) : (rand() % 8 ? 0 : B2L_MALI_REQ_ALONE);
			bad += r < 3;
		}
		latency_us = 1 + rand() % 5; wake_us = rand() % 120;
		fresh();
		asks_at = now + 1 + (uint64_t)rand() % 20000000;
		run(n, seed % 5 == 0 ? (unsigned)rand() % 150 : 0, 1, &followed);
		asks += asks_at == 0;
		asks_at = 0;
		if (asked) { b2l_chain_got(); asked = 0; }
		two += (unsigned)pairs;
		lefts += (unsigned)left_runs;
		cleaned += (unsigned)cleans;
		for (int i = 0; i < n; i++) { victims += (unsigned)spoilt[i]; }
		assert(gB2LChainWanted == 0 && followed > 0 && (gB2LChainBeside || pairs == 0));
	}
	printf("900 rounds: %lu asked for the lock, %lu chains ended badly, %lu ran beside another, %lu went with the other's fault\n", asks,
	    bad, two, victims);
	printf("%lu left the caches to their pixels, %lu of them were written back for the pixels did not follow\n", lefts, cleaned);
	assert(lefts > 10000 && cleaned >= 5);
	assert(asks > 600 && bad > 1500 && two > 10000 && victims > 0 && victims * 200 < bad);
	assert(gB2LGpuIrq.live);
	return 0;
}
'''
BROKEN = (
    ("b2l_mali_runner.h", "\n			(void)b2l_mali_clean_caches(io);\n", "\n"),
    ("b2l_mali_runner.h", "				last = true;\n", ""),
    ("b2l_mali_runner.h", "				(void)b2l_mali_clean_caches(io);\n", ""),
    ("b2l_mali_chain.h", "next->slot == B2L_MALI_SLOT_FRAGMENT && j->pid == next->pid &&", "next->slot == B2L_MALI_SLOT_FRAGMENT &&"),
    ("b2l_mali_chain.h", "	       (j->marks & B2L_MALI_REQ_HEAPS) == (next->marks & B2L_MALI_REQ_HEAPS);\n}\n\nstatic inline void\nb2l_mali_chain_start", "	       1;\n}\n\nstatic inline void\nb2l_mali_chain_start"),
    ("b2l_mali_chain.h", "c->leave && c->staged != c->run && b2l", "c->leave && b2l"),
)
with tempfile.TemporaryDirectory() as d:
    def run(name, change=None):
        """The whole test on the files as they are, or with one line of them broken."""
        c, exe, own = Path(d) / (name + ".cpp"), Path(d) / name, Path(d) / (name + "-h")
        own.mkdir()
        if change:
            text = (ARM / change[0]).read_text(encoding="utf-8")
            assert text.count(change[1]) == 1, change
            (own / change[0]).write_text(text.replace(change[1], change[2]), encoding="utf-8")
            if change[0] != "b2l_mali_runner.h":        # the file that includes it looks beside itself first
                (own / "b2l_mali_runner.h").write_text((ARM / "b2l_mali_runner.h").read_text(encoding="utf-8"), encoding="utf-8")
        c.write_text(SRC.replace("STAGE", stage).replace("HANDLER", handler), encoding="utf-8")
        subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Werror",
                        "-fsanitize=address,undefined", "-I", str(own), "-I", str(ARM), str(c), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)], capture_output=change is not None)
    assert run("whole").returncode == 0
    for n, b in enumerate(BROKEN):
        assert run("broken%d" % n, b).returncode != 0, b
print("the chains: %d variants broken on purpose are noticed" % len(BROKEN))
