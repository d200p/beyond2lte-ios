#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: the chip's own safety nets (b2l_guard.h) on made-up registers. The watchdog must end what is not fed within 30 seconds
and never what is; the interconnect's watchers must all count, and tell who did not answer, where; the temperature units are only
read; the four clocks that halve must keep every other bit; the words for the cache before the memory are stock's. Then the file
broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_guard.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
static struct { uint32_t at, v; } cells[400];
static unsigned used, writes, reads_of_unit_writes;
static uint32_t deaf;           /* a register that takes nothing */
static uint32_t *cell(uint32_t at)
{
	for (unsigned i = 0; i < used; i++) { if (cells[i].at == at) { return &cells[i].v; } }
	cells[used].at = at;
	cells[used].v = 0;
	return &cells[used++].v;
}
/* the watchdog as the chip has it: it counts down at 26 MHz / prescaler / 128 while bit 5 is up, and restarts with bit 0 */
static double left;
static int restarted;
static uint32_t rd(void *c, uint32_t at)
{
	(void)c;
	if (at == B2L_WDT_COUNT) { return (uint32_t)left; }
	return *cell(at);
}
static void wr(void *c, uint32_t at, uint32_t v)
{
	(void)c;
	writes++;
	if (at == deaf) { return; }
	if ((at & 0xffff0000u) == B2L_TMU_CPUS || (at & 0xffff0000u) == B2L_TMU_REST) { reads_of_unit_writes++; }
	if (at == B2L_WDT_COUNT) { left = v; return; }
	*cell(at) = v;
}
static const struct b2l_guard_io io = { 0, rd, wr };
static void second(void)
{
	const uint32_t c = *cell(B2L_WDT_CONTROL);
	if (!(c & 0x20)) { return; }
	const double hz = 26000000.0 / ((c >> 8 & 0xff) + 1) / (double)(16u << (c >> 3 & 3));
	left -= hz;
	if (left <= 0) {
		if ((c & 1) && (*cell(0x15861244u) & 4)) { restarted = 1; }
		left = *cell(B2L_WDT_RELOAD);
	}
}
int main(void)
{
	/* the watchdog */
	*cell(0x15861244u) = 0xf0;
	left = 7;
	NEED(b2l_wdt_start(&io));
	NEED(*cell(0x15861244u) == 0xf4);
	int s;
	for (s = 0; s < 100 && !restarted; s++) { second(); }
	NEED(restarted && s >= 29 && s <= 31);
	restarted = 0;
	NEED(b2l_wdt_start(&io));
	for (s = 0; s < 3600; s++) { second(); if (s % 14 == 13) { b2l_wdt_feed(&io); } }
	NEED(!restarted);
	b2l_wdt_stop(&io);
	for (s = 0; s < 3600; s++) { second(); }
	NEED(!restarted);
	NEED(B2L_WDT_FEED_SECONDS + 6 < B2L_WDT_SECONDS / 2);
	deaf = B2L_WDT_RELOAD;
	*cell(B2L_WDT_RELOAD) = 3;
	NEED(!b2l_wdt_start(&io) && !(*cell(B2L_WDT_CONTROL) & 0x20));  /* and is left still */
	deaf = 0;

	/* the watchers: all different, none of them another's */
	for (unsigned i = 0; i < B2L_WATCH_ENDS; i++) {
		NEED((b2l_watch_ends[i].at & 0xffffu) == 0x3000u && b2l_watch_ends[i].at >= 0x1a800000u && b2l_watch_ends[i].at < 0x1bc00000u);
		for (unsigned j = 0; j < i; j++) { NEED(b2l_watch_ends[i].at != b2l_watch_ends[j].at); }
	}
	*cell(0x1b8b3000u + 0x2010u) = 1;
	*cell(0x1b8b3000u + 0x2014u) = 0xfffff;
	deaf = 0x1ac73000u + 0x2010u;
	struct b2l_watch_end_found f = b2l_watch_start(&io);
	NEED(f.counted == 1 && f.refused == 1 && f.set == B2L_WATCH_ENDS - 2);
	NEED(*cell(0x1ac63000u + 0x2014u) == 0xfffff / 3 && *cell(0x1b953000u + 0x2014u) == 0xfffff && *cell(0x1b953000u + 0x2010u) == 1);
	deaf = 0;
	f = b2l_watch_start(&io);
	NEED(f.counted == B2L_WATCH_ENDS - 1 && f.set == 1);
	unsigned from = 0;
	struct b2l_watch_said say;
	NEED(!b2l_watch_next(&io, &from, &say));
	*cell(0x1b893000u + 0x40u + 8u) = 6u << 28 | 1u << 27 | 5u;     /* peric0: the answer to a read, in time */
	*cell(0x1b893000u + 0x40u + 0x10u) = 0x10430000u;
	*cell(0x1b893000u + 0x40u + 0x14u) = 0xabc0008u;
	*cell(0x1ac63000u + 0x20u + 8u) = 3u << 28 | 1u << 27;          /* the GPU's: a write, no power */
	*cell(0x1ac63000u + 0x20u + 0x10u) = 0x18500000u;
	*cell(0x1ac83000u + 0x60u + 8u) = 6u << 28;                     /* not marked as having happened */
	from = 0;
	NEED(b2l_watch_next(&io, &from, &say) && !strcmp(say.end, "gpu") && !strcmp(say.kind, "a write asked for") && !strcmp(say.why, "NO POWER THERE") &&
	    say.address == 0x18500000u);
	NEED(b2l_watch_next(&io, &from, &say) && !strcmp(say.end, "peric0") && !strcmp(say.kind, "a read's answer") && !strcmp(say.why, "NO ANSWER IN TIME") &&
	    say.address == 0x810430000ull);
	NEED(!b2l_watch_next(&io, &from, &say) && !b2l_watch_next(&io, &from, &say));

	/* the temperature units: two points, one point, nothing there; and not one write */
	*cell(B2L_TMU_CPUS) = 1u << 23;
	*cell(B2L_TMU_CPUS + 6 * 4) = 60u | 121u << 9;                  /* 60 at 25 degrees, 121 at 85 */
	*cell(B2L_TMU_CPUS + 0x84 + 3 * 4) = 91u;
	*cell(B2L_TMU_CPUS + 0xd0 + 6 * 0x50) = 151u << 16 | 7u;
	*cell(B2L_TMU_CPUS + 0x50) = 0x1001u;
	struct b2l_tmu_state t = b2l_tmu_look(&io, B2L_TMU_CPUS, 6);
	NEED(t.on && t.trips && t.now_c == 55 && t.hottest_c == 114);
	*cell(B2L_TMU_REST + 1 * 4) = 60u;
	*cell(B2L_TMU_REST + 0x84) = 75u << 16 | 9u;
	*cell(B2L_TMU_REST + 0x50) = 1u;
	t = b2l_tmu_look(&io, B2L_TMU_REST, 1);
	NEED(t.on && !t.trips && t.now_c == 40 && t.hottest_c == -1);
	NEED(reads_of_unit_writes == 0);

	/* the clocks that halve */
	*cell(0x10430060u) = 0x00012345u;
	*cell(0x10430068u) = 0x00033333u;
	*cell(0x1d020840u) = 0x3ff000u;
	*cell(0x1d030830u) = 0x3ff181u;
	*cell(0x1d120838u) = 0x3ff181u;
	*cell(0x18400824u) = 0x3ff181u;
	NEED(!b2l_droop_armed(&io));
	NEED(b2l_droop_arm(&io) && b2l_droop_armed(&io));
	NEED(*cell(0x10430060u) == 0x000f2345u && *cell(0x10430068u) == 0x3333u);
	NEED(*cell(0x1d020840u) == 0x3ff001u && *cell(0x1d030830u) == 0x3ff101u && *cell(0x1d120838u) == 0x3ff101u && *cell(0x18400824u) == 0x3ff101u);
	NEED((B2L_DROOP_CHIP_VALUE & ~B2L_DROOP_CHIP_MASK) == 0);
	*cell(0x18400824u) |= 0x80u;
	NEED(!b2l_droop_armed(&io));

	/* the firmware's words */
	NEED(B2L_LLC_WHOSE(1) == 0x1042u && B2L_LLC_WHOSE(7) == 0x11c2u && B2L_LLC_ON == 0x1043u && B2L_LLC_EMPTY == 1u);
	NEED(b2l_llc_error(0x2001u) == 1 && b2l_llc_error(0x1fffu) == 0 && b2l_llc_data(0x1043u) == 1 && b2l_llc_data(0x11c2u) == 7);
	NEED(b2l_reset_cause(0)[0] == 'a' && b2l_reset_cause(1u << 24)[0] == 'T' && b2l_reset_cause(1u << 23)[4] == 'o' && b2l_reset_cause(1)[0] == 's' && b2l_reset_cause(1u << 29)[0] == 'a');
	char why[40];
	b2l_power_why(0x90, true, why, sizeof(why));
	NEED(!strcmp(why, " told to, THE BATTERY'S VOLTAGE"));
	b2l_power_why(0x05, false, why, sizeof(why));
	NEED(!strcmp(why, " the key, a charger"));
	b2l_power_why(0xff, false, why, sizeof(why));
	NEED(strlen(why) < sizeof(why) && !strcmp(why, " the key, the test jig, a charger"));
	b2l_power_why(0, false, why, sizeof(why));
	NEED(why[0] == 0);
	printf("ok\n");
	return 0;
}
"""
MUTANTS = [
    ("((92u << 8)", "((255u << 8)"), ("(3u << 3) | 1u)", "(3u << 3))"), ("| B2L_WDT_LETS_IT);\n", ");\n"),
    ("io->write(io->ctx, B2L_WDT_RELOAD, B2L_WDT_TICKS);\n\tio->write(io->ctx, B2L_WDT_COUNT, B2L_WDT_TICKS);", "io->write(io->ctx, B2L_WDT_RELOAD, B2L_WDT_TICKS);"),
    ("if (io->read(io->ctx, B2L_WDT_RELOAD) != B2L_WDT_TICKS ||", "if ("), ("0x1ac63000u, \"gpu\", B2L_WATCH_LONG / 3u", "0x1ac63000u, \"gpu\", B2L_WATCH_LONG"),
    ("{ 0x1b953000u, \"fsys0\"", "{ 0x1b943000u, \"fsys0\""), ("io->write(io->ctx, e->at + B2L_WATCH_TIME, e->time);\n", ""),
    ("if (info & B2L_WATCH_HAPPENED)", "if (info)"), ("info >> 28 & 7u", "info >> 24 & 7u"), ("0x14u) & 0xfu)", "0x14u))"),
    ("* 60 / (e2 - e1)", "* 85 / (e2 - e1)"), ("sensor % 2u * 16u", "0u"), ("s.control >> 12 & 1u", "s.control & 1u"),
    ("& ~0x80u);", ");"), ("| 1u);\n\t}\n\treturn b2l_droop_armed", "| 3u);\n\t}\n\treturn b2l_droop_armed"),
    ("(uint32_t)(w) << 6)", "(uint32_t)(w) << 7)"), ("word >> 13 & 7u", "word >> 12 & 7u"),
]


def main():
    text = (ARM / "b2l_guard.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="b2l-guard-") as d:
        d = Path(d)
        (d / "t.c").write_text(SRC)

        def run(header, name):
            (d / name).mkdir()
            (d / name / "b2l_guard.h").write_text(header, encoding="utf-8")
            exe = d / name / "t"
            c = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-O1", "-I", str(d / name), str(d / "t.c"), "-o", str(exe)],
                               capture_output=True, text=True)
            assert c.returncode == 0, c.stderr[-1500:]
            return subprocess.run([str(exe)], capture_output=True, text=True)

        r = run(text, "real")
        assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
        for i, (a, b) in enumerate(MUTANTS):
            assert text.count(a) == 1, (i, text.count(a), a)
            assert run(text.replace(a, b), f"m{i}").returncode != 0, f"the change {i} went unnoticed: {a!r}"
    # who runs long with the interrupts off tells the watchdog
    power = (ARM / "B2LPower.cpp").read_text(encoding="utf-8")
    off = power.index("b2l_power_off(&b2l_power_ops);")
    assert power.index("b2l_guard_stop();", off) < power.index("still powered after PS_HOLD", off)
    text_loop = power[power.index("for (unsigned s = 0; s < B2L_POWER_READ_S; s++)"):]
    assert "b2l_guard_feed();" in text_loop[:120]
    early = (ROOT / "xnu-overlay/osfmk/arm64/b2l_early.c").read_text(encoding="utf-8")
    assert early.index("int saved = b2l_log_panic_flush();") < early.index("    b2l_guard_panic();\n")
    print(f"the chip's safety nets: watchdog, {text.count('B2L_WATCH_LONG }') + 1} watchers, temperatures, droop, cache; {len(MUTANTS)} broken ones caught: PASS")


main()
