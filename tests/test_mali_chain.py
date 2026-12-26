#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the interrupt that ends a job chain starts the next one (b2l_mali_chain.h, b2l_mali_runner.h).

The queue's thread, the handler and chainStage as they are in the kernel, on a made-up GPU: chains of random lengths, some
that fail, fault or never end, interrupts that get lost, others that want the GPU's lock. Held to: one chain at a time and in
order, each once, each with its own status; none after a bad one until the thread has reset the GPU; no register touched
without the lock (the GPU's power may be off); whoever asks for the lock waits for the running chain only; and the time the GPU
stands still with chains waiting, which is what all of this is for."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
mali = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def body(start, end):
    a = mali.index(start)
    return mali[a:mali.index(end, a)]


stage = body("void\nB2LMali::chainStage(void *owner)", "/*\n * Round 144: chains are not handed over while iOS starts")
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

/* ---- the GPU: one chain at a time; how each ends is the script's */
enum { GOOD, FAILS, FAULTS, HANGS, LOST };      /* LOST: ends well and its interrupt never comes */
#define VA(n)   (0x100000ull + 64ull * (n))
#define MOST    4000
static struct { int how; unsigned us; int slot; } script[MOST];
static uint32_t reg[0x4000 / 4], base_words[0x4000 / 4];
static int held, broken, running = -1, lose_irq, stopped;
static int started, latency_us = 2, wake_us = 50;
static uint64_t ends_at, line_since, still_ns, last_end;
static B2LMali gpu;
static uint32_t rd(void *, uint32_t o) { assert(held); return reg[o / 4]; }
static void wr(void *, uint32_t o, uint32_t v)
{
	assert(held);
	if (o == B2L_MALI_JOB_IRQ_CLEAR) { reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_MMU_IRQ_CLEAR) { reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] &= ~v; return; }
	reg[o / 4] = v;
	for (unsigned slot = 0; slot < 2; slot++) {
		const uint32_t js = B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE;
		if (o == js + B2L_MALI_JS_COMMAND_NEXT && v == B2L_MALI_JS_START) {
			/* in order, each once, alone, with nothing broken, and what the one before raised is cleared */
			assert(running < 0 && !broken && reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] == VA(started));
			assert(script[started].slot == (int)slot && reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] == 0);
			assert(reg[(js + B2L_MALI_JS_FLUSH_ID_NEXT) / 4] == (uint32_t)started + 7);
			running = started++;
			stopped = 0;
			ends_at = now + script[running].us * 1000ull;
			if (last_end != 0) { still_ns += now - last_end; }
		}
		if (o == js + B2L_MALI_JS_COMMAND && v == B2L_MALI_JS_HARD_STOP && running >= 0) {
			assert(running == (int)gB2LChains.run - 1);
			stopped = 1;
			ends_at = now + 5000;
		}
	}
}
static void job_event(void)
{
	const int slot = script[running].slot, how = script[running].how;
	if (stopped || how == FAILS) {
		reg[(B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE + B2L_MALI_JS_STATUS) / 4] = 0x40 + slot;
		reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] |= B2L_MALI_JOB_FAILED(slot);
		broken = 1;
	} else if (how == FAULTS || how == HANGS) {
		if (how == FAULTS) {
			reg[(B2L_MALI_AS0 + B2L_MALI_AS_FAULTSTATUS) / 4] = 0xc1;
			reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] |= 1;
		}
		ends_at = ~0ull;                /* it stays on the GPU until it is stopped */
		return;
	} else {
		reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] |= B2L_MALI_JOB_DONE(slot);
		lose_irq = how == LOST;
	}
	last_end = now;
	running = -1;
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
		if (running >= 0 && ends_at < next) { next = ends_at; }
		if (line() && !off_depth && line_since + latency_us * 1000ull < next) { next = line_since + latency_us * 1000ull; }
		if (asks_at != 0 && !off_depth && asks_at < next) { next = asks_at; }
		if (next > now) { now = next; }
		if (running >= 0 && ends_at <= now) { job_event(); line_since = now; continue; }
		if (line() && !off_depth && line_since + latency_us * 1000ull <= now) {
			base_words[B2L_MALI_JOB_IRQ_MASK / 4] = 1;
			B2LMali::gpuInterrupt(&gpu, 320);
			if (base_words[B2L_MALI_JOB_IRQ_MASK / 4] == 0) {
				reg[B2L_MALI_JOB_IRQ_MASK / 4] = reg[B2L_MALI_MMU_IRQ_MASK / 4] = 0;
			}
			/* Boot 156: a level nobody takes down comes again at once, and if the queue's thread sits on the processor
			 * that takes it, that thread never runs again; after a thousand the line was turned off for good. */
			assert(!line());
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
	started = 0; still_ns = last_end = 0; *followed = 0; running = -1; gpu.queueHead = gpu.queueTail = 0;
	gpu.first = { 1, 0, 0 };                /* all of them the display's */
	memset(&gB2LChains, 0, sizeof(gB2LChains));
	gB2LStillNS = gB2LStillMaxNS = 0; gB2LChainEndNS = now;
	for (int i = 0; i < n; i++) {
		for (;;) {
			while (put < n && put - i < B2L_JOB_QUEUE - 1 && now >= due) {
				gpu.jobs->ring[gpu.queueTail++ % B2L_JOB_QUEUE] = { VA(put), script[put].slot == B2L_MALI_SLOT_FRAGMENT ? 1ull : 0ull,
				    (uint64_t)put, 1, (uint32_t)put + 7, now };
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
			assert(!held && running < 0);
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
		const uint32_t status = b2l_chain_run(&gpu.io, script[i].slot, job.jc, 1, job.flush, 50000, chain ? B2LMali::chainStage :
		    [](void *) {}, &gpu, &record);
		assert(status == expected(i) && record.va == VA(i) && record.ended >= record.began);
		if (status == 1) {
			assert(record.ended - record.began >= script[i].us * 1000ull);
			if (script[i].how == GOOD && chain && gB2LGpuIrq.live && !line_off) { assert(record.ended - record.began < script[i].us * 1000ull + 110000); }
		} else {                        /* the thread's reset; nothing began in between */
			assert(running < 0 && started == i + 1 && !b2l_mali_chain_ahead(&gB2LChains));
			broken = 0;
			reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] = reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] = 0;
		}
		*followed += record.followed;
		b2l_chain_still(job.queuedNS, record.began, record.ended);
		advance(20000);                 /* the line of figures, whoever waits is told */
		kept = b2l_mali_chain_ahead(&gB2LChains) != 0;
		if (!kept) {
			assert(running < 0 && gB2LGpuIrqArmed == 0 && reg[B2L_MALI_JOB_IRQ_MASK / 4] == 0);
			held = 0;
		}
	}
	assert(started == n && !kept && !held);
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
	for (int i = 0; i < 60; i++) { script[i] = { GOOD, 58, i % 2 ? 0 : 1 }; }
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
	for (int i = 0; i < 60; i++) { script[i] = { GOOD, 58, i % 2 ? 0 : 1 }; }
	fresh();
	line_off = 1;
	run(60, 0, 1, &followed);
	assert(!gB2LGpuIrq.live && line_off);
	now += B2L_MALI_IRQ_RECOVER_BASE_NS;
	run(60, 0, 1, &followed);
	assert(gB2LGpuIrq.live && !line_off && strstr(said, "the jobs' line was turned off and is on again") && followed >= 58);

	/* everything at once, many times over */
	unsigned long asks = 0, bad = 0;
	for (unsigned seed = 1; seed <= 300; seed++) {
		srand(seed);
		const int n = 50 + rand() % 300, trouble = seed % 3 ? 40 : 1000000;
		for (int i = 0; i < n; i++) {
			const int r = rand() % trouble;
			script[i] = { r == 0 ? FAILS : r == 1 ? FAULTS : r == 2 ? HANGS : r == 3 || r == 4 ? LOST : GOOD,
			    5u + (unsigned)rand() % (rand() % 8 ? 200u : 3000u), rand() % 2 };
			bad += r < 3;
		}
		latency_us = 1 + rand() % 5; wake_us = rand() % 120;
		fresh();
		asks_at = now + 1 + (uint64_t)rand() % 20000000;
		run(n, seed % 5 == 0 ? (unsigned)rand() % 150 : 0, 1, &followed);
		asks += asks_at == 0;
		asks_at = 0;
		if (asked) { b2l_chain_got(); asked = 0; }
		assert(gB2LChainWanted == 0 && followed > 0);
	}
	assert(asks > 200 && bad > 500);
	assert(gB2LGpuIrq.live);
	printf("300 rounds: %lu asked for the lock, %lu chains ended badly: ok\n", asks, bad);
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.cpp", Path(d) / "t"
    c.write_text(SRC.replace("STAGE", stage).replace("HANDLER", handler), encoding="utf-8")
    subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(ARM), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
