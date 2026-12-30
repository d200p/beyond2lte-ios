#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: the GPU's clock with little to do (b2l_gpu_ease.h), against pictures made up: a film at 24 and at 30, a small thing that
turns at 60, the interface being moved, one heavy picture among light ones, a clock that ticks once a second. How long each picture
takes at the clock it finds; when it is down, when it is up again; and the rule broken on purpose."""
from pathlib import Path
import subprocess, sys, tempfile
ARM = Path(__file__).resolve().parents[1] / "xnu-overlay/iokit/Kernel/arm"
RULE = (ARM / "b2l_gpu_ease.h").read_text(encoding="utf-8")
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_gpu_ease.h"
#define MS 1000000ull
static struct b2l_gpu_ease e;
static uint64_t t, longest;
/* one picture: chains of 0.1 ms at the top clock, one after the other, and then nothing until its time is over */
static void picture(uint64_t top_ns, uint64_t every, int may)
{
	const uint64_t from = t;
	for (uint64_t done = 0; done < top_ns; done += MS / 10) {
		const uint32_t khz = b2l_ease_khz[e.step];
		const uint64_t ran = MS / 10 * 702000 / khz;
		t += ran; (void)b2l_ease_ran(&e, t, ran, khz, may);
	}
	longest = t - from > longest ? t - from : longest;
	if (t < from + every) { t = from + every; }
}
static void pictures(unsigned n, uint64_t top_ns, uint64_t every, int may) { longest = 0; for (unsigned i = 0; i < n; i++) { picture(top_ns, every, may); } }
static void anew(void) { memset(&e, 0, sizeof(e)); t += 100000 * MS; }
int main(void)
{
	/* a film: 2 ms every 41.7: at the lowest within 2.2 s, and it stays there */
	anew(); pictures(53, 2 * MS, 41667 * MS / 1000, 1); assert(e.step == 2 && e.downs == 2);
	pictures(2000, 2 * MS, 41667 * MS / 1000, 1); assert(e.step == 2 && e.bursts == 0 && longest < 4 * MS);
	/* not before 0.8 s */
	anew(); pictures(18, 2 * MS, 41667 * MS / 1000, 1); assert(e.step == 0);
	/* a small thing that turns: 1.5 ms at 60 */
	anew(); pictures(200, 15 * MS / 10, 16667 * MS / 1000, 1); assert(e.step == 2 && longest < 3 * MS);
	/* 4 ms at 60 is a quarter of the time: the middle step, and no lower */
	anew(); pictures(1000, 4 * MS, 16667 * MS / 1000, 1); assert(e.step == 1 && e.bursts == 0 && longest < 6 * MS);
	/* the interface as it scrolls, 5.5 ms at 60: never down */
	anew(); pictures(1000, 55 * MS / 10, 16667 * MS / 1000, 1); assert(e.step == 0 && e.downs == 0);
	/* one heavy picture among light ones: up in the middle of it, 3 ms late at the most */
	anew(); pictures(300, 1 * MS, 16667 * MS / 1000, 1); assert(e.step == 2);
	pictures(1, 11 * MS, 16667 * MS / 1000, 1); assert(e.step == 0 && e.bursts == 1 && longest < 145 * MS / 10);
	/* and then twice as long before the next try */
	pictures(90, 1 * MS, 16667 * MS / 1000, 1); assert(e.step == 0); pictures(20, 1 * MS, 16667 * MS / 1000, 1); assert(e.step == 1);
	/* heavy ones that come again and again: soon it does not try any more, 13 s between two tries */
	anew(); for (int i = 0; i < 60; i++) { pictures(100, 1 * MS, 16667 * MS / 1000, 1); pictures(1, 11 * MS, 16667 * MS / 1000, 1); }
	assert(e.looks > 4 && e.bursts < 12);
	/* a finger: up at the first chain, and it is as if nothing had been counted */
	anew(); pictures(300, 1 * MS, 16667 * MS / 1000, 1); assert(e.step == 2); e.looks = 64;
	assert(b2l_ease_ran(&e, t + MS / 10, MS / 10, 433000, 0) == 1 && e.step == 0 && e.looks == B2L_EASE_LOOKS && e.quiet == 0);
	pictures(2000, 1 * MS, 16667 * MS / 1000, 0); assert(e.step == 0);
	/* a clock not known counts as the top one, and nothing comes down on it */
	anew(); for (int i = 0; i < 2000; i++) { t += 16 * MS; assert(!b2l_ease_ran(&e, t, MS / 10, 0, 1) && e.step == 0); }
	/* something that ticks once a second says nothing, whatever the step was */
	anew(); pictures(300, 2 * MS, 1000 * MS, 1); assert(e.step == 0 && e.downs == 0);
	pictures(300, 1 * MS, 16667 * MS / 1000, 1); assert(e.step == 2); const unsigned downs = e.downs; pictures(300, 2 * MS, 1000 * MS, 1); assert(e.step == 2 && e.downs == downs);
	/* the time by step: what passed between chains, the long pauses left out */
	anew(); const uint64_t from = t; pictures(600, 1 * MS, 16667 * MS / 1000, 1);
	const uint64_t all = e.spent[0] + e.spent[1] + e.spent[2]; assert(all <= t - from && all + 20 * MS > t - from && e.spent[2] > e.spent[0]);
	/* a clock under the lowest step (heat, a weak cell): more time for less work, never down for it */
	anew(); for (int i = 0; i < 1000; i++) { t += 9 * MS; (void)b2l_ease_ran(&e, t, 9 * MS, 325000, 1); } assert(e.step == 0);
	puts("the GPU's clock with little to do: ok");
	return 0;
}
"""
def run(rule):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_gpu_ease.h").write_text(rule, encoding="utf-8")
        (d / "t.c").write_text(SRC, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], stderr=subprocess.DEVNULL).returncode
assert run(RULE) == 0
broken = 0
for old, new in (("e->debt > B2L_EASE_BURST_NS", "e->debt > B2L_EASE_BURST_NS * 2"), ("e->looks * 2", "e->looks"), ("if (!may || khz == 0)", "if (may < 0 || khz == 0)"),
                 ("if (!may || khz == 0)", "if (!may)"), ("since >= B2L_EASE_GAP_NS) {\n\t\te->from", "since >= ~0ull) {\n\t\te->from"), ("1000, 300, 200", "1000, 300, 290"),
                 ("1000, 300, 200", "1000, 400, 200"), ("++e->quiet >= e->looks", "++e->quiet >= 1"), ("ran * (khz < b2l_ease_khz[0] ? khz : b2l_ease_khz[0]) / b2l_ease_khz[0]", "ran / 4"),
                 ("e->debt - since / 2 : 0) + ran", "e->debt : 0) + ran"), ("\t\te->looks = B2L_EASE_LOOKS;\n\t\treturn was != 0;", "\t\treturn was != 0;"), ("if (since < B2L_EASE_GAP_NS) {", "if (1) {")):
    assert RULE.count(old) >= 1, old
    try:
        assert run(RULE.replace(old, new, 1)) != 0, old
    except subprocess.CalledProcessError:
        raise SystemExit("does not compile: " + old)
    broken += 1
driver = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")
assert driver.count("b2l_ease_ran(&gB2LEase,") == 1 and "most = b2l_ease_khz[gB2LEase.step];" in driver
print("the GPU's clock: ok, %d broken variants noticed: PASS" % broken)
