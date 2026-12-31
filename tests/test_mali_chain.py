#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the interrupt that ends a job chain starts the next one (b2l_mali_chain.h, b2l_mali_runner.h).

The queue's thread, the handler and chainStage as they are in the kernel, on a made-up GPU: chains of random lengths, some
that fail, fault or never end, interrupts that get lost, others that want the GPU's lock. Held to: in order, each once, each
with its own status; none after a bad one until the thread has reset the GPU; no register touched without the lock (the GPU's
power may be off); whoever asks for the lock waits for what is on the GPU only; and the time the GPU stands still with chains
waiting, which is what all of this is for.
Round 170: two on the GPU only when the second is the geometry that may, right behind pixels that let it, in another part of the
heap; a chain counts as ended when all before it have; and the time the two share is counted once.
Round 177: the display's chains in the slots' second registers. The made-up GPU does with them what ARM's and Linux's drivers say of the real
one: the second begins by itself behind one that ended clean, waits behind one that failed, and can be taken back until it begins; one bit
stands for one end or for two. Each chain is drawn once, also those taken back; the address caches are emptied by the first start after
the lock was taken; and what the driver looks at once a start (proveNext) finds such a GPU right and seven others wrong."""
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
beside = body("static void\nbesideTrial(void)", "/*\n * Round 177: the display's chains in the slots' second registers")
order = [beside.index(x) for x in ('"b2l_gpu_beside"', "!b2l_try_begin(B2L_BESIDE_MARK_PATH)", "&gB2LChainBeside, 1", "b2l_try_end(B2L_BESIDE_MARK_PATH)")]
assert order == sorted(order) and mali.count("&gB2LChainBeside, 1") == 1 and trial.index("the trial is over") < trial.index("besideTrial();")
# a chain that goes wrong with another beside it is the last to have one
assert "status != B2L_MALI_STATUS_DONE && (record.beside || b2l_mali_chain_ahead(&gB2LChains)) &&\n\t\t    __atomic_exchange_n(&gB2LChainBeside, 0," in submit
# round 177: behind marks of their own, after the above; off with the first chain that goes wrong with others there, or on a fault of its memory
ahead = body("static void\naheadTrial(", "/*\n * Round 144: chains are not handed over while iOS starts")
order = [ahead.index(x) for x in ("PE_parse_boot_argn(arg,", "if (!wanted || !can) {", "if (!b2l_try_begin(mark)) {", "__atomic_store_n(on, 1,", "b2l_try_end(mark);")]
assert order == sorted(order) and trial.index("besideTrial();") < trial.index('aheadTrial("NEXT", "b2l_gpu_next", B2L_NEXT_MARK_PATH, gB2LNextProven &&') < \
    trial.index('aheadTrial("TABLES", "b2l_gpu_tables", B2L_TABLES_MARK_PATH, true,')
assert "status != B2L_MALI_STATUS_DONE && (record.next || b2l_mali_chain_ahead(&gB2LChains)) &&\n\t\t    __atomic_exchange_n(&gB2LChainNext, 0," in submit
assert "(status & B2L_MALI_STATUS_MMU_FAULT) && __atomic_exchange_n(&gB2LChainKeep, 0," in submit
assert submit.index("} else if (reset) {") < submit.index("recover();", submit.index("} else if (reset) {")) < submit.index("lastTilerChain =")
# the tables change only where the lock is held: every way to them goes over lockRuntime(), which waits for the chains
for name in ("mapMemory(", "unmapRange(", "b2l_mali_pt_unmap(&pt"):
    assert name not in runner[:runner.index("\n}\n")] and name not in stage and name not in handler
prove = body("void\nB2LMali::proveNext()", "void\nB2LMali::runPass()")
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
	struct bytes { void *at; void *getBytesNoCopy() { return at; } } *control, *target;
	struct { uint64_t tables_pa; } pt;
	void proveNext();
};
STAGE
HANDLER
enum { FALSE };
#define B2L_GPU_PT_TABLES       0
#define B2L_GPU_WIDTH           64
#define B2L_GPU_HEIGHT          64
#define B2L_GPU_STRIDE          256
#define B2L_GPU_RT_BYTES        (64 * 256)
#define B2L_GPU_RT_VA           0x20000000ull
#define B2L_GPU_JOB_VA          0x10000000ull
typedef uint64_t addr64_t;
static void flush_dcache64(addr64_t, unsigned, int) {}

/* ---- the GPU: a slot for pixels and one for geometry, each with a chain and one that waits; how each chain ends is the script's */
enum { GOOD, FAILS, FAULTS, HANGS, LOST };      /* LOST: ends well and its interrupt never comes */
#define VA(n)   (0x100000ull + 64ull * (n))
#define MOST    4000
static struct { int how; unsigned us; int slot; uint32_t marks; int pid; } script[MOST];
static uint32_t reg[0x4000 / 4], base_words[0x4000 / 4];
static int held, broken, running[2] = { -1, -1 }, waiting[2] = { -1, -1 }, lose_irq, stopped[2];
static int started, latency_us = 2, wake_us = 50, pairs, twos, spoilt[MOST], begun[MOST], gone[MOST], stood[MOST], put_back, emptied, kept_runs;
static uint64_t ends_at[2], line_since, still_ns, last_end;
static B2LMali gpu;
/* what proveNext() is to find: 1 the second does not begin, 2 it cannot be taken back, 3 the state says nothing, 4 it says too much, 5 one never ends,
 * 6 a chain taken back is drawn all the same, 7 the first is drawn last */
static int resets, proving, oddity; static uint8_t job_page[4096]; static uint32_t target_pixels[64 * 64];
static int busy(void) { return running[0] >= 0 || running[1] >= 0; }
static void job_event(int slot);
static unsigned events;
static uint32_t js_of(int slot) { return B2L_MALI_JS0 + slot * B2L_MALI_JS_STRIDE; }
/* what the second registers hold becomes the slot's chain: at once when there is none, or when that one has ended clean */
static void promote(int slot, uint64_t from)
{
	const int n = waiting[slot];
	if (n < 0 || running[slot] >= 0 || (reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] & B2L_MALI_JOB_FAILED(slot))) { return; }
	if (proving && oddity == 1 && n == 1) { return; }
	running[slot] = n; waiting[slot] = -1; stopped[slot] = 0;
	reg[(js_of(slot) + B2L_MALI_JS_HEAD_NEXT_LO) / 4] = reg[(js_of(slot) + B2L_MALI_JS_HEAD_NEXT_HI) / 4] = reg[(js_of(slot) + B2L_MALI_JS_COMMAND_NEXT) / 4] = 0;
	ends_at[slot] = (from ? from : now) + (proving ? 400000ull : script[n].us * 1000ull + (unsigned)n * 37 % 400);
	if (proving) { return; }
	assert(!begun[n]);              /* each once */
	begun[n] = 1; started++;
	unsigned before = 0;
	for (int m = n > 8 ? n - 8 : 0; m < n; m++) {   /* all before it are over, but for what it may be beside */
		if (gone[m]) { continue; }
		const auto &pixels = script[m], &mine = script[n];
		before++;
		assert(gB2LChainBeside && slot == B2L_MALI_SLOT_TILER && pixels.slot == B2L_MALI_SLOT_FRAGMENT);
		assert((mine.marks & B2L_MALI_REQ_BESIDE) && !(pixels.marks & B2L_MALI_REQ_ALONE));
		assert(pixels.pid != mine.pid || ((pixels.marks ^ mine.marks) & B2L_MALI_REQ_HEAPS));
		assert(before == 1 || (gB2LChainNext && mine.pid == 1));        /* two passes ahead: the display's only */
	}
	pairs += before != 0; twos += before > 1;
}
static uint32_t rd(void *, uint32_t o)
{
	assert(held);
	const uint32_t v = reg[o / 4];
	now += 150;                     /* the GPU goes on while its registers are read: a chain may end between a look and what is done of it */
	for (int i = 0; i < 2; i++) { while (running[i] >= 0 && ends_at[i] <= now) { job_event(i); } }
	return v;
}
static void wr(void *, uint32_t o, uint32_t v)
{
	assert(held);
	if (o == B2L_MALI_JOB_IRQ_CLEAR) {
		(void)rd(NULL, B2L_MALI_ID);    /* (the time the write takes to get there) */
		reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] &= ~v;
		for (int i = 0; i < 2; i++) {   /* the state of the slots whose bits go, before anything held back begins */
			const uint32_t its = B2L_MALI_JOB_DONE(i) | B2L_MALI_JOB_FAILED(i);
			if (!(v & its)) { continue; }
			reg[B2L_MALI_JOB_IRQ_JS_STATE / 4] = (reg[B2L_MALI_JOB_IRQ_JS_STATE / 4] & ~its) | (running[i] >= 0 ? 1u << i : 0) | (waiting[i] >= 0 ? 0x10000u << i : 0);
			if (proving && oddity == 3) { reg[B2L_MALI_JOB_IRQ_JS_STATE / 4] = 0; }
			if (proving && oddity == 4) { reg[B2L_MALI_JOB_IRQ_JS_STATE / 4] = 1; }
			promote(i, 0);
		}
		return;
	}
	if (o == B2L_MALI_MMU_IRQ_CLEAR) { assert(!busy()); reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_GPU_IRQ_CLEAR) { reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] &= ~v; return; }
	reg[o / 4] = v;
	for (int slot = 0; slot < 2; slot++) {
		const uint32_t js = js_of(slot);
		if (o == js + B2L_MALI_JS_COMMAND_NEXT && v == B2L_MALI_JS_START && proving) {
			assert(waiting[slot] < 0 && slot == 0);
			waiting[slot] = (int)(reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] - B2L_GPU_JOB_VA) / B2L_MALI_JOB_BYTES;
			promote(slot, 0);
		} else if (o == js + B2L_MALI_JS_COMMAND_NEXT && v == B2L_MALI_JS_START) {
			const int n = (int)((reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] - VA(0)) / 64);
			assert(waiting[slot] < 0 && n >= 0 && n < MOST && script[n].slot == slot);
			assert(reg[(js + B2L_MALI_JS_FLUSH_ID_NEXT) / 4] == (uint32_t)n + 7);
			const uint32_t config = reg[(js + B2L_MALI_JS_CONFIG_NEXT) / 4];
			assert((config | B2L_MALI_JS_START_MMU) == (B2L_MALI_JS_CONFIG | B2L_MALI_JS_CONFIG_REDUCE));
			if (config & B2L_MALI_JS_START_MMU) { emptied = 1; } else { assert(gB2LChainKeep && emptied); kept_runs++; }
			if (b2l_mali_chain_live(&gB2LChains) == 1) {    /* (this one) nothing else is there: what the last one raised is cleared, nothing is broken */
				assert(!broken && !busy() && reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] == 0 && reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] == 0);
				if (last_end != 0) { still_ns += now - last_end; }
			} else if (b2l_mali_chain_at(&gB2LChains, (uint64_t)n + 1)->next) {
				assert(gB2LChainNext && script[n].pid == 1);    /* nobody else's chain waits where it cannot be passed by */
			} else {
				assert(!(reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] & (B2L_MALI_JOB_DONE(slot) | B2L_MALI_JOB_FAILED(slot))));
			}
			waiting[slot] = n;
			promote(slot, 0);
		}
		if (o == js + B2L_MALI_JS_COMMAND_NEXT && v == B2L_MALI_JS_NOP && waiting[slot] >= 0) {
			if (proving && oddity == 6) { reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] = 1; continue; }
			waiting[slot] = -1;     /* (its address stays) */
			if (proving && oddity == 2) { reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] = 0; }
			put_back++;
		}
		if (o == js + B2L_MALI_JS_COMMAND && v == B2L_MALI_JS_HARD_STOP && running[slot] >= 0) {
			stopped[slot] = 1;
			ends_at[slot] = now + 5000;
		}
	}
}
static void job_event(int slot)
{
	const int n = running[slot], how = proving ? (oddity == 5 && n == 1 && !stopped[slot] ? HANGS : GOOD) : script[n].how;
	const uint64_t at = ends_at[slot];
	events++;
	if (stopped[slot] || how == FAILS) {
		reg[(js_of(slot) + B2L_MALI_JS_STATUS) / 4] = 0x40 + slot;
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
		if (proving && !(oddity == 7 && n == 1)) { for (auto &p : target_pixels) { p = *(uint32_t *)(job_page + n * B2L_MALI_JOB_BYTES + B2L_MALI_RT_OFFSET + 48); } }
	}
	last_end = now;
	gone[n] = 1;
	stood[n] = reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] & 1;       /* with another's fault there: it may be said of this one too, had it ended a moment later */
	running[slot] = -1;
	promote(slot, at);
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
			started_when_asked = (int)gB2LChains.run;        /* also what still waits in the registers */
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
static uint64_t nowNS() { return now; }
static unsigned recovered;
static void IODelay(unsigned us) { advance(us * 1000ull); }
static int recover_gpu(void) { recovered++; memset(reg, 0, sizeof(reg)); running[0] = running[1] = waiting[0] = waiting[1] = -1; return 1; }
#define b2l_mali_recover(io, tables)    recover_gpu()
PROVE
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
	started = put_back = twos = kept_runs = 0; memset(begun, 0, sizeof(begun)); memset(gone, 0, sizeof(gone)); waiting[0] = waiting[1] = -1; still_ns = last_end = 0; *followed = 0; running[0] = running[1] = -1; gpu.queueHead = gpu.queueTail = 0;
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
			emptied = 0;            /* whoever had it may have changed the tables */
			gB2LChainGroup = 0;
		}
		gB2LChainGroup++;
		assert(held && job.jc == VA(i) && !b2l_first_holds(&gpu.first, gpu.presentDue, &job));
		struct b2l_mali_chain_job record;
		bool reset = false;
		const uint32_t status = b2l_chain_run(&gpu.io, script[i].slot, job.jc, 1, job.flush, b2l_chain_marks(job.requirements), job.pid,
		    gpu.first.pid, 120000, chain ? B2LMali::chainStage : [](void *) {}, &gpu, &record, &reset);
		assert(record.va == VA(i) && record.ended >= record.began && record.from >= record.began && record.pid == job.pid);
		/* it is over, and so are all before it; one that was stopped with the other's fault says so and not that it is done */
		for (int k = i > 8 ? i - 8 : 0; k <= i; k++) { assert(gone[k]); }
		assert(spoilt[i] ? status != 1 : script[i].how == GOOD || script[i].how == LOST ? status == 1 || (stood[i] && (status & 0x100)) : status != 1);
		assert(spoilt[i] || stood[i] || status == expected(i) || record.beside || started > i + 1);
		spent += record.spent;
		if (status == 1) {
			assert(record.next || record.ended - record.began >= script[i].us * 1000ull);     /* (two ends may be seen at once) */
			/* seen at once, when no interrupt was lost here or right beside it */
			bool all_good = true;
			for (int k = i > 7 ? i - 7 : 0; k < n && k <= i + 7; k++) { all_good = all_good && script[k].how == GOOD; }
			if (all_good && chain && gB2LGpuIrq.live && !line_off) { assert(record.ended - record.began < script[i].us * 1000ull + 110000); }
		}
		resets += status == 1 && reset;
		if (status != 1 || reset) {     /* the thread's reset; nothing began in between */
			assert(!busy() && waiting[0] < 0 && waiting[1] < 0 && gB2LChains.run <= (uint64_t)i + 8 && gB2LChains.staged == gB2LChains.run);
			if (gB2LChains.run == (uint64_t)i + 1) { assert(!b2l_mali_chain_ahead(&gB2LChains)); }
			broken = 0;
			reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] = reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] = 0;
		}
		*followed += record.followed;
		b2l_chain_still(job.queuedNS, record.from, record.from + record.spent);
		advance(20000);                 /* the line of figures, whoever waits is told */
		kept = b2l_mali_chain_ahead(&gB2LChains) != 0;
		if (!kept) {
			assert(!busy() && gB2LGpuIrqArmed == 0 && reg[B2L_MALI_JOB_IRQ_MASK / 4] == 0);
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
	static B2LMali::bytes pages[2] = { { job_page }, { target_pixels } };
	gpu.control = &pages[0]; gpu.target = &pages[1];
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

	/* round 177: the display's chains in the second registers. The Control Center's small passes, 35 us of geometry and 23 of pixels, and one in five of 400:
	 * behind such a one the geometry of two passes goes on, and no chain waits for an interrupt. */
	const auto small = [](int pid) {
		for (int i = 0; i < 60; i++) {
			script[i] = { GOOD, i % 2 == 0 ? 35u : i / 2 % 5 == 4 ? 400u : 23u, i % 2 ? 0 : 1, B2L_MALI_REQ_HEAP(1 + (i / 2) % 4) | (i % 2 ? 0u : B2L_MALI_REQ_BESIDE), pid };
		}
		fresh();
	};
	small(1);
	const uint64_t one = run(60, 0, 1, &followed);
	assert(twos == 0 && gB2LNextRuns == 0 && kept_runs == 0);
	gB2LChainNext = 1;
	small(1);
	const uint64_t two_ahead = run(60, 0, 1, &followed);
	printf("thirty small passes: %llu us with one pass of geometry ahead, %llu with two (%d times)\n", (unsigned long long)one / 1000,
	    (unsigned long long)two_ahead / 1000, twos);
	assert(twos >= 5 && gB2LNextRuns >= 5 && one - two_ahead > 5 * 25000 && put_back == 0 && followed == 59);
	/* another program's: as before */
	small(2);
	run(60, 0, 1, &followed);
	assert(twos == 0 && pairs > 20);
	/* in the registers behind a chain of its own slot: the pixels of three passes without geometry end one behind the other with nothing between */
	for (int i = 0; i < 60; i++) { script[i] = { GOOD, 58, 0, B2L_MALI_REQ_HEAP(7), 1 }; }
	fresh();
	{ const uint64_t took = run(60, 0, 1, &followed); assert(took < 60ull * 58000 + 250000 && pairs == 0); }
	/* the address caches: emptied by the first start after the lock was taken, and by the thread's own hand */
	gB2LChainKeep = 1; gB2LKeepRuns = 0;
	small(1);
	run(60, 0, 1, &followed);
	assert(kept_runs == 59 && gB2LKeepRuns == 59);
	small(1);
	run(60, 2000, 1, &followed);
	assert(kept_runs == 0);

	/* geometry that faults beside long pixels that are well, with the next pass's in the registers. A fault may stand for 50 ms; if the pixels end
	 * just as they are given up, the GPU is reset before what was taken back begins, for the fault is behind it in the order. */
	for (unsigned us = 50000; us < 54500; us++) {
		for (int i = 0; i < 6; i++) { script[i] = { i == 4 ? FAULTS : GOOD, i == 1 ? us : 20u, i % 2 ? 0 : 1, B2L_MALI_REQ_HEAP(1 + i / 2) | (i % 2 ? 0u : B2L_MALI_REQ_BESIDE), 1 }; }
		fresh();
		run(6, 0, 1, &followed);
	}
	assert(resets > 0);

	/* what the driver looks at once a start: a GPU as it should be, one that is slow to be looked at, and seven others */
	memset(&gB2LChains, 0, sizeof(gB2LChains));
	proving = held = 1;
	fresh(); oddity = 0; gpu.proveNext(); assert(gB2LNextProven && strstr(said, "begins by itself"));
	for (oddity = 1; oddity <= 7; oddity++) {
		fresh(); running[0] = running[1] = waiting[0] = waiting[1] = -1; recovered = 0;
		gpu.proveNext();
		assert(!gB2LNextProven && strstr(said, "is not used") && recovered + (oddity == 6 || oddity == 7) >= 1);
	}
	proving = oddity = held = 0; running[0] = running[1] = waiting[0] = waiting[1] = -1;

	/* everything at once, many times over */
	unsigned long asks = 0, bad = 0, two = 0, victims = 0, three = 0, back = 0;
	for (unsigned seed = 1; seed <= 1400; seed++) {
		srand(seed);
		gB2LChainBeside = seed % 3 != 0;
		gB2LChainNext = seed % 7 > 1;
		gB2LChainKeep = seed % 5 != 0;
		const int n = 50 + rand() % 300, trouble = seed % 3 ? 40 : 1000000;
		for (int i = 0; i < n; i++) {
			const int r = rand() % trouble;
			script[i] = { r == 0 ? FAILS : r == 1 ? FAULTS : r == 2 ? HANGS : r == 3 || r == 4 ? LOST : GOOD,
			    rand() % 300 == 0 ? 80000u : rand() % 20 == 0 ? (unsigned)rand() % 6 : 5u + (unsigned)rand() % (rand() % 8 ? 200u : 3000u), seed % 4 ? !(i % 2) : rand() % 2,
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
		three += (unsigned)twos;
		back += (unsigned)put_back;
		for (int i = 0; i < n; i++) { victims += (unsigned)spoilt[i]; }
		assert(gB2LChainWanted == 0 && followed > 0 && (gB2LChainBeside || pairs == 0));
	}
	printf("1400 rounds: %lu asked for the lock, %lu chains ended badly, %lu ran beside another, %lu went with the other's fault\n", asks,
	    bad, two, victims);
	printf("%lu had two passes before them; %lu were taken back from the registers\n", three, back);
	assert(asks > 900 && bad > 2300 && two > 15000 && three > 4000 && back > 100 && victims > 0 && victims * 100 < bad);
	assert(gB2LGpuIrq.live);
	return 0;
}
'''
CHAIN, RUNNER = "b2l_mali_chain.h", "b2l_mali_runner.h"
BROKEN = (
    (CHAIN, "	} else if (left == 0) {\n", "	} else if (left != 9) {\n"),
    (CHAIN, "	} else if (left == 0) {\n", "	} else if (left == 9) {\n"),
    (CHAIN, "	if (b2l_mali_r(io, B2L_MALI_JOB_IRQ_RAWSTAT) & failed) {\n", "	if (raw & failed) {\n"),
    (CHAIN, "	b2l_mali_w(io, B2L_MALI_JOB_IRQ_CLEAR, done);\n", ""),
    (CHAIN, "		if (!j->begun || j->bad || c->fault_at != 0) {\n", "		if (0) {\n"),
    (CHAIN, "c->staged == c->run || c->ill > c->taken", "c->staged == c->run"),
    (CHAIN, "c->ahead != 0 && next->pid == c->ahead", "c->ahead != 0"),
    (CHAIN, "(ahead ? same < 2 : same == 0 && c->run == c->ended + 1)", "(ahead ? same < 3 : same == 0 && c->run == c->ended + 1)"),
    (CHAIN, "		} else if (!b2l_mali_chain_pair(j, next)) {\n", "		} else if (n == c->run && !b2l_mali_chain_pair(j, next)) {\n"),
    (CHAIN, "	if (behind) {\n", "	if (behind > 1) {\n"),
    (CHAIN, "c->keep && j->followed ?", "c->keep ?"),
    (CHAIN, "	} else if (!b2l_mali_chain_at(c, n)->begun) {\n", "	} else if (0) {\n"),
    (CHAIN, "			j->begun = j->waits = 0;\n", "			b2l_mali_chain_end(j, clock());\n"),
    (CHAIN, "	return bits & ~not_these;\n", "	return bits;\n"),
    (RUNNER, "b2l_chain_now) != 0;", "b2l_chain_now) > 9;"),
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
        c.write_text(SRC.replace("STAGE", stage).replace("HANDLER", handler + "static bool gB2LNextProven;\n").replace("PROVE", prove), encoding="utf-8")
        subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Werror",
                        "-fsanitize=address,undefined", "-I", str(own), "-I", str(ARM), str(c), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)], capture_output=change is not None)
    assert run("whole").returncode == 0
    for n, b in enumerate(BROKEN):
        assert run("broken%d" % n, b).returncode != 0, b
print("the chains: %d variants broken on purpose are noticed" % len(BROKEN))
