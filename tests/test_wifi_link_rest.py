#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 151: the radio's PCIe link asleep between two looks (b2l_wifi_link_rest.h), against two ends of the test's own that
notice what is written where it does not belong, status bits taken away, the chip allowed to rest before the root is, and
anything written to an end that is not the one this is for. Then the header broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_link_rest.h"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_wifi_link_rest.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)

static uint32_t reg[4][0x1000 / 4];
static unsigned writes, wrong, sticks_w = 9, sticks_at;
static uint32_t rd(void *c, enum b2l_rest_window w, uint32_t at)
{
	(void)c;
	wrong += at % 4 != 0 || at >= 0x1000;
	return reg[w][at / 4];
}
static void wr(void *c, enum b2l_rest_window w, uint32_t at, uint32_t v)
{
	uint32_t *r = &reg[w][at / 4];
	(void)c;
	writes++;
	if ((unsigned)w == sticks_w && at == sticks_at) { return; }
	switch (w) {
	case B2L_REST_ELBI: wrong += !(at == 0x34 && v == 0x10) && !(at == 0x2f0 && v == 0); break;
	case B2L_REST_SQ: wrong += at > 0x15c || (at == 0 && reg[w][0x150 / 4] != 0x40030010); break;      /* begun when it is all there */
	case B2L_REST_ROOT: {
		const uint32_t mine = at == 0x80 ? 0x43 : at == 0x158 ? 0xffffffff : at == 0x15c || at == 0xb44 || at == 0x98 ? 0xffffffff : 0;
		wrong += mine == 0 || (at == 0x80 && (v >> 16) != 0) || (((v ^ *r) & 0xffff) & ~mine) != 0;
		wrong += at == 0x158 && (v & *r) != *r;
		wrong += at == 0x15c && (reg[B2L_REST_CHIP][0xbc / 4] & 3) != 0;
		break; }
	case B2L_REST_CHIP:
		wrong += at != 0xbc && at != 0x24c && at != 0x1b4 && at != 0xd4 && at != 0x248;
		wrong += at == 0xbc && ((v >> 16) != 0 || ((v ^ *r) & 0xffff & ~0x143u) != 0);
		wrong += at == 0xbc && (v & 3) != 0 && (reg[B2L_REST_ROOT][0x80 / 4] & 3) != 2;         /* never the chip alone */
		wrong += at == 0xbc && (v & 3) != 0 && (reg[w][0x248 / 4] & 0xf) != 0xf;
		wrong += at == 0x248 && (v & *r) != *r;
		wrong += at != 0xbc && (reg[w][0xbc / 4] & 3) != 0;                                     /* the times: while it may not */
		break;
	}
	if (w == B2L_REST_ROOT && at == 0x80) {
		wrong += (v & 3) == 0 && (reg[B2L_REST_CHIP][0xbc / 4] & 3) != 0;
	}
	*r = at == 0x80 || at == 0xbc ? (*r & 0xffff0000u) | (v & 0xffff) : v;
}
static const struct b2l_rest_io io = { 0, rd, wr };

static void ends(void)
{
	memset(reg, 0, sizeof(reg));
	writes = wrong = 0;
	reg[B2L_REST_CHIP][0] = 0x447514e4; reg[B2L_REST_CHIP][0xac / 4] = 0x00020010; reg[B2L_REST_CHIP][0x240 / 4] = 0x0001001e;
	reg[B2L_REST_CHIP][0xbc / 4] = 0x10110008; reg[B2L_REST_CHIP][0xd4 / 4] = 0x9; reg[B2L_REST_CHIP][0x248 / 4] = 0x100;
	reg[B2L_REST_ROOT][0x70 / 4] = 0x00420010; reg[B2L_REST_ROOT][0x150 / 4] = 0x0001001e; reg[B2L_REST_ROOT][0x80 / 4] = 0xf0110008;
	reg[B2L_REST_ELBI][0x74 / 4] = 0x11;
}

int main(void)
{
	struct b2l_rest r = { 0 };
	ends();
	NEED(b2l_rest_prepare(&io) && wrong == 0);
	NEED(reg[B2L_REST_SQ][0] == 1 && reg[B2L_REST_SQ][0x30 / 4] == 0x13ed0000 && reg[B2L_REST_SQ][0x154 / 4] == 0x1000b);
	NEED((reg[B2L_REST_ROOT][0x80 / 4] & 3) == 0 && (reg[B2L_REST_CHIP][0xbc / 4] & 3) == 0);       /* not yet */
	NEED(reg[B2L_REST_CHIP][0xd4 / 4] == 0x409 && reg[B2L_REST_CHIP][0x248 / 4] == 0x40a00b0f && reg[B2L_REST_ROOT][0x158 / 4] == 0x40a0200f);
	NEED(b2l_rest_allow(&io, 1) && wrong == 0);
	NEED(reg[B2L_REST_ROOT][0x80 / 4] == 0xf011004a && reg[B2L_REST_CHIP][0xbc / 4] == 0x1011014a);
	NEED(b2l_rest_allow(&io, 0) && wrong == 0);
	NEED(reg[B2L_REST_ROOT][0x80 / 4] == 0xf0110048 && reg[B2L_REST_CHIP][0xbc / 4] == 0x10110148);

	/* another chip, or a capability that is somewhere else: nothing is written */
	static const struct { unsigned w, at; uint32_t v; } other[] = { { B2L_REST_CHIP, 0, 0x449114e4 }, { B2L_REST_CHIP, 0, 0xffffffff },
	    { B2L_REST_CHIP, 0xac, 0x5 }, { B2L_REST_CHIP, 0x240, 0x1001b }, { B2L_REST_ROOT, 0x70, 0x1 }, { B2L_REST_ROOT, 0x150, 0 } };
	for (unsigned i = 0; i < sizeof(other) / sizeof(other[0]); i++) {
		ends();
		reg[other[i].w][other[i].at / 4] = other[i].v;
		NEED(!b2l_rest_prepare(&io) && writes == 0);
	}
	/* a register that does not take it */
	static const struct { unsigned w, at; } deaf[] = { { B2L_REST_SQ, 0x120 }, { B2L_REST_CHIP, 0x24c }, { B2L_REST_CHIP, 0xd4 },
	    { B2L_REST_CHIP, 0x248 }, { B2L_REST_ROOT, 0x158 }, { B2L_REST_ROOT, 0x15c }, { B2L_REST_ROOT, 0xb44 }, { B2L_REST_ROOT, 0x98 } };
	for (unsigned i = 0; i < sizeof(deaf) / sizeof(deaf[0]); i++) {
		ends();
		sticks_w = deaf[i].w; sticks_at = deaf[i].at;
		NEED(!b2l_rest_prepare(&io) && (reg[B2L_REST_CHIP][0xbc / 4] & 3) == 0);
	}
	ends();
	sticks_w = B2L_REST_CHIP; sticks_at = 0xbc;
	NEED(!b2l_rest_allow(&io, 1));
	sticks_w = 9;

	/* where it is */
	ends();
	NEED(b2l_rest_where(&io) == 0);
	reg[B2L_REST_ELBI][0x20 / 4] = 1u << 23;
	NEED(b2l_rest_where(&io) == 0);
	reg[B2L_REST_ELBI][0x74 / 4] = 0x40084414;
	NEED(b2l_rest_where(&io) == 2);
	reg[B2L_REST_ELBI][0x20 / 4] = 0;
	NEED(b2l_rest_where(&io) == 1 && writes == 0);

	/* the trial */
	NEED(!b2l_rest_saw(&r, 2) && r.looks == 0);             /* not allowed yet: it does not count */
	r.on = 1;
	for (unsigned i = 0; i + 1 < B2L_REST_LOOKS; i++) { NEED(!b2l_rest_saw(&r, i % 2 ? 2 : 0)); }
	NEED(b2l_rest_saw(&r, 1) && r.answer == B2L_REST_IN_FORCE && r.l12 == B2L_REST_LOOKS / 2 - 1 && r.l1 == 1);
	NEED(!b2l_rest_saw(&r, 0) && r.looks == B2L_REST_LOOKS);
	r = (struct b2l_rest){ .on = 1 };
	for (unsigned i = 0; i + 1 < B2L_REST_LOOKS; i++) { NEED(!b2l_rest_saw(&r, i < B2L_REST_LOOKS / 2 - 1)); }
	NEED(b2l_rest_saw(&r, 0) && r.answer == B2L_REST_REFUSED);
	puts("the radio's link: ok");
	return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / HEADER.name).write_text(text)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True)


header = HEADER.read_text()
r = run(header)
assert r.returncode == 0, r.stdout + r.stderr
BROKEN = [
    ("the chip first", "\t\troot = b2l_rest_bits(io, B2L_REST_ROOT, B2L_REST_ROOT_LINK, 0xffff0000u | B2L_REST_MAY, B2L_REST_ONE_CLOCK | B2L_REST_L1);\n", "\t\troot = 0x42;\n"),
    ("status bits taken away", "root = b2l_rest_bits(io, B2L_REST_ROOT, B2L_REST_ROOT_LINK, 0xffff0000u | B2L_REST_MAY, 0);", "root = b2l_rest_bits(io, B2L_REST_ROOT, B2L_REST_ROOT_LINK, B2L_REST_MAY, 0);"),
    ("any chip", "io->read(io->ctx, B2L_REST_CHIP, 0) != 0x447514e4u || ", ""),
    ("the capabilities not looked for", "(io->read(io->ctx, B2L_REST_ROOT, 0x150) & 0xffffu) != 0x1eu) {", "0) {"),
    ("what was there lost", "b2l_rest_bits(io, B2L_REST_CHIP, 0x248, 0, ", "b2l_rest_bits(io, B2L_REST_CHIP, 0x248, UINT32_MAX, "),
    ("the sequencer not read back", "good &= io->read(io->ctx, B2L_REST_SQ, b2l_rest_sequence[i].at) == b2l_rest_sequence[i].value;", "good &= i < n;"),
    ("a trial that is always good", ">= B2L_REST_LOOKS / 2 ?", ">= 1 ?"),
    ("L1 taken for L1.2", "(1u << 23)) != 0 ? 2 : 1", "(1u << 23)) != 0 ? 2 : 2"),
]
for what, old, new in BROKEN:
    assert header.count(old) == 1, what
    assert run(header.replace(old, new)).returncode != 0, "not noticed: " + what

# the driver: asked for with a mark on the disk, and awake again whenever the service ends
driver = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text()
battery = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LBattery.cpp").read_text()
assert battery.index("b2l_try_begin(B2L_WIFI_MARK_PATH)") < battery.index("b2l_wifi_link_rest_asked = 1;")
assert driver.count("(void)wifi_rest_step(regions, &rest, 0);") == 1
assert "python3 tests/test_wifi_link_rest.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip())
