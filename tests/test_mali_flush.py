#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: what a flush of the GPU's caches costs (B2LMali::measureFlush), and the switch that hangs on it (leaveTrial).

Both as they are in the kernel, on a made-up GPU that takes longer for every flush asked of it. Held to: the six ways and three
jobs run with the bits they are named after; and geometry leaves the caches to its pixels only when the picture was right in every
way, nothing was left unmeasured and the job was shorter by enough; not twice after tries that never ended; off when a chain goes wrong."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
mali = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def body(start, end):
    a = mali.index(start)
    return mali[a:mali.index(end, a)]


measure = body("void\nB2LMali::buildPass(bool fill)", "void\nB2LMali::runPass()\n")
leave = body("#define B2L_LEAVE_MARK_PATH", "/*\n * Round 144: chains are not handed over while iOS starts")
trial = re.search(r"#define B2L_BESIDE_TRIAL\s+(\S+)", mali).group(1)
defines = "\n".join(l for l in mali.splitlines() if re.match(r"#define B2L_GPU_\w+\s", l) and not l.endswith("\\") and "(" not in l.split()[1])
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_mali_core.h"
#include "b2l_mali_draw.h"
#include "b2l_mali_shaders.h"
#define bcopy(a, b, n) memcpy(b, a, n)
#define FALSE 0
#define TRUE 1
#define B2L_MALI_VA_LOG2 48
typedef uint64_t addr64_t;
DEFINES
#define B2L_BESIDE_TRIAL TRIAL
static char said[8][400];
static int told;
#define b2l_diag_record(...) ((void)snprintf(said[told++ % 8], sizeof(said[0]), __VA_ARGS__))
static uint64_t t;
static void flush_dcache64(addr64_t, unsigned, int) {}

/* the GPU: a job takes 1000 cycles, and more for what its configuration asks for */
struct mem { uint8_t *p; void *getBytesNoCopy() { return p; } };
static uint32_t regs[0x3000], up, runs, cycles, dear = 700, hang_at, seen[6][2];
static uint32_t rd(void *, uint32_t r)
{
	t += 100;
	return r == B2L_MALI_JOB_IRQ_RAWSTAT ? up : r == B2L_MALI_CYCLE_COUNT_LO ? cycles : r == B2L_MALI_GPU_IRQ_RAWSTAT ? ~0u :
	    r == B2L_MALI_AS0 + B2L_MALI_AS_STATUS ? 0 : regs[r / 4];
}
static void wr(void *, uint32_t r, uint32_t v)
{
	regs[r / 4] = v;
	if (r == B2L_MALI_JOB_IRQ_CLEAR) { up &= ~v; }
	for (unsigned s = 0; s < 2; s++) {
		const uint32_t js = B2L_MALI_JS0 + s * B2L_MALI_JS_STRIDE, both = B2L_MALI_JS_START_FLUSH | B2L_MALI_JS_END_FLUSH;
		if (r != js + B2L_MALI_JS_COMMAND_NEXT) { continue; }
		const uint32_t c = regs[(js + B2L_MALI_JS_CONFIG_NEXT) / 4];
		const bool empties = c & B2L_MALI_JS_START_MMU;
		assert((c & ~both) == (B2L_MALI_JS_CONFIG & ~both & ~(empties ? 0 : B2L_MALI_JS_START_MMU)) && !(c & B2L_MALI_JS_CONFIG_REDUCE));
		const uint32_t end = c & B2L_MALI_JS_END_FLUSH;
		const unsigned way = ((c & B2L_MALI_JS_START_FLUSH) ? 0 : end == B2L_MALI_JS_END_FLUSH ? 1 : end == B2L_MALI_JS_END_CLEAN ? 2 : 3) + (empties ? 0 : 4);
		assert(way % 4 != 0 || end == B2L_MALI_JS_END_FLUSH);
		seen[way][s]++;
		cycles += 1000 + (way % 4 == 0 ? 500 : 0) + (empties ? 90 : 0) + (end == B2L_MALI_JS_END_FLUSH ? dear : end != 0 ? dear / 2 : 0);
		if (++runs != hang_at) { up |= 1u << s; }
	}
}
static void dl(void *, uint32_t us) { t += us * 1000ull; }
static uint64_t us_now(void *) { return t / 1000; }
static int right;                               /* the ways after which the picture is as it should be */
struct B2LMali {
	struct b2l_mali_io io;
	mem *control, *target, *texture;
	static uint64_t nowNS() { return t += 50; }
	void reportFault(unsigned) {}
	bool checkPass(uint64_t way, uint64_t) { return (right >> way) & 1; }
	void buildPass(bool);
	void measureFlush();
};

/* the start's arguments, the marks on the disk, and the passes that go by while the trial waits */
static int arg = 1, mark_ok = 1, begun, ended, slept, wrong_at;
static bool PE_parse_boot_argn(const char *n, int *v, int) { assert(!strcmp(n, "b2l_gpu_leave")); *v = arg; return true; }
static uint32_t gB2LChainBeside, gB2LChainLeave;
static uint64_t gB2LLeftEver;
static bool b2l_try_begin(const char *) { begun++; assert(!gB2LChainLeave); return mark_ok; }
static void b2l_try_end(const char *) { ended++; }
static void IOSleep(unsigned) { gB2LLeftEver += 1000; if (++slept == wrong_at) { gB2LChainLeave = 0; } }
MEASURE
LEAVE

static bool goes(int ways_right, uint32_t flush_cycles, uint32_t hangs)
{
	static B2LMali m;
	static mem c = { (uint8_t *)calloc(1, B2L_GPU_MEM_BYTES) }, g = { (uint8_t *)calloc(1, B2L_GPU_RT_BYTES) },
	    x = { (uint8_t *)calloc(1, 2 * B2L_GPU_TEX_BYTES) };
	m.io = { NULL, rd, wr, dl, us_now, NULL };
	m.control = &c; m.target = &g; m.texture = &x;
	right = ways_right; dear = flush_cycles; hang_at = hangs;
	runs = up = 0; memset(seen, 0, sizeof(seen));
	gB2LChainLeave = 0; gB2LLeftEver = 0; begun = ended = slept = told = 0;
	m.measureFlush();
	leaveTrial();
	return gB2LChainLeave != 0;
}
int main(void)
{
	gB2LChainBeside = 1;
	assert(goes(0x0f, 7000, 0) && gB2LFlushSpare == 7000 && strstr(said[0], "pictures wrong 0x30"));     /* the last two ways are only looked at */
	assert(goes(0x3f, 7000, 0) && gB2LFlushSpare == 7000 && begun == 1 && ended == 1 && slept == 5);
	assert(runs == 108 && strstr(said[0], "at the end 8090 8090 8090") && strstr(said[0], "not at all 1090 1090 1090; pictures wrong 0x0"));
	assert(strstr(said[1], "both ends 8500 8500 8500, at the end 8000 8000 8000"));
	for (int w = 0; w < 6; w++) { assert(seen[w][B2L_MALI_SLOT_TILER] == 6 && seen[w][B2L_MALI_SLOT_FRAGMENT] == 12); }
	assert(strstr(said[3], "it stays"));
	/* a wrong picture in any way, too little to gain, one chain at a time, not wanted: nothing changes and no mark is made */
	for (int w = 0; w < 4; w++) { assert(!goes(0xf & ~(1 << w), 7000, 0) && gB2LFlushSpare == 0 && !begun); }
	assert(!goes(0xf, 700, 0) && gB2LFlushSpare == 700 && !begun);
	gB2LChainBeside = 0; assert(!goes(0xf, 7000, 0) && !begun); gB2LChainBeside = 1;
	arg = 0; assert(!goes(0xf, 7000, 0) && !begun); arg = 1;
	/* a job that does not end, whichever: what was not measured is no gain */
	for (uint32_t n = 1; n <= 108; n++) { assert(!goes(0xf, 7000, n) && gB2LFlushSpare == 0 && !begun && runs == n); }
	/* two tries that never ended; and a chain that goes wrong during the trial */
	mark_ok = 0; assert(!goes(0xf, 7000, 0) && begun == 1 && !ended); mark_ok = 1;
	wrong_at = 2; assert(!goes(0xf, 7000, 0) && ended == 1 && slept == 2 && strstr(said[3], "off"));
	printf("the flush measured, and the switch that hangs on it: ok\n");
	return 0;
}
'''
BROKEN = (
    ("					wrong |= 0x200;", "					wrong |= 0;"),
    ("			wrong |= 1u << way;\n", ""),
    ("gB2LFlushSpare < B2L_LEAVE_LEAST || ", ""),
    ("B2L_MALI_JS_END_FLUSH, B2L_MALI_JS_END_CLEAN, 0,", "B2L_MALI_JS_END_FLUSH, 2u << 12, 0,"),
    ("(wrong & ~0x30u) == 0", "wrong == 0"),
    ("(way < 4 ? kept : kept & ~B2L_MALI_JS_START_MMU)", "kept"),
)
with tempfile.TemporaryDirectory() as d:
    def run(name, change=None):
        """The whole test on the kernel's text, or with one thing in it broken."""
        text = (measure, leave)
        if change:
            assert sum(p.count(change[0]) for p in text) == 1, change
            text = tuple(p.replace(*change) for p in text)
        c, exe = Path(d) / (name + ".cpp"), Path(d) / name
        c.write_text(SRC.replace("MEASURE", text[0]).replace("LEAVE\n\nstatic bool goes", text[1] + "\nstatic bool goes")
                     .replace("DEFINES", defines).replace("B2L_BESIDE_TRIAL TRIAL", "B2L_BESIDE_TRIAL " + trial), encoding="utf-8")
        subprocess.run(["c++", "-std=c++17", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-Wno-unused-function",
                        "-Wno-missing-braces", "-Werror", "-fsanitize=address,undefined", "-I", str(ARM), str(c), "-o", str(exe)], check=True)
        return subprocess.run([str(exe)], capture_output=change is not None)
    assert run("whole").returncode == 0
    for n, b in enumerate(BROKEN):
        assert run("broken%d" % n, b).returncode != 0, b
print("the flush: %d variants broken on purpose are noticed" % len(BROKEN))
