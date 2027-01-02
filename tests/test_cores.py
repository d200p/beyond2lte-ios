#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 149: the four larger processors down in the dark. B2LCPU's own functions, with XNU's part played as XNU does it
(quiesceCPU on the processor that goes, the wait for its token, startCPU on another, initCPU on the one that is back) against
a monitor and a power controller of the test's own. What is wrong with each order is told by the model, not by the code."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "xnu-overlay/iokit/Kernel/arm"
source = (HERE / "B2LCPU.cpp").read_text(encoding="utf-8")


def part(first, last):
    at = source.index(first)
    return source[at:source.index(last, at)]


CODE = {
    "state": part("/*\n * Round 149. A processor is put down by XNU's own way", "/*\n * Round 151: without power whenever they wait"),
    "init": part("void B2LCPU::initCPU(bool boot)", "\nkern_return_t B2LCPU::startCPU("),
    "start": part("kern_return_t B2LCPU::startCPU(", "\n/* One that XNU put down"),
    "again": part("kern_return_t B2LCPU::startAgain(", "\nvoid B2LCPU::signalCPU("),
    "quiesce": part("void B2LCPU::quiesceCPU(void)", "\nvoid B2LCPU::haltCPU"),
    "rest": part('extern "C" bool b2l_chip_rest(bool on)', "/* Of the last of them"),
}
PRE = r'''
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "b2l_idle_down.h"
#include "b2l_chip_rest.h"
typedef int kern_return_t; typedef uint64_t vm_offset_t; typedef int IOLock; typedef uint64_t vm_size_t;
#define KERN_SUCCESS 0
#define MAX_CPUS 8u
#define NSEC_PER_MSEC 1000000ull
#define REASON_CLPC_SYSTEM 5
enum { CPU_BOOTED, CPU_DOWN };
enum { kIOCPUStateUninitalized = 1, kIOCPUStateRunning = 3 };
enum { B2L_SECONDARY_TARGET_WORD = 5, B2L_SECONDARY_STAGE_WORD = 6, B2L_SECONDARY_IDENTITY_WORD = 16 };
/* a processor whose power went, and a kernel that stopped, both end up where they were started from */
enum { WENT_ON, GONE, STOPPED };
#ifdef _WIN32
static void *place[5];
#define MARK() __builtin_setjmp(place)
#define BACK() __builtin_longjmp(place, 1)
#else
#include <setjmp.h>
static jmp_buf place;
#define MARK() _setjmp(place)
#define BACK() _longjmp(place, 1)
#endif
static int outcome; static char why[512];
/* (a function of its own, with nothing in registers that it needs afterwards) */
template <typename F> __attribute__((noinline)) static int how_ends(F what) { outcome = WENT_ON; if (MARK() == 0) what(); return outcome; }
#define HOW(x) how_ends([=] { x; })
[[noreturn]] static void leave(int how) { outcome = how; BACK(); }
[[noreturn]] static void panic(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(why, sizeof(why), f, a); va_end(a); leave(STOPPED); }
static uint64_t now = 1000; static unsigned running;
static int cpu_number() { return (int)running; }
static uint64_t mach_absolute_time() { return now; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *n) { *n = t; }
static void nanoseconds_to_deadline(uint64_t n, uint64_t *d) { *d = now + n; }
static char log_text[8192]; static size_t log_n;
extern "C" void b2l_diag_record(const char *f, ...) { char b[600]; va_list a; va_start(a, f); int n = vsnprintf(b, sizeof(b), f, a); va_end(a); assert(n > 0 && n < 512 && b[n - 1] == '\n' && log_n + (size_t)n < sizeof(log_text)); memcpy(log_text + log_n, b, (size_t)n + 1); log_n += (size_t)n; }
extern "C" void b2l_early_trace(const char *, ...) {}
static IOLock lock_; static bool lock_held; static IOLock *IOLockAlloc() { return &lock_; }
static void IOLockLock(IOLock *) { assert(!lock_held); lock_held = true; } static void IOLockUnlock(IOLock *) { assert(lock_held); lock_held = false; }

/* the chip: what has power, and what the power controller was told */
static struct registers {
	uint32_t at[64], v[64]; unsigned n;
	uint32_t &operator[](uint32_t a) { for (unsigned i = 0; i < n; i++) if (at[i] == a) return v[i]; assert(n < 64); at[n] = a; v[n] = 0; return v[n++]; }
	void clear() { n = 0; } unsigned size() const { return n; }
} regs; static uint32_t power = 0xff, keeps, late; static uint64_t off_at[8];
static uint32_t told_off[8];
static bool part_told, part_keeps; static uint64_t part_off_at; static uint32_t part_late = 2500000;
static bool part_on() { return !part_told || part_keeps || now < part_off_at + part_late; }
static uint64_t secondary_page_words[64]; static volatile unsigned long long *secondary_page = (volatile unsigned long long *)secondary_page_words;
static uint64_t secondary_pa = 0x90850000; static bool pristine = true;
static uint32_t chipRead(uint32_t at)
{
	for (unsigned c = 0; c < 8; c++) if (at == 0x15860000u + b2l_core_at[c] + 4) {
		const bool on = (power >> c & 1) || (keeps >> c & 1) || now < off_at[c] + late;
		return 0x10u | on;
	}
	if (at == 0x15861604) return 0x10u | part_on();
	return regs[at];
}
static void chipWrite(uint32_t at, uint32_t v)
{
	if (at == 0x1587010c) { regs[0x15870108] &= ~v; return; }        /* what is written is cleared */
	if (at == 0x1587020c) { regs[0x15870208] &= ~v; return; }
	regs[at] = v;
}
extern "C" vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t n) { assert(n == 0x4000); return pa; }
static bool b2l_secondary_template(const volatile unsigned long long *) { return pristine; }
extern "C" { bool b2l_prepare_cpu_start(unsigned); void b2l_secondary_entry(void) {} void b2l_send_self_ipi(void); void b2l_cpu_sleep_path(void); uint64_t b2l_smp_progress(unsigned) { return 0; } }
static vm_offset_t ml_static_vtop(vm_offset_t) { return 0x80104000; }
static uint32_t prepared, ipis, token, events_down, events_up;
bool b2l_prepare_cpu_start(unsigned c) { prepared |= 1u << c; return true; }
void b2l_send_self_ipi(void) { ipis |= 1u << running; }
void b2l_cpu_sleep_path(void) { token |= 1u << running; }
static void ml_broadcast_cpu_event(int e, unsigned c) { assert(c == running); (e == CPU_DOWN ? events_down : events_up) |= 1u << c; }
static void IODelay(unsigned us) { now += us * 1000ull; }
static int b2l_cpu_firmware_id(unsigned c) { return c < 6 ? (int)c : 0x100 + (int)c - 6; }
static int b2l_cpu_from_identity(uint64_t, uint64_t) { return (int)running; } static bool b2l_cpu_midr_matches(unsigned, uint64_t) { return true; }
static void startupContext(const char *, unsigned, bool) {}
static unsigned registered_cpus = 8;
static int refuse_on, refuse_off; static unsigned calls_on;
/* CPU_ON: only for one whose power the monitor has taken, with what it reads written out for it */
static int32_t b2l_cpu_on(uint64_t id, uint64_t entry, uint64_t)
{
	const unsigned c = id < 0x100 ? (unsigned)id : (unsigned)id - 0x100 + 6;
	calls_on++;
	assert(entry == secondary_pa && (prepared >> c & 1));
	if (refuse_on) return refuse_on;
	if (now < off_at[c] + late / 2) return -4;                      /* still on its way out */
	assert(!(c >= 6 && part_told && part_on()));                    /* "cpu 6 failed to come online": boot 203 */
	if (c >= 6) part_told = false;
	assert(!(power >> c & 1)); power |= 1u << c; prepared &= ~(1u << c);
	return 0;
}
static void sched_perfcontrol_update_powered_cores(uint64_t mask, int reason, uint32_t flags);
static void IOSleep(unsigned ms);
typedef int boolean_t; enum { FALSE, TRUE };
static boolean_t ml_set_interrupts_enabled(boolean_t) { return TRUE; }
static vm_offset_t idle_mct = 1; static bool b2l_idle_ready(unsigned) { return true; } static bool idleTimerWorks(unsigned) { return true; }
class B2LCPU {
	unsigned id; unsigned cpuInitialized = 0; bool startedBefore = false; kern_return_t startAgain(unsigned, vm_offset_t);
public:
	int state = 0;
	explicit B2LCPU(unsigned i) : id(i) {} unsigned getCPUNumber() { return id; } void setCPUState(int s) { state = s; }
	void initCPU(bool boot); kern_return_t startCPU(vm_offset_t, vm_offset_t); void quiesceCPU(void);
};
'''
POST = r'''
static B2LCPU *cpus[8];
/* XNU, as osfmk/kern/machine.c and sched_prim.c do it: new ones first, then the ones to put down, one after the other */
static uint64_t asked = 0xff, online = 0xff; static unsigned asks;
static void sched_perfcontrol_update_powered_cores(uint64_t mask, int reason, uint32_t flags) { assert(reason == REASON_CLPC_SYSTEM && flags == 0); asked = mask; asks++; }
static void xnu()
{
	for (unsigned c = 0; c < 8; c++) if ((asked >> c & 1) && !(online >> c & 1)) {
		running = 0; cpus[c]->startCPU(0, 0);
		assert(power >> c & 1);
		running = c; ipis &= ~(1u << c); events_up &= ~(1u << c); cpus[c]->initCPU(false);
		assert((ipis >> c & 1) && (events_up >> c & 1) && cpus[c]->state == kIOCPUStateRunning);
		online |= 1u << c;
	}
	for (unsigned c = 0; c < 8; c++) if (!(asked >> c & 1) && (online >> c & 1)) {
		running = c; token = events_down = 0;
		const int how = HOW(cpus[c]->quiesceCPU());
		assert(how == GONE && token == 1u << c && events_down == 1u << c);        /* cpu_exit_wait() */
		online &= ~(uint64_t)(1u << c);
	}
	running = 0;
}
static bool scheduler_stuck;
static bool busy;      /* the governor has work for them as soon as they are gone */
static int governor;   /* what it wants at every look, whoever waits: 1 all of them, -1 fewer */
static void IOSleep(unsigned ms) { now += ms * 1000000ull; if (!scheduler_stuck) xnu(); if (busy && ms == 1000) { b2l_cores_want(false); xnu(); } if (governor && !lock_held) { b2l_cores_want(governor < 0); xnu(); } }   /* (it waits for the lock) */

static void header()
{
	/* the words of one processor and only its bits of the shared ones */
	for (unsigned c = 0; c < 8; c++) {
		regs.clear(); regs[0x15870200] = 0xa5000000u; regs[0x15870108] = 0xffffffffu; regs[0x15870208] = 0xffffffffu;
		const uint32_t en = 0x15860000u + b2l_core_at[c] + 0x44; regs[en] = 0xf0f0f0f0u & ~8u;
		b2l_core_going(&cores_io, c);
		assert(regs[0x15860860 + 4 * c] == 1 && regs[0x15870200] == (0xa5000000u | 1u << c) && regs[en] == (0xf0f0f0f0u | 8u));
		assert(regs[0x15870108] == ~(1u << c | 1u << (c + 8)) && regs[0x15870208] == 0xffffffffu && regs.size() == 5);
		b2l_core_back(&cores_io, c);
		assert(regs[0x15860860 + 4 * c] == 0 && regs[0x15870200] == 0xa5000000u && regs[en] == (0xf0f0f0f0u & ~8u) && regs[0x15870208] == ~(1u << c));
	}
	/* when: after a while with nothing to do, back at once, and a longer while when they were hardly gone */
	b2l_cores_rule r = {};
	for (unsigned i = 0; i + 1 < B2L_CORES_QUIET; i++) assert(!b2l_cores_step(&r, true));
	assert(!b2l_cores_step(&r, false));                                    /* once more from the start */
	for (unsigned i = 0; i + 1 < B2L_CORES_QUIET; i++) assert(!b2l_cores_step(&r, true));
	assert(b2l_cores_step(&r, true) && b2l_cores_step(&r, true) && !b2l_cores_step(&r, false));
	unsigned n = 1; while (!b2l_cores_step(&r, true)) n++;
	assert(n == 2 * B2L_CORES_QUIET);
	for (unsigned k = 0; k < 9; k++) { assert(!b2l_cores_step(&r, false)); n = 1; while (!b2l_cores_step(&r, true)) n++; assert(n <= B2L_CORES_WAIT_MOST); }
	assert(n == B2L_CORES_WAIT_MOST);
	for (unsigned i = 0; i < B2L_CORES_SHORT; i++) assert(b2l_cores_step(&r, true));
	assert(!b2l_cores_step(&r, false)); n = 1; while (!b2l_cores_step(&r, true)) n++;
	assert(n == B2L_CORES_QUIET);
}
static bool said(const char *t) { return strstr(log_text, t) != NULL; }
int main()
{
	header(); regs.clear();
	static B2LCPU all[8] = { B2LCPU(0), B2LCPU(1), B2LCPU(2), B2LCPU(3), B2LCPU(4), B2LCPU(5), B2LCPU(6), B2LCPU(7) };
	for (unsigned c = 0; c < 8; c++) cpus[c] = &all[c];
	for (unsigned c = 0; c < 8; c++) { running = c; cpus[c]->initCPU(true); }
	running = 0;
	int how = HOW(cpus[4]->initCPU(true)); assert(how == STOPPED);
	/* before the trial nobody goes */
	b2l_cores_want(true); assert(asks == 0);
	/* a start that is not as it was at boot, and a power controller that is another one: nobody goes either */
	assert(!b2l_cores_trial() && asks == 0 && said("not as it was at boot")); secondary_page[B2L_SECONDARY_TARGET_WORD] = 0x80104000;
	pristine = false; assert(!b2l_cores_trial() && asks == 0); pristine = true;
	power = 0x0f; assert(!b2l_cores_trial() && asks == 0); power = 0xff;
	late = 3000; log_n = 0;
	assert(b2l_cores_trial() && asks == 6 && online == 0xff && power == 0xff && said("gone and back three times") && said("power while they were down: 0xf, seen 3 times of 3\n"));
	/* work that wants them back before the look: nothing is said of their power (boot 202 said "NOT TAKEN AWAY" of processors that ran) */
	busy = true; log_n = 0; asks = 0; assert(b2l_cores_trial() && asks == 6 && said("down: 0x0, seen 0 times of 3 (work had them back") && !said("NOT TAKEN")); busy = false;
	assert(cores_kept_power == 0 && cores_gone == 0 && regs[0x15870200] == 0);
	/* the same thing asked for twice is asked of XNU once; the boot processor and the little ones never go */
	asks = 0; b2l_cores_want(true); b2l_cores_want(true); assert(asks == 1); xnu(); assert(online == 0x0f && power == 0x0f && cores_gone == 0xf0);
	assert(regs[0x15870200] == 0xf0 && regs[0x15860870] == 1);
	b2l_cores_want(false); xnu(); assert(online == 0xff && cores_gone == 0 && regs[0x15860870] == 0);
	/* one whose power is not taken comes back all the same, and is told of */
	keeps = 0x40; b2l_cores_want(true); xnu(); now += 1000000; b2l_cores_want(false); xnu(); assert(online == 0xff && cores_kept_power == 0x40); keeps = 0;
	/* gone for a moment only: the monitor is not done with it yet, and is asked again */
	late = 5000000; b2l_cores_want(true); xnu(); calls_on = 0; b2l_cores_want(false); xnu(); assert(online == 0xff && calls_on > 4); late = 3000;
	/* a monitor that says no stops the phone with the number, it does not hang */
	b2l_cores_want(true); xnu(); refuse_on = -3; b2l_cores_want(false); how = HOW(xnu()); assert(how == STOPPED && strstr(why, "(-3)")); refuse_on = 0; xnu();
	refuse_off = -3; running = 5; how = HOW(cpus[5]->quiesceCPU()); assert(how == STOPPED && strstr(why, "CPU5")); refuse_off = 0;
	for (unsigned c = 0; c < 4; c++) { running = c; how = HOW(cpus[c]->quiesceCPU()); assert(how == STOPPED); }
	xnu(); b2l_cores_want(false); online = power = 0xff; cores_gone = 0; chip.down = 0; cores_wanted = B2L_CORES_ALL;
	/* round 177, while the chip may rest: the last of the two big ones takes their shared part along, and the first one back gives it its clocks */
	static uint32_t clocks; cores_big_clocks = &clocks; chip.armed = true;
	b2l_cores_want(true); xnu(); assert(power == 0x0f && (told_off[6] == 0x1010000) + (told_off[7] == 0x1010000) == 1 && told_off[4] == 0x10000 && told_off[5] == 0x10000 && clocks == 0);
	chip.armed = false; b2l_cores_want(false); xnu(); assert(online == 0xff && clocks == 0xffffffff && !cores_big_off && chip.down == 0);
	clocks = 0; b2l_cores_want(true); xnu(); assert(told_off[6] == 0x10000 && told_off[7] == 0x10000); b2l_cores_want(false); xnu(); assert(clocks == 0 && online == 0xff);
	/* round 183: the phone's sleep takes them with their shared part while the governor wants them all, four times a second (boot 203) */
	idle_cpus[1].allowed = idle_cpus[2].allowed = idle_cpus[3].allowed = 1;
	for (governor = -1; governor <= 1; governor++) {
		log_n = 0; log_text[0] = 0;
		assert(b2l_chip_rest(true));
		assert(online == 0x0f && !part_on() && cores_deep && b2l_cores_big_away() && idle_cpus[0].allowed && log_n == 0);
		assert(b2l_cores_big_block() == 0 && !lock_held);
		b2l_cores_want(false); xnu(); assert(online == 0x0f && cores_owed);     /* the panel, a moment before the sleep is over */
		(void)b2l_chip_rest(false); xnu();
		assert(online == 0xff && !cores_deep && !idle_cpus[0].allowed && !chip.armed && !cores_lost && !cores_held && !cores_stay);
		assert(b2l_cores_big_block() == 1 && lock_held); b2l_cores_big_block_end(); assert(!lock_held);
	}
	governor = 0;
	/* nobody wanted them: they stay where they are, and who wants them later has them, the shared part off or still on its way */
	assert(b2l_chip_rest(true)); (void)b2l_chip_rest(false); xnu(); assert(online == 0x0f && cores_deep); b2l_cores_want(false); xnu(); assert(online == 0xff && !cores_deep);
	chip.armed = true; b2l_cores_want(true); xnu(); assert(part_on()); b2l_cores_want(false); xnu(); assert(online == 0xff); chip.armed = false;
	/* the processors are being tried meanwhile: left alone */
	cores_held = true; asks = 0; log_n = 0; assert(!b2l_chip_rest(true) && asks == 0 && cores_held && said("being tried")); cores_held = false;
	/* it never goes: the two are left where they are, the phone goes on with six, and is not asked again */
	part_keeps = true; log_n = 0; governor = 1; assert(!b2l_chip_rest(true)); xnu();
	assert(online == 0x3f && cores_lost == 0xc0 && said("THE BIG ONES' SHARED PART KEEPS ITS POWER (gone 0xf0;") && said("the chip stays awake: the big ones' shared part keeps its power"));
	governor = 0; b2l_cores_want(true); xnu(); assert(online == 0x0f); b2l_cores_want(false); xnu(); assert(online == 0x3f && b2l_cores_big_block() == -1 && !lock_held);
	log_n = 0; asks = 0; assert(!b2l_chip_rest(true) && asks == 0 && said("away until the next start"));
	puts("processors down and up: ok");
}
'''


def run(code):
    text = code["state"]
    # the monitor's two calls and the registers are the model's
    off = text.index("static int32_t b2l_cpu_off(uint32_t what)")
    text = text[:off] + ("static int32_t b2l_cpu_off(uint32_t what) { told_off[running] = what; if (refuse_off) return refuse_off; assert((power >> running & 1) && token == 1u << running); "
                         "power &= ~(1u << running); off_at[running] = now; if (what == 0x1010000) { assert(!(power & 0xc0)); part_told = true; part_off_at = now; } leave(GONE); }\n") + text[text.index("\n}\n", off) + 3:]
    read = text.index("static uint32_t coresRead(")
    text = text[:read] + ("static uint32_t coresRead(void *, uint32_t at) { return chipRead(at); }\n"
                          "static void coresWrite(void *, uint32_t at, uint32_t v) { chipWrite(at, v); }\n") + text[text.index("static const struct b2l_cores_io cores_io", read):]
    text = text.replace('__asm__ volatile("yield")', "assert(!\"the lock is held\")").replace('__asm__ volatile("isb");', "")
    text = text.replace('__builtin_arm_rsr64("CNTVCT_EL0")', "now")
    for name, answer in (("uint32_t b2l_wake_pins_open(void)", "0"), ("bool b2l_ufs_transport_asleep(void)", "true"),
                         ("bool b2l_wifi_chip_asleep(void)", "true"), ("bool b2l_bt_asleep(void)", "true")):
        assert text.count(name + ";") == 1
        text = text.replace(name + ";", name + " { return " + answer + "; }")
    rest = "".join(code[k] for k in ("rest", "init", "again", "quiesce")) + "kern_return_t B2LCPU::startCPU(vm_offset_t start, vm_offset_t arg)\n" + code["start"].split("\n", 1)[1]
    rest = rest.replace('__asm__ volatile("yield")', "assert(!\"the lock is held\")")
    rest = re.sub(r'__builtin_arm_rsr64\("\w+"\)', "0", rest)
    rest = rest.replace('__asm__ volatile("msr CNTV_CTL_EL0, xzr\\n\\tisb");', "").replace('__asm__ volatile("dsb sy":::"memory");', "")
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "t.cpp").write_text(PRE + text + rest + POST, encoding="utf-8")
        subprocess.run(["clang++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Wno-unused-variable", "-Wno-unused-function", "-Wno-unused-but-set-variable",
                        "-fsanitize=address,undefined", "-I", str(HERE), str(d / "t.cpp"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True)


r = run(CODE)
assert r.returncode == 0, r.stdout + r.stderr
BROKEN = [
    ("state", "the big ones' clocks not given back", "            *cores_big_clocks = 0xffffffffu;\n", ""),
    ("quiesce", "gone for good, and told as a wait", "    coresTell(id, true, true);", "    coresTell(id, true, false);"),
    ("quiesce", "gone before the monitor has it", "    b2l_cpu_sleep_path();                       /* whoever waits for this one to be gone goes on */\n", ""),
    ("quiesce", "still counted as started", "    __atomic_store_n(&cpuInitialized, 0, __ATOMIC_RELEASE);\n", ""),
    ("init", "the power controller not told that it is back", "        coresTell(id, false, true);\n", ""),
    ("init", "no signal to itself", "        b2l_send_self_ipi();\n        setCPUState", "        setCPUState"),
    ("again", "the monitor asked once", "== -4 || result == -5", "== -400 || result == -500"),
    ("again", "what it reads not written out", " || !b2l_prepare_cpu_start(target)", ""),
    ("state", "down without a trial", "    if (!__atomic_load_n(&cores_allowed, __ATOMIC_ACQUIRE)) return;\n", ""),
    ("state", "looked at when they run again", "if (__atomic_load_n(&cores_gone, __ATOMIC_ACQUIRE) == (B2L_CORES_ALL & ~B2L_CORES_DARK)) {", "if (true) {"),
    ("state", "had back by the governor while the phone sleeps", "__atomic_load_n(&cores_held, __ATOMIC_ACQUIRE) : __atomic_load_n(&cores_stay, __ATOMIC_ACQUIRE)) {", "__atomic_load_n(&cores_held, __ATOMIC_ACQUIRE) : false) {"),
    ("state", "started with their shared part on its way out", "    if (!less) coresBigSettle();\n    else if (chip.armed)", "    if (less && chip.armed)"),
    ("state", "wanted back although it never went off", "B2L_CORES_ALL & ~__atomic_load_n(&cores_lost, __ATOMIC_ACQUIRE)", "B2L_CORES_ALL"),
    ("state", "whoever wanted them is forgotten", "cores_owed = cores_owed || !less;", "cores_owed = false;"),
    ("state", "their block lent out without power", "    if (!__atomic_load_n(&cores_deep, __ATOMIC_ACQUIRE)) return 1;", "    if (true) return 1;"),
    ("state", "without power for good", "        if (id >= 6) __atomic_store_n(&cores_deep, false, __ATOMIC_RELEASE);\n", ""),
    ("rest", "had back before they are gone", "__atomic_store_n(&cores_stay, no == nullptr, __ATOMIC_RELEASE);", "__atomic_store_n(&cores_stay, false, __ATOMIC_RELEASE);"),
    ("rest", "kept away for good", "        __atomic_store_n(&cores_stay, false, __ATOMIC_RELEASE);\n", ""),
    ("rest", "asleep while they are tried", "__atomic_exchange_n(&cores_held, true, __ATOMIC_ACQ_REL)", "false"),
    ("rest", "asked again though lost", "    else if (cores_lost != 0) no =", "    else if (false) no ="),
    ("state", "a trial on another chip's registers", "    if (power != B2L_CORES_ALL) return false;", "    if (power == 1) return false;"),
]
for where, what, old, new in BROKEN:
    assert CODE[where].count(old) == 1, what
    assert run({**CODE, where: CODE[where].replace(old, new)}).returncode != 0, "not noticed: " + what

# the mark on the disk is around the trial; XNU's side is open for these four and for no other
driver = (HERE / "B2LBattery.cpp").read_text(encoding="utf-8")
assert driver.index("b2l_try_begin(B2L_CORES_MARK_PATH)") < driver.index("done = b2l_cores_trial();") < driver.index("b2l_try_end(B2L_CORES_MARK_PATH)")
patch = (ROOT / "patches/0097-b2l-processors-down.patch").read_text(encoding="utf-8")
assert "+\tif (cpu_id >= 4 && cpu_id < 8) {\n+\t\treturn true;" in patch
assert patch.index("+#if !defined(B2L)") < patch.index("CleanPoC_Dcache();") and "ARM_CPU_ON_SLEEP_PATH" in patch
prepare = (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")
assert prepare.index("0096-b2l-connect-before-address.patch") < prepare.index("0097-b2l-processors-down.patch") < prepare.index("0100-b2l-try-mark.patch")
assert "python3 tests/test_cores.py" in (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")
print(r.stdout.strip())
