#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: the meter in the panel's supply chip (b2l_panel_meter.h) against a chip of the test's own: a pointer in one register, a
byte at a time in another, a first round that takes its time, a bus that fails at every place; only the meter's two registers written.
Then the reading broken in each way that matters; and that it is asked only with the panel's lock held and its supplies on."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_panel_meter.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
static uint8_t reg[256]; static uint16_t live[8], held[8]; static unsigned bad, fail_at, asked; static uint32_t us, since; static bool measuring;
static bool one(void *c, uint8_t r, uint8_t *v, bool put)
{
	(void)c;
	if (fail_at != 0 && ++asked == fail_at) { return false; }
	if (put) {
		if (r != 0x0a && r != 0x0b) { bad++; return true; }
		if (r == 0x0a && (*v & 0x80) && !(reg[0x0a] & 0x80)) { memcpy(held, live, sizeof(held)); since = us; *v |= reg[0x0a] & 0x40; }
		if (r == 0x0b && ((reg[r] ^ *v) & 0x40)) { bad++; }
		reg[r] = *v;
		if ((reg[0x0b] & 0xb0) == 0x90 && (reg[0x0a] & 0xf) == 0xc) { measuring = true; }
		if (!(reg[0x0b] & 0x80)) { measuring = false; }
		return true;
	}
	if (r == 0x0c) { const unsigned at = reg[0x0b] & 0xf; if (us - since < 2000) { *v = 0xee; return true; } *v = (uint8_t)(held[at / 2] >> (at & 1 ? 8 : 0)); return true; }
	*v = reg[r];
	return true;
}
static void waits(void *c, uint32_t n) { (void)c; us += n; }
static const struct b2l_pm_io io = { 0, one, waits };
static void fresh(void) { memset(reg, 0, sizeof(reg)); reg[0x0a] = 0x05; reg[0x0b] = 0x63; bad = fail_at = asked = 0; measuring = false; for (unsigned i = 0; i < 8; i++) { live[i] = (uint16_t)(1000 + 0x111 * i); } live[0] = 65535; }
int main(void)
{
	uint32_t uw[8] = { 0 };
	fresh();
	NEED(b2l_pm_read(&io, uw) == 0 && bad == 0);
	NEED(b2l_pm_start(&io) && measuring && (reg[0x0b] & 0x40) == 0x40);
	NEED(b2l_pm_read(&io, uw) == 0 && uw[0] == 0);
	for (unsigned round = 0; round < 3; round++) {
		reg[0x0a] = (uint8_t)((reg[0x0a] & ~0x80) | 0x40);      /* a round is over: the hold ends by itself */
		live[1] = (uint16_t)(400 + round);
		us += 16000000;
		NEED(b2l_pm_read(&io, uw) == 1 && bad == 0);
		NEED(uw[0] == 16056075u && uw[1] == (400 + round) * 245u && uw[2] == (1000 + 0x222) * 306u / 10 && uw[3] == (1000 + 0x333) * 1525ull / 100 && uw[7] == (1000 + 0x777) * 50u);
	}
	NEED(measuring && b2l_pm_stop(&io) && !measuring && bad == 0);
	/* a bus that fails at each place in turn */
	for (unsigned at = 1; at < 60; at++) {
		fresh();
		fail_at = at;
		const bool started = b2l_pm_start(&io);
		NEED(started == (at > 4) && bad == 0);
		if (started) { reg[0x0a] |= 0x40; us += 16000000; const int r = b2l_pm_read(&io, uw); NEED(r == (asked < at ? 1 : -1) && bad == 0); }
	}
	printf("ok\n");
	return 0;
}
"""
MUTANTS = [("(now & ~mask) | value", "value"), ("io->wait(io->ctx, 2000);", ""), ("(v & 0x40u) == 0", "0"), ("(uint8_t)(2 * i + 1)", "(uint8_t)(2 * i)"),
           ("{ 24500, 24500, 3060,", "{ 24500, 3060, 24500,"), ("B2L_PM_CONTROL, 0x80, 0x80)", "B2L_PM_CONTROL, 0x80, 0)")]


def main():
    text = (ARM / "b2l_panel_meter.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="b2l-meter-") as d:
        d = Path(d)
        (d / "t.c").write_text(SRC)

        def run(header, name):
            (d / name).mkdir()
            (d / name / "b2l_panel_meter.h").write_text(header, encoding="utf-8")
            exe = d / name / "t"
            c = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-O1", "-I", str(d / name), str(d / "t.c"), "-o", str(exe)], capture_output=True, text=True)
            assert c.returncode == 0, c.stderr[-1500:]
            return subprocess.run([str(exe)], capture_output=True, text=True)

        r = run(text, "real")
        assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
        for i, (a, b) in enumerate(MUTANTS):
            assert text.count(a) == 1, (i, text.count(a), a)
            assert run(text.replace(a, b), f"m{i}").returncode != 0, f"the change {i} went unnoticed: {a!r}"
    part = (ARM / "B2LPanelMeter.h").read_text(encoding="utf-8")
    part = part[part.index("\nb2l_fb_panel_meter("):]
    assert part.index("IOLockLock(fb->fPanelLock);") < part.index("!fb->fPower.cut") < part.index("b2l_pp_find(") < part.index("b2l_pm_start(") < part.index("IOLockUnlock(fb->fPanelLock);")
    print(f"the panel's own meter: units, first round, a bus that fails; {len(MUTANTS)} broken ones caught: PASS")


main()
