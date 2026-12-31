#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the GPU's shader cores between the pictures of a car (b2l_gpu_car_rest). coresUp, shadersBack, idleExpired and lastJobTimeout of
B2LMali.cpp and the registers' part of b2l_mali_core.h against a GPU whose cores answer or do not, with a thread call that comes when it was
asked for and pictures of several chains. Off by default; never in the middle of a picture or with a job on; the whole power-off after 60 ms as
before; no job with the cores off; and what happens when they do not come back. Then the code broken on purpose."""
from pathlib import Path
import subprocess, tempfile
ARM = Path(__file__).resolve().parents[1] / "xnu-overlay/iokit/Kernel/arm"
S = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")
CORE = (ARM / "b2l_mali_core.h").read_text(encoding="utf-8")


def function(name, kind):
    at = S.index("\nB2LMali::" + name + "(")
    return kind + S[at:S.index("\n}\n", at) + 3]


def define(name):
    at = S.index("#define " + name + " ")
    return S[at:S.index("\n", at) + 1]


at = S.index("static uint32_t gB2LCarRest;")
STATE = S[at:S.index("static uint32_t gB2LMemEase;", at)]
at = S.index("static bool\nb2l_gpu_car_rests(")
CODE = define("B2L_RT_IDLE_MS") + define("B2L_GPU_CAR_REST_MS") + STATE + S[at:S.index("\n}\n", at) + 3] + "CLASS" + function("coresOff", "void") + \
    function("coresUp", "bool") + function("shadersBack", "bool") + function("idleExpired", "void") + function("lastJobTimeout", "uint64_t")
SRC = r"""
#include <cassert>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include "b2l_mali_core.h"
#define B2L_MALI_VA_LOG2 48
#define kMillisecondScale 1000000u
#undef __unused
#define __unused __attribute__((unused))
typedef void *thread_call_param_t; typedef int IOLock; struct timer { uint64_t at; }; typedef timer *thread_call_t;
static uint32_t reg[0x4000 / 4]; static uint64_t now_ns = 1000000000ull, asked_at; static bool locked, back = true, goes = true, cleans = true, camera, chain_on, cleaned; static uint64_t encoded_at;
static unsigned offs, ons, whole, fulls, recovers, locks_with_chain;
static uint32_t rd(void *, uint32_t o) { now_ns += 100; return reg[o / 4]; }
static void wr(void *, uint32_t o, uint32_t v)
{
	assert(locked && !chain_on);
	switch (o) {
	case B2L_MALI_GPU_COMMAND: if (v == B2L_MALI_CMD_CLEAN_INV_CACHES && cleans) { reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] |= B2L_MALI_IRQ_CLEAN_CACHES_DONE; cleaned = true; } return;
	case B2L_MALI_GPU_IRQ_CLEAR: reg[B2L_MALI_GPU_IRQ_RAWSTAT / 4] &= ~v; return;
	case B2L_MALI_SHADER_PWROFF: assert(v == 0 || cleaned); if (v) { offs++; if (goes) { reg[B2L_MALI_SHADER_READY / 4] &= ~v; } else { reg[B2L_MALI_SHADER_PWRTRANS / 4] = v; } } return;
	case B2L_MALI_SHADER_PWRON: ons++; if (back) { reg[B2L_MALI_SHADER_READY / 4] = v; } return;
	case B2L_MALI_L2_PWROFF: whole++; reg[B2L_MALI_L2_READY / 4] = 0; return;
	case B2L_MALI_TILER_PWROFF: reg[B2L_MALI_TILER_READY / 4] = 0; return;
	case B2L_MALI_L2_PWRON: reg[B2L_MALI_L2_READY / 4] = v; return;
	case B2L_MALI_TILER_PWRON: reg[B2L_MALI_TILER_READY / 4] = v; return;
	}
}
static void wait_(void *, uint32_t us) { now_ns += us * 1000ull; }
static uint64_t us(void *) { return now_ns / 1000; }
static uint32_t b2l_mfc_encoded_ms_ago() { return encoded_at ? (uint32_t)((now_ns - encoded_at) / 1000000) : ~0u; }
static bool b2l_camera_streams() { return camera; }
static uint64_t mach_absolute_time() { return now_ns; } static uint64_t absolutetime_to_nanoseconds(uint64_t t, uint64_t *to) { return *to = t; }
static uint64_t b2l_mali_set_as0(const struct b2l_mali_io *, int) { return 1; }
static void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *to) { assert(n >= 1 && n <= 61); *to = now_ns + (uint64_t)n * scale; }
static void thread_call_enter_delayed(thread_call_t t, uint64_t at) { assert(locked); t->at = at; }
static void IOLockUnlock(IOLock *) { assert(locked); locked = false; }
static void b2l_diag_record(const char *, ...) {} static void b2l_cpu_picture_begins() {} static uint64_t gB2LGpuOnNS, gB2LGpuOnSince;
CODE
static B2LMali m; static timer call; static unsigned pictures, lates;
void B2LMali::recover() { recovers++; working = false; reg[B2L_MALI_SHADER_READY / 4] = 0xfff; back = true; shadersRest = false; working = true; }
/* time goes by; the thread call comes when it was asked for */
static void pass(uint64_t ns) { const uint64_t to = now_ns + ns; while (call.at && call.at <= to) { now_ns = now_ns > call.at ? now_ns : call.at; call.at = 0; B2LMali::idleExpired(&m, nullptr); assert(!locked); } now_ns = now_ns > to ? now_ns : to; }
static bool chain(uint64_t ns)
{
	m.lockRuntime(); if (!m.coresUp()) { IOLockUnlock(nullptr); return false; }
	m.working = true; assert(reg[B2L_MALI_SHADER_READY / 4] == 0xfff); chain_on = true;
	/* the runner's lock is free for whoever asks while the chain is on: that somebody would wait for its end */
	locked = false; cleaned = false; const uint64_t to = now_ns + ns; while (call.at && call.at <= to) { now_ns = call.at; call.at = 0; m.asks = 0; B2LMali::idleExpired(&m, nullptr); locks_with_chain += m.asks; locked = false; } now_ns = to; locked = true;
	chain_on = false; m.lastJobNS = B2LMali::nowNS(); m.working = false; thread_call_enter_delayed(m.idleCall, B2LMali::lastJobTimeout()); IOLockUnlock(nullptr); return true;
}
/* a picture: chains with short gaps, then nothing until its time is over */
static void picture(unsigned chains, uint64_t ran, uint64_t every, bool car) { const uint64_t from = now_ns; if (car) { encoded_at = now_ns; } for (unsigned i = 0; i < chains; i++) { assert(chain(ran)); pass(i + 1 < chains ? 300000 : 0); } if (now_ns < from + every) { pass(from + every - now_ns); } }
int main()
{
	m.idleCall = &call; reg[B2L_MALI_L2_PRESENT / 4] = 1; reg[B2L_MALI_TILER_PRESENT / 4] = 1; reg[B2L_MALI_SHADER_PRESENT / 4] = 0xfff;
	/* not by default */
	for (int i = 0; i < 60; i++) { picture(6, 700000, 16666667, true); } assert(offs == 0 && whole == 0 && m.coresOn);
	pass(200000000); assert(whole == 1 && !m.coresOn && call.at == 0);
	/* asked for: once in every picture, never between its chains; the L2 and the tiler stay on */
	gB2LCarRest = 1; offs = ons = whole = 0; for (int i = 0; i < 300; i++) { picture(6, 700000, 16666667, true); }
	assert(offs == 300 && whole == 0 && m.coresOn && gB2LCarRests == 300 && locks_with_chain == 0 && gB2LCarRestNS > 2000000000ull && gB2LCarBackMax < 50000);
	/* chains longer than the wait: nobody asks for the lock while they are on */
	for (int i = 0; i < 50; i++) { picture(2, 6000000, 33333333, true); } assert(locks_with_chain == 0 && offs == 350);
	/* no picture for long: all of it off, 60 ms after the last job as ever, and up again */
	whole = 0; const uint64_t last = m.lastJobNS; while (m.coresOn && now_ns < last + 200000000) { pass(1000000); } assert(whole == 1 && !m.shadersRest && now_ns - last >= 60000000 && now_ns - last <= 64000000 && call.at == 0);
	picture(3, 700000, 16666667, true); assert(m.coresOn && m.shadersRest); picture(3, 700000, 16666667, true);
	/* the phone's own pictures, and a film with the camera: let alone */
	pass(3000000000ull); offs = 0; for (int i = 0; i < 100; i++) { picture(6, 700000, 16666667, false); } assert(offs == 0 && m.coresOn);
	camera = true; for (int i = 0; i < 100; i++) { picture(6, 700000, 33333333, true); } assert(offs == 0); camera = false;
	/* the car goes away while they rest: the whole of it 60 ms after the last job */
	picture(6, 700000, 16666667, true); assert(m.shadersRest); encoded_at = 0; whole = 0; pass(60000000); assert(whole == 1 && !m.coresOn);
	/* a job while they rest and the car is gone */
	picture(6, 700000, 16666667, true); assert(m.shadersRest); encoded_at = 0; assert(chain(700000) && !m.shadersRest);
	/* they do not come back: a reset, the job is drawn, and never again */
	picture(6, 700000, 16666667, true); assert(m.shadersRest); back = false; const uint64_t from = now_ns; picture(6, 700000, 16666667, true);
	assert(recovers == 1 && gB2LCarRest == 0 && now_ns - from < 40000000); offs = 0; for (int i = 0; i < 100; i++) { picture(6, 700000, 16666667, true); } assert(offs == 0);
	/* they do not go off, or the caches are not cleaned: never again, and asked for before the next job all the same */
	gB2LCarRest = 1; goes = false; picture(6, 700000, 16666667, true); assert(gB2LCarRest == 0 && offs == 1); goes = true; reg[B2L_MALI_SHADER_PWRTRANS / 4] = 0; ons = 0; picture(6, 700000, 16666667, true); assert(ons == 1 && offs == 1);
	gB2LCarRest = 1; cleans = false; picture(6, 700000, 60000000, true); assert(gB2LCarRest == 0 && offs == 1);
	puts("the shader cores between a car's pictures: ok");
	return 0;
}
"""
CLASS = r"""
struct B2LMali {
	struct b2l_mali_io io = { nullptr, rd, wr, wait_, us, nullptr }; struct { int tables_pa; } pt = { 0 }; struct { bool off; } block = { false };
	bool coresOn = false, resetNeeded = false, clockChecked = true, acpmReady = false, memoryLow = false, shadersRest = false; volatile bool working = false; uint64_t restedSince = 0, lastJobNS = 0;
	uint32_t gpuRateKHz = 0, gpuBaseKHz = 0, gpuBoostKHz = 0; uint64_t powerUps = 0, powerUpNS = 0; thread_call_t idleCall = nullptr; IOLock *runtimeLock = nullptr; unsigned asks = 0;
	static uint64_t nowNS() { return now_ns; } void gpuClock(bool) {} void measureClock() {} void stillChange(bool) {} bool blockPower(bool) { return true; }
	void lockRuntime() { asks++; if (chain_on) { chain_on = false; locked = true; asked_at = now_ns; } else { assert(!locked); locked = true; } }
	bool coresUp(); void coresOff(); bool shadersBack(); void recover(); static void idleExpired(thread_call_param_t owner, thread_call_param_t unused); static uint64_t lastJobTimeout();
};
"""


def run(code, core):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_mali_core.h").write_text(core, encoding="utf-8")
        for name in ("b2l_mali_pt.h",):
            if (ARM / name).exists():
                (d / name).write_text((ARM / name).read_text(encoding="utf-8"), encoding="utf-8")
        text = SRC.replace("CODE", code.replace("CLASS", CLASS, 1)).replace("static uint64_t b2l_mali_set_as0(const struct b2l_mali_io *, int) { return 1; }\n", "")
        (d / "t.cpp").write_text(text, encoding="utf-8")
        subprocess.run(["c++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-missing-field-initializers", "-I", str(d), "-I", str(ARM),
                        str(d / "t.cpp"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], stderr=subprocess.DEVNULL).returncode


assert run(CODE, CORE) == 0
broken = 0
for old, new in (("if (rests && self->working) {", "if (false) {"), ("return !shadersRest || shadersBack();", "return true;"), ("__atomic_load_n(&gB2LCarRest, __ATOMIC_RELAXED) != 0 &&", "true &&"),
                 (" && !b2l_camera_streams()", ""), ("b2l_mfc_encoded_ms_ago() <= 2000", "true"), ("self->shadersRest = true;", "self->shadersRest = false;"),
                 ("		thread_call_enter_delayed(self->idleCall, deadline);\n", ""),
                 ("		recover();\n		return coresOn;", "		return coresOn;"), ("(b2l_gpu_car_rests() ? B2L_GPU_CAR_REST_MS :", "(b2l_gpu_car_rests() ? 0 + 60 :"),
                 ("idle >= B2L_RT_IDLE_MS * 1000000ull", "idle >= 3000000ull")):
    assert CODE.count(old) == 1, (CODE.count(old), old)
    assert run(CODE.replace(old, new), CORE) != 0, old
    broken += 1
for old, new in (("	if (!b2l_mali_clean_caches(io)) {\n		return 0;\n	}\n	b2l_mali_w(io, B2L_MALI_SHADER_PWROFF", "	b2l_mali_w(io, B2L_MALI_SHADER_PWROFF"),
                 ("return b2l_mali_wait(io, B2L_MALI_SHADER_READY, shader, shader, 20000);", "return 1;")):
    assert CORE.count(old) == 1, old
    assert run(CODE, CORE.replace(old, new)) != 0, old
    broken += 1
assert S.count("	working = true;\n") == 2 and S.count("	working = false;\n") == 2 and S.count('PE_parse_boot_argn("b2l_gpu_car_rest"') == 1
print("the shader cores between a car's pictures: %d broken variants noticed: PASS" % broken)
