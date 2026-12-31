#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: one reply of ACPM's that is lost does not end the clocks' management. B2LMali's own functions against a
firmware that answers when it is told to: asked again after a pause that grows, the clock not known in between, the GPU
capped while its sensor is silent and free again when it answers, and an end only after eight in a row."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
s = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text()


def function(name, kind):
    at = s.index("\nB2LMali::" + name + "(")
    return kind + s[at:s.index("\n}\n", at) + 3]


def define(name):
    at = s.index("#define " + name + " ")
    return s[at:s.index("\n", at) + 1]


acpm_h = (ROOT / "xnu-overlay/iokit/Kernel/arm/b2l_acpm.h").read_text()
at = acpm_h.index("static inline unsigned\nb2l_acpm_heat_step(")
ACPM = acpm_h[at:acpm_h.index("\n}\n", at) + 3]
at = s.index("static const uint32_t b2lGpuHeat[]")
HEAT = s[at:s.index("\n", at) + 1] + define("B2L_GPU_HEAT_LAST")
boost = function("clusterBoost", "void")
assert "rates[i] = 0;" in boost and "!holding && !blind" in boost
memory = function("displayMemory", "void")
assert "mifKHz = answered ? want : 0;" in memory
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "b2l_mali_ask.h"
#include "b2l_gpu_ease.h"
''' + ACPM + HEAT + "".join(define(n) for n in ("B2L_GPU_UNGUARDED_KHZ", "B2L_GPU_SAVING_KHZ", "B2L_GPU_WEAK_KHZ", "B2L_GPU_HOT_C", "B2L_GPU_COOL_C", "B2L_GPU_MOST_C", "B2L_GPU_TEMP_HOT_NS", "B2L_GPU_TEMP_EVERY_NS", "B2L_GPU_STATS_EVERY", "B2L_MIF_KHZ", "B2L_INT_KHZ",
    "B2L_INT_STANDBY_KHZ", "B2L_INT_REST_KHZ", "B2L_DISP_KHZ", "B2L_DISP_STILL_KHZ", "B2L_DISP_MOST_KHZ", "B2L_DISP_GRACE", "B2L_DISP_STANDBY_KHZ", "B2L_MIF_STANDBY_KHZ", "B2L_MIF_STANDBY_DEFAULT", "B2L_MIF_STILL_KHZ")) + r'''
enum { B2L_TMU_BIG, B2L_TMU_MID, B2L_TMU_LITTLE, B2L_TMU_G3D, B2L_TMU_ISP, B2L_TMU_COUNT };
enum { B2L_DVFS_MIF = 0, B2L_DVFS_INT = 1, B2L_DVFS_DISP = 6, B2L_DVFS_G3D = 10 };
typedef int *IOLock;
static uint32_t domains[11], order[64]; static unsigned ordered; static int arg_int_standby = -1;
static int PE_parse_boot_argn(const char *name, void *to, int) { if (!strcmp(name, "b2l_int_standby_khz") && arg_int_standby >= 0) { *(int *)to = arg_int_standby; return 1; } return 0; }
static void IOLockUnlock(IOLock) {}
#define SECOND 1000000000ull
static uint64_t t = 1000 * SECOND; static bool answers = true, sensors = true; static unsigned asked, looked; static uint32_t rate; static int heat = 40;
static int b2l_acpm_set_rate(const int *, int *, uint32_t domain, uint32_t khz) { asked++; if (answers) { rate = domains[domain] = khz; order[ordered++ % 64] = domain; } else { t += SECOND / 20; } return answers; }
static int b2l_acpm_read_temp(const int *, int *, uint32_t) { looked++; if (!sensors) { t += SECOND / 20; return -1; } return heat; }
static void b2l_diag_record(const char *, ...) {}
static int gB2LChipTemperatures[B2L_TMU_COUNT]; static uint64_t gB2LChipTemperaturesAt;
static int saving, dark, weak; static int b2l_low_power() { return saving; } static int b2l_battery_weak() { return weak; } static int b2l_fb_display_is_off() { return dark; }       /* round 171 */
static struct b2l_gpu_ease gB2LEase; static uint32_t still_ms; static uint32_t b2l_fb_still_ms() { return still_ms; }
static uint32_t gB2LMemEase; static uint32_t link_errors; static uint32_t b2l_fb_link_errors() { const uint32_t e = link_errors; link_errors = 0; return e; }
static unsigned coresBack; static void b2l_cores_want(bool less) { assert(!less); coresBack++; }
struct B2LMali {
	bool acpmReady = true, tmuReady = true, gpuBlind = false; unsigned heatStep = 0, heatSaid = 0; int acpm = 0, acpmDvfs = 0, acpmTmu = 0;
	struct b2l_ask clockAsk = {}, sensorAsk = {}; uint32_t gpuBaseKHz = 260000, gpuBoostKHz = 572000, gpuRateKHz = 260000, temperatureReads = 0;
	uint64_t lastTemperatureNS = 0, cleanNS = 0;
	static uint64_t nowNS() { return t; }
	volatile uint32_t mifKHz = 2093000; volatile bool panelSleeps = false; uint32_t memoryFullKHz = 0; struct b2l_ask memoryAsk = {}; int lock = 0; IOLock runtimeLock = &lock; void lockRuntime() {}
	enum { restInterconnect, restDisplay, restCount }; uint32_t restKHz[restCount] = {}; bool restAsked[restCount] = {}; volatile bool busLow = false;
	bool displayFull = false; unsigned displayLooks = 0; struct b2l_ask displayAsk = {}; void displayLook(bool still);
	bool restClock(unsigned which, bool full); void displayMemory(bool on, bool cores = true); void sleepMemory(bool busy); void busRests();
	uint32_t memoryWanted() const { return memoryFullKHz; } uint64_t memoryEased = 0;       /* tests/test_mem_ease.py */
	volatile bool memoryLow = false; bool coresOn = false; void stillMemory(bool rest); void stillChange(bool rest);
	bool setRate(uint32_t domain, uint32_t khz); void gpuClock(bool busy); void checkTemperature(); void readTemperatures(int *temperatures);
};
''' + function("setRate", "bool") + function("gpuClock", "void") + function("checkTemperature", "void") + function("readTemperatures", "void") + function("restClock", "bool") + function("displayLook", "void") + memory + function("busRests", "void") + function("sleepMemory", "void") + function("stillChange", "void") + function("stillMemory", "void") + r'''
/* round 148: the three clocks that rest with the display */
static void rests()
{
	B2LMali m; ordered = 0; domains[1] = 534000; domains[6] = 0; domains[0] = 2093000;
	m.displayMemory(true); assert(ordered == 0);            /* never brought down: nothing is asked for */
	m.displayMemory(false); assert(domains[0] == 421000 && domains[1] == 400000 && domains[6] == 134000 && ordered == 3);
	m.displayMemory(false); assert(ordered == 3);
	/* work with the panel asleep: the interconnect with the memory, the display's stays */
	m.sleepMemory(true); assert(domains[0] == 2093000 && domains[1] == 534000 && domains[6] == 134000 && ordered == 5);
	m.sleepMemory(true); assert(ordered == 5);
	m.sleepMemory(false); assert(domains[0] == 421000 && domains[1] == 400000 && ordered == 7);
	/* the panel wakes: the display's first, the memory last, all up when it returns */
	m.displayMemory(true); assert(domains[0] == 2093000 && domains[1] == 534000 && domains[6] == 333000 && ordered == 10);
	assert(order[7] == B2L_DVFS_DISP && order[8] == B2L_DVFS_INT && order[9] == B2L_DVFS_MIF);
	m.sleepMemory(false); assert(ordered == 10);             /* never under a panel that is awake */
	/* nobody answers as it goes off, all do as it wakes: up again, whatever they were */
	answers = false; m.displayMemory(false); assert(m.restKHz[0] == 0 && m.restKHz[1] == 0 && m.mifKHz == 0);
	domains[1] = 400000; domains[6] = 134000; answers = true; m.displayMemory(true);
	assert(domains[1] == 534000 && domains[6] == 333000 && domains[0] == 2093000);
	/* one of them left alone, by argument */
	arg_int_standby = 0; m.displayMemory(false); assert(domains[1] == 534000 && domains[6] == 134000 && domains[0] == 421000);
	m.displayMemory(true); arg_int_standby = -1; m.acpmReady = false; ordered = 0; m.displayMemory(false); assert(ordered == 0);
	/* round 149: 200 MHz once the dark's measures come to it: at once in the dark, and never with the panel on */
	B2LMali n; domains[1] = 534000; domains[0] = 2093000; ordered = 0; coresBack = 0;
	n.busRests(); assert(ordered == 0 && domains[1] == 534000);
	n.displayMemory(false); assert(domains[1] == 200000); n.displayMemory(true); assert(domains[1] == 534000 && coresBack == 1);
	n.displayMemory(false); n.displayMemory(true, false); assert(domains[1] == 534000 && coresBack == 1);  /* the time on a display that is off: the memory, and no large processor */
	n.busLow = false; n.displayMemory(false); assert(domains[1] == 400000); n.busRests(); assert(domains[1] == 200000);
	n.sleepMemory(true); assert(domains[1] == 534000 && domains[0] == 2093000); n.sleepMemory(false); assert(domains[1] == 200000);
	/* round 151: the display on and its picture still: down with nobody reading, up before any work, and never the other way */
	B2LMali s; ordered = 0; domains[0] = 2093000; still_ms = 500;
	s.stillMemory(true); assert(ordered == 0);              /* where it goes back to is not known yet */
	s.memoryFullKHz = 2093000;
	s.coresOn = true; s.stillMemory(true); assert(ordered == 0);
	s.coresOn = false; still_ms = 0; s.stillMemory(true); assert(ordered == 0);
	still_ms = 500; s.stillMemory(true); assert(ordered == 1 && domains[0] == 676000 && s.memoryLow && s.mifKHz == 676000);
	s.stillMemory(true); s.sleepMemory(false); s.sleepMemory(true); assert(ordered == 1);
	s.stillChange(false); assert(ordered == 2 && domains[0] == 2093000 && !s.memoryLow);
	s.stillChange(false); s.stillMemory(false); assert(ordered == 2);
	/* the display goes off meanwhile, and comes back: its own clocks, and the still one's is forgotten */
	s.stillMemory(true); s.displayMemory(false); assert(domains[0] == 421000 && !s.memoryLow && s.panelSleeps);
	s.stillMemory(true); s.stillChange(false); assert(domains[0] == 421000);
	s.displayMemory(true); assert(domains[0] == 2093000 && !s.memoryLow);
	/* nobody answers on the way up: asked twice, and again before the next work; on the way down the same */
	s.stillMemory(true); answers = false; asked = 0; s.stillChange(false); assert(asked == 2 && s.memoryLow && s.mifKHz == 0);
	answers = true; s.stillChange(false); assert(domains[0] == 2093000 && !s.memoryLow);
	answers = false; asked = 0; s.stillMemory(true); assert(asked == 1 && s.memoryLow); answers = true; domains[0] = 676000;
	s.stillMemory(false); assert(domains[0] == 2093000 && !s.memoryLow && s.mifKHz == 2093000);
	/* round 171: the display's clock while it is on: down from where the start left it, lower still under a picture that stands */
	B2LMali d; ordered = 0; domains[6] = 640000; link_errors = 7;
	for (unsigned i = 0; i < 9; i++) d.displayLook(false);
	assert(ordered == 1 && domains[6] == 333000 && !d.displayFull);
	d.displayLook(true); assert(domains[6] == 200000); d.displayLook(true); d.displayLook(false); assert(domains[6] == 333000 && ordered == 3);
	d.displayMemory(false); assert(domains[6] == 134000); ordered = 0; d.displayLook(false); assert(ordered == 0 && d.displayLooks == 0);
	d.displayMemory(true); assert(domains[6] == 333000);
	/* what the link says within the first second is of before; later it is believed, once and for all, whatever the picture does */
	link_errors = 1; d.displayLook(false); assert(!d.displayFull); for (unsigned i = 0; i < 20; i++) d.displayLook(true);
	assert(domains[6] == 200000); link_errors = 4; d.displayLook(true); assert(d.displayFull && domains[6] == 640000);
	d.displayLook(true); assert(domains[6] == 640000); d.displayMemory(false); assert(domains[6] == 134000); d.displayMemory(true); assert(domains[6] == 640000);
	/* nobody answers: not at every look */
	B2LMali e; answers = false; asked = 0; e.displayLook(false); e.displayLook(false); assert(asked == 1 && e.restKHz[1] == 0);
	answers = true; t += 2 * SECOND; e.displayLook(false); assert(domains[6] == 333000);
	asked = 0; rate = 0;
}
''' + r'''
int main()
{
	rests();
	B2LMali m;
	m.gpuClock(true); assert(rate == 572000 && m.gpuRateKHz == 572000 && asked == 1);
	m.gpuClock(true); assert(asked == 1);
	/* one lost: not known, and not asked again at every job but after a second */
	answers = false; m.gpuClock(false); assert(m.gpuRateKHz == 0 && m.acpmReady && asked == 2);
	answers = true; m.gpuClock(true); m.gpuClock(false); assert(asked == 2);
	t += SECOND; m.gpuClock(false); assert(rate == 260000 && m.gpuRateKHz == 260000 && asked == 3 && m.clockAsk.lost == 0);
	/* hot after a lost reply: the clock still comes down */
	m.gpuClock(true); assert(rate == 572000);
	answers = false; heat = 90; t += 3 * SECOND; m.checkTemperature(); assert(m.heatStep == B2L_GPU_HEAT_LAST && m.gpuRateKHz == 0);
	answers = true; t += 3 * SECOND; m.checkTemperature(); assert(rate == 260000);
	/* round 171: and up again a step a look, no more than was asked for */
	heat = 84; for (int i = 0; i < 9; i++) { t += SECOND; m.checkTemperature(); } assert(rate == 260000 && m.heatStep == B2L_GPU_HEAT_LAST);
	heat = 60; t += SECOND; m.checkTemperature(); assert(rate == 325000); t += SECOND; m.checkTemperature(); assert(rate == 433000);
	t += SECOND / 4; m.checkTemperature(); assert(rate == 433000);  /* not before its time */
	for (int i = 0; i < 4; i++) { t += SECOND; m.checkTemperature(); } assert(m.heatStep == 0 && rate == 572000);
	/* down a step a look: never under the last but one unless it is as hot as that */
	m.gpuBoostKHz = 702000; heat = 86; uint32_t seen[8];
	for (int i = 0; i < 8; i++) { t += 3 * SECOND; m.checkTemperature(); seen[i] = rate; }
	assert(seen[0] == 650000 && seen[1] == 572000 && seen[2] == 433000 && seen[3] == 325000 && seen[7] == 325000);
	m.gpuClock(false); assert(rate == 260000); m.gpuClock(true); assert(rate == 325000);
	heat = 90; t += SECOND; m.checkTemperature(); assert(rate == 260000);
	/* Low Power Mode: less at most, never more than the heat lets it; not for a car's pictures */
	heat = 60; for (int i = 0; i < 6; i++) { t += SECOND; m.checkTemperature(); } assert(m.heatStep == 0 && rate == 702000);
	saving = 1; m.gpuClock(true); assert(rate == 572000); m.gpuClock(false); assert(rate == 260000); dark = 1; m.gpuClock(true); assert(rate == 702000); dark = 0;
	heat = 86; for (int i = 0; i < 3; i++) { t += 3 * SECOND; m.checkTemperature(); } assert(rate == 433000); saving = 0; m.gpuClock(true); assert(rate == 433000);
	/* round 175: a weak cell: as Low Power Mode, then slower still, with the display off too */
	for (int i = 0; i < 9; i++) { heat = 40; t += 3 * SECOND; m.checkTemperature(); } m.gpuClock(true); assert(rate == 702000);
	weak = 1; m.gpuClock(true); assert(rate == 572000); dark = 1; m.gpuClock(true); assert(rate == 702000); weak = 2; m.gpuClock(true); assert(rate == 433000); dark = 0;
	m.gpuClock(true); assert(rate == 433000); m.gpuClock(false); assert(rate == 260000); weak = 0; m.gpuClock(true); assert(rate == 702000);
	heat = 86; for (int i = 0; i < 3; i++) { t += 3 * SECOND; m.checkTemperature(); } assert(rate == 433000);
	/* round 176: with little to do; whatever else holds the clock lower still does, and the rest is the rest */
	heat = 40; for (int i = 0; i < 9; i++) { t += 3 * SECOND; m.checkTemperature(); } assert(rate == 702000);
	gB2LEase.step = 1; m.gpuClock(true); assert(rate == 572000); gB2LEase.step = 2; m.gpuClock(true); assert(rate == 433000); m.gpuClock(false); assert(rate == 260000);
	gB2LEase.step = 1; weak = 2; m.gpuClock(true); assert(rate == 433000); weak = 0; gB2LEase.step = 0; m.gpuClock(true); assert(rate == 702000);
	m.gpuBoostKHz = 572000; heat = 60; for (int i = 0; i < 6; i++) { t += SECOND; m.checkTemperature(); } assert(m.heatStep == 0 && rate == 572000);
	/* the sensor silent: capped at once, and only as long as it is */
	sensors = false; t += 3 * SECOND; m.checkTemperature(); assert(m.gpuBlind && rate == B2L_GPU_UNGUARDED_KHZ);
	unsigned before = looked; m.checkTemperature(); assert(looked == before);
	sensors = true; t += 3 * SECOND; m.checkTemperature(); assert(!m.gpuBlind && rate == 572000 && m.tmuReady);
	/* the five of them: the first that is silent ends the look, all are "not known", and the next look waits */
	int c[B2L_TMU_COUNT]; m.readTemperatures(c); for (int v : c) { assert(v == 60); }
	for (int v : gB2LChipTemperatures) { assert(v == 60); } assert(gB2LChipTemperaturesAt == t);    /* what iOS's sensors read */
	sensors = false; before = looked; m.readTemperatures(c); assert(looked == before + 1); for (int v : c) { assert(v == -1); }
	sensors = true; m.readTemperatures(c); assert(looked == before + 1 && c[4] == -1);
	t += SECOND; m.readTemperatures(c); assert(c[0] == 60 && c[4] == 60);
	/* nobody there: 1 + 2 + ... + 64 s, and then never again */
	answers = false; asked = 0; const uint64_t began = t;
	for (int i = 0; i < 100000 && m.acpmReady; i++) { t += SECOND / 100; m.gpuClock(true); m.gpuClock(false); }
	assert(!m.acpmReady && asked == B2L_ASK_LOST_MAX && t - began > 126 * SECOND && t - began < 130 * SECOND);
	answers = true; t += 100000 * SECOND; m.gpuClock(true); assert(asked == B2L_ASK_LOST_MAX);
	puts("ACPM's lost replies: ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.cpp", Path(d) / "t"
    c.write_text(SRC)
    subprocess.run(["clang++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined",
                    "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
