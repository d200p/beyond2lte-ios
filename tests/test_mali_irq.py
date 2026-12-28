#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 136: the wait for a job's interrupt. b2l_mali_irq.h (Scion's, MIT-0): what a sleep's end means, the way back to
looking after sixteen lost interrupts and to the interrupt after a while. b2l_mali_core.h: a running job is waited for by
job_wait when there is one, by delay_us otherwise, and what says that it is done is the status either way."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
mali = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text()
wait = mali[mali.index("B2LMali::ioJobWait(void *ctx, uint32_t finished)"):mali.index("B2LMali::interruptAttach()")]
# the wait is asserted before the masks are set, the status is read before they go
order = [wait.index(x) for x in ("assert_wait_deadline(", "&gB2LGpuIrqArmed, 1", "B2L_MALI_JOB_IRQ_MASK, finished)", "thread_block(",
                                 "const bool pending", "b2l_chain_disarm(regsIO)")]
assert order == sorted(order)
# and the masks go before the armed word: a line that is up with nobody armed is taken down by nobody (boot 156)
runner = (ROOT / "xnu-overlay/iokit/Kernel/arm/b2l_mali_runner.h").read_text(encoding="utf-8")
disarm = runner[runner.index("\nb2l_chain_disarm(const"):runner.index("\nb2l_chain_look(const")]
assert disarm.index("B2L_MALI_JOB_IRQ_MASK, 0)") < disarm.index("(void)b2l_mali_r(") < disarm.index("&gB2LGpuIrqArmed, 0")
assert mali.count("&gB2LGpuIrqArmed, 0") == 1 and runner.count("&gB2LGpuIrqArmed, 0") == 1        # the handler's own exchange, and there
handler = mali[mali.index("B2LMali::gpuInterrupt(void *ctx"):mali.index("B2LMali::ioJobWait(void *ctx, uint32_t finished)")]
assert handler.index("return 0;") < handler.index("r[B2L_MALI_JOB_IRQ_MASK / 4] = 0;"), "no register of the GPU's when nobody waits"
assert "b2l_gpu_irq" in mali and "self->interruptAttach();" in mali
SRC = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "b2l_mali_core.h"
#include "b2l_mali_irq.h"
static uint32_t reg[0x4000 / 4];
static uint64_t clock_us;
static unsigned waits, delays, ends_after;
static uint32_t end_bits, asked_for, fault;
static uint32_t r(void *c, uint32_t o) { (void)c; return reg[o / 4]; }
static void w(void *c, uint32_t o, uint32_t v)
{
	(void)c;
	if (o == B2L_MALI_JOB_IRQ_CLEAR) { reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] &= ~v; return; }
	if (o == B2L_MALI_MMU_IRQ_CLEAR) { reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] &= ~v; return; }
	reg[o / 4] = v;
}
static void step(void)
{
	if (waits + delays >= ends_after) {
		reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] |= end_bits;
		reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] |= fault;
	}
}
static void d(void *c, uint32_t us) { (void)c; delays++; clock_us += us; step(); }
static uint64_t now(void *c) { (void)c; return clock_us; }
static void jw(void *c, uint32_t bits) { (void)c; waits++; asked_for = bits; clock_us += 500; step(); }
static uint32_t run(const struct b2l_mali_io *io, unsigned slot, unsigned after, uint32_t bits, uint32_t mmu)
{
	waits = delays = 0; ends_after = after; end_bits = bits; fault = mmu; asked_for = 0;
	reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] = reg[B2L_MALI_MMU_IRQ_RAWSTAT / 4] = 0;
	return b2l_mali_run_job(io, slot, 0x100000, 100000);
}
int main(void)
{
	const struct b2l_mali_io with = { NULL, r, w, d, now, jw, 0 }, without = { NULL, r, w, d, now, NULL, 0 }, blind = { NULL, r, w, d, NULL, jw, 0 };
	/* the job's own two bits are asked for, and its end is read from the status */
	assert(run(&with, 0, 3, B2L_MALI_JOB_DONE(0), 0) == 1 && waits == 3 && delays == 0 && asked_for == 0x00010001u);
	assert(run(&with, 1, 1, B2L_MALI_JOB_DONE(1), 0) == 1 && waits == 1 && asked_for == 0x00020002u);
	assert(run(&without, 0, 3, B2L_MALI_JOB_DONE(0), 0) == 1 && waits == 0 && delays == 3);
	assert(run(&blind, 0, 3, B2L_MALI_JOB_DONE(0), 0) == 1 && waits == 0 && delays == 3);   /* no clock: the count of delays is the clock */
	/* woken with the job still running (a sleep that ran out, a stray): asleep again */
	assert(run(&with, 0, 9, B2L_MALI_JOB_DONE(0), 0) == 1 && waits == 9);
	/* a fault of the address space ends it; a job that never ends does at the deadline, by the clock */
	reg[(B2L_MALI_AS0 + B2L_MALI_AS_FAULTSTATUS) / 4] = 0xc1;
	assert(run(&with, 0, 2, 0, 1) == (B2L_MALI_STATUS_MMU_FAULT | 0xc1));
	assert(run(&with, 0, 1000000, 0, 0) == 0 && waits <= 202);

	struct b2l_mali_irq s;
	uint64_t t = 1000;
	b2l_mali_irq_init(&s, 0);
	assert(!s.live && !b2l_mali_irq_should_recover(&s, ~0ull));
	b2l_mali_irq_init(&s, 1);
	assert(s.live && b2l_mali_irq_on_wait(&s, 1, 1, 1, t) == B2L_MALI_WAIT_IRQ);
	assert(b2l_mali_irq_on_wait(&s, 0, 0, 0, t) == B2L_MALI_WAIT_NAP);              /* a long job */
	assert(b2l_mali_irq_on_wait(&s, 0, 1, 1, t) == B2L_MALI_WAIT_IRQ && s.raced_total == 1);
	/* fifteen lost and one taken: nothing changes. Sixteen lost: back to looking */
	for (int i = 0; i < 15; i++) assert(b2l_mali_irq_on_wait(&s, 0, 0, 1, t) == B2L_MALI_WAIT_MISSED);
	assert(b2l_mali_irq_on_wait(&s, 1, 1, 1, t) == B2L_MALI_WAIT_IRQ && s.missed_run == 0);
	uint64_t pause = B2L_MALI_IRQ_RECOVER_BASE_NS;
	for (int round = 0;; round++) {
		for (int i = 0; i < 15; i++) assert(b2l_mali_irq_on_wait(&s, 0, 0, 1, t) == B2L_MALI_WAIT_MISSED);
		assert(b2l_mali_irq_on_wait(&s, 0, 0, 1, t) == B2L_MALI_WAIT_LOST && !s.live);
		if (s.given_up) { assert(round == 9 && !b2l_mali_irq_should_recover(&s, ~0ull)); break; }
		if (round) { pause = pause * 2 > B2L_MALI_IRQ_RECOVER_MAX_NS ? B2L_MALI_IRQ_RECOVER_MAX_NS : pause * 2; }
		assert(!b2l_mali_irq_should_recover(&s, t + pause - 1) && b2l_mali_irq_should_recover(&s, t + pause) && s.live);
		t += pause;
	}
	/* one that works again for eight waits is trusted as at the start */
	b2l_mali_irq_init(&s, 1);
	for (int i = 0; i < 16; i++) b2l_mali_irq_on_wait(&s, 0, 0, 1, 5);
	assert(b2l_mali_irq_should_recover(&s, 5 + B2L_MALI_IRQ_RECOVER_BASE_NS) && s.recovering);
	for (int i = 0; i < 8; i++) b2l_mali_irq_on_wait(&s, 1, 1, 1, 6);
	assert(!s.recovering && s.backoff_ns == B2L_MALI_IRQ_RECOVER_BASE_NS);
	puts("the job's interrupt: ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / "t.c", Path(d) / "t"
    c.write_text(SRC)
    subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"), str(c), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
