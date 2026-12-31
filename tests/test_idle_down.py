#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 151: a processor that waits goes without power (iokit/Kernel/arm/b2l_idle_down.h), against a model of what wakes it:
its own timer stops with its power, the one outside of it and the others' signals do not. No timer is late, nothing is left
as it was not found, and a chip or a monitor that does not do its part ends it. Each rule is broken once, and noticed."""
from pathlib import Path
import subprocess, sys, tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "xnu-overlay/iokit/Kernel/arm/b2l_idle_down.h").read_text(encoding="utf-8")
DRIVER = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LCPU.cpp").read_text(encoding="utf-8")
PATCH = (ROOT / "patches/0102-b2l-wait-without-power.patch").read_text(encoding="utf-8")

# The ends of it that no model sees: the boot processor is never allowed, the monitor's call is the stock kernel's, and the
# kernel's own wait and way back lead here.
assert "for (unsigned i = 1; i < MAX_CPUS; ++i) {\n        static const uint8_t order[MAX_CPUS] = { 0, 3, 2, 1, 5, 4, 7, 6 };" in DRIVER
assert DRIVER.count(".allowed = 1") + DRIVER.count("->allowed = 1") == 2 and DRIVER.count("idle_cpus[0].allowed = 1") == 1     # round 177: test_chip_rest.py
assert "0xc4000001ULL" in DRIVER and "= cores_ask[id];     /* 0x10000, or the chip with it (b2l_chip_rest.h) */\n    register uint64_t x2 __asm__(\"x2\") = secondary_pa;" in DRIVER
assert "+\t\tb2l_idle_wait();" in PATCH and "+\tb2l_idle_back();" in PATCH
assert "280, sources" not in PATCH and "0x280" not in PATCH, "what is pending may be what woke it"

CODE = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_idle_down.h"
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
#define US 26ull
#define NEVER UINT64_MAX
static uint64_t t, cval, signal_at;             /* the counter, the processor's own timer, another one's signal */
static unsigned me, told, power_gone, tells;
static int32_t monitor_says;                    /* 0: it does it */
static int monitor_keeps, timer_deaf;
static unsigned way;                            /* us the way back takes */
static struct { uint32_t tcntb, icntb, tcon, cstat, enb, wstat, late; uint64_t fires; } mct;

static void mct_step(void) { if (mct.fires != NEVER && t >= mct.fires) { mct.cstat = 1; mct.fires = NEVER; } }
static int mct_line(void) { mct_step(); return mct.cstat && mct.enb; }
static uint64_t mct_next(void) { return mct_line() ? t : mct.enb ? mct.fires : NEVER; }
static uint32_t mct_read(uint32_t at)
{
	assert(at >= B2L_MCT_LOCAL(me) && at < B2L_MCT_LOCAL(me) + 0x100);      /* nobody else's */
	t++; mct_step();
	switch (at - B2L_MCT_LOCAL(me)) {
	case B2L_MCT_WSTAT: if (timer_deaf || mct.late > 0) { mct.late -= mct.late > 0; return 0; } return mct.wstat;
	case B2L_MCT_TCON: return mct.tcon;
	case B2L_MCT_CSTAT: return mct.cstat;
	}
	assert(!"a word it need not read"); return 0;
}
static void mct_write(uint32_t at, uint32_t v)
{
	assert(at >= B2L_MCT_LOCAL(me) && at < B2L_MCT_LOCAL(me) + 0x100);
	t += 2; mct_step();
	switch (at - B2L_MCT_LOCAL(me)) {
	case B2L_MCT_TCNTB: mct.tcntb = v; mct.wstat |= 1; mct.late = 3; return;
	case B2L_MCT_ICNTB: assert(v >> 31); mct.icntb = v & 0x7fffffff; mct.wstat |= 2; mct.late = 3; return;
	case B2L_MCT_TCON:
		if ((v & 3) == 3 && (mct.tcon & 3) != 3) mct.fires = t + (uint64_t)mct.icntb * (mct.tcntb + 1);
		if ((v & 3) != 3) mct.fires = NEVER;
		mct.tcon = v; mct.wstat |= 8; mct.late = 3; return;
	case B2L_MCT_CSTAT: if (v & 1) mct.cstat = 0; return;
	case B2L_MCT_ENB: mct.enb = v & 1; return;
	case B2L_MCT_WSTAT: mct.wstat &= ~v; return;
	}
	assert(!"a word it need not write");
}
static uint64_t now(void) { return ++t; }
static uint64_t alarm_(void) { return cval; }
static void set_alarm(uint64_t at) { cval = at; t++; }
static bool pending(void) { t++; return cval <= t || signal_at <= t || mct_line(); }
static uint64_t least(uint64_t a, uint64_t b) { return a < b ? a : b; }
static void wait_(void) { if (!pending()) { const uint64_t w = least(least(cval, signal_at), mct_next()); assert(w != NEVER); t = w; } }
static void tell(unsigned cpu, bool going) { assert(cpu == me && told == !going); told = going; tells++; t += 20; }
static int32_t away(void)
{
	assert(told && !power_gone);
	t += 50;
	if (monitor_says != 0) return monitor_says;
	if (monitor_keeps || pending()) { wait_(); return 0; }
	power_gone = 1;
	const uint64_t w = least(signal_at, mct_next());        /* not its own timer: that one stopped */
	assert(w != NEVER && w < t + 100000000ull * US && "it never wakes");
	t = w + way * US;
	cval = 12345;                                           /* whatever a processor that starts has there */
	BACK();
}
static const struct b2l_idle_ops ops = { now, alarm_, set_alarm, wait_, pending, mct_read, mct_write, tell, away };
static struct b2l_idle_cpu cpus[B2L_IDLE_CPUS];

/* (a function of its own, with nothing in registers that it needs afterwards) */
static int came_back;
__attribute__((noinline)) static int by_reset(void) { came_back = 0; if (MARK() == 0) b2l_idle_run(&ops, &cpus[me], me); else came_back = 1; return came_back; }

/* One wait. The timer is `timer' from now, a signal comes at `sig'. */
static void one(uint64_t timer, uint64_t sig)
{
	struct b2l_idle_cpu *c = &cpus[me];
	const uint64_t from = t, alarm = cval = timer == NEVER ? NEVER : t + timer;
	signal_at = sig == NEVER ? NEVER : t + sig;
	const uint32_t times = c->times;
	power_gone = 0;
	if (!c->allowed) wait_();               /* as b2l_idle_wait() has it */
	else if (by_reset()) { b2l_idle_resumed(&ops, c, me, false); power_gone = 0; }
	assert(!told && !c->down && cval == alarm);                     /* as it was found */
	assert((mct.tcon & 7) == 0 && !mct_line());
	assert(signal_at <= t || alarm <= t + b2l_idle_return(me) + 100 || c->looks || timer_deaf);
	if (c->times != times) assert(alarm - from >= b2l_idle_worth(me) + b2l_idle_return(me));        /* never for less */
	if (signal_at > t && alarm > t) { signal_at = NEVER; wait_(); }         /* woken for the timer a little before it: the next, short wait */
}
static void fresh(unsigned cpu)
{
	me = cpu; memset(&mct, 0, sizeof(mct)); mct.fires = NEVER; memset(&cpus[cpu], 0, sizeof(cpus[cpu]));
	monitor_says = 0; monitor_keeps = timer_deaf = 0; told = tells = 0;
	way = (unsigned)(b2l_idle_return(cpu) / US) - B2L_IDLE_MARGIN_US;
	assert(b2l_mct_begin(&ops, cpu) && mct.tcntb == 1);
	cpus[cpu].allowed = 1;
}
int main(void)
{
	srand(9);
	t = 5000;
	for (unsigned cpu = 1; cpu < B2L_IDLE_CPUS; cpu++) {
		struct b2l_idle_cpu *c = &cpus[cpu];
		/* any mix of timers and signals */
		fresh(cpu);
		for (unsigned i = 0; i < 30000; i++) {
			t += (uint64_t)(rand() % 3000) * US;            /* work */
			const uint64_t timer = rand() % 9 == 0 ? (uint64_t)(rand() % 900) * 1000 * US : (uint64_t)(rand() % 20000) * US;
			const uint64_t sig = rand() % 3 == 0 ? NEVER : (uint64_t)(rand() % 40000) * US;
			const uint64_t late = c->latest;
			one(timer, sig);
			/* its timer is never late when the way back is as the tree says; with a signal right before it, by no more than that way */
			if (sig == NEVER) assert(c->latest == late);
			assert(c->latest <= (way + 10) * US);
		}
		assert(c->times == c->by_reset + c->stayed && c->by_reset > 3000 && c->failed == 0 && c->allowed && c->looks > 1000);
		assert(tells == 2 * c->times);
		/* a phone that does nothing: a timer every 100 ms. Nearly all of it without power */
		fresh(cpu);
		const uint64_t from = t;
		for (unsigned i = 0; i < 200; i++) one(100000 * US, NEVER);
		assert(c->away * 100 / (t - from) >= 95 && c->early == 0);
		/* always interrupted sooner than it pays: after the first few it only waits awake */
		fresh(cpu); c->long_last = true;
		for (unsigned i = 0; i < 1000; i++) one(500000 * US, 700 * US);
		assert(c->times == 1 && c->early == 1 && c->looks == 0);
		/* a way back slower than the tree says is seen */
		fresh(cpu); way += 300; c->long_last = true; one(50000 * US, NEVER);
		assert(c->times == 1 && c->latest >= 200 * US && c->latest <= 320 * US);
		/* a monitor that does not want to: eight times, and no more */
		fresh(cpu); monitor_says = -2;
		for (unsigned i = 0; i < 100; i++) one(50000 * US, NEVER);
		assert(c->times == B2L_IDLE_FAILS && c->error == -2 && !c->allowed);
		/* one that keeps the power: a wait like the others, and it shows */
		fresh(cpu); monitor_keeps = 1;
		for (unsigned i = 0; i < 100; i++) one(50000 * US, NEVER);
		assert(c->by_reset == 0 && c->stayed >= 90 && c->failed == 0);
		/* a timer that takes nothing: never without power */
		fresh(cpu); timer_deaf = 1; c->long_last = true; one(50000 * US, NEVER);
		assert(c->times == 0 && c->no_timer && !c->allowed && tells == 0);
	}
	puts("a wait without power: ok");
	return 0;
}
'''

BROKEN = [
    ("the timer not set again after the look", "\t\tnow = o->now();\n\t\to->set_alarm(c->alarm);", "\t\tnow = o->now();"),
    ("the timer not set again on the way back", "\to->set_alarm(c->alarm);         /* one that is past comes at once */\n", ""),
    ("the controller not told", "\tconst uint64_t now = o->now(), worth = b2l_idle_worth(cpu);\n\n\to->tell(cpu, false);", "\tconst uint64_t now = o->now(), worth = b2l_idle_worth(cpu);\n"),
    ("the way back not counted", "c->alarm - now - way_back)", "c->alarm - now)"),
    ("gone for any wait", "alarm <= now || alarm - now < worth + way_back", "alarm <= now"),
    ("no look first", "return long_last ? B2L_IDLE_GOES : B2L_IDLE_LOOKS;", "(void)long_last; return B2L_IDLE_GOES;"),
    ("the timer outside not quieted", "\t(void)b2l_mct_quiet(o, cpu);\n\to->set_alarm(c->alarm);", "\to->set_alarm(c->alarm);"),
    ("a refusal tried for ever", "\t\t\t\tc->allowed = 0;\n\t\t\t}\n\t\t}", "\t\t\t}\n\t\t}"),
    ("gone though its timer is deaf", "} else if (!b2l_mct_set(o, cpu, c->alarm - now - way_back)) {", "} else if (b2l_mct_set(o, cpu, c->alarm - now - way_back) && 0) {"),
]

def run(header, quiet):
    with tempfile.TemporaryDirectory(prefix="b2l-idle-") as tmp:
        tmp = Path(tmp)
        (tmp / "b2l_idle_down.h").write_text(header, encoding="utf-8")
        (tmp / "t.c").write_text(CODE, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-I", str(tmp),
                        str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        return subprocess.run([str(tmp / "t")], timeout=60, stderr=subprocess.DEVNULL if quiet else None).returncode

if run(HEADER, False) != 0:
    sys.exit(1)
for what, old, new in BROKEN:
    assert HEADER.count(old) == 1, what
    assert run(HEADER.replace(old, new), True) != 0, f"not noticed: {what}"
print(f"a wait without power: PASS, and {len(BROKEN)} broken ones noticed")
