#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 164: the GPU's block without power in the dark (b2l_gpu_power.h). A block of the test's own, that forgets what a block
forgets and answers only while it has power and a clock, is taken off and on, with a monitor that refuses, a block that does not go,
and one that comes back late. Then the file broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_gpu_power.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
enum { BLOCK, HOLDER, PARTS };
static struct {
	uint32_t want[PARTS], have[PARTS], out, pll, lock, tree[B2L_GP_KEPT];
	uint64_t us, at[PARTS];
	bool saved, given;              /* the monitor's: it was told to keep, to give back */
	unsigned bad, late, sticks;     /* late: us a part takes; sticks: the block does not go off that many times */
	bool deaf, says_no, says_no_on;
} m;
static uint32_t *slot(uint32_t at)
{
	for (unsigned i = 0; i < B2L_GP_KEPT; i++) { if (b2l_gp_kept[i] == at) { return &m.tree[i]; } }
	return at == B2L_GP_PLL ? &m.pll : at == B2L_GP_PLL_LOCK ? &m.lock : 0;
}
static void follow(void)
{
	for (unsigned p = 0; p < PARTS; p++) {
		if (m.have[p] == m.want[p] || m.us - m.at[p] < m.late || m.deaf) { continue; }
		if (p == BLOCK && !m.want[p] && m.sticks) { continue; }
		m.have[p] = m.want[p];
		/* the holder off: the clock tree forgets; the block off: the monitor's settings go */
		if (p == HOLDER && !m.have[p]) { for (unsigned i = 0; i < B2L_GP_KEPT; i++) { m.tree[i] = 0xdead0000u + i; } }
		if (p == BLOCK && !m.have[p]) { m.bad += !m.saved; m.given = false; }
		if (p == BLOCK && m.have[p]) { m.bad += !m.have[HOLDER] || m.out != 4 || !(m.pll & 0x10) || m.lock != 0x30000003u; }
	}
}
static uint32_t rd(void *c, uint32_t at)
{
	(void)c; follow();
	if (at == B2L_GP_BLOCK) { return 0x50 | m.want[BLOCK]; }
	if (at == B2L_GP_HOLDER) { return 0x70 | m.want[HOLDER]; }
	if (at == B2L_GP_BLOCK + 4) { return 0x100 | m.have[BLOCK]; }
	if (at == B2L_GP_HOLDER + 4) { return 0x100 | m.have[HOLDER]; }
	uint32_t *s = slot(at);
	m.bad += s == 0 || (s >= m.tree && s < m.tree + B2L_GP_KEPT && !m.have[HOLDER]);         /* nobody home: the phone would stop */
	return s ? *s : 0;
}
static void wr(void *c, uint32_t at, uint32_t v)
{
	(void)c; follow();
	if (at == B2L_GP_BLOCK || at == B2L_GP_HOLDER) {
		const unsigned p = at == B2L_GP_BLOCK ? BLOCK : HOLDER;
		m.bad += (v & ~1u) != (p == BLOCK ? 0x50u : 0x70u);
		m.bad += p == HOLDER && !(v & 1) && m.have[BLOCK];                              /* never from under it */
		if ((v & 1) != m.want[p]) { m.want[p] = v & 1; m.at[p] = m.us; }
		if (p == HOLDER && !(v & 1)) { m.out = 0; }
		return;
	}
	if (at == B2L_GP_BLOCK_OUT) { m.bad += m.have[HOLDER]; m.out |= 1u << v; return; }
	uint32_t *s = slot(at);
	m.bad += s == 0 || (s >= m.tree && s < m.tree + B2L_GP_KEPT && !m.have[HOLDER]);
	if (at == B2L_GP_PLL && !(v & 0x10)) { m.bad += m.have[BLOCK] || (m.tree[3] & 0x10); }        /* no clock taken from a user */
	if (s) { *s = v; }
}
static uint32_t mon(void *c, bool on, uint32_t block)
{
	(void)c; follow(); m.bad += block != 0x18410204u || !m.have[BLOCK];
	if (on ? m.says_no_on : m.says_no) { return 7; }
	if (on) { m.given = true; } else { m.saved = true; }
	return 0;
}
static void wait_us(void *c, uint32_t us) { (void)c; m.us += us; follow(); }
static const struct b2l_gp_io io = { 0, rd, wr, mon, wait_us };
static uint32_t was[B2L_GP_KEPT];
static struct b2l_gpu_power p;
static void fresh(void)
{
	memset(&m, 0, sizeof(m)); memset(&p, 0, sizeof(p));
	m.want[0] = m.have[0] = m.want[1] = m.have[1] = 1; m.pll = 0x8142a310u; m.lock = 0x30000003u; m.out = 4; m.given = true; m.late = 30;
	for (unsigned i = 0; i < B2L_GP_KEPT; i++) { was[i] = m.tree[i] = 0x01000014u * (i + 1) | 0x10; }
}
static bool whole(void) { return m.have[0] && m.have[1] && !memcmp(m.tree, was, sizeof(was)) && m.pll == 0x8142a310u && m.lock == 0x30000003u && m.given && !m.bad; }

int main(void)
{
	for (unsigned i = 0; i < B2L_GP_KEPT; i++) { for (unsigned j = 0; j < i; j++) { NEED(b2l_gp_kept[i] != b2l_gp_kept[j]); } }
	NEED(B2L_GP_BLOCK_OUT == 0x1586e120u);
	for (unsigned late = 0; late < 9000; late = late * 2 + 7) {
		fresh(); m.late = late; NEED(b2l_gp_on(&p, &io) && whole() && m.us == 0);
		for (unsigned night = 0; night < 3; night++) {
			m.saved = false;
			NEED(b2l_gp_off(&p, &io) == B2L_GP_OFF && p.off && !m.have[BLOCK] && !m.bad && !(m.pll & 0x10) && m.lock == 0x10000001u);
			NEED(b2l_gp_off(&p, &io) == B2L_GP_OFF);
			m.us += 1000000; NEED(b2l_gp_on(&p, &io) && !p.off && whole());
		}
	}
	/* the monitor says no: nothing was touched */
	fresh(); m.says_no = true; NEED(b2l_gp_off(&p, &io) == B2L_GP_REFUSED && !p.off && whole());
	/* it does not go off: as it was */
	fresh(); m.sticks = 1; NEED(b2l_gp_off(&p, &io) == B2L_GP_ON_AGAIN && !p.off && m.have[BLOCK] && !memcmp(m.tree, was, sizeof(was)));
	/* it goes and is late to come back: every step may be done again */
	fresh(); NEED(b2l_gp_off(&p, &io) == B2L_GP_OFF); m.deaf = true; NEED(!b2l_gp_on(&p, &io) && p.off);
	m.deaf = false; m.late = 0; NEED(b2l_gp_on(&p, &io) && whole());
	fresh(); NEED(b2l_gp_off(&p, &io) == B2L_GP_OFF); m.says_no_on = true; NEED(!b2l_gp_on(&p, &io) && p.off);
	puts("gpu power: ok");
	return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_gpu_power.h").write_text(text)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(d),
                        str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=60)


whole = (ARM / "b2l_gpu_power.h").read_text()
r = run(whole)
assert r.returncode == 0, r.stdout + r.stderr
for what, old, new in [
    ("a register not kept", "\t\tp->kept[i] = io->read(io->ctx, b2l_gp_kept[i]);", "\t\tp->kept[i] = i == 9 ? 0 : io->read(io->ctx, b2l_gp_kept[i]);"),
    ("kept too late", "\tb2l_gp_bits(io, B2L_GP_TREE + 0x303cu, 4u, 0);\n", "\tb2l_gp_bits(io, B2L_GP_TREE + 0x303cu, 4u, 0);\n\tp->kept[8] = io->read(io->ctx, b2l_gp_kept[8]) & ~0x10u;\n"),
    ("the PLL gone from under it", "\tb2l_gp_bits(io, B2L_GP_BLOCK, 1u, 0);\n\tp->off = true;", "\tb2l_gp_bits(io, B2L_GP_PLL, 0x10u, 0);\n\tb2l_gp_bits(io, B2L_GP_BLOCK, 1u, 0);\n\tp->off = true;"),
    ("the clock tree not started again", "\tio->write(io->ctx, B2L_GP_BLOCK_OUT, 2);\n", ""),
    ("other bits lost", "(io->read(io->ctx, at) & ~mask) | value", "(mask & 0) | value"),
    ("the monitor not told", "\tif (io->monitor(io->ctx, false, B2L_GP_MONITOR) != 0) {", "\tif (0) {"),
    ("the monitor told too soon", "!b2l_gp_wait(io, B2L_GP_BLOCK, 1) || io->monitor(io->ctx, true, B2L_GP_MONITOR) != 0", "io->monitor(io->ctx, true, B2L_GP_MONITOR) != 0 || !b2l_gp_wait(io, B2L_GP_BLOCK, 1)"),
    ("not waited for", "\tif (!b2l_gp_wait(io, B2L_GP_BLOCK, 0)) {", "\tif (0) {"),
    ("nothing given back", "\t\tio->write(io->ctx, b2l_gp_kept[i], p->kept[i]);", "\t\t(void)i;"),
    ("waited for ever", "waited >= B2L_GP_WAIT_US", "waited >= 5"),
]:
    assert whole.count(old) == 1, what
    assert run(whole.replace(old, new)).returncode != 0, "not noticed: " + what

driver = (ARM / "B2LMali.cpp").read_text()
# nobody resets or feeds a GPU whose block is off
up = driver[driver.index("B2LMali::coresUp()\n{"):]
assert up.index("block.off && !blockPower(true)") < up.index("b2l_mali_soft_reset(&io)")
begin = driver[driver.index("b2l_mali_pt_init(&pt, (uint64_t *)runtimeTables"):]
assert "(block.off && !blockPower(true)) || !b2l_mali_soft_reset(&io)" in begin[:900]
assert "python3 tests/test_gpu_power.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip())
