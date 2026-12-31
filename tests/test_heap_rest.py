#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: the tiler heap of a program that does not draw gives its memory back (b2l_heap_rest.h). The rules as they are; then the
driver's own functions, taken from B2LMali.cpp, with programs that draw at random, a queue that runs their chains and the call that
takes memory back, all at the same time: whenever a chain runs its heap has memory, that memory is nobody else's, the GPU's old
entries are gone, and at the end every piece is accounted for. Then both broken in the ways that matter."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
RULES = (ROOT / "xnu-overlay/iokit/Kernel/arm/b2l_heap_rest.h").read_text(encoding="utf-8")
DRIVER = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text(encoding="utf-8")


def function(name):
    at = DRIVER.index(f"\n{name}(")
    start = DRIVER.rindex("\n", 0, at) + 1
    return DRIVER[start:DRIVER.index("\n}\n", at) + 3]


QUEUE = function("B2LMali::jobQueue")
QUEUE = QUEUE[:QUEUE.index("\tqueuedJob job;\n")] + "\treturn put(client, jc, seq);\n}\n"
QUEUE = re.sub(r"\t__asm__ volatile[^\n]*\n", "", QUEUE)
GLUE = function("b2l_heap_spare") + function("B2LMali::heapWake") + function("B2LMali::heapsRest") + QUEUE

RULE_TEST = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_heap_rest.h"
static void wrong(int line, const char *what) { printf("%d: %s\n", line, what); exit(1); }
#define NEED(x) do { if (!(x)) wrong(__LINE__, #x); } while (0)
#define S 1000000000ull
int main(void)
{
	static struct b2l_heap h[B2L_HEAPS]; int a, b, c;
	NEED(!b2l_heap_more(h, 7) && b2l_heap_due(h, 7, 100, 100 * S) == -1 && b2l_heap_use(h, &a, 1, S));   /* nobody has one */
	NEED(b2l_heap_add(h, &a, 11, 7, S) && !b2l_heap_more(h, 7) && b2l_heap_more(h, 8));                    /* the display's own */
	NEED(b2l_heap_due(h, 7, 100, 100 * S) == -1);
	NEED(b2l_heap_add(h, &b, 12, 20, S) && b2l_heap_add(h, &b, 13, 20, S) && b2l_heap_add(h, &c, 14, 30, S) && b2l_heap_more(h, 7));
	NEED(b2l_heap_use(h, &b, 5, 2 * S) && b2l_heap_use(h, &c, 6, 3 * S) && h[1].seq == 5 && h[2].seq == 5 && h[3].seq == 6 && h[0].seq == 0);
	NEED(b2l_heap_due(h, 7, 6, 6 * S - 1) == -1 && b2l_heap_due(h, 7, 4, 6 * S) == -1 && b2l_heap_due(h, 7, 6, S) == -1);
	NEED(b2l_heap_due(h, 7, 5, 6 * S) == 1 && b2l_heap_due(h, 7, 5, 6 * S) == 2 && b2l_heap_due(h, 7, 5, 9 * S) == -1);      /* c's chain is not over */
	NEED(!b2l_heap_use(h, &b, 9, 9 * S) && h[1].seq == 5 && b2l_heap_asleep(h, &b) == 1 && b2l_heap_asleep(h, &a) == -1);
	h[1].asleep = false; NEED(!b2l_heap_use(h, &b, 9, 9 * S)); h[2].asleep = false; NEED(b2l_heap_use(h, &b, 9, 9 * S) && h[2].used_ns == 9 * S);
	NEED(b2l_heap_due(h, 7, 6, 9 * S) == 3 && b2l_heap_more(h, 7)); b2l_heap_gone(h, 12); b2l_heap_gone(h, 13); NEED(!b2l_heap_more(h, 7) && h[0].client == &a && h[3].client == &c);
	NEED(b2l_heap_add(h, &b, 15, 40, S) && h[1].handle == 15 && h[1].seq == 0 && !h[1].asleep);
	NEED(h[3].asleep); b2l_heap_gone(h, 14);                /* one that ends at rest: whoever comes to its place has memory */
	for (unsigned i = 2; i < B2L_HEAPS; i++) NEED(b2l_heap_add(h, &b, 100 + i, 40, S) && !h[i].asleep);
	NEED(!b2l_heap_add(h, &b, 999, 40, S));
	printf("ok\n");
	return 0;
}
"""
STRESS = r"""
#define restrict __restrict
extern "C" {
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
}
#undef restrict
#ifdef _WIN32
static void yield() { __builtin_ia32_pause(); }
#else
extern "C" int sched_yield(void);
static void yield() { sched_yield(); }
#endif
static void wrong(int line, const char *what) { printf("%d: %s\n", line, what); exit(1); }
#define NEED(x) do { if (!(x)) wrong(__LINE__, #x); } while (0)
#include "b2l_heap_rest.h"
#define PROGRAMS 4
#define CHAINS 6000
typedef int IOReturn; enum { kIOReturnSuccess = 0, kIOReturnNoMemory = 1, kIOReturnBadArgument = 2 };
#define B2L_MALI_BO_HEAP_RESIDENT (32u << 20)
#define B2L_MALI_REQ_KNOWN 0xffu
#define B2L_JOB_QUEUE 16u
#define THREAD_UNINT 0
#undef __unused          /* a Mac has its own */
#define __unused __attribute__((unused))
struct IOLock { pthread_mutex_t m; volatile int held; };
static void IOLockLock(IOLock *l) { pthread_mutex_lock(&l->m); l->held = 1; } static void IOLockUnlock(IOLock *l) { NEED(l->held); l->held = 0; pthread_mutex_unlock(&l->m); }
static void IOLockSleep(IOLock *l, void *, int) { IOLockUnlock(l); yield(); IOLockLock(l); }
static uint64_t nowNS() { return __builtin_ia32_rdtsc() / 4; }
static int pieces, wired, refusals, records;
struct IOBufferMemoryDescriptor { int count, prepared; volatile int owner; bool stand;
	void retain() { __atomic_add_fetch(&count, 1, __ATOMIC_SEQ_CST); }
	void release() { if (__atomic_sub_fetch(&count, 1, __ATOMIC_SEQ_CST) == 0) { NEED(prepared == 0 && !stand); __atomic_sub_fetch(&pieces, 1, __ATOMIC_SEQ_CST); free(this); } }
	int prepare() { __atomic_add_fetch(&prepared, 1, __ATOMIC_SEQ_CST); return 0; }
	void complete() { NEED(__atomic_fetch_sub(&prepared, 1, __ATOMIC_SEQ_CST) > 0); } };
typedef IOBufferMemoryDescriptor IOMemoryDescriptor;
static volatile int noMemory;
static IOBufferMemoryDescriptor *b2l_pages_make(uint64_t n) { NEED(n == B2L_MALI_BO_HEAP_RESIDENT); if (noMemory) return NULL; IOBufferMemoryDescriptor *m = (IOBufferMemoryDescriptor *)calloc(1, sizeof(*m)); m->count = m->prepared = 1; m->owner = -1; int now = __atomic_add_fetch(&pieces, 1, __ATOMIC_SEQ_CST); if (now > wired) wired = now; return m; }
static void b2l_pages_drop(IOBufferMemoryDescriptor *m) { if (m) { m->complete(); m->release(); } }
static struct b2l_heap gB2LHeaps[B2L_HEAPS]; static IOBufferMemoryDescriptor *gB2LHeapSpare, *gB2LHeapStand; static bool gB2LHeapArmed; static volatile int armed;
typedef int *thread_call_t; static int aCall; static thread_call_t gB2LHeapCall = &aCall; static uint64_t gB2LHeapRests, gB2LHeapWakes, gB2LHeapSpares, gB2LHeapWorstNS;
static void clock_interval_to_deadline(uint32_t, int, uint64_t *d) { *d = 1; } enum { kMillisecondScale = 1 };
static void thread_call_enter_delayed(thread_call_t, uint64_t d) { NEED(d == 1); __atomic_store_n(&armed, 1, __ATOMIC_SEQ_CST); }
static void b2l_diag_record(const char *f, ...) { (void)f; records++; } static int proc_selfpid() { return 1; }
struct b2l_mali_bo { IOMemoryDescriptor *memory; uint64_t va, resident; };
struct ringed { const void *client; uint64_t jc, seq; };
struct B2LMali {
	IOLock runtime, queue, *runtimeLock, *queueLock; struct b2l_mali_bo *bos; uint64_t boBytes, boPeak, queueTail, queueHead, queuedSeq, doneSeq, queueFullWaits; struct { int pid; } first; ringed ring[B2L_JOB_QUEUE];
	IOBufferMemoryDescriptor *entry[PROGRAMS + 1]; bool stale[PROGRAMS + 1], tables;
	void lockRuntime() { IOLockLock(runtimeLock); }
	bool mapMemory(IOBufferMemoryDescriptor *m, uint64_t va, uint64_t n, bool) { NEED(runtimeLock->held && n == B2L_MALI_BO_HEAP_RESIDENT && !m->stand && entry[va] == NULL); for (int i = 0; i <= PROGRAMS; i++) NEED(entry[i] != m); entry[va] = m; tables = stale[va] = true; return true; }
	void unmapRange(uint64_t va, uint64_t n) { NEED(runtimeLock->held && n == B2L_MALI_BO_HEAP_RESIDENT && entry[va] != NULL); entry[va] = NULL; }
	void flushTables() { tables = false; } void flushRange(uint64_t va, uint64_t) { NEED(!tables); stale[va] = false; }
	IOReturn put(const void *client, uint64_t jc, uint64_t *seq) { NEED(queueLock->held && queueTail - queueHead < B2L_JOB_QUEUE); ring[queueTail++ % B2L_JOB_QUEUE] = { client, jc - 1, *seq = ++queuedSeq }; IOLockUnlock(queueLock); return 0; }
	bool heapWake(const void *client); void heapsRest(); IOReturn jobQueue(const void *client, uint64_t jc, uint64_t requirements, uint64_t *seq);
};
#include "glue.inc"
static B2LMali gpu; static struct b2l_mali_bo objects[PROGRAMS + 1]; static int clients[PROGRAMS + 1]; static volatile int over, drawing = PROGRAMS + 1; static uint64_t drawn[PROGRAMS + 1];
static void rest(uint64_t ns) { const uint64_t t = nowNS(); while (nowNS() - t < ns) yield(); }
static void *program(void *arg)
{
	const uintptr_t me = (uintptr_t)arg; uint32_t dice = 77 + (uint32_t)me * 991;
	for (int i = 0; i < CHAINS; i++) {
		uint64_t seq = 0; dice = dice * 1664525 + 1013904223;
		if (gpu.jobQueue(&clients[me], me + 1, 0, &seq) != 0) { __atomic_add_fetch(&refusals, 1, __ATOMIC_SEQ_CST); continue; }
		NEED(seq != 0);
		if ((dice >> 16) % 40 == 0 && me != 0) rest(((dice >> 20) % 5) * 100000);         /* longer than a heap keeps its memory, or not */
	}
	__atomic_sub_fetch(&drawing, 1, __ATOMIC_SEQ_CST);
	return NULL;
}
static void *runner(void *)
{
	for (;;) {
		IOLockLock(gpu.queueLock);
		if (gpu.queueHead == gpu.queueTail) { const bool end = __atomic_load_n(&drawing, __ATOMIC_SEQ_CST) == 0; IOLockUnlock(gpu.queueLock); if (end) return NULL; yield(); continue; }
		const ringed job = gpu.ring[gpu.queueHead++ % B2L_JOB_QUEUE];
		IOLockUnlock(gpu.queueLock);
		gpu.lockRuntime();
		IOBufferMemoryDescriptor *m = gpu.entry[job.jc];                /* the chain: geometry into it, pixels out of it */
		NEED(m != NULL && m == objects[job.jc].memory && m->prepared > 0 && !gpu.stale[job.jc] && !gpu.tables && objects[job.jc].resident == B2L_MALI_BO_HEAP_RESIDENT);
		m->owner = (int)job.jc; for (int i = 0; i < 50; i++) NEED(m->owner == (int)job.jc);
		drawn[job.jc]++;
		IOLockUnlock(gpu.runtimeLock);
		IOLockLock(gpu.queueLock); gpu.doneSeq = job.seq; IOLockUnlock(gpu.queueLock);
	}
}
static void *caller(void *)
{
	while (!over) { if (__atomic_exchange_n(&armed, 0, __ATOMIC_SEQ_CST)) { rest(100000); gpu.heapsRest(); } else yield(); }
	return NULL;
}
int main(void)
{
	pthread_t t[PROGRAMS + 1], r, c;
	pthread_mutex_init(&gpu.runtime.m, NULL); pthread_mutex_init(&gpu.queue.m, NULL); gpu.runtimeLock = &gpu.runtime; gpu.queueLock = &gpu.queue; gpu.bos = objects; gpu.first.pid = 500;
	gB2LHeapStand = (IOBufferMemoryDescriptor *)calloc(1, sizeof(IOBufferMemoryDescriptor)); gB2LHeapStand->count = 1; gB2LHeapStand->stand = true;
	for (int i = 0; i <= PROGRAMS; i++) { objects[i] = { b2l_pages_make(B2L_MALI_BO_HEAP_RESIDENT), (uint64_t)i, B2L_MALI_BO_HEAP_RESIDENT }; gpu.entry[i] = objects[i].memory; gpu.boBytes += B2L_MALI_BO_HEAP_RESIDENT; NEED(b2l_heap_add(gB2LHeaps, &clients[i], (uint32_t)i + 1, 500 + i, nowNS())); }
	pthread_create(&r, NULL, runner, NULL); pthread_create(&c, NULL, caller, NULL);
	for (uintptr_t i = 0; i <= PROGRAMS; i++) pthread_create(&t[i], NULL, program, (void *)i);
	for (int i = 0; i <= PROGRAMS; i++) pthread_join(t[i], NULL);
	pthread_join(r, NULL);
	for (int i = 0; i <= PROGRAMS; i++) NEED(drawn[i] == CHAINS);
	NEED(refusals == 0 && gB2LHeapWakes > 20 && gB2LHeapSpares > 0 && objects[0].resident == B2L_MALI_BO_HEAP_RESIDENT);
	/* left alone they all give it back, but for the display's; one piece stays ready, the call does not come again, and nothing is lost */
	for (int i = 0; i < 400 && __atomic_load_n(&gB2LHeapArmed, __ATOMIC_SEQ_CST); i++) rest(1000000);
	over = 1; pthread_join(c, NULL);
	NEED(!gB2LHeapArmed && gB2LHeapSpare != NULL && pieces == 2 && gpu.boBytes == B2L_MALI_BO_HEAP_RESIDENT && gB2LHeapStand->prepared == PROGRAMS && gB2LHeapRests == gB2LHeapWakes + PROGRAMS);
	/* no memory to be had: the chain is refused and not run without; and it goes once there is some */
	uint64_t seq = 0; b2l_pages_drop(gB2LHeapSpare); gB2LHeapSpare = NULL; noMemory = 1; NEED(gpu.jobQueue(&clients[1], 2, 0, &seq) == kIOReturnNoMemory && gpu.queueHead == gpu.queueTail && seq == 0);
	noMemory = 0; NEED(gpu.jobQueue(&clients[1], 2, 0, &seq) == 0 && gpu.entry[1] == objects[1].memory && objects[1].resident != 0 && gB2LHeapArmed && armed);
	printf("ok %d %d\n", (int)gB2LHeapWakes, wired);
	return 0;
}
"""
BROKEN_RULES = [("h[i].seq <= done && ", ""), ("h[i].asleep = true;\n\t\t\treturn (int)i;", "return (int)i;"), (" && h->pid != display", ""), ("now >= h[i].used_ns && ", ""), ("\tif (b2l_heap_asleep(h, client) >= 0) {\n\t\treturn false;\n\t}\n", ""),
                ("\t\t\th[i].asleep = false;\n", ""), ("\t\t\th[i].seq = 0;\n", "")]
BROKEN_GLUE = [("\t\tflushTables();\n", ""), ("\t\tflushRange(bo->va, B2L_MALI_BO_HEAP_RESIDENT);\n", ""), ("\t\tbo->memory = memory;\n\t\tmemory = NULL;", "\t\tmemory = NULL;"), ("\t\tboBytes += bo->resident;\n", ""),
               ("\t\tunmapRange(bo->va, bo->resident);\n", ""), ("\t\t(void)gB2LHeapStand->prepare();\n", ""), ("\t\tif (!heapWake(client)) {\n\t\t\treturn kIOReturnNoMemory;\n\t\t}\n", "\t\tIOLockLock(queueLock);\n\t\tbreak;\n"),
               ("\t\tgB2LHeaps[which].asleep = false;\n", ""), ("\t\tb2l_pages_drop(drop[i]);\n", ""), ("\tgB2LHeapSpare = NULL;\n\tgB2LHeapSpares", "\tgB2LHeapSpares"), ("\t\tgB2LHeapArmed = true;\n", ""),
               ("\t\tif (which < 0) {                /* all", "\t\tif (false) {                /* all")]


def run(source, rules, glue=None):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_heap_rest.h").write_text(rules, encoding="utf-8")
        name = "t.c" if glue is None else "t.cpp"
        if glue is not None:
            (d / "glue.inc").write_text(glue, encoding="utf-8")
        (d / name).write_text(source, encoding="utf-8")
        tool = ["cc", "-std=gnu11"] if glue is None else ["c++", "-std=gnu++17", "-Wno-unused-parameter", "-Wno-missing-field-initializers"]
        subprocess.run(tool + ["-O1", "-Wall", "-Wextra", "-I", str(d), str(d / name), "-o", str(d / "t")] + ([] if glue is None else ["-lpthread"]), check=True)
        try:
            return subprocess.run([str(d / "t")], capture_output=True, text=True, errors="replace", timeout=30)
        except subprocess.TimeoutExpired:
            return subprocess.CompletedProcess([], 99, "it hangs", "")


FAST = RULES.replace("4000000000ull", "150000ull")
assert FAST != RULES
GLUE_FAST = GLUE
r = run(RULE_TEST, RULES)
assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
for old, new in BROKEN_RULES:
    assert RULES.count(old) == 1, (RULES.count(old), old)
    assert run(RULE_TEST, RULES.replace(old, new)).returncode != 0, f"not noticed: {old!r}"
r = run(STRESS, FAST, GLUE_FAST)
assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
said = r.stdout.strip()
for old, new in BROKEN_GLUE:
    assert GLUE.count(old) >= 1, (GLUE.count(old), old)
    assert run(STRESS, FAST, GLUE.replace(old, new)).returncode != 0, f"not noticed: {old!r}"
# the places in the driver: an object at rest is dropped without touching the tables, and is forgotten; the queue asks for its client
drop = function("B2LMali::boDrop")
assert drop.index("if (bo->resident != 0) {") < drop.index("unmapRange(") < drop.index("b2l_heap_gone(")
assert "owner->jobQueue(this, " in DRIVER and re.search(r"if \(asyncJobs && heaps != 0\)", DRIVER)
print(f"test_heap_rest: {said}; {len(BROKEN_RULES) + len(BROKEN_GLUE)} broken variants noticed: PASS")
