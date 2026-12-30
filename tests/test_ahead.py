#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 148: the next picture is encoded while the GPU draws this one (xnu-overlay/iokit/Kernel/arm/b2l_ahead.h).

B2LMali.cpp's own queue (queueMain, jobQueue, jobWait and what the framebuffer asks of it) runs here on a made-up clock,
with a window server that encodes a picture at every refresh, the thread that puts pictures onto the panel, and another
process whose chains come when they like. Held to: every chain once and in order; a picture goes onto the panel after its
last chain and before any chain queued after it, whoever's that is; a panel thread that is late, or never comes, keeps the
GPU for 30 ms and no longer; nobody waits for a picture that is there already; and a picture of 4 ms before its first chain and
13 ms of GPU is shown at every refresh, where taking turns it was not. (SwapEnd's side: tests/test_behind.py; the Metal layer's:
tests/test_metal_left.py; the interrupt that starts the next chain: tests/test_mali_chain.py.)"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
s = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def function(name, kind):
    at = s.index("\nB2LMali::" + name + "(")
    return kind + s[at:s.index("\n}\n", at) + 3]


CODE = "".join(function(*f) for f in (("queueMain", "void"), ("queueHeld", "bool"), ("drawnChain", "uint64_t"),
    ("presentIsDue", "void"), ("presentIsOver", "void"), ("chainDone", "bool"), ("jobQueue", "IOReturn"),
    ("jobWait", "void"), ("jobDrain", "void"))).replace('__asm__ volatile("dsb sy" ::: "memory");', "/* host */")
# a chain that must wait is not started by the interrupt of the one before it either
stage = function("chainStage", "void")
assert "|| b2l_first_holds(&seen, self->presentDue, job)) {\n\t\t\t\tbreak;" in stage
# the client's word for the last chain that may use an object; closing the client waits for all of them
assert "owner->jobDrain(args->scalarInputCount == 2 ? args->scalarInput[1] : UINT64_MAX);" in s
SRC = r'''
#include <cassert>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_mali_core.h"
#include "b2l_mali_uapi.h"
#include "b2l_ahead.h"
#include "b2l_first.h"
#include "b2l_heap_rest.h"
#ifndef __unused
#define __unused __attribute__((unused))
#endif
typedef int IOReturn, wait_result_t, boolean_t;
#define FALSE 0
static bool may_come = true;                    /* interrupts: what is asked of the GPU between a question and its register */
static boolean_t ml_set_interrupts_enabled(boolean_t on) { const bool was = may_come; may_come = on; return was; }
typedef const void *event_t;
struct IOLock { int held; };
enum { THREAD_AWAKENED, THREAD_TIMED_OUT, THREAD_UNINT, kIOReturnSuccess = 0, kIOReturnBadArgument = -1 };
/* round 176: the programs' heaps at rest are tests/test_heap_rest.py's; here there is no thread call, so the queue asks nothing of them */
typedef int *thread_call_t; static thread_call_t gB2LHeapCall; static bool gB2LHeapArmed; static struct b2l_heap gB2LHeaps[B2L_HEAPS];
enum { kIOReturnNoMemory = -7 };
#ifndef kMillisecondScale
#define kMillisecondScale 1000000ull
#endif
static inline void thread_call_enter_delayed(thread_call_t, uint64_t) { assert(!"a heap's rest without a thread call"); }
#define THREAD_CONTINUE_NULL NULL
#define kMicrosecondScale 1000ull
static uint64_t now = 1000000;
static uint64_t nowNS() { return now; }
static void clock_interval_to_deadline(uint32_t n, uint64_t unit, uint64_t *d) { *d = now + n * unit; }
static char said[300];
static unsigned lines;
__attribute__((format(printf, 1, 2))) static void b2l_diag_record(const char *f, ...)
{
	char line[300];
	va_list a;
	va_start(a, f);
	const int n = vsnprintf(line, sizeof(line), f, a);
	va_end(a);
	assert(n < 255);
	if (strstr(line, "chains so far") == NULL) {            /* that one comes every 5000 */
		memcpy(said, line, sizeof(said));
		lines++;
	}
}
enum { SERVER = 66, OTHER = 9 };
static int self_pid = SERVER;
static bool ahead_on = true;
static int proc_selfpid() { return self_pid; }
static bool b2l_fb_pace_queued(int pid, uint64_t) { return pid == SERVER; }
static bool b2l_fb_ahead(int pid) { return ahead_on && pid == SERVER; }
static uint32_t gB2LFlushReduce, gB2LJobFlush;
static uint64_t gB2LJobQueuedNS, gB2LChains;
static bool gB2LJobFlushValid;
static unsigned gB2LChainGroup;
static unsigned b2l_mali_chain_ahead(uint64_t *) { return 0; }
#define B2L_JOB_QUEUE 256

static void IOLockLock(IOLock *l);
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = 0; }
static void IOLockSleep(IOLock *l, void *event, int);
static void IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int);
static void IOLockWakeup(IOLock *l, const void *event, bool);
static void assert_wait_deadline(event_t, int, uint64_t d);
static wait_result_t thread_block(void *);

class B2LMali {
public:
	struct b2l_mali_io io{};
	IOLock lock1{}, lock2{}, *queueLock = &lock1, *runtimeLock = &lock2;
	typedef struct b2l_queued_chain queuedJob;
	struct jobQueueMemory { queuedJob ring[B2L_JOB_QUEUE]; uint32_t status[B2L_JOB_QUEUE]; uint64_t over[B2L_JOB_QUEUE]; } *jobs;
	struct b2l_first first{};
	uint64_t firstPassed = 0, firstBefore = 0;
	void presentTakesBack(uint64_t) {}
	uint64_t firstPlace(const queuedJob *) { return queueTail; }    /* in the order they came: tests/test_first.py has the other */
	uint64_t queueHead = 0, queueTail = 0, queuedSeq = 0, doneSeq = 0, queueMax = 0, queueFullWaits = 0, queueDrains = 0;
	uint64_t drawnSeq = 0, presentDue = 0, presentHeldNS = 0, presentsLate = 0;
	bool asyncJobs = true, coresOn = false;
	int jobPid = 0;
	void lockRuntime();
	bool queueHeld(const queuedJob *job, uint64_t *deadline);
	static void queueMain(void *owner, wait_result_t result);
	bool heapWake(const void *) { assert(!"a heap woken without a thread call"); return false; }
	IOReturn jobQueue(const void *client, uint64_t jc, uint64_t requirements, uint64_t *seq);
	IOReturn jobSubmit(uint64_t jc, uint64_t requirements, uint64_t *out);
	void jobWait(uint64_t seq, uint64_t timeoutUS, uint64_t *out, int pid);
	void jobDrain(uint64_t upTo);
	uint64_t drawnChain(void);
	void presentIsDue(uint64_t seq);
	void presentIsOver(uint64_t seq);
	bool chainDone(uint64_t seq, uint64_t milliseconds);
};
static B2LMali gpu;

/* ---- everybody but the queue's thread moves on when time passes, a microsecond at a time */
#define US 1000ull
#define REFRESH 16667ull
static struct {
	bool ahead;                             /* SwapEnd comes with the GPU still at work */
	unsigned chains, chain_us, before_us, encode_us, present_us;
	unsigned late_us, late_every;           /* the panel's thread gets the processor that much later, now and then */
	bool absent;                            /* or never */
	bool others;
} how;
static uint64_t ran[1 << 20];                   /* the chains, by number: when each began */
static uint64_t last_run;
static struct { unsigned queued; uint64_t next_at, vsync; unsigned pictures; bool waits_gpu; uint64_t last; } server;
static struct { bool busy, presenting; uint64_t chain, free_at, done_at; unsigned shown; uint64_t last_shown; unsigned on_time, late; } panel;
static uint64_t other_at;
static bool queue_awake;
static unsigned held_presents, before_picture;

static void panel_step()
{
	if (!panel.busy || how.absent || now < panel.free_at) return;
	if (!panel.presenting) {
		if (gpu.doneSeq < panel.chain) return;
		if (gpu.lock2.held) { before_picture++; return; }       /* a chain is on the GPU: it must be one of before */
		gpu.lock2.held = 1;
		panel.presenting = true;
		panel.done_at = now + how.present_us * US;
		if (panel.chain != 0) {
			assert(gpu.doneSeq == panel.chain || !how.ahead || gpu.presentDue == 0);        /* nothing after it has run */
			held_presents++;
		}
		return;
	}
	if (now < panel.done_at) return;
	gpu.lock2.held = 0;
	panel.presenting = panel.busy = false;
	panel.shown++;
	const uint64_t gap = now - panel.last_shown;
	(gap < 25 * US * 1000 ? panel.on_time : panel.late)++;
	panel.last_shown = now;
	if (panel.chain != 0) gpu.presentIsOver(panel.chain);
}
static void server_step()
{
	if (now < server.next_at) return;
	uint64_t seq;
	self_pid = SERVER;
	if (server.queued < how.chains) {
		assert(gpu.jobQueue(&gpu, 0x1000 + server.queued, 0, &seq) == kIOReturnSuccess);
		server.last = seq;
		server.queued++;
		server.next_at = now + how.encode_us * US / how.chains;
		return;
	}
	if (!how.ahead && gpu.doneSeq < server.last) return;    /* commit comes back with the GPU done */
	if (panel.busy) return;                                 /* SwapEnd waits for the picture before */
	const uint64_t chain = gpu.drawnChain();
	assert(how.ahead ? chain == 0 || chain == server.last : chain == 0);
	panel.chain = chain;
	panel.busy = true;
	panel.free_at = now + (how.late_every != 0 && server.pictures % how.late_every == 0 ? how.late_us : 20) * US;
	if (chain != 0) gpu.presentIsDue(chain);
	server.pictures++;
	server.queued = 0;
	server.vsync += REFRESH * US;
	while (server.vsync < now) server.vsync += REFRESH * US;
	server.next_at = server.vsync + how.before_us * US;
}
static void other_step()
{
	if (!how.others || now < other_at || gpu.queueTail - gpu.queueHead > 200) return;
	uint64_t seq;
	self_pid = OTHER;
	assert(gpu.jobQueue(&gpu, 0x9000, 0, &seq) == kIOReturnSuccess);
	other_at = now + (uint64_t)(rand() % 3000) * US;
	self_pid = SERVER;
}
static bool inside;
static void advance(uint64_t by)
{
	assert(!inside);
	inside = true;
	for (const uint64_t to = now + by; now < to;) {
		now += US;
		panel_step();
		server_step();
		other_step();
	}
	inside = false;
}
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = 1; }
void B2LMali::lockRuntime() { while (lock2.held) { advance(US); } lock2.held = 1; }
static void IOLockWakeup(IOLock *l, const void *event, bool)
{
	assert(l->held);
	if (event == &gpu.queueTail) queue_awake = true;
}
static uint64_t ends;                           /* the run is over at */
static void finish();
static void sleep_until(IOLock *l, void *event, uint64_t deadline)
{
	assert(l == &gpu.lock1 && event == &gpu.queueTail && gpu.lock2.held == panel.presenting);   /* never with the GPU's lock */
	IOLockUnlock(l);
	queue_awake = false;
	while (!queue_awake && now < deadline) {
		if (now >= ends) finish();
		advance(US);
	}
	advance(30 * US);                       /* until the thread is there */
	IOLockLock(l);
}
static void IOLockSleep(IOLock *l, void *event, int) { sleep_until(l, event, ~0ull); }
static void IOLockSleepDeadline(IOLock *l, void *event, uint64_t deadline, int)
{
	assert(deadline > now && deadline <= now + B2L_AHEAD_HOLD_NS + US);
	sleep_until(l, event, deadline);
}
IOReturn B2LMali::jobSubmit(uint64_t jc, uint64_t, uint64_t *out)
{
	const uint64_t seq = doneSeq + 1;
	assert(lock2.held && jobs->ring[(queueHead - 1) % B2L_JOB_QUEUE].seq == seq && ran[seq] == 0);  /* in order, once */
	assert(jobPid == (jc == 0x9000 ? OTHER : SERVER));
	assert(presentDue == 0 || seq <= presentDue);   /* the picture before it is on the panel, or was waited for long enough */
	ran[last_run = seq] = now;
	advance((jc == 0x9000 ? 200 : how.chain_us) * US);
	out[0] = 1;
	return kIOReturnSuccess;
}
/* ---- the waits of a client's thread, on their own: chains end while it sleeps */
static uint64_t wait_deadline;
static event_t wait_event;
static bool chains_end;
static unsigned blocks;
static void assert_wait_deadline(event_t e, int, uint64_t d) { wait_event = e; wait_deadline = d; }
static wait_result_t thread_block(void *)
{
	blocks++;
	assert(!gpu.lock1.held);
	while (chains_end && gpu.doneSeq < gpu.queuedSeq) {
		gpu.doneSeq++;
		gpu.jobs->status[gpu.doneSeq % B2L_JOB_QUEUE] = 1;
		gpu.jobs->over[gpu.doneSeq % B2L_JOB_QUEUE] = gpu.doneSeq;
		if (wait_event == &gpu.jobs->status[gpu.doneSeq % B2L_JOB_QUEUE]) return THREAD_AWAKENED;
	}
	now = wait_deadline;
	return THREAD_TIMED_OUT;
}
CODE
static unsigned scene;
static B2LMali::jobQueueMemory memory;
static void begin(unsigned ms)
{
	gpu = B2LMali();
	memset(&memory, 0, sizeof(memory));
	gpu.jobs = &memory; gpu.queueLock = &gpu.lock1; gpu.runtimeLock = &gpu.lock2;
	memset(ran, 0, sizeof(ran));
	server = {}; panel = {};
	held_presents = before_picture = lines = 0;
	server.vsync = now; server.next_at = now; panel.last_shown = now; other_at = now;
	ends = now + ms * 1000ull * US;
}
static void next_scene();
static void finish()
{
	const unsigned shown = panel.shown;
	printf("%u: %u pictures in 5 s, %u of them late; %u came before their GPU work, %llu given up, %llu chains\n", scene, shown,
	    panel.late, held_presents, (unsigned long long)gpu.presentsLate, (unsigned long long)last_run);
	for (uint64_t i = 1; i <= last_run; i++) assert(ran[i] != 0);
	assert(gpu.doneSeq == last_run && gpu.drawnSeq <= gpu.queuedSeq);
	switch (scene) {
	case 0:         /* as it was: 4 ms, then 13 ms of GPU, and only then the next one; 1.6 ms onto the panel */
		assert(held_presents == 0 && panel.late > 100 && lines == 0);
		break;
	case 1:         /* the same pictures, encoded ahead */
		assert(shown >= 298 && panel.late <= 1 && held_presents >= 297 && lines == 0);
		break;
	case 2:         /* with another process's chains all over, and a panel thread that is 9 ms late now and then */
		assert(shown > 200 && held_presents > 150 && gpu.presentsLate == 0 && lines == 0);
		break;
	case 3:         /* 45 ms late: the GPU goes on after 30 */
		assert(shown > 100 && gpu.presentsLate > 10 && lines == 8 && strstr(said, "waited 30 ms for the picture before it and goes first"));
		break;
	case 4:         /* it never comes: the window server is stuck at its next SwapEnd, the others are not */
		assert(shown == 0 && gpu.presentsLate == 1 && last_run > 1000 && gpu.presentDue == 0);
		break;
	}
	scene++;
	next_scene();
}
static void waits()
{
	uint64_t out[3], seq;
	begin(1);
	for (unsigned i = 0; i < 10; i++) { self_pid = i < 6 ? SERVER : OTHER; assert(gpu.jobQueue(&gpu, 1, 0, &seq) == 0 && seq == i + 1); }
	assert(gpu.jobQueue(&gpu, 0, 0, &seq) == kIOReturnBadArgument && gpu.jobQueue(&gpu, 1, 1u << 20, &seq) == kIOReturnBadArgument);
	assert(gpu.drawnChain() == 6);                  /* the other process's four are not the picture's */
	/* what the client is told: who may go on without the GPU */
	self_pid = SERVER;
	gpu.jobWait(0, 0, out, self_pid);
	assert(out[0] == 0 && out[2] == (B2L_MALI_QUEUES | B2L_MALI_BESIDE | B2L_MALI_AHEAD));
	self_pid = OTHER;
	gpu.jobWait(0, 0, out, self_pid);
	assert(out[2] == (B2L_MALI_QUEUES | B2L_MALI_BESIDE));
	self_pid = SERVER;
	ahead_on = false;
	gpu.jobWait(0, 0, out, self_pid);
	assert(out[2] == (B2L_MALI_QUEUES | B2L_MALI_BESIDE) && blocks == 0);
	ahead_on = true;
	/* an object may go once the last chain that may use it is done; a client that closes waits for all */
	chains_end = true;
	gpu.jobDrain(4);
	assert(gpu.doneSeq == 4 && blocks == 1 && gpu.queueDrains == 1);
	gpu.jobDrain(3);
	assert(blocks == 1 && gpu.queueDrains == 1);
	assert(gpu.chainDone(6, 1000) && gpu.doneSeq == 6 && gpu.drawnChain() == 0);
	gpu.jobDrain(UINT64_MAX);
	assert(gpu.doneSeq == 10);
	gpu.jobDrain(1000);                             /* a number nobody has given out */
	assert(gpu.doneSeq == 10 && blocks == 3);
	/* a chain that does not end: the picture is shown as it is after a second */
	chains_end = false;
	gpu.jobQueue(&gpu, 1, 0, &seq);
	const uint64_t t0 = now;
	assert(!gpu.chainDone(seq, B2L_AHEAD_WAIT_MS) && now - t0 == 1000000000ull);
	/* what is over is over; another picture's end does not let this one's go */
	gpu.presentIsDue(11);
	gpu.presentIsOver(10);
	assert(gpu.presentDue == 11);
	gpu.presentIsOver(11);
	assert(gpu.presentDue == 0);
	gpu.asyncJobs = false;
	assert(gpu.drawnChain() == 0);
	gpu.jobWait(0, 0, out, self_pid);
	assert(out[2] == 0);
}
static void next_scene()
{
	how = { true, 45, 290, 4000, 2000, 1600, 0, 0, false, false };
	switch (scene) {
	case 0: how.ahead = false; begin(5000); break;
	case 1: begin(5000); break;
	case 2: how.others = true; how.chain_us = 200; how.late_us = 9000; how.late_every = 3; begin(5000); break;
	case 3: how.others = true; how.chain_us = 100; how.late_us = 45000; how.late_every = 2; begin(5000); break;
	case 4: how.others = true; how.absent = true; begin(5000); break;
	default:
		puts("the next picture ahead of the GPU: the order, the picture first, 30 ms at most, the waits PASS");
		exit(0);
	}
	inside = false;
	gpu.lock1.held = gpu.lock2.held = 0;
	last_run = 0;
	B2LMali::queueMain(&gpu, 0);
}
int main()
{
	srand(148);
	waits();
	next_scene();
	return 1;
}
'''
with tempfile.TemporaryDirectory(prefix="b2l-ahead-") as tmp:
    tmp = Path(tmp)
    (tmp / "t.cpp").write_text(SRC.replace("CODE\n", CODE), encoding="utf-8", newline="\n")
    subprocess.run(["clang++", "-std=c++17", "-g", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Werror",
                    "-fsanitize=address,undefined", "-I", str(ARM), str(tmp / "t.cpp"), "-o", str(tmp / "t")], check=True)
    print(subprocess.run([str(tmp / "t")], check=True, capture_output=True, text=True).stdout, end="")
