#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 148: the unused blocks of the chip switched off (b2l_blocks_off.h) on a PMU of the test's own: the order, the
monitor before the setting, what happens when one stays on or the monitor says no, and nothing else touched. Then the same
with the header broken in each way that matters: the test has to notice."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_blocks_off.h"
static uint32_t pmu[B2L_DOMAINS_BYTES / 4];
static uint32_t told, stays, dead, refuses, refuses_back, waited, wrong, went[32], count;
static const struct { uint32_t child, parent; } family[] = { { 0x1d80, 0x1d00 }, { 0x1f00, 0x1e80 }, { 0x2b00, 0x2480 } };
static uint32_t rd(void *c, uint32_t o) { (void)c; assert(o + 4 <= B2L_DOMAINS_BYTES && o % 4 == 0); return pmu[o / 4]; }
static void wr(void *c, uint32_t o, uint32_t v)
{
	(void)c;
	bool ours = false;
	for (unsigned i = 0; i < B2L_BLOCKS_OFF_COUNT; i++) { ours |= b2l_blocks_off[i].at == o; }
	if (!ours || ((v ^ pmu[o / 4]) & ~1u) != 0 || told != o) { wrong++; }   /* only bit 0, of ours, and the monitor told of it */
	pmu[o / 4] = v;
	if (v & 1) { if (dead != o) { pmu[o / 4 + 1] |= 1; } return; }
	for (unsigned i = 0; i < 3; i++) { if (family[i].parent == o && (pmu[family[i].child / 4 + 1] & 1)) { wrong++; } }
	if (stays != o) { pmu[o / 4 + 1] &= ~1u; went[count++] = o; }
}
static uint32_t monitor(void *c, bool on, const struct b2l_block *b)
{
	(void)c;
	if (!on) { if ((pmu[b->at / 4] & 1) == 0) { wrong++; } told = b->at; return refuses == b->at ? 0xfffffffeu : 0; }
	if ((pmu[b->at / 4 + 1] & 1) == 0) { wrong++; }         /* told of a block that is not on yet */
	return refuses_back == b->at;
}
static void delay(void *c, uint32_t us) { (void)c; waited += us; }
static const struct b2l_blocks_io io = { 0, rd, wr, monitor, delay };
static uint32_t run(enum b2l_block_end *last, unsigned *left)
{
	told = waited = wrong = count = 0;
	for (unsigned i = 0; i < B2L_DOMAINS_COUNT; i++) { pmu[b2l_domains[i].at / 4] = 0xa0 | 1; pmu[b2l_domains[i].at / 4 + 1] = 0x10 | 1; }
	return b2l_blocks_off_all(&io, last, left);
}
#define NEED(x) do { if (!(x)) { printf("%s\n", #x); return 1; } } while (0)
int main(void)
{
	enum b2l_block_end last; unsigned left; char names[128];
	uint32_t off = run(&last, &left);
	b2l_domains_names(off, names, sizeof(names));
	NEED(!strcmp(names, " npu0 npu1 dspm dsps g2d isphq isplp iva vts vra2"));
	NEED(wrong == 0 && last == B2L_BLOCK_OFF && left == 0 && count == 10 && waited == 0);
	NEED((~b2l_domains_read((const volatile uint8_t *)pmu) & 0xffff) == off);
	for (unsigned i = 0; i < B2L_BLOCKS_OFF_COUNT; i++) { NEED(pmu[b2l_blocks_off[i].at / 4] == 0xa0); }
	/* a second time: nothing to do, and the monitor is not asked */
	told = 0; NEED(b2l_blocks_off_all(&io, &last, &left) == off && last == B2L_BLOCK_WAS_OFF && told == 0 && left == 0);
	/* one that does not go off: on again, its parent and the rest left alone */
	stays = 0x1f00; off = run(&last, &left);
	NEED(last == B2L_BLOCK_ON_AGAIN && left == 7 && count == 2 && wrong == 0 && waited >= B2L_BLOCKS_OFF_WAIT_US && waited < 2 * B2L_BLOCKS_OFF_WAIT_US);
	NEED((pmu[0x1f00 / 4] & 1) && (pmu[0x1f04 / 4] & 1) && (pmu[0x1e80 / 4] & 1) && !(off >> 5 & 1));
	refuses_back = 0x1f00; run(&last, &left); NEED(last == B2L_BLOCK_STUCK && left == 7); refuses_back = 0; stays = 0;
	/* the monitor says no: its setting is as it was */
	refuses = 0x2b00; run(&last, &left); NEED(last == B2L_BLOCK_REFUSED && left == 5 && pmu[0x2b00 / 4] == 0xa1 && (pmu[0x2480 / 4] & 1) && wrong == 0);
	refuses = 0;
	puts("blocks off: ok");
	return 0;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_blocks_off.h").write_text(header)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-but-set-variable", "-fsanitize=address,undefined",
                        "-I", str(d), "-I", str(HERE), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True)


good = (HERE / "b2l_blocks_off.h").read_text()
r = run(good)
assert r.returncode == 0, r.stdout + r.stderr
BROKEN = [
    ("parents before children", "\t{ 0x1d80, 0x17a20204 },         /* npu1 */\n\t{ 0x1d00, 0x17920204 },         /* npu0 */\n",
     "\t{ 0x1d00, 0x17920204 },         /* npu0 */\n\t{ 0x1d80, 0x17a20204 },         /* npu1 */\n"),
    ("the monitor's no not heard", "!= 0) {\n\t\treturn B2L_BLOCK_REFUSED;", "== 77) {\n\t\treturn B2L_BLOCK_REFUSED;"),
    ("not on again", "io->write(io->ctx, block->at, io->read(io->ctx, block->at) | 1u);", ""),
    ("other bits lost", "io->read(io->ctx, block->at) & ~1u", "0"),
    ("goes on after one that stayed", "\t\t\tbreak;\n", ""),
    ("one that is off touched again", "return B2L_BLOCK_WAS_OFF;", ";"),
]
for what, old, new in BROKEN:
    assert good.count(old) == 1, what
    assert run(good.replace(old, new)).returncode != 0, "not noticed: " + what

# the addresses and what the monitor knows them by, against the phone's own device tree where it is at hand
tree = ROOT.parent / "device/s10-live.dtb"
if tree.exists():
    blob = tree.read_bytes()
    for line in good.splitlines():
        if line.startswith("\t{ 0x") and "/*" in line and "0204" in line:
            assert bytes.fromhex(line.split("0x")[2][:8]) in blob, line
print(r.stdout.strip())
