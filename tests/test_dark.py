#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 149: what the phone does less of in the dark. The measures one after the other (b2l_dark.h) on readings of the test's
own, and the clocks that stop by themselves (b2l_clock_gates.h) on registers of its own: nothing in a block without power is
touched, no bit beside the ones meant, nothing written that was there. Then both broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_dark.h"
#include "b2l_clock_gates.h"
#include "b2l_domains.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)

static struct { uint32_t at, value; } regs[128];
static unsigned count, writes, wrong;
static uint32_t on, sticks;
static uint32_t *reg(uint32_t at)
{
	for (unsigned i = 0; i < count; i++) { if (regs[i].at == at) { return &regs[i].value; } }
	assert(count < 128); regs[count].at = at; regs[count].value = 0x5a5a5a5au & ~B2L_CLOCK_UNIT_STOPS;
	return &regs[count++].value;
}
/* the block an address is in: what stands at the start of a block's megabyte */
static bool powered(uint32_t at)
{
	static const struct { uint32_t from, to; const char *name; } blocks[] = { { 0x19000000, 0x19100000, "display" },
	    { 0x18400000, 0x18600000, "g3d" }, { 0x17000000, 0x17100000, "isppre" }, { 0x18800000, 0x18900000, "mfc" },
	    { 0x18c00000, 0x18f00000, "audio" }, { 0x15500000, 0x15600000, "vts" }, { 0x17900000, 0x17a00000, "npu0" },
	    { 0x17a00000, 0x17b00000, "npu1" }, { 0x17c00000, 0x17e00000, "dspm" }, { 0x17f00000, 0x18000000, "dsps" },
	    { 0x17700000, 0x17800000, "isphq" }, { 0x17400000, 0x17600000, "isplp" }, { 0x17600000, 0x17700000, "vra2" },
	    { 0x18000000, 0x18100000, "iva" }, { 0x18a00000, 0x18c00000, "g2d" }, { 0x10a00000, 0x10d00000, "fsys0a" } };
	for (unsigned i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
		if (at < blocks[i].from || at >= blocks[i].to) { continue; }
		for (unsigned d = 0; d < B2L_DOMAINS_COUNT; d++) { if (!strcmp(b2l_domains[d].name, blocks[i].name)) { return on >> d & 1; } }
		assert(0);
	}
	return true;
}
static uint32_t rd(void *c, uint32_t at) { (void)c; wrong += !powered(at) || at % 4; return *reg(at); }
static void wr(void *c, uint32_t at, uint32_t v)
{
	const struct b2l_gate *g = 0;
	(void)c;
	for (unsigned i = 0; i < B2L_GATES_COUNT; i++) { g = b2l_gates[i].at == at ? &b2l_gates[i] : g; }
	wrong += !powered(at) || g == 0 || ((v ^ *reg(at)) & ~g->mask) != 0 || (v & g->mask) != g->value || (*reg(at) & g->mask) == g->value;
	writes++;
	if (at != sticks) { *reg(at) = v; }
}
static const struct b2l_gates_io io = { 0, rd, wr };

static int gates(void)
{
	char text[128];
	for (unsigned i = 0; i < B2L_GATES_COUNT; i++) {
		NEED((b2l_gates[i].value & ~b2l_gates[i].mask) == 0 && b2l_gates[i].mask != 0);
		for (unsigned j = 0; j < i; j++) { NEED(b2l_gates[i].at != b2l_gates[j].at); }
		for (unsigned j = 0; j < B2L_CLOCK_UNITS_COUNT; j++) { NEED(b2l_gates[i].at != b2l_clock_units[j].at); }
	}
	on = 0xffff;
	struct b2l_gates_end e = b2l_gates_apply(&io, on);
	NEED(wrong == 0 && e.dark == 0 && e.refused == 0 && e.set == writes && e.had + e.set == B2L_GATES_COUNT && e.set > 40);
	const unsigned first = writes;
	e = b2l_gates_apply(&io, on);                   /* again: nothing to write */
	NEED(writes == first && e.had == B2L_GATES_COUNT && e.set == 0);
	count = writes = 0; on = 0;                     /* no block has power: only the ones that always have */
	e = b2l_gates_apply(&io, on);
	NEED(wrong == 0 && e.dark > 15 && e.had + e.set + e.dark == B2L_GATES_COUNT);
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 13 && wrong == 0 && !strstr(text, "g3d"));
	count = writes = 0; on = 0xffff; sticks = 0x1a240850;
	*reg(sticks) = 0;
	e = b2l_gates_apply(&io, on);
	NEED(e.refused == 1 && e.first_refused == sticks && wrong == 0);
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 17 && strstr(text, " top core") == text && strlen(text) < sizeof(text));
	*reg(0x1a240800) |= 1u << 28;                   /* half of it is not enough */
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 17);
	*reg(0x1a240800) |= 1u << 29;
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 16 && strstr(text, "top") == 0);
	char small[8];
	NEED(b2l_clock_units_awake(&io, on, small, sizeof(small)) == 16 && strlen(small) < sizeof(small));
	return 0;
}

static int dark(void)
{
	struct b2l_dark d = { 0 };
	struct b2l_dark_said s;
	const unsigned whole = B2L_DARK_SETTLE + B2L_DARK_READINGS;
	for (unsigned m = 0; m <= B2L_DARK_MEASURES; m++) {
		NEED(d.in_force == m);
		/* a stretch cut short by the display, twice; what was read of it is not used */
		for (unsigned i = 0; i + 1 < whole; i++) { NEED(!b2l_dark_feed(&d, true, -5000, &s)); }
		NEED(!b2l_dark_feed(&d, false, -1200, &s) && d.in_force == m);
		for (unsigned i = 0; i < B2L_DARK_SETTLE; i++) { NEED(!b2l_dark_feed(&d, true, -9999, &s)); }     /* let go by */
		for (unsigned i = 0; i + 1 < B2L_DARK_READINGS; i++) { NEED(!b2l_dark_feed(&d, true, -300 + (int)m * 20 - (i == 0 ? 30 : 0), &s)); }
		NEED(b2l_dark_feed(&d, true, -270 + (int)m * 20, &s));
		NEED(s.mean == -300 + (int)m * 20 && s.lowest == -330 + (int)m * 20 && s.highest == -270 + (int)m * 20 && s.in_force == m);
		NEED(s.next == (m < B2L_DARK_MEASURES));
		if (s.next) {
			for (unsigned i = 0; i < 3 * whole; i++) { NEED(!b2l_dark_feed(&d, true, -100, &s)); }   /* not before it is in force */
			b2l_dark_done(&d);
		}
	}
	NEED(d.over);
	b2l_dark_done(&d);
	for (unsigned i = 0; i < 3 * whole; i++) { NEED(!b2l_dark_feed(&d, true, -100, &s)); }
	NEED(d.in_force == B2L_DARK_MEASURES);
	return 0;
}

int main(void)
{
	NEED(!strcmp(b2l_domains[B2L_GATE_IN_DISPLAY].name, "display") && !strcmp(b2l_domains[B2L_GATE_IN_G3D].name, "g3d"));
	NEED(!strcmp(b2l_domains[B2L_GATE_IN_ISPPRE].name, "isppre") && !strcmp(b2l_domains[B2L_GATE_IN_MFC].name, "mfc"));
	if (gates() || dark()) { return 1; }
	puts("dark: ok");
	return 0;
}
"""


def run(changed=None):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        for name in ("b2l_dark.h", "b2l_clock_gates.h", "b2l_domains.h"):
            text = (HERE / name).read_text()
            (d / name).write_text(changed[1] if changed and changed[0] == name else text)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True)


r = run()
assert r.returncode == 0, r.stdout + r.stderr
BROKEN = [
    ("b2l_clock_gates.h", "a block without power touched", "(on >> g->domain & 1u) == 0) {\n\t\t\tend.dark++;", "(on >> g->domain & 1u) == 7) {\n\t\t\tend.dark++;"),
    ("b2l_clock_gates.h", "a register in the wrong block", "B2L_GATE_BUS(0x18420000u, B2L_GATE_IN_G3D)", "B2L_GATE_BUS(0x18420000u, B2L_GATE_ALWAYS)"),
    ("b2l_clock_gates.h", "other bits lost", "(was & ~g->mask) | g->value", "g->value"),
    ("b2l_clock_gates.h", "written again", "if ((was & g->mask) == g->value) {", "if ((was & g->mask) == g->value && on == 1) {"),
    ("b2l_dark.h", "the settling counted", "d->let_go < B2L_DARK_SETTLE", "d->let_go < 1"),
    ("b2l_dark.h", "the display's readings counted", "\tif (!rest) {\n\t\td->let_go = d->readings = 0;\n", "\tif (!rest) {\n"),
    ("b2l_dark.h", "measured while the next one is not in force", "if (d->over || d->waits) {", "if (d->over) {"),
    ("b2l_dark.h", "a sum of two stretches", "\t\td->sum = 0;\n", ""),
]
for name, what, old, new in BROKEN:
    text = (HERE / name).read_text()
    assert text.count(old) == 1, what
    assert run((name, text.replace(old, new))).returncode != 0, "not noticed: " + what

# the driver uses both, the first with a mark on the disk before it writes
driver = (HERE / "B2LBattery.cpp").read_text()
assert driver.index("b2l_try_begin(B2L_GATES_MARK_PATH)") < driver.index("b2l_gates_apply(&")
assert "python3 tests/test_dark.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip())
