#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: walking and running as the message locationd expects (bsd/dev/ssp/b2l_moving.h): each field at the place it was read
at in iOS 27.2.1, when a walk begins, turns into a run and ends, and that a phone without steps is never called still or driven.
Then one rule at a time is broken: the test has to notice."""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEXT = (ROOT / "xnu-overlay/bsd/dev/ssp/b2l_moving.h").read_text(encoding="utf-8")
HUB = (ROOT / "xnu-overlay/bsd/dev/b2l_shub.c").read_text(encoding="utf-8")
TEST = r"""
#include <stdio.h>
#include <stdlib.h>
#include "moving.h"
static void wrong(int line, const char *what) { printf("%d: %s\n", line, what); exit(1); }
#define NEED(x) do { if (!(x)) wrong(__LINE__, #x); } while (0)
static uint32_t u(const uint8_t *m, int at) { uint32_t v; memcpy(&v, m + at, 4); return v; }
static uint64_t l(const uint8_t *m, int at) { uint64_t v; memcpy(&v, m + at, 8); return v; }
static uint8_t m[B2L_MOVING_BYTES + 1];
int main(void)
{
	struct b2l_moving w; memset(&w, 0, sizeof(w));
	uint64_t now = 500000;
	/* nobody walks: nothing is said, however long */
	NEED(!b2l_moving_ended(&w, now) && !b2l_moving_ended(&w, now + 86400000) && !b2l_moving_steps(&w, 0, 0, now));
	/* a hand that moves: a few steps, then none; the next few are not added to them */
	NEED(!b2l_moving_steps(&w, 4, 2200, now) && !b2l_moving_steps(&w, 3, 1650, now + 2560) && !b2l_moving_ended(&w, now + 20000));
	now += 60000; NEED(!b2l_moving_steps(&w, 5, 2500, now) && w.steps == 5);
	/* a walk */
	now += 2560; NEED(b2l_moving_steps(&w, 5, 2560, now) && w.kind == 0x10 && w.steps == 10);
	m[B2L_MOVING_BYTES] = 0xa5; memset(m, 0xee, B2L_MOVING_BYTES); b2l_moving_message(&w, now, m);
	NEED(m[0] == 3 && m[1] == 1 && m[2] == 0 && m[3] == 0 && u(m, 4) == 0x10 && m[8] == 0 && m[9] == 0 && m[10] == 1 && m[11] == 0 && u(m, 12) == 1);
	NEED(l(m, 16) == now * 1000 && l(m, 24) == (now - 2560 - 2500) * 1000 && u(m, 32) == 0x10 && m[36] == 1 && m[91] == 0xff && m[92] == 0xff && m[B2L_MOVING_BYTES] == 0xa5);
	for (int i = 37; i < (int)B2L_MOVING_BYTES; i++) NEED(m[i] == 0 || i == 91 || i == 92);
	const uint64_t since = w.since_ms;
	/* it goes on: said again every ten seconds, with the same beginning, and by then for sure */
	unsigned said = 0; for (int i = 0; i < 12; i++) { now += 2560; NEED(!b2l_moving_ended(&w, now)); if (b2l_moving_steps(&w, 5, 2560, now)) { said++; b2l_moving_message(&w, now, m); } }
	NEED(said == 3 && w.kind == 0x10 && m[1] == 2 && l(m, 24) == since * 1000 && u(m, 12) == 4);
	/* one quick stretch is no run, two are */
	now += 2560; (void)b2l_moving_steps(&w, 7, 2560, now); NEED(w.kind == 0x10); now += 2560; (void)b2l_moving_steps(&w, 5, 2560, now); NEED(w.kind == 0x10 && w.other == 0);
	now += 2560; (void)b2l_moving_steps(&w, 7, 2560, now); NEED(w.kind == 0x10); now += 2560; NEED(b2l_moving_steps(&w, 7, 2560, now) && w.kind == 0x40 && w.since_ms == now);
	b2l_moving_message(&w, now, m); NEED(u(m, 4) == 0x40 && u(m, 32) == 0x40 && m[10] == 1);
	/* and back to a walk */
	now += 2560; (void)b2l_moving_steps(&w, 5, 2560, now); now += 2560; NEED(b2l_moving_steps(&w, 5, 2560, now) && w.kind == 0x10);
	b2l_moving_message(&w, now, m);
	now += 2560; (void)b2l_moving_steps(&w, 5, 2560, now); NEED(w.since_ms == now - 2560);
	/* the end: not known, and since the last step; never still, never driving; and once */
	NEED(!b2l_moving_ended(&w, now + 9999) && !b2l_moving_ended(&w, now - 1) && b2l_moving_ended(&w, now + 10000) && w.kind == 0 && w.since_ms == now);
	b2l_moving_message(&w, now + 10000, m); NEED(u(m, 4) == 0 && u(m, 32) == 0 && m[1] == 0 && m[10] == 0 && l(m, 24) == now * 1000 && l(m, 16) == (now + 10000) * 1000);
	NEED(!b2l_moving_ended(&w, now + 30000));
	/* a hub that kept its steps to itself in the dark: a crowd at once, with the time they took */
	now += 600000; NEED(b2l_moving_steps(&w, 300, 165000, now) && w.kind == 0x10 && w.since_ms == now - 165000);
	b2l_moving_message(&w, now, m); NEED(m[1] == 2);
	/* the first seconds after a start: no time before it */
	memset(&w, 0, sizeof(w)); NEED(b2l_moving_steps(&w, 20, 11000, 3000) && w.since_ms == 0);
	/* whatever comes: only these three kinds, and what is said is never in the future */
	srand(9); memset(&w, 0, sizeof(w)); now = 1000;
	for (int i = 0; i < 100000; i++) {
		now += (uint64_t)(rand() % 6000);
		const uint32_t n = (uint32_t)(rand() % 12);
		const bool tell = rand() % 3 ? b2l_moving_steps(&w, n, (uint64_t)n * (uint64_t)(300 + rand() % 400), now) : b2l_moving_ended(&w, now);
		if (tell) { b2l_moving_message(&w, now, m); NEED((u(m, 4) == 0 || u(m, 4) == 0x10 || u(m, 4) == 0x40) && l(m, 24) <= l(m, 16) && m[9] == 0); }
	}
	printf("ok\n");
	return 0;
}
"""
BROKEN = [
    ("#define B2L_MOVING_MESSAGE      3u", "#define B2L_MOVING_MESSAGE      4u"), ("|| now_ms - w->last_ms >= B2L_MOVING_END_MS) {\n\t\tw->steps = 0;", ") {\n\t\tw->steps = 0;"),
    ("\tif (w->steps < B2L_MOVING_STEPS) {\n\t\treturn false;\n\t}\n", ""), ("took_ms < now_ms ? now_ms - took_ms : 0", "now_ms - took_ms"), ("\t\tw->since_ms = w->first_ms;\n", "\t\tw->since_ms = now_ms;\n"),
    ("if (++w->other >= 2) {", "if (++w->other >= 1) {"), ("\t} else {\n\t\tw->other = 0;\n\t}\n", "\t}\n"), ("\treturn now_ms - w->said_ms >= B2L_MOVING_AGAIN_MS;", "\treturn false;"), ("now_ms < w->last_ms || ", ""),
    ("\tw->kind = B2L_MOVING_UNKNOWN;\n\tw->since_ms = w->last_ms;", "\tw->kind = 2;\n\tw->since_ms = w->last_ms;"), ("\tw->since_ms = w->last_ms;\n", ""), ("\tw->number++;\n", ""), ("\tw->said_ms = now_ms;\n", ""),
    ("memcpy(m + 16, &now_us, 8);", "memcpy(m + 24, &now_us, 8);"), ("\tm[91] = m[92] = 0xff;\n", ""), ("\tmemcpy(m + 32, &w->kind, 4);\n", ""), ("B2L_MOVING_RUN_MS       415u", "B2L_MOVING_RUN_MS       600u"),
    ("w->steps >= B2L_MOVING_SURE ? 2 : 1", "1"), ("\tw->last_ms = now_ms;\n", ""),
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
        (folder / "moving.h").write_text(text, encoding="utf-8")
        (folder / "t.c").write_text(TEST, encoding="utf-8")
        exe = folder / "t.exe"
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", *(["-Werror"] if number < 0 else []), "-I", str(folder), str(folder / "t.c"), "-o", str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True, errors="replace")
        if number < 0 and r.returncode:
            sys.exit(r.stdout + (r.stderr or ""))
        return r.returncode == 0

    assert tried(-1)
    with ThreadPoolExecutor(4) as pool:
        missed = [BROKEN[i][0] for i, ok in enumerate(pool.map(tried, range(len(BROKEN)))) if ok]
    assert not missed, missed
# the hub's driver: told before the steps they are of, and looked at when none come
tell = HUB[HUB.index("\nsteps_tell(uint64_t now)"):]
tell = tell[:tell.index("\n}\n")]
assert tell.index("walk.waiting_ms;") < tell.index("b2l_steps_message(") < tell.index("b2l_moving_steps(") < tell.index("b2l_hid_steps(") and "b2l_moving_ended(&moving, now)" in tell
print(f"moving: walking and running as locationd's message, and {len(BROKEN)} variants broken on purpose caught: PASS")
