#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: after a fault the GPU is reset. A reset that does not work turns the cores off, and the next job resets
first, instead of running jobs that never end on a GPU that is not there. A short wait (an address space command) looks
before it sleeps. An evicted mapping goes with the flush that drops it, and the queue's longest is kept until it is said.
Round 164: the whole block goes without power in the dark. Its registers stop this test, as they stop the phone, until it has it back;
the next job finds a GPU that was reset; a block that does not come back is no GPU, and is asked for again at each job."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
s = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text()


def function(name, kind):
    at = s.index("\nB2LMali::" + name + "(")
    return kind + s[at:s.index("\n}\n", at) + 3]


evict = function("evictSlot", "void")
assert "flushRange(va, bytes);" in evict and "b2l_mali_flush_region" not in evict
submit, chain = function("submit", "IOReturn"), function("jobSubmit", "IOReturn")
assert submit.count("recover();") == 1 and chain.count("recover();") == 2      # its own, and round 177 one behind it
assert "b2l_mali_soft_reset" not in submit + chain
queue = function("queueMain", "void")
at = queue.index("if (note) {")
assert queue.count("self->queueMax = ") == 1 and "self->queueMax = self->firstPassed = self->firstBefore = 0;" in queue[at:queue.index("}", at)]
# a new object's pages are found, wired and cleaned before the GPU's lock is taken
at = s.index("\nB2LMaliUserClient::externalMethod(")
call = s[at:s.index("\n}\n", at)]
assert call.index("made = owner->boPagesMake(") < call.index("externalMethodLocked(selector, args, &made)") and "lockRuntime" not in call
assert call.index("externalMethodLocked(") < call.index("made->complete();") < call.index("made->release();")
create = function("boCreate", "IOReturn")
assert "flush_dcache64" not in create and create.count("*made = NULL;") == 1
assert create.index("mapMemory(memory, base, resident, exec)") < create.index("*made = NULL;"), "taken once nothing can fail any more"
REST = s[s.index('static volatile bool gB2LGpuBlockRest;'):s.index('bool\nB2LMali::blockPower(')] + s[s.index('#define B2L_GPU_BLOCK_IDLE_NS'):s.index('/* The registers of b2l_gpu_power.h: five places')]
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include "b2l_mali_core.h"
typedef uint64_t IOByteCount;
#define B2L_MALI_VA_LOG2 48
static bool dead, locked, comes_back = true, goes = true; static unsigned offs, ons, said_;
static uint32_t reg[0x4000 / 4]; static uint64_t clock_us; static unsigned delays, resets, busy_looks;
static bool resets_work = true, power_works = true, too_deep, cleaned; static unsigned hards, cleans; static uint32_t still_ms;
static uint32_t b2l_fb_still_ms() { return still_ms; }
static int PE_parse_boot_argn(const char *, void *, int) { return 0; }
#define NSEC_PER_MSEC 1000000ull
static uint32_t rd(void *, uint32_t o)
{
	clock_us++;
	assert(!dead);
	if (o == B2L_MALI_AS0 + B2L_MALI_AS_STATUS && busy_looks) { busy_looks--; return B2L_MALI_AS_ACTIVE; }
	return reg[o / 4];
}
static void wr(void *, uint32_t o, uint32_t v)
{
	assert(!dead);
	if (o == B2L_MALI_GPU_COMMAND && v == B2L_MALI_CMD_SOFT_RESET) {
		resets++;
		reg[B2L_MALI_L2_READY / 4] = reg[B2L_MALI_TILER_READY / 4] = reg[B2L_MALI_SHADER_READY / 4] = 0;
		if (resets_work && !too_deep) { reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] |= B2L_MALI_IRQ_RESET_DONE; }
		reg[B2L_MALI_L2_MMU_CONFIG / 4] = 0x00c3f0a5; reg[B2L_MALI_COHERENCY_ENABLE / 4] = 0;
		return;
	}
	if (o == B2L_MALI_GPU_COMMAND && v == B2L_MALI_CMD_HARD_RESET) {
		hards++;
		if (resets_work) { reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] |= B2L_MALI_IRQ_RESET_DONE; too_deep = false; }
		return;
	}
	if (o == B2L_MALI_GPU_COMMAND && v == B2L_MALI_CMD_CLEAN_INV_CACHES) { cleans++; cleaned = true; reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] |= B2L_MALI_IRQ_CLEAN_CACHES_DONE; return; }
	if (o == B2L_MALI_SHADER_PWROFF) { if (v != 0 && resets_work && power_works) { assert(cleaned); } cleaned = false; reg[B2L_MALI_SHADER_READY / 4] &= ~v; }
	if (o == B2L_MALI_GPU_IRQ_CLEAR) { reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_L2_PWRON && power_works) { reg[B2L_MALI_L2_READY / 4] = v; }
	if (o == B2L_MALI_TILER_PWRON) { reg[B2L_MALI_TILER_READY / 4] = v; }
	if (o == B2L_MALI_SHADER_PWRON) { reg[B2L_MALI_SHADER_READY / 4] = v; }
	if (o == B2L_MALI_L2_PWROFF) { reg[B2L_MALI_L2_READY / 4] = 0; }
	reg[o / 4] = v;
}
static void wait_(void *, uint32_t us) { delays++; clock_us += us > 60 ? us : 60; }     /* a sleep takes longer than asked */
static uint64_t now(void *) { return clock_us; }
static void b2l_diag_record(const char *, ...) { said_++; }
/* b2l_gpu_power.h has a test of its own (test_gpu_power.py) */
struct b2l_gpu_power { bool off; };
struct b2l_gp_io { void *ctx; void *read, *write, *monitor, *delay; };
enum b2l_gp_end { B2L_GP_OFF, B2L_GP_REFUSED, B2L_GP_ON_AGAIN, B2L_GP_LOST };
static void *gpuBlockRead, *gpuBlockWrite, *gpuBlockMonitor, *gpuBlockDelay;
static bool b2l_gp_on(struct b2l_gpu_power *p, const struct b2l_gp_io *)
{
	assert(locked && p->off == dead);
	if (!p->off) { return true; }
	ons++; clock_us += 1200;
	if (!comes_back) { return false; }
	for (uint32_t &r : reg) { r = 0x5a5a5a5a; }              /* it has forgotten everything */
	reg[B2L_MALI_ID / 4] = B2L_MALI_GPU_ID; reg[B2L_MALI_AS0 / 4 + B2L_MALI_AS_STATUS / 4] = 0;
	reg[B2L_MALI_L2_PRESENT / 4] = 1; reg[B2L_MALI_TILER_PRESENT / 4] = 1; reg[B2L_MALI_SHADER_PRESENT / 4] = 0xfff;
	return p->off = dead = false, true;
}
static enum b2l_gp_end b2l_gp_off(struct b2l_gpu_power *p, const struct b2l_gp_io *)
{
	assert(locked && !p->off && !dead && !reg[B2L_MALI_L2_READY / 4] && !reg[B2L_MALI_JOB_IRQ_MASK / 4]); offs++;
	if (!goes) { return B2L_GP_REFUSED; }
	return p->off = dead = true, B2L_GP_OFF;
}
typedef int IOLock;
#define NSEC_PER_SEC 1000000000ull
static void IOLockUnlock(IOLock *) { assert(locked); locked = false; }
static void IOSleep(unsigned ms) { clock_us += ms * 1000; }
static void IODelay(unsigned us) { clock_us += us; }
static unsigned pictures; static void b2l_cpu_picture_begins() { pictures++; }       /* round 171: test_clusters.py */
struct B2LMali {
	struct b2l_mali_io io = { nullptr, rd, wr, wait_, now, nullptr };
	struct { uint64_t tables_pa; } pt = { 0x100000 };
	bool coresOn = false, resetNeeded = false, clockChecked = true, acpmReady = false;
	uint32_t gpuRateKHz = 0, gpuBaseKHz = 0, gpuBoostKHz = 0; uint64_t powerUps = 0, powerUpNS = 0;
	static uint64_t nowNS() { return clock_us * 1000; }
	void gpuClock(bool) {}
	void measureClock() {}
	bool memoryLow = false; unsigned memoryUps = 0; void stillChange(bool rest) { assert(!rest); memoryLow = false; memoryUps++; }
	bool coresUp();
	void coresOff();
	bool shadersRest = false; bool shadersBack() { return true; }     /* round 177: tests/test_gpu_car_rest.py */
	void recover();
	/* round 164 */
	struct b2l_gpu_power block = {};
	bool panelSleeps = false, selfTestPassed = true; void *base = this; uint64_t lastJobNS = 0; IOLock *runtimeLock = nullptr;
	void lockRuntime() { assert(!locked); locked = true; }
	bool blockPower(bool on);
	void blockRests();
	bool blockTrial();
};
static uint64_t gB2LGpuOnNS, gB2LGpuOnSince; static uint32_t gB2LGpuRecovered;
''' + REST + function("blockPower", "bool") + function("blockRests", "void") + function("blockTrial", "bool") + function("coresOff", "void") + function("coresUp", "bool") + function("recover", "void") + r'''
int main()
{
	B2LMali m;
	reg[B2L_MALI_L2_PRESENT / 4] = 1; reg[B2L_MALI_TILER_PRESENT / 4] = 1; reg[B2L_MALI_SHADER_PRESENT / 4] = 0xfff;
	m.memoryLow = true;                                     /* round 151: the memory is up before the first job, and before one that finds the cores on */
	assert(m.coresUp() && m.coresOn && resets == 0 && m.memoryUps == 1 && pictures == 1);
	m.memoryLow = true; assert(m.coresUp() && m.memoryUps == 2 && pictures == 1);
	/* a fault, a reset that works: ready for the next job */
	m.recover(); assert(m.coresOn && resets == 1 && reg[B2L_MALI_SHADER_READY / 4] == 0xfff);
	assert(m.coresUp() && resets == 1);
	/* one that does not: off, and "not ready" is said for as long as it does not work, soon each time */
	resets_work = false; { const uint64_t since = gB2LGpuOnSince, on = gB2LGpuOnNS; m.recover(); assert(since && !gB2LGpuOnSince && gB2LGpuOnNS - on == clock_us * 1000 - since && gB2LGpuRecovered == 2); }
	assert(!m.coresOn && resets == 2);
	const uint64_t before = clock_us;
	assert(!m.coresUp() && !m.coresOn && resets == 3 && clock_us - before < 800000);
	resets_work = true; assert(m.coresUp() && m.coresOn && resets == 4);
	assert(m.coresUp() && resets == 4);
	assert(reg[B2L_MALI_L2_MMU_CONFIG / 4] == 0x00c000a5 && reg[B2L_MALI_COHERENCY_ENABLE / 4] == 31);
	/* round 171: one too deep for the soft reset comes back with the hard one */
	{ const unsigned r = resets, h = hards; too_deep = true; m.recover(); assert(m.coresOn && resets == r + 1 && hards == h + 1); resets = r; }
	/* the reset works and the cores do not come back: the same */
	power_works = false; m.recover(); assert(!m.coresOn && resets == 5);
	assert(!m.coresUp() && resets == 6);
	power_works = true; assert(m.coresUp());
	/* a command that ends in a few microseconds is not slept over; one that takes long is */
	delays = 0; busy_looks = 3;
	assert(b2l_mali_flush_region(&m.io, 0, B2L_MALI_VA_LOG2) && delays == 0);
	busy_looks = 30; assert(b2l_mali_flush_region(&m.io, 0, B2L_MALI_VA_LOG2) && delays > 0);
	assert(!b2l_mali_wait(&m.io, B2L_MALI_GPU_IRQ_RAWSTAT, 1u << 30, 1u << 30, 1000));
	/* round 164: nothing before it was tried; then in the dark, two seconds after the last job, its cores off */
	resets_work = power_works = true; busy_looks = 0;
	const auto rest = [&] { m.blockRests(); assert(!locked); };
	const auto up = [&] { m.lockRuntime(); const bool ok = m.coresUp(); IOLockUnlock(nullptr); return ok; };
	const auto idle = [&] { b2l_mali_power_off(&m.io); m.coresOff(); reg[B2L_MALI_L2_READY / 4] = 0; m.lastJobNS = m.nowNS(); };
	assert(up()); idle();
	m.panelSleeps = true; clock_us += 5000000; rest(); assert(offs == 0);
	resets = 0; assert(m.blockTrial() && !locked && offs == 3 && ons == 3 && resets == 3 && !dead && !m.coresOn && gB2LGpuBlockRest);
	reg[B2L_MALI_L2_READY / 4] = 0;
	m.lastJobNS = m.nowNS(); clock_us += 1900000; rest(); assert(offs == 3);
	m.panelSleeps = false; clock_us += 200000; rest(); assert(offs == 3);
	still_ms = 1900; rest(); assert(offs == 3);             /* lit: a picture that stands for two seconds as well */
	still_ms = 2100; rest(); assert(offs == 4 && dead); still_ms = 0; assert(up() && !dead); idle(); clock_us += 2100000; rest(); assert(offs == 4); offs = ons = resets = 3;
	m.panelSleeps = true; rest(); assert(offs == 4 && dead); rest(); assert(offs == 4);
	assert(up() && !dead && ons == 4 && resets == 4 && m.coresOn && reg[B2L_MALI_SHADER_READY / 4] == 0xfff);
	clock_us += 5000000; rest(); assert(offs == 4);         /* with the cores on it stays */
	idle(); clock_us += 5000000; rest(); assert(offs == 5 && dead);
	/* it does not come back: no job, and it is asked for at each; then it does */
	comes_back = false; assert(!up() && !m.coresOn && ons == 7 && dead); assert(!up() && ons == 10);
	comes_back = true; assert(up() && m.coresOn && !dead && resets == 5);
	/* the monitor says no: never again */
	idle(); goes = false; clock_us += 5000000; rest(); assert(offs == 6 && !dead && !gB2LGpuBlockRest); rest(); assert(offs == 6);
	assert(up() && resets == 6);
	idle(); assert(!m.blockTrial() && !dead && !gB2LGpuBlockRest && !locked);
	puts("the GPU after a fault: ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.cpp", Path(d) / "t"
    c.write_text(SRC)
    subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-missing-field-initializers",
                    "-fsanitize=address,undefined", "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
