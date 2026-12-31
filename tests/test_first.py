#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 159: the display's chains go before the other programs' that wait (xnu-overlay/iokit/Kernel/arm/b2l_first.h).

The queue whole, as it is in the kernel (jobQueue, firstPlace, queueMain, queueHeld, chainStage, the interrupt's handler and
jobWait), on a made-up GPU that never leaves a chain half way. A window server draws a picture at every refresh and a thread
puts it onto the panel; an animated wallpaper, widgets and an app queue chains of up to 17 ms and wait for them, all of them at
any moment, also between a look at the queue and the handing over. Held to: every chain once, one at a time, each process's own
in their order; one of the others begins with a picture's chain waiting only when it has waited two refreshes itself, or was on
its way; nothing after a picture before it is on the panel, a chain passed by included; "done up to n" is true of all up to n;
whoever waits is woken by the chain's end and never by the clock; and pictures that were late are not."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
mali = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def function(name, kind):
    at = mali.index("\nB2LMali::" + name + "(")
    return kind + mali[at:mali.index("\n}\n", at) + 3]


def harness():
    """The made-up GPU of tests/test_mali_chain.py: its kernel, its registers' reading and its interrupt's line."""
    s = (ROOT / "tests/test_mali_chain.py").read_text(encoding="utf-8")
    return s[s.index("/* ---- the kernel, as far as"):s.index("#define B2L_JOB_QUEUE")], \
        s[s.index("static int line(void)"):s.index("static uint64_t asks_at;")]


KERNEL, LINE = harness()
KERNEL = KERNEL.replace("static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = 0; }", "static void IOLockUnlock(IOLock *l);")
RECORD = "#define b2l_diag_record(...)    ((void)snprintf(said, sizeof(said), __VA_ARGS__))\nstatic char said[400];\n"
assert RECORD in KERNEL
KERNEL = KERNEL.replace(RECORD, """static char said[400];
__attribute__((format(printf, 1, 2))) static void b2l_diag_record(const char *f, ...)
{
	va_list a;
	va_start(a, f);
	const int n = vsnprintf(said, sizeof(said), f, a);
	va_end(a);
	assert(n < 255);
}
""")
CODE = "static int gB2LGpuFirst = 1;\n" + "".join(function(*f) for f in (("chainStage", "void"), ("gpuInterrupt", "int"),
    ("queueMain", "void"), ("queueHeld", "bool"), ("drawnChain", "uint64_t"), ("presentTakesBack", "void"), ("presentIsDue", "void"),
    ("presentIsOver", "void"),
    ("firstPlace", "uint64_t"), ("jobQueue", "IOReturn"))).replace('__asm__ volatile("dsb sy" ::: "memory");', "/* host */")
EMPTY = "			if (self->queueHead == self->queueTail) {\n"
assert CODE.count(EMPTY) == 1                   # the thread never ends; here it does, when the run is over
CODE = CODE.replace(EMPTY, EMPTY + "				if (over()) { IOLockUnlock(self->queueLock); return; }\n")
WAIT = function("jobWait", "void")
# what is asked of the queue from outside: a client sees its own chains, the drains and a surface's lock everybody's
assert "args->scalarOutput, proc_selfpid());" in mali and "jobWait(last, 1000000, out, 0);" in mali and \
    "jobWait(last, milliseconds * 1000, out, 0);" in mali and '"b2l_gpu_first", &gB2LGpuFirst' in mali
# only a process whose commit does not wait for the GPU could hand on a surface that is not drawn yet, and that one goes first
assert "(b2l_fb_ahead(proc_selfpid()) ? B2L_MALI_AHEAD : 0)" in mali
SRC = r'''
#include <cassert>
#include <cstdarg>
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
#include "b2l_heap_rest.h"
KERNEL
typedef int IOReturn, boolean_t;
#define FALSE 0
static bool may_come = true;
static boolean_t ml_set_interrupts_enabled(boolean_t on) { const bool was = may_come; may_come = on; return was; }
enum { kIOReturnSuccess = 0, kIOReturnBadArgument = -1 };
/* round 176: the programs' heaps at rest are tests/test_heap_rest.py's; here there is no thread call, so the queue asks nothing of them */
typedef int *thread_call_t; static thread_call_t gB2LHeapCall; static bool gB2LHeapArmed; static struct b2l_heap gB2LHeaps[B2L_HEAPS];
enum { kIOReturnNoMemory = -7 };
#ifndef kMillisecondScale
#define kMillisecondScale 1000000ull
#endif
static inline void thread_call_enter_delayed(thread_call_t, uint64_t) { assert(!"a heap's rest without a thread call"); }
#define kMicrosecondScale 1000ull
#define B2L_JOB_QUEUE   256
#define B2L_CHAIN_GROUP 128u
static unsigned gB2LChainGroup;
static uint64_t gB2LChainOrder, gB2LJobQueuedNS;
static uint32_t gB2LJobFlush;
static bool gB2LJobFlushValid;
static uint64_t nowNS() { return now; }
enum { SERVER = 66, OTHERS = 70 };              /* and 71, 72 ... */
static int self_pid;
static int proc_selfpid() { return self_pid; }
static bool b2l_fb_pace_queued(int pid, uint64_t) { return pid == SERVER; }
static bool b2l_fb_ahead(int pid) { return pid == SERVER; }
static void IOLockSleep(IOLock *l, void *event, int);
static void IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int);
static void IOLockWakeup(IOLock *l, const void *event, bool);
static bool over(void);
class B2LMali {
public:
	volatile uint32_t *base;
	struct b2l_mali_io io;
	IOLock *queueLock, *runtimeLock;
	typedef struct b2l_queued_chain queuedJob;
	struct jobQueueMemory { queuedJob ring[B2L_JOB_QUEUE]; uint32_t status[B2L_JOB_QUEUE]; uint64_t over[B2L_JOB_QUEUE]; } *jobs;
	struct b2l_first first;
	uint64_t firstPassed, firstBefore, queueHead, queueTail, queuedSeq, doneSeq, queueMax, queueFullWaits, queueDrains;
	uint64_t drawnSeq, presentDue, presentHeldNS, presentsLate;
	bool coresOn, asyncJobs;
	int jobPid;
	void boSurfacesClean(bool before) { assert(before); advance(2000); }
	void lockRuntime();
	uint64_t firstPlace(const queuedJob *job);
	void presentTakesBack(uint64_t seq);
	bool queueHeld(const queuedJob *job, uint64_t *deadline);
	static void queueMain(void *owner, wait_result_t result);
	static void chainStage(void *owner);
	static int gpuInterrupt(void *ctx, unsigned intid);
	bool heapWake(const void *) { assert(!"a heap woken without a thread call"); return false; }
	IOReturn jobQueue(const void *client, uint64_t jc, uint64_t requirements, uint64_t *seq);
	IOReturn jobSubmit(uint64_t jc, uint64_t requirements, uint64_t *out);
	void jobWait(uint64_t seq, uint64_t timeoutUS, uint64_t *out, int pid);
	uint64_t drawnChain(void);
	void presentIsDue(uint64_t seq);
	void presentIsOver(uint64_t seq);
};
CODE
/* ---- the chains, by number (their seq): whose, how long, when. The GPU gets their address, VA(seq). */
#define VA(n)   (0x100000ull + 64ull * (n))
#define MOST    200000
#define MS      1000000ull
static struct { int pid; unsigned us; uint64_t queued, began, ended, passed_at_begin; } chain[MOST];
static B2LMali gpu;
static uint32_t reg[0x4000 / 4], base_words[0x4000 / 4];
static int held, running = -1, lose_irq, latency_us, wake_us;
static uint64_t ends_at, line_since, asks_at, last_of[80], begun_count, ends;
static int asked;
static uint32_t rd(void *, uint32_t o) { assert(held); return reg[o / 4]; }
static struct { bool on, busy, presenting; uint64_t chain, free_at, done_at, shown_at; unsigned shown, late; uint64_t lates; } panel;
static struct { unsigned chains, us, queued; uint64_t next_at, vsync, last, from; bool swap; } server;
static struct { int pid; unsigned most_us, pause_us, pass; uint64_t next_at, last; bool asleep, woken; unsigned done; uint64_t worst; } other[4];
static unsigned others_n, late_starts;
static bool plain;

static void wr(void *, uint32_t o, uint32_t v)
{
	assert(held);
	if (o == B2L_MALI_JOB_IRQ_CLEAR) { reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_MMU_IRQ_CLEAR) { reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] &= ~v; return; }
	reg[o / 4] = v;
	const uint32_t js = B2L_MALI_JS0 + B2L_MALI_SLOT_TILER * B2L_MALI_JS_STRIDE;
	if (o != js + B2L_MALI_JS_COMMAND_NEXT || v != B2L_MALI_JS_START) { return; }
	const uint64_t n = (reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] - VA(0)) / 64;
	assert(running < 0 && n >= 1 && n <= gpu.queuedSeq && chain[n].began == 0);     /* alone, once */
	assert(n > last_of[chain[n].pid]);                                              /* a process's own in their order */
	last_of[chain[n].pid] = n;
	chain[n].began = now;
	begun_count++;
	running = (int)n;
	ends_at = now + chain[n].us * 1000ull;
	if (chain[n].pid != SERVER) {
		/* a chain of the display's waits: since when? */
		uint64_t first = 0;
		for (uint64_t i = last_of[SERVER] + 1; i <= gpu.queuedSeq && first == 0; i++) {
			if (chain[i].pid == SERVER) { first = i; }
		}
		if (first != 0 && !plain && !(gpu.presentDue != 0 && gpu.presentDue < first) &&
		    now - chain[n].queued < B2L_FIRST_PATIENCE_NS && now > chain[first].queued + 20000 && first - n < B2L_JOB_QUEUE / 2) {
			/* the one that was on its way when the display's came, and no second one */
			assert(chain[first].passed_at_begin++ == 0);
			late_starts++;
		}
		/* the picture whose last chain is over is not on the panel yet: nobody goes in between */
		assert(gpu.presentDue == 0 || chain[gpu.presentDue].ended == 0 || !panel.on);
	}
}
LINE
static void still_true(void)
{
	/* "every chain up to doneSeq is over", and the display's own up to first.done */
	static uint64_t looked;
	if (gpu.doneSeq < looked) { looked = 0; }
	for (; looked < gpu.doneSeq; looked++) { assert(chain[looked + 1].ended != 0); }
	if (gpu.first.done != 0) { assert(chain[gpu.first.done].ended != 0 && chain[gpu.first.done].pid == SERVER); }
}
static uint64_t put(int pid, unsigned us)
{
	uint64_t seq = 0;
	self_pid = pid;
	/* the number is the queue's to give; what the chain is must be there before it can run */
	const uint64_t n = gpu.queuedSeq + 1;
	assert(n < MOST);
	chain[n] = { pid, us, now, 0, 0, 0 };
	assert(gpu.jobQueue(&gpu, VA(n), 0, &seq) == kIOReturnSuccess && seq == n);
	assert(gpu.queueTail - gpu.queueHead <= B2L_JOB_QUEUE);
	still_true();
	return seq;
}
static void panel_step(void)
{
	if (!panel.busy || now < panel.free_at) { return; }
	if (!panel.presenting) {
		if (b2l_first_done(&gpu.first, SERVER, gpu.doneSeq) < panel.chain || held) { return; }
		panel.presenting = true;
		panel.done_at = now + 1600000;
		held = 2;                               /* the GPU's lock is the panel's */
		return;
	}
	if (now < panel.done_at) { return; }
	held = 0;
	panel.presenting = panel.busy = false;
	panel.shown++;
	if (now - panel.shown_at > 25 * MS) { panel.late++; panel.lates += now - panel.shown_at; }
	panel.shown_at = now;
	gpu.presentIsOver(panel.chain);
}
static void server_step(void)
{
	if (server.chains == 0 || now < server.next_at) { return; }
	if (server.queued < server.chains) {
		server.last = put(SERVER, 1 + server.us * (unsigned)(rand() % 200) / 100);
		server.queued++;
		server.next_at = now + 40000;
		if (server.queued == server.chains && rand() % 4 == 0) { server.next_at += (uint64_t)(rand() % 3000) * 1000; }  /* SwapEnd */
		return;
	}
	if (panel.busy) { return; }
	const uint64_t last = gpu.drawnChain();
	assert(last == 0 || (last == server.last && chain[last].ended == 0) || gpu.first.done < last);   /* over is over */
	panel.chain = last;
	panel.free_at = now + 20000;
	panel.busy = true;
	if (last != 0) { gpu.presentIsDue(last); }
	server.queued = 0;
	do { server.vsync += 16666667; } while (server.vsync < now);
	server.next_at = server.vsync;
}
static void other_step(void)
{
	for (unsigned i = 0; i < others_n; i++) {
		if (now < other[i].next_at) { continue; }
		if (other[i].last != 0) {
			/* commit: asleep at its last chain's place until that is over. Only a wake-up makes it look. */
			if (other[i].asleep && !other[i].woken) { continue; }
			other[i].woken = false;
			other[i].asleep = b2l_first_done(&gpu.first, other[i].pid, gpu.doneSeq) < other[i].last;
			if (other[i].asleep) { continue; }
			assert(chain[other[i].last].ended != 0);
			const uint64_t took = now - chain[other[i].last].queued;
			other[i].worst = took > other[i].worst ? took : other[i].worst;
			other[i].last = 0;
			other[i].done++;
			other[i].next_at = now + (uint64_t)(rand() % (2 * other[i].pause_us + 1)) * 1000;
			continue;
		}
		if (gpu.queueTail - gpu.queueHead > 180) { continue; }
		for (unsigned k = 0; k < other[i].pass; k++) { other[i].last = put(other[i].pid, 1 + (unsigned)rand() % other[i].most_us); }
	}
}
static int depth;
static void job_event(void)
{
	chain[running].ended = now;
	reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] |= B2L_MALI_JOB_DONE(B2L_MALI_SLOT_TILER);
	running = -1;
}
/* time passes: the GPU, the interrupt when interrupts are on, and every other thread when nobody has the queue's lock */
static void advance(uint64_t by)
{
	const uint64_t to = now + by;
	if (depth) { now = to; return; }
	depth = 1;
	while (now < to) {
		now = now + 1000 < to ? now + 1000 : to;
		if (running >= 0 && ends_at <= now) { job_event(); line_since = now; }
		if (line() && !off_depth && line_since + latency_us * 1000ull <= now) {
			base_words[B2L_MALI_JOB_IRQ_MASK / 4] = 1;
			B2LMali::gpuInterrupt(&gpu, 320);
			if (base_words[B2L_MALI_JOB_IRQ_MASK / 4] == 0) { reg[B2L_MALI_JOB_IRQ_MASK / 4] = reg[B2L_MALI_MMU_IRQ_MASK / 4] = 0; }
			assert(!line());
			line_since = now;
		}
		if (off_depth || gpu.queueLock->held) { continue; }
		panel_step();
		server_step();
		other_step();
		if (asks_at != 0 && asks_at <= now) { asks_at = 0; b2l_chain_ask(); asked = 1; }
	}
	depth = 0;
}
static wait_result_t thread_block(void *)
{
	assert(asleep_until_set && !gB2LChainLock->held);
	while (!woken && now < asleep_until) { advance(1000); }
	const int r = woken ? THREAD_AWAKENED : THREAD_TIMED_OUT;
	asleep_until_set = woken = 0;
	advance(wake_us * 1000ull);
	return r;
}
static void delay(void *, uint32_t us) { advance((us > 25 ? us : 25) * 1000ull); }
static uint64_t us_now(void *) { return now / 1000; }
static void job_wait(void *, uint32_t) { advance(500000); }
static void IOLockUnlock(IOLock *l)
{
	assert(l->held);
	l->held = 0;
	if (l == gpu.runtimeLock) { held = 0; }
	advance((uint64_t)(rand() % 3) * 1000);         /* and somebody else's turn comes at once */
}
void B2LMali::lockRuntime()
{
	while (held) { advance(1000); }
	if (asked) { advance(30000); b2l_chain_got(); asked = 0; }
	while (held) { advance(1000); }
	runtimeLock->held = held = 1;
}
static bool queue_awake;
static void IOLockWakeup(IOLock *l, const void *event, bool)
{
	assert(l->held);
	if (event == &gpu.queueTail) { queue_awake = true; }
	for (unsigned i = 0; i < others_n; i++) {
		if (other[i].last != 0 && event == &gpu.jobs->status[other[i].last % B2L_JOB_QUEUE]) { other[i].woken = true; }
	}
}
static bool over(void) { return now >= ends && gpu.queueHead == gpu.queueTail; }
static void sleep_until(IOLock *l, void *event, uint64_t deadline)
{
	assert(l == gpu.queueLock && event == &gpu.queueTail);
	l->held = 0;
	queue_awake = false;
	while (!queue_awake && now < deadline && !over()) {
		advance(1000);
	}
	advance(30000);
	while (l->held) { advance(1000); }
	l->held = 1;
}
static void IOLockSleep(IOLock *l, void *event, int) { sleep_until(l, event, ~0ull); }
static void IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int)
{
	assert(deadline > now && deadline <= now + B2L_AHEAD_HOLD_NS + 1000);
	sleep_until(l, event, deadline);
}
IOReturn B2LMali::jobSubmit(uint64_t jc, uint64_t, uint64_t *out)
{
	const uint64_t n = (jc - VA(0)) / 64;
	struct b2l_mali_chain_job record;
	assert(held == 1 && jobPid == chain[n].pid && gB2LJobFlush == 0);
	bool reset;
	out[0] = b2l_chain_run(&io, B2L_MALI_SLOT_TILER, jc, 1, gB2LJobFlush, 0, jobPid, 0, 50000, chainStage, this, &record, &reset);
	assert(out[0] == 1 && record.va == jc && chain[n].ended != 0);
	advance(20000);
	if (now >= ends) { server.chains = 0; others_n = 0; }
	return kIOReturnSuccess;
}
static B2LMali::jobQueueMemory memory;
static void run(unsigned ms, unsigned pictures_chains, unsigned chain_us, int first)
{
	static IOLock a, b;
	static IOSimpleLock c;
	gpu = B2LMali();
	memset(&memory, 0, sizeof(memory)); memset(chain, 0, sizeof(chain)); memset(reg, 0, sizeof(reg)); memset(last_of, 0, sizeof(last_of));
	memset(&gB2LChains, 0, sizeof(gB2LChains));
	gpu.base = base_words; gpu.jobs = &memory; gpu.queueLock = &a; gpu.runtimeLock = &b; gB2LChainLock = &c; gpu.asyncJobs = true;
	gpu.io = { NULL, rd, wr, delay, us_now, job_wait };
	b2l_mali_irq_init(&gB2LGpuIrq, 1);
	a.held = b.held = c.held = 0;
	gB2LGpuFirst = first; plain = !first; gB2LChainOn = 1; gB2LChainWanted = 0; gB2LChainOrder = 0; asked = 0;
	held = depth = off_depth = 0; running = -1; late_starts = 0; begun_count = 0;
	panel = {}; panel.on = pictures_chains != 0; panel.shown_at = now;
	server = {}; server.chains = pictures_chains; server.us = chain_us; server.vsync = server.next_at = now;
	for (unsigned i = 0; i < others_n; i++) {
		const auto was = other[i];
		other[i] = {}; other[i].pid = was.pid; other[i].most_us = was.most_us; other[i].pause_us = was.pause_us; other[i].pass = was.pass;
		other[i].next_at = now + (uint64_t)(rand() % 20) * MS;
	}
	ends = now + ms * MS;
	const unsigned n = others_n;
	B2LMali::queueMain(&gpu, 0);
	others_n = n;
	assert(gpu.doneSeq == gpu.queuedSeq && begun_count == gpu.queuedSeq && gB2LChains.run == gB2LChains.ended);
	for (uint64_t i = 1; i <= gpu.queuedSeq; i++) { assert(chain[i].ended != 0); }
	still_true();
}
static void one(int pid, unsigned most_us, unsigned pause_us, unsigned pass, unsigned i)
{
	other[i] = {}; other[i].pid = pid; other[i].most_us = most_us; other[i].pause_us = pause_us; other[i].pass = pass;
	others_n = i + 1;
}
static void rules(void)
{
	struct b2l_queued_chain ring[8] = {}, c = { 0, 0, 20, SERVER, 0, 40 * MS };
	auto set = [&](unsigned at, int pid, uint64_t seq, uint64_t ns) { ring[at % 8] = { 0, 0, seq, pid, 0, ns }; };
	assert(b2l_first_place(ring, 8, 5, 5, &c) == 5);        /* empty */
	set(5, OTHERS, 17, 39 * MS); set(6, OTHERS + 1, 18, 39 * MS); set(7, OTHERS, 19, 39 * MS);
	assert(b2l_first_place(ring, 8, 5, 8, &c) == 5);
	set(6, SERVER, 18, 39 * MS);
	assert(b2l_first_place(ring, 8, 5, 8, &c) == 7);        /* behind its own last one */
	set(6, OTHERS, 18, 7 * MS + 1); set(5, OTHERS, 17, 7 * MS);
	assert(b2l_first_place(ring, 8, 5, 8, &c) == 6);        /* 33 ms, and the one just below */
	set(5, OTHERS, 15, 39 * MS); set(6, OTHERS, 16, 39 * MS); set(7, OTHERS, 17, 39 * MS);
	assert(b2l_first_place(ring, 8, 5, 8, &c) == 7);        /* half a ring of numbers and no more */
	b2l_first_put(ring, 8, 6, 9, &c);                       /* (4 has gone; 6, 7 and 8 move up: 7, 0, 1) */
	assert(ring[5].seq == 15 && ring[6].seq == 20 && ring[7].seq == 16 && ring[0].seq == 17);
	struct b2l_first f = {};
	const struct b2l_queued_chain mine = { 0, 0, 7, SERVER, 0, 0 }, next = { 0, 0, 9, SERVER, 0, 0 }, old = { 0, 0, 5, OTHERS, 0, 0 },
	    late = { 0, 0, 8, OTHERS, 0, 0 };
	b2l_first_took(&f, &mine);
	assert(f.taken == 0 && b2l_first_done(&f, 0, 3) == 3 && !b2l_first_holds(&f, 0, &next));
	b2l_first_is(&f, SERVER);
	assert(b2l_first_holds(&f, 7, &next) && !b2l_first_holds(&f, 7, &mine) && !b2l_first_holds(&f, 7, &old));
	b2l_first_took(&f, &old); b2l_first_ended(&f, &old);
	assert(f.taken == 0 && f.done == 0);
	b2l_first_took(&f, &mine);
	assert(b2l_first_holds(&f, 7, &old) && b2l_first_holds(&f, 7, &late) && !b2l_first_holds(&f, 7, &mine) && !b2l_first_holds(&f, 0, &old));
	b2l_first_ended(&f, &mine);
	assert(b2l_first_done(&f, SERVER, 4) == 7 && b2l_first_done(&f, OTHERS, 4) == 4 && b2l_first_done(&f, 0, 4) == 4 &&
	    b2l_first_done(&f, SERVER, 11) == 11);
	b2l_first_is(&f, SERVER);
	assert(f.done == 7);
	b2l_first_is(&f, OTHERS);                               /* another window server */
	assert(f.done == 0 && f.taken == 0);
}
int main()
{
	now = 1000 * MS;
	rules();
	/* the lock screen's wallpaper: a pass of up to 17 ms ten times a second, and a widget's; a picture of 30 chains, 6 ms */
	unsigned late[2], shown[2];
	uint64_t passed = 0;
	for (int first = 0; first < 2; first++) {
		srand(159);
		latency_us = 2; wake_us = 50;
		one(OTHERS, 6000, 5000, 3, 0);
		one(OTHERS + 1, 2500, 3000, 6, 1);
		run(5000, 30, 200, first);
		late[first] = panel.late; shown[first] = panel.shown; passed = gpu.firstPassed;
		assert(other[0].done > 40 && other[1].done > 40 && gpu.presentsLate == 0);
		printf("%s: %u pictures in 5 s, %u of them late; the others' %u and %u passes, at worst %llu and %llu ms\n",
		    first ? "the display's first" : "in the order they came", panel.shown, panel.late, other[0].done, other[1].done,
		    (unsigned long long)(other[0].worst / MS), (unsigned long long)(other[1].worst / MS));
	}
	assert(late[1] * 3 < late[0] && shown[1] > shown[0] && shown[1] >= 285 && passed > 0);

	/* a display that asks for more than there is stops nobody: a chain waits two refreshes and what is before it */
	srand(1);
	one(OTHERS, 1000, 1000, 2, 0);
	run(3000, 60, 330, 1);
	printf("too much for the GPU: %u pictures, the other's %u passes, at worst %llu ms\n", panel.shown, other[0].done,
	    (unsigned long long)(other[0].worst / MS));
	assert(other[0].done > 40 && other[0].worst < 120 * MS);

	/* everything at once: short chains, long ones, somebody who wants the GPU's lock */
	uint64_t chains = 0, went = 0;
	for (unsigned seed = 1; seed <= 60; seed++) {
		srand(seed);
		latency_us = 1 + rand() % 5; wake_us = rand() % 120;
		const unsigned n = 1 + (unsigned)rand() % 4;
		for (unsigned i = 0; i < n; i++) {
			one(OTHERS + (int)i, 10u + (unsigned)rand() % (rand() % 4 ? 400u : 9000u), 1 + (unsigned)rand() % 4000, 1 + (unsigned)rand() % 40, i);
		}
		asks_at = now + (uint64_t)(rand() % 200) * MS;
		run(400, 1 + (unsigned)rand() % 90, 5 + (unsigned)rand() % 200, seed % 9 != 0);
		asks_at = 0;
		if (asked) { b2l_chain_got(); asked = 0; }
		for (unsigned i = 0; i < n; i++) { assert(other[i].done > 0); }
		chains += gpu.queuedSeq;
		went += gpu.firstPassed;
	}
	assert(went > 2000);
	printf("60 rounds: %llu chains, %llu of the display's went before others: ok\n", (unsigned long long)chains, (unsigned long long)went);
	return 0;
}
'''
VARIANTS = {
    "nothing is taken back": ("		b2l_mali_chain_withdraw(&gB2LChains);\n		const uint64_t begun", "		const uint64_t begun"),
    "the one the GPU is at is passed by": ("		if (at < begun) {", "		if (at < begun && false) {"),
    "handed over in the old order": ("	    gB2LChainOrder == order) {", "	    (order | 1) != 0) {"),
    "done as far as the last one": ("		while (self->jobs->over[(self->doneSeq + 1) % B2L_JOB_QUEUE] == self->doneSeq + 1) {\n",
                                    "		self->doneSeq = job.seq;\n		while (self->jobs->over[(self->doneSeq + 1) % B2L_JOB_QUEUE] == self->doneSeq + 1) {\n"),
    "a chain passed by goes before the picture": ("	if (!b2l_first_holds(&first, presentDue, job)) {", "	if (presentDue == 0 || job->seq <= presentDue) {"),
    "handed over before the picture": ("b2l_first_holds(&seen, self->presentDue, job)", "(self->presentDue != 0 && job->seq > self->presentDue)"),
    "the display waits for everybody": ("drawnSeq > b2l_first_done(&first, first.pid, doneSeq)", "drawnSeq > doneSeq"),
    "handed over before anybody knew of the picture": ("	presentTakesBack(seq);\n", ""),
    "on its way when the picture is known": ("	gB2LChainOrder++;                       /* nor", "	/* nor"),
    "never in front": ("	if (!gB2LGpuFirst ||", "	if (true ||"),
}
HEADER = {
    "its own out of order": ("before->pid == chain->pid || ", ""),
    "no patience": ("chain->queuedNS - before->queuedNS >= B2L_FIRST_PATIENCE_NS ||", ""),
    "a whole ring of numbers": ("chain->seq - before->seq >= size / 2", "chain->seq - before->seq >= 100 * size"),
}


def build(tmp, name, code, header):
    d = tmp / str(abs(hash(name)))
    d.mkdir()
    (d / "b2l_first.h").write_text(header, encoding="utf-8", newline="\n")
    (d / "t.cpp").write_text(SRC.replace("KERNEL\n", KERNEL).replace("CODE\n", code).replace("LINE\n", LINE), encoding="utf-8", newline="\n")
    subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-missing-field-initializers",
                    "-Werror", "-fsanitize=address,undefined", "-I", str(d), "-I", str(ARM), str(d / "t.cpp"), "-o", str(d / "t")], check=True)
    return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=200)


assert WAIT.count("b2l_first_done(&first, pid, doneSeq)") == 2 and "jobs->over[seq % B2L_JOB_QUEUE] == seq" in WAIT
header = (ARM / "b2l_first.h").read_text(encoding="utf-8")
with tempfile.TemporaryDirectory(prefix="b2l-first-") as tmp:
    tmp = Path(tmp)
    r = build(tmp, "as it is", CODE, header)
    print(r.stdout, end="")
    assert r.returncode == 0, (r.stdout + r.stderr)[-1500:]
    missed = []
    for name, (a, b) in VARIANTS.items():
        assert CODE.count(a) == 1, name
        if build(tmp, name, CODE.replace(a, b), header).returncode == 0:
            missed.append(name)
    for name, (a, b) in HEADER.items():
        assert header.count(a) == 1, name
        if build(tmp, name, CODE, header.replace(a, b)).returncode == 0:
            missed.append(name)
    assert not missed, "not caught: %s" % missed
print("the display's chains first: %d variants broken on purpose caught PASS" % (len(VARIANTS) + len(HEADER)))
