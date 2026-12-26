#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 159: the steps the sensor hub counts as the message locationd expects (bsd/dev/ssp/b2l_steps.h): each field at
the place it was read at in iOS 27.2.1, the numbers a walk and a run give, a hub that speaks rarely or nonsense, and
nothing lost between two messages. Then one rule at a time is broken: the test has to notice."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEXT = (ROOT / "xnu-overlay/bsd/dev/ssp/b2l_steps.h").read_text(encoding="utf-8")
TEST = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "steps.h"
static uint32_t u(const uint8_t *m, int at) { uint32_t v; memcpy(&v, m + at, 4); return v; }
static float f(const uint8_t *m, int at) { float v; memcpy(&v, m + at, 4); return v; }
static double size_of(double x) { return x < 0 ? -x : x; }
#define NEARLY(a, b) (size_of((double)(a) - (double)(b)) <= 1e-4 * size_of((double)(b)) + 1e-9)
static struct b2l_steps s; static uint8_t m[B2L_STEPS_BYTES];
int main(void)
{
	/* the floats, against the compiler's own */
	const uint64_t nums[] = { 1, 3, 7, 100000, 999, 1000, 1024, 1ull << 39, 123456789 }, dens[] = { 1, 3, 1000, 1024, 71 * 1800, 1ull << 39, 999999 };
	for (unsigned i = 0; i < 9; i++) for (unsigned k = 0; k < 7; k++) {
		const uint32_t bits = b2l_float_bits(nums[i], dens[k]); float v; memcpy(&v, &bits, 4);
		assert(size_of((double)v - (double)nums[i] / (double)dens[k]) <= (double)nums[i] / (double)dens[k] * 1.2e-7);
	}
	assert(b2l_float_bits(0, 5) == 0 && b2l_float_bits(5, 0) == 0 && b2l_float_bits(1, 1) == 0x3f800000);
	/* a walk: ten steps at once (the hub waits to be sure), then one each 550 ms */
	uint64_t now = 100000;
	assert(!b2l_steps_due(&s, now));
	b2l_steps_add(&s, 10, now); assert(s.waiting == 10 && !b2l_steps_due(&s, now + 2559) && b2l_steps_due(&s, now + 2560));
	for (int i = 0; i < 4; i++) { now += 550; b2l_steps_add(&s, 1, now); }
	now = 102560; assert(b2l_steps_due(&s, now));
	memset(m, 0xee, sizeof(m)); b2l_steps_message(&s, m);
	assert(m[0] == 4 && m[1] == 71 && m[2] == 0 && m[3] == 0 && u(m, 4) == 14 && m[36] == 14);
	for (int i = 8; i < 28; i++) assert(m[i] == 0);                         /* no floors, and nothing where nothing is known */
	for (int i = 52; i < 64; i++) assert(m[i] == 0);
	assert(m[37] == 0 && m[38] == 0 && m[39] == 0);
	assert(NEARLY(f(m, 40), 1.818) && NEARLY(f(m, 28), 1 / (0.71 * 1.818)) && NEARLY(f(m, 32), 14 * 0.55) && u(m, 44) == 14 * 550000 && u(m, 48) == u(m, 44));
	assert(!b2l_steps_due(&s, now + 100000) && s.waiting == 0);
	/* a run, straight on */
	now = 102200;
	for (int i = 0; i < 8; i++) { now += 350; b2l_steps_add(&s, 1, now); }
	b2l_steps_message(&s, m);
	assert(u(m, 4) == 22 && m[36] == 8 && m[1] >= 95 && m[1] <= 105 && f(m, 40) > 2.6 && f(m, 40) < 2.9 && f(m, 28) > 0.3 && f(m, 28) < 0.4);
	/* the hub quiet for ten minutes, then a crowd of steps at once: not ten minutes of walking */
	now += 600000; b2l_steps_add(&s, 300, now); b2l_steps_message(&s, m);
	assert(u(m, 4) == 322 && m[36] == 255 && u(m, 48) == 300 * 550000u && m[1] == 71 && NEARLY(f(m, 32), 14 * 0.55 + 8 * 0.35 + 300 * 0.55));
	/* the time since the last report is the time they took, as long as a person can walk like that */
	now += 20000; b2l_steps_add(&s, 20, now); b2l_steps_message(&s, m); assert(u(m, 48) == 20000000 && NEARLY(f(m, 40), 1) && m[1] == 47);
	now += 20 * 1500; b2l_steps_add(&s, 20, now); b2l_steps_message(&s, m); assert(u(m, 48) == 30000000 && m[1] == 36);
	now += 20 * 1500 + 1; b2l_steps_add(&s, 20, now); b2l_steps_message(&s, m); assert(u(m, 48) == 11000000);
	now += 20 * 250; b2l_steps_add(&s, 20, now); b2l_steps_message(&s, m); assert(u(m, 48) == 5000000 && m[1] == 137);
	now += 20 * 250 - 1; b2l_steps_add(&s, 20, now); b2l_steps_message(&s, m); assert(u(m, 48) == 11000000);
	/* nonsense is no step; a day's worth is */
	const uint32_t before = s.total;
	b2l_steps_add(&s, 0, now); b2l_steps_add(&s, 100001, now); b2l_steps_add(&s, 0xffffffffu, now); assert(s.total == before && !s.waiting);
	now += 86400000; b2l_steps_add(&s, 100000, now); b2l_steps_message(&s, m); assert(u(m, 4) == before + 100000 && u(m, 48) == UINT32_MAX && m[36] == 255);
	/* whatever comes, nothing is lost: what was told adds up to what was counted, and the count never goes back */
	uint64_t sum = 0; uint32_t last = s.total;
	const uint32_t start = s.total;
	srand(5);
	for (int i = 0; i < 200000; i++) {
		now += (uint64_t)(rand() % 900);
		if (rand() % 3 == 0) { const uint32_t n = 1 + (uint32_t)(rand() % 4); sum += n; b2l_steps_add(&s, n, now); }
		if (b2l_steps_due(&s, now)) {
			b2l_steps_message(&s, m);
			assert(u(m, 4) - last == m[36] && u(m, 4) > last && m[1] >= 36 && m[1] <= 137 && f(m, 40) > 0.6f && f(m, 40) < 4.1f && f(m, 28) > 0.1f && f(m, 28) < 5);
			last = u(m, 4);
		}
	}
	assert(s.total - start == sum && last + s.waiting == s.total);
	return 0;
}
"""
BROKEN = [
    ("#define B2L_STEPS_MESSAGE       4u", "#define B2L_STEPS_MESSAGE       3u"),
    ("steps == 0 || steps > B2L_STEPS_MOST", "steps == 0"),
    ("took < (uint64_t)steps * B2L_STEP_LEAST_MS || ", ""),
    (" || took > (uint64_t)steps * B2L_STEP_MOST_MS", ""),
    ("\tif (s->waiting == 0) {\n\t\ts->first_ms = now_ms;\n\t}\n", "\ts->first_ms = now_ms;\n"),
    ("\ts->waiting += steps;", "\ts->waiting = steps;"),
    ("\ts->waiting_ms += took;", "\ts->waiting_ms = took;"),
    ("\ts->active_ms += took;", "\ts->active_ms = took;"),
    ("\ts->total += steps;", "\ts->total = steps;"),
    ("\ts->waiting = 0;\n", ""),
    ("\ts->waiting_ms = 0;\n", ""),
    ("s->waiting > 255 ? 255 : s->waiting", "s->waiting"),
    ("v > UINT32_MAX ? UINT32_MAX : (uint32_t)v", "(uint32_t)v"),
    ("m + 28, b2l_float_bits(100000, length * rate)", "m + 28, b2l_float_bits(length * rate, 100000)"),
    ("m + 32, b2l", "m + 24, b2l"),
    ("m + 40, b2l", "m + 36, b2l"),
    ("m + 44, ", "m + 52, "),
    ("while (num >= den << 1) {", "while (num > den << 1) {"),
    ("return s->waiting != 0 && ", "return "),
    ("17 + 30 * rate / 1000", "30 * rate / 1000"),
]
with tempfile.TemporaryDirectory() as d:
    d = Path(d)

    def tried(number):
        text = TEXT
        if number >= 0:
            old, new = BROKEN[number]
            assert text.count(old) == 1, (old, text.count(old))
            text = text.replace(old, new)
        folder = d / f"v{number}"
        folder.mkdir()
        (folder / "steps.h").write_text(text, encoding="utf-8")
        (folder / "t.c").write_text(TEST, encoding="utf-8")
        exe = folder / "t.exe"
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", *([] if number < 0 else ["-Wno-error"]), "-I", str(folder), str(folder / "t.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, errors="replace")
        if number < 0 and r.returncode:
            sys.exit(r.stdout + r.stderr)
        return r.returncode == 0

    assert tried(-1)
    with ThreadPoolExecutor(4) as pool:
        missed = [BROKEN[i][0] for i, ok in enumerate(pool.map(tried, range(len(BROKEN)))) if ok]
    assert not missed, missed
print(f"steps: the hub's count as locationd's message, and {len(BROKEN)} variants broken on purpose caught: PASS")
