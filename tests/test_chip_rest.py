#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the whole chip at rest with its last processor (iokit/Kernel/arm/b2l_chip_rest.h), against a model of the words it
writes. It is asked for only by the last of the first six, all eight without power, nothing due for 10 ms, nothing at work and the
big ones' shared part off; whoever comes back first leaves nothing of it behind. Each rule is broken once, and noticed."""
from pathlib import Path
import subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
HEADER = (ARM / "b2l_chip_rest.h").read_text(encoding="utf-8")
CORES = (ARM / "b2l_cores.h").read_text(encoding="utf-8")
DRIVER = (ARM / "B2LCPU.cpp").read_text(encoding="utf-8")
SLEEP = (ARM / "B2LSleep.h").read_text(encoding="utf-8")
PATCH = (ROOT / "patches/0117-b2l-consumi.patch").read_text(encoding="utf-8")

# What no model sees: the first processor goes only while the phone sleeps, what was asked for is what the monitor is given, and the
# first time has a mark on the disk around it.
rest = DRIVER[DRIVER.index('extern "C" bool b2l_chip_rest(bool on)'):DRIVER.index("static void xcall_proof")]
assert rest.count("idle_cpus[0].allowed = 1;") == 1 and rest.index("idle_cpus[0].allowed = 0;") < rest.index("chip.armed = false;")
assert DRIVER.count("idle_cpus[0].allowed") == 2
assert rest.index("coresAre(0, 3000)") < rest.index("__atomic_store_n(&cores_stay, no == nullptr") < rest.index("__atomic_store_n(&chip.armed, no == nullptr") < rest.index("b2l_cores_want(true)")
assert '__asm__("x1") = cores_ask[id];' in DRIVER and "b2l_cpu_off(cores_ask[id])" in DRIVER
assert SLEEP.index("b2l_try_begin(B2L_CHIP_MARK_PATH)") < SLEEP.index("rests = b2l_chip_rest(true)") < SLEEP.index("b2l_try_end(B2L_CHIP_MARK_PATH)")
assert "(chipProved || marked) && b2l_audio_memory(false)" in SLEEP
assert "+    if ((cpu == 0 && !b2l_first_rests) || cpu >= MAX_CPUS) return false;" in PATCH

CODE = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_chip_rest.h"
#define PMU(at) pmu[(at) / 4]
#define GRP(at) group[(at) / 4]
static uint32_t pmu[0x4000 / 4], group[0x4000 / 4];
static unsigned writes;
static uint32_t rd(void *c, uint32_t at)
{
	(void)c;
	if (at >= B2L_CORES_GROUPS) { assert(at < B2L_CORES_GROUPS + 0x4000); return GRP(at - B2L_CORES_GROUPS); }
	assert(at >= B2L_CORES_PMU && at < B2L_CORES_PMU + 0x4000);
	return PMU(at - B2L_CORES_PMU);
}
static void wr(void *c, uint32_t at, uint32_t v)
{
	(void)c;
	writes++;
	if (at >= B2L_CORES_GROUPS) {
		at -= B2L_CORES_GROUPS;
		if ((at & 0xff) == 0x0c) { GRP(at - 4) &= ~v; return; }         /* a word that clears the one before it */
		assert((at & 0xff) == 0);
		GRP(at) = v;
		return;
	}
	PMU(at - B2L_CORES_PMU) = v;
}
static const struct b2l_cores_io io = { NULL, rd, wr };
static struct b2l_chip c;
static uint32_t went(unsigned cpu, bool off, uint64_t now, uint64_t alarm, uint32_t pins, bool quiet)
{
	b2l_core_going(&io, cpu);
	const uint32_t ask = b2l_chip_going(&io, &c, cpu, off, now, alarm, 260000, pins, quiet);
	/* the hint and what is asked for are the same thing */
	assert(PMU(B2L_CORE_HINT + 4 * cpu) == (ask == B2L_ASK_CORE ? 1u : ask == B2L_ASK_CLUSTER ? 2u : 3u));
	return ask;
}
static void back(unsigned cpu, bool stayed, uint64_t now)
{
	b2l_chip_back(&io, &c, cpu, stayed, now);
	b2l_core_back(&io, cpu);
	assert(PMU(B2L_CORE_HINT + 4 * cpu) == 0);
}
/* nothing of the chip's rest is in the words */
static void clean(void)
{
	assert(!c.in && PMU(B2L_CHIP_WAKE_ON) == 0 && PMU(B2L_CHIP_WAKE2_ON) == 0);
	for (unsigned i = 0; i < 4; i++) assert(PMU(B2L_CHIP_UNITS_MASK + 4 * i) == 0);
}
static void fresh(void)
{
	memset(&c, 0, sizeof(c)); memset(pmu, 0, sizeof(pmu)); memset(group, 0, sizeof(group));
	PMU(B2L_CHIP_UNITS + 12) = B2L_CHIP_DEBUG_BIT;
	PMU(B2L_CHIP_SEQUENCER) = 0xffffffff;
	PMU(B2L_CLUSTER_BIG_STATE) = 1;
}
static void big_ones_off(void)
{
	assert(went(4, true, 0, UINT64_MAX, 0, false) == B2L_ASK_CORE);
	assert(went(7, true, 0, UINT64_MAX, 0, false) == B2L_ASK_CORE);
	assert(went(5, true, 0, UINT64_MAX, 0, false) == B2L_ASK_CORE);         /* the six have one shared part, and four of them run */
	assert(went(6, true, 0, UINT64_MAX, 0, false) == B2L_ASK_CLUSTER);
	PMU(B2L_CLUSTER_BIG_STATE) = 0;
}
int main(void)
{
	/* not armed: nothing is new */
	fresh();
	for (unsigned i = 0; i < 8; i++) {
		b2l_core_going(&io, i);
		const unsigned before = writes;
		assert(b2l_chip_going(&io, &c, i, i >= 4, 0, UINT64_MAX, 260000, 0, true) == B2L_ASK_CORE && writes == before);
	}
	for (unsigned i = 0; i < 8; i++) back(i, false, 1);
	assert(c.down == 0 && c.times == 0);

	/* once, all as it should be */
	fresh(); c.armed = true; big_ones_off();
	assert(went(1, false, 1000, 1000 + 900000, 0, true) == B2L_ASK_CORE);
	assert(went(3, false, 1000, 1000 + 900000, 0, true) == B2L_ASK_CORE);
	assert(went(2, false, 1000, 1000 + 900000, 0, true) == B2L_ASK_CORE);
	clean();
	assert(went(0, false, 2000, 2000 + 300000, 0x80088, true) == B2L_ASK_CHIP);
	assert(c.in && PMU(B2L_CHIP_PINS_MASK) == ~0x80088u && PMU(B2L_CHIP_PINS_MASK2) == ~0u && PMU(B2L_CHIP_WAKE_ON) == 0x7ff81fff);
	assert(PMU(B2L_CHIP_UNITS_MASK) == ~0u && PMU(B2L_CHIP_UNITS_MASK + 12) == ~(1u << 15));
	GRP(0x1a08) = 1u << 6 | 1u << 3; GRP(0x1b08) = 0x11; GRP(0x1f08) = 7; GRP(0x408) = 3;
	back(2, false, 2000 + 290000);
	clean();
	assert(c.ticks == 290000 && c.times == 1 && c.cut_short == 0);
	assert(GRP(0x1a08) == 1u << 3 && GRP(0x1b08) == 0 && GRP(0x1f08) == 0 && GRP(0x408) == 3 && PMU(B2L_CHIP_SEQUENCER) == ~0u);
	back(0, false, 300000);
	assert(c.ticks == 290000 && c.down == 0xfa);

	/* cut short: the monitor gives it back at once */
	assert(went(2, false, 300100, UINT64_MAX, 0, true) == B2L_ASK_CORE);
	assert(went(0, false, 300100, UINT64_MAX, 0, true) == B2L_ASK_CHIP);    /* with no timer at all */
	back(0, true, 300200);
	clean();
	assert(c.cut_short == 1 && PMU(B2L_CHIP_SEQUENCER) == ~(1u << 14) && GRP(0x408) == 2);

	/* a big one that only waits never asks for the chip, whatever the words say */
	back(2, false, 300300); back(6, false, 300300);
	assert(went(2, false, 300400, UINT64_MAX, 0, true) == B2L_ASK_CORE && went(0, false, 300400, UINT64_MAX, 0, true) == B2L_ASK_CORE);
	assert(went(6, false, 300400, UINT64_MAX, 0, true) == B2L_ASK_CORE && c.down == B2L_CORES_ALL);

	/* and any mix of them */
	srand(177);
	unsigned chips = 0;
	for (unsigned round = 0; round < 400; round++) {
		fresh(); c.armed = true; big_ones_off();
		uint64_t now = 1000, due[8]; uint32_t down = 0xf0;
		for (unsigned i = 4; i < 8; i++) due[i] = UINT64_MAX;
		for (unsigned step = 0; step < 300; step++) {
			unsigned cpu = (unsigned)rand() % 8;
			now += (uint64_t)rand() % 30000;
			for (unsigned i = 0; i < 8; i++) if ((down >> i & 1) && due[i] <= now) cpu = i;         /* its timer */
			const bool timer = (down >> cpu & 1) && due[cpu] <= now;
			if (!timer && (cpu >= 4 ? rand() % 20 != 0 && (down >> cpu & 1) : rand() % 3 != 0 && (down >> cpu & 1))) continue;
			if (down >> cpu & 1) {
				back(cpu, rand() % 8 == 0, now); down &= ~(1u << cpu); clean();
				if (cpu >= 6) PMU(B2L_CLUSTER_BIG_STATE) = 1;
				continue;
			}
			const bool off = cpu >= 4 && rand() % 8, quiet = rand() % 4 != 0, traced = rand() % 9 == 0;
			due[cpu] = off ? UINT64_MAX : now + (uint64_t)(rand() % 32768) * 61;
			PMU(B2L_CHIP_UNITS + 12) = traced ? 0 : B2L_CHIP_DEBUG_BIT;
			const uint32_t ask = went(cpu, off, now, due[cpu], 1, quiet);
			down |= 1u << cpu;
			bool soon = false;
			for (unsigned i = 0; i < 8; i++) soon = soon || due[i] < now + 260000;
			const bool may = down == 0xff && cpu < 6 && !off && quiet && !traced && !soon && !(PMU(B2L_CLUSTER_BIG_STATE) & 1);
			assert((ask == B2L_ASK_CHIP) == may);
			assert((ask == B2L_ASK_CLUSTER) == (off && cpu >= 6 && (down & 0xc0) == 0xc0));
			if (ask == B2L_ASK_CLUSTER) PMU(B2L_CLUSTER_BIG_STATE) = 0;
			if (ask != B2L_ASK_CHIP) clean();
			chips += may;
			assert(c.down == down);
		}
	}
	if (chips < 500) { printf("only %u\n", chips); return 1; }
	puts("the chip's rest: ok");
	return 0;
}
'''

BROKEN = [
    ("asked for with one still running", "if (c->down != B2L_CORES_ALL || ", "if (0 || "),
    ("asked for by a big one", "(B2L_CHIP_MAY_ASK >> cpu & 1u) == 0 || c->in", "c->in"),
    ("a timer of another's not looked at", "first = c->alarm[i] < first ? c->alarm[i] : first;", "first = i == cpu ? c->alarm[i] : first;"),
    ("for any time", "first - now < least", "first - now < 1"),
    ("while something is at work", "if (!quiet || ", "if ("),
    ("with the big ones' part on", "(io->read(io->ctx, B2L_CORES_PMU + B2L_CLUSTER_BIG_STATE) & 1u) != 0)", "0)"),
    ("all pins wake", "B2L_CHIP_PINS_MASK, ~pins)", "B2L_CHIP_PINS_MASK, 0)"),
    ("nothing wakes", "B2L_CHIP_WAKE_ON, B2L_CHIP_WAKES)", "B2L_CHIP_WAKE_ON, 0)"),
    ("the units' masks left", "B2L_CHIP_UNITS_MASK + 4u * i, 0)", "B2L_CHIP_UNITS_MASK + 4u * i, i == 2)"),
    ("the wakes left on", "\tio->write(io->ctx, B2L_CORES_PMU + B2L_CHIP_WAKE_ON, 0);\n\tio", "\tio"),
    ("the sequencer not told", "b2l_cores_bits(io, B2L_CORES_PMU + B2L_CHIP_SEQUENCER, B2L_CHIP_SEQUENCER_ASKED, 0);", ""),
    ("told though it slept", "\tif (stayed) {", "\tif (1) {"),
    ("another group's bits taken away", "b2l_chip_settle(io, 0x1a00u, 1u << 6);", "b2l_chip_settle(io, 0x1a00u, 0xffffffffu);"),
    ("the shared part taken from one that runs", "(c->down & B2L_CHIP_BIG) != B2L_CHIP_BIG", "0"),
    ("the six's shared part too", "(B2L_CHIP_BIG >> cpu & 1u) == 0 || (c->down & B2L_CHIP_BIG) != B2L_CHIP_BIG", "(c->down & (cpu >= 6 ? 0xc0u : 0x30u)) != (cpu >= 6 ? 0xc0u : 0x30u)"),
    ("not armed and all the same", "\tif (!c->armed) {\n\t\treturn B2L_ASK_CORE;\n\t}\n", ""),
    ("who is back not counted", "\tc->down &= ~(1u << cpu);\n", ""),
]

def run(header, quiet):
    with tempfile.TemporaryDirectory(prefix="b2l-chip-") as tmp:
        tmp = Path(tmp)
        (tmp / "b2l_chip_rest.h").write_text(header, encoding="utf-8")
        (tmp / "b2l_cores.h").write_text(CORES, encoding="utf-8")
        (tmp / "t.c").write_text(CODE, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-I", str(tmp),
                        str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        return subprocess.run([str(tmp / "t")], timeout=60, stdout=subprocess.DEVNULL if quiet else None, stderr=subprocess.DEVNULL if quiet else None).returncode

if run(HEADER, False) != 0:
    raise SystemExit("b2l_chip_rest.h fails")
for name, old, new in BROKEN:
    assert HEADER.count(old) == 1, f"{name}: the line is not there once"
    if run(HEADER.replace(old, new), True) == 0:
        raise SystemExit(f"not noticed: {name}")
print(f"PASS: {len(BROKEN)} broken variants noticed")
