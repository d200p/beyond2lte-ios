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


boost = function("clusterBoost", "void")
assert "rates[i] = 0;" in boost and "!holding && !blind" in boost
memory = function("displayMemory", "void")
assert "mifKHz = answered ? want : 0;" in memory
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "b2l_mali_ask.h"
''' + "".join(define(n) for n in ("B2L_GPU_UNGUARDED_KHZ", "B2L_GPU_HOT_C", "B2L_GPU_COOL_C", "B2L_GPU_TEMP_EVERY_NS", "B2L_GPU_STATS_EVERY")) + r'''
enum { B2L_TMU_BIG, B2L_TMU_MID, B2L_TMU_LITTLE, B2L_TMU_G3D, B2L_TMU_ISP, B2L_TMU_COUNT };
enum { B2L_DVFS_G3D = 10 };
#define SECOND 1000000000ull
static uint64_t t = 1000 * SECOND; static bool answers = true, sensors = true; static unsigned asked, looked; static uint32_t rate; static int heat = 40;
static int b2l_acpm_set_rate(const int *, int *, uint32_t, uint32_t khz) { asked++; if (answers) { rate = khz; } else { t += SECOND / 20; } return answers; }
static int b2l_acpm_read_temp(const int *, int *, uint32_t) { looked++; if (!sensors) { t += SECOND / 20; return -1; } return heat; }
static void b2l_diag_record(const char *, ...) {}
struct B2LMali {
	bool acpmReady = true, tmuReady = true, thermalHold = false, gpuBlind = false; int acpm = 0, acpmDvfs = 0, acpmTmu = 0;
	struct b2l_ask clockAsk = {}, sensorAsk = {}; uint32_t gpuBaseKHz = 260000, gpuBoostKHz = 572000, gpuRateKHz = 260000, temperatureReads = 0;
	uint64_t lastTemperatureNS = 0, cleanNS = 0;
	static uint64_t nowNS() { return t; }
	bool setRate(uint32_t domain, uint32_t khz); void gpuClock(bool busy); void checkTemperature(); void readTemperatures(int *temperatures);
};
''' + function("setRate", "bool") + function("gpuClock", "void") + function("checkTemperature", "void") + function("readTemperatures", "void") + r'''
int main()
{
	B2LMali m;
	m.gpuClock(true); assert(rate == 572000 && m.gpuRateKHz == 572000 && asked == 1);
	m.gpuClock(true); assert(asked == 1);
	/* one lost: not known, and not asked again at every job but after a second */
	answers = false; m.gpuClock(false); assert(m.gpuRateKHz == 0 && m.acpmReady && asked == 2);
	answers = true; m.gpuClock(true); m.gpuClock(false); assert(asked == 2);
	t += SECOND; m.gpuClock(false); assert(rate == 260000 && m.gpuRateKHz == 260000 && asked == 3 && m.clockAsk.lost == 0);
	/* hot after a lost reply: the clock still comes down */
	m.gpuClock(true); assert(rate == 572000);
	answers = false; heat = 90; t += 3 * SECOND; m.checkTemperature(); assert(m.thermalHold && m.gpuRateKHz == 0);
	answers = true; t += 3 * SECOND; m.checkTemperature(); assert(rate == 260000);
	heat = 60; t += 3 * SECOND; m.checkTemperature(); assert(!m.thermalHold && rate == 572000);
	/* the sensor silent: capped at once, and only as long as it is */
	sensors = false; t += 3 * SECOND; m.checkTemperature(); assert(m.gpuBlind && rate == B2L_GPU_UNGUARDED_KHZ);
	unsigned before = looked; m.checkTemperature(); assert(looked == before);
	sensors = true; t += 3 * SECOND; m.checkTemperature(); assert(!m.gpuBlind && rate == 572000 && m.tmuReady);
	/* the five of them: the first that is silent ends the look, all are "not known", and the next look waits */
	int c[B2L_TMU_COUNT]; m.readTemperatures(c); for (int v : c) { assert(v == 60); }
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
