#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the memory's clock with the GPU's (memoryWanted, memoryFollows, memoryLook and what stands beside them in B2LMali.cpp), against
a firmware that answers when it is told to and a phone in use: a film, a finger, a loaded processor, a picture that stands still, the display
off, a link that complains. The memory is never slower than the GPU's step asks, never slower than its highest with somebody there who
would feel it, and up before the GPU is. Then the code broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ARM = Path(__file__).resolve().parents[1] / "xnu-overlay/iokit/Kernel/arm"
S = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")


def function(name, kind):
    at = S.index("\nB2LMali::" + name + "(")
    return kind + S[at:S.index("\n}\n", at) + 3]


def define(name):
    at = S.index("#define " + name + " ")
    return S[at:S.index("\n", at) + 1]


CODE = "".join(define(n) for n in ("B2L_MIF_KHZ", "B2L_INT_KHZ", "B2L_INT_STANDBY_KHZ", "B2L_INT_REST_KHZ", "B2L_DISP_KHZ", "B2L_DISP_STILL_KHZ", "B2L_DISP_MOST_KHZ",
    "B2L_DISP_GRACE", "B2L_DISP_STANDBY_KHZ", "B2L_MIF_STANDBY_KHZ", "B2L_MIF_STANDBY_DEFAULT", "B2L_MIF_STILL_KHZ")) + "CLASS" + function("restClock", "bool") + \
    function("displayLook", "void") + function("displayMemory", "void") + function("sleepMemory", "void") + function("memoryWanted", "uint32_t") + \
    function("memoryFollows", "void") + function("memoryLook", "void") + function("stillChange", "void") + function("stillMemory", "void")
SRC = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include "b2l_mali_ask.h"
#include "b2l_gpu_ease.h"
enum { B2L_DVFS_MIF = 0, B2L_DVFS_INT = 1, B2L_DVFS_DISP = 6 };
typedef int *IOLock;
#define SECOND 1000000000ull
static uint64_t t = 1000 * SECOND, gB2LTouchedUntil, gB2LMemTurns, gB2LMemLowNS;
static uint32_t gB2LMemEase, domains[11] = { 2093000 }, still_ms, link_errors; static bool gB2LMemMay, answers = true; static unsigned asked, off_lines; static int mem_arg = -1;
static struct b2l_gpu_ease gB2LEase;
static int locked;
static int PE_parse_boot_argn(const char *n, void *to, int) { if (!strcmp(n, "b2l_mif_khz") && mem_arg >= 0) { *(int *)to = mem_arg; } return 0; }
static void IOLockUnlock(IOLock) { assert(locked); locked = 0; }
static int b2l_acpm_set_rate(const int *, int *, uint32_t domain, uint32_t khz) { assert(locked); asked += domain == 0; if (answers) { domains[domain] = khz; } return answers; }
static void b2l_diag_record(const char *f, ...) { off_lines += strstr(f, "GPU MEMORY: OFF") != 0; }
static void b2l_cores_want(bool) {}
static uint32_t b2l_fb_still_ms() { return still_ms; }
static uint32_t b2l_fb_link_errors() { const uint32_t e = link_errors; link_errors = 0; return e; }
CODE
static B2LMali m;
/* the clusters' thread for `ms`, one look in ten */
static void looks(unsigned ms, bool may) { for (unsigned i = 0; i < ms; i += 100) { t += SECOND / 10; m.stillMemory(still_ms >= 200 && may); m.displayLook(false); m.memoryLook(may); assert(!locked); } }
/* what jobSubmit does when b2l_ease_ran() says so */
static void step(unsigned to) { gB2LEase.step = to; m.lockRuntime(); m.memoryFollows(); IOLockUnlock(m.runtimeLock); }
static void work() { if (m.memoryLow) { m.lockRuntime(); m.stillChange(false); IOLockUnlock(m.runtimeLock); } }
int main()
{
	m.memoryFullKHz = 2093000;
	/* not before its trial, nor with b2l_mem_ease=0 */
	looks(2000, true); step(2); looks(1000, true); assert(asked == 0 && domains[0] == 2093000);
	gB2LMemEase = 1;
	/* a film: each step of the GPU's has its own */
	gB2LEase.step = 0; looks(300, true); assert(asked == 0);
	step(1); assert(domains[0] == 1794000); step(2); assert(domains[0] == 1352000 && gB2LMemTurns == 2 && asked == 2);
	looks(3000, true); assert(asked == 2 && gB2LMemLowNS >= 29 * SECOND / 10 && gB2LMemLowNS <= 31 * SECOND / 10);
	/* a heavy picture: up with the GPU */
	step(0); assert(domains[0] == 2093000 && asked == 3); step(2); assert(domains[0] == 1352000);
	/* a finger: at the look it causes, and also for whoever asks before that; down again when it is long gone */
	gB2LTouchedUntil = t + 3 * SECOND / 2; assert(m.memoryWanted() == 2093000); m.memoryLook(false); assert(domains[0] == 2093000);
	step(2); assert(domains[0] == 2093000); looks(1400, false); assert(domains[0] == 2093000);
	t += SECOND; looks(100, true); assert(domains[0] == 1352000);
	/* a processor at work, a camera, a video, a car: not allowed, whatever the GPU's step */
	m.memoryLook(false); assert(domains[0] == 2093000); step(2); step(1); looks(500, false); assert(domains[0] == 2093000);
	looks(100, true); assert(domains[0] == 1794000); step(2);
	/* the picture stands still: that clock is lower, and it is not raised by this; the next work goes where the GPU's step is */
	still_ms = 500; looks(300, true); assert(domains[0] == 676000 && m.memoryLow); step(2); assert(domains[0] == 676000);
	still_ms = 0; work(); assert(domains[0] == 1352000 && !m.memoryLow);
	still_ms = 500; looks(300, true); still_ms = 0; gB2LEase.step = 0; work(); assert(domains[0] == 2093000); step(2);
	/* the display goes off and comes back: the dark's own clocks, and its highest when the panel wakes */
	m.displayMemory(false, true); assert(domains[0] == 421000); asked = 0; step(1); step(2); looks(500, true); looks(500, false); assert(asked == 0 && domains[0] == 421000);
	m.sleepMemory(true); assert(domains[0] == 2093000); m.sleepMemory(false); m.displayMemory(true, true); assert(domains[0] == 2093000);
	looks(100, true); assert(domains[0] == 1352000);
	/* nobody answers: on the way up asked twice, then not at every look; and the clock is not known until somebody does */
	answers = false; asked = 0; m.memoryLook(false); assert(asked == 2 && m.mifKHz == 0); looks(500, false); assert(asked == 2);
	answers = true; looks(1000, false); assert(domains[0] == 2093000 && m.mifKHz == 2093000 && asked == 3);
	/* the link to the panel complains with the memory slower: up, and off until the next start */
	looks(1500, true); assert(domains[0] == 1352000); link_errors = 1; looks(200, true); assert(off_lines == 1 && gB2LMemEase == 0 && domains[0] == 2093000);
	step(2); looks(1000, true); assert(domains[0] == 2093000);
	/* complaints of before a wake, or with the memory at its highest for long: not this one's doing */
	gB2LMemEase = 1; m.displayMemory(false, true); m.displayMemory(true, true); m.displayLooks = 0; looks(200, true); assert(domains[0] == 1352000);
	link_errors = 1; looks(100, true); assert(gB2LMemEase == 1); m.memoryLook(false); looks(1500, false); link_errors = 1; looks(100, false); assert(gB2LMemEase == 1);
	/* the memory's clock left alone from the start on (b2l_mif_khz=0) */
	{ B2LMali n; asked = 0; n.mifKHz = 0; gB2LEase.step = 2; n.memoryLook(true); assert(asked == 0); }
	/* the pairs: a slower GPU never has a faster memory, and none is under what the controller reads many times over */
	for (unsigned i = 1; i < B2L_EASE_STEPS; i++) { assert(b2l_ease_memory_khz[i] < b2l_ease_memory_khz[i - 1] && b2l_ease_memory_khz[i] >= 1000000); }
	puts("the memory's clock with the GPU's: ok");
	return 0;
}
"""
CLASS = r"""
struct B2LMali {
	bool acpmReady = true; int acpm = 0, acpmDvfs = 0; static uint64_t nowNS() { return t; }
	volatile uint32_t mifKHz = 2093000; volatile bool panelSleeps = false, memoryLow = false, coresOn = false; uint32_t memoryFullKHz = 0; struct b2l_ask memoryAsk = {};
	int lock = 0; IOLock runtimeLock = &lock; void lockRuntime() { assert(!locked); locked = 1; }
	enum { restInterconnect, restDisplay, restCount }; uint32_t restKHz[restCount] = {}; bool restAsked[restCount] = {}; volatile bool busLow = false;
	bool displayFull = false; unsigned displayLooks = 0; struct b2l_ask displayAsk = {}; uint64_t memoryLooked = 0, memoryEased = 0;
	bool restClock(unsigned which, bool full); void displayLook(bool still); void displayMemory(bool on, bool cores); void sleepMemory(bool busy);
	uint32_t memoryWanted() const; void memoryFollows(); void memoryLook(bool may); void stillChange(bool rest); void stillMemory(bool rest);
};
"""


def run(code):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "t.cpp").write_text(SRC.replace("CODE", code.replace("CLASS", CLASS, 1)), encoding="utf-8")
        subprocess.run(["c++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ARM), str(d / "t.cpp"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], stderr=subprocess.DEVNULL).returncode


assert run(CODE) == 0
broken = 0
for old, new in (("__atomic_load_n(&gB2LMemEase, __ATOMIC_ACQUIRE) != 0 &&", "true &&"), ("__atomic_load_n(&gB2LMemMay, __ATOMIC_RELAXED) &&", "true &&"),
                 (" &&\n	    nowNS() >= __atomic_load_n(&gB2LTouchedUntil, __ATOMIC_RELAXED) ? with", " ? with"), ("(uint32_t)still : memoryWanted();", "(uint32_t)still : memoryFullKHz;"),
                 ("if (panelSleeps || memoryLow || !acpmReady || memoryFullKHz == 0 ||", "if (memoryLow || !acpmReady || memoryFullKHz == 0 ||"),
                 ("if (panelSleeps || memoryLow || !acpmReady || memoryFullKHz == 0 ||", "if (panelSleeps || !acpmReady || memoryFullKHz == 0 ||"),
                 (" || want == was || !b2l_ask_due(&memoryAsk, nowNS())", " || want == was"), ("mifKHz = answered ? want : 0;\n	gB2LMemTurns", "mifKHz = answered ? want : want;\n	gB2LMemTurns"),
                 ("__atomic_exchange_n(&gB2LMemEase, 0, __ATOMIC_ACQ_REL) != 0", "gB2LMemEase == 9"), ("displayLooks >= B2L_DISP_GRACE && ", ""),
                 ("nowNS() - memoryEased < 1000000000ull", "true"), ("since < 1000000000ull ? since : 0", "since > ~0ull - 9")):
    assert CODE.count(old) == 1, (CODE.count(old), old)
    assert run(CODE.replace(old, new)) != 0, old
    broken += 1
# where it is asked from: beside the GPU's clock, before it on the way up; the clusters' thread says who else is there; behind a mark of its own
submit = S[S.index("B2LMali::jobSubmit("):]
at = submit.index("if (b2l_ease_ran(&gB2LEase,")
order = [submit.index(x, at) for x in ("const bool up = b2l_ease_khz[gB2LEase.step] > gpuRateKHz;", "if (up) {", "memoryFollows();", "gpuClock(true);", "if (!up) {")]
assert order == sorted(order)
look = S[S.index("		memoryLook(enabled &&"):]
look = look[:look.index(";")]
for who in ("!dark", "!touched", "!load.boosted", "!one[0].boosted", "!one[1].boosted", "!one[2].boosted", "!drawing.on", "!b2l_camera_streams()", "gB2LVideoOn", "b2l_mfc_encoded_ms_ago() > 2000"):
    assert who in look, who
assert 'aheadTrial("MEMORY", "b2l_mem_ease", B2L_MEMORY_MARK_PATH,' in S and "__atomic_store_n(&gB2LVideoOn, on," in S
print("the memory's clock with the GPU's: %d broken variants noticed: PASS" % broken)
