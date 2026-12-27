#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 166: chains that leave the GPU's caches to the next one (xnu-overlay/iokit/Kernel/arm/b2l_mali_chain.h).

The header as it is, on a made-up GPU: a memory, a second level of cache that all cores share, the cores' own caches, and the
flushes as a job's configuration asks for them, flush reduction included. Two processes queue chains that read and write; the
processor writes memory no waiting chain names, straight into the memory behind the caches; chains are handed over one or
many at a time, taken back, or run by the thread itself. Held to, over 60 000 chains:

- a chain reads what was written last, by the chains before it or by the processor before it was queued;
- once nothing runs and nothing waits, the memory itself holds everything: the processor may look;
- without the bit, every chain is configured exactly as before this round;
- with it, most of the flushes are gone; and any of the rules left out is told by a wrong value."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'
CORE = (ARM / 'b2l_mali_core.h').read_text(encoding='utf-8')
CHAIN = (ARM / 'b2l_mali_chain.h').read_text(encoding='utf-8')
MALI = (ARM / 'B2LMali.cpp').read_text(encoding='utf-8')
DRM = (ROOT / 'scripts/mesa/b2l-drm/b2l_drm.c').read_text(encoding='utf-8')
BENCH = (ROOT / 'userspace/b2l-mtltest.c').read_text(encoding='utf-8')
# nobody but the bench asks for it
assert DRM.count('B2L_MALI_REQ_KEEP') == 1 and DRM.index('getenv("B2L_DRM_KEEP")') < DRM.index('B2L_MALI_REQ_KEEP')
asks = [p for p in ROOT.rglob('*') if p.is_file() and p.suffix in ('.c', '.h', '.m', '.cpp') and 'out' not in p.relative_to(ROOT).parts[:1]
        and 'B2L_DRM_KEEP' in p.read_text(encoding='utf-8', errors='replace')]
assert sorted(p.name for p in asks) == ['b2l-mtltest.c', 'b2l_drm.c', 'b2l_mali_uapi.h'], asks
assert BENCH.count('setenv("B2L_DRM_KEEP", "1", 1)') == 1 and BENCH.count('unsetenv("B2L_DRM_KEEP")') == 1
assert MALI.count('B2L_MALI_REQ_FS | B2L_MALI_REQ_FLUSH | B2L_MALI_REQ_KEEP') == 2 and MALI.count('b2l_mali_chain_keeps(') == 1
SRC = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_mali_chain.h"
#define CELLS 24
#define TOTAL 60000
struct line { int in, dirty; uint32_t v; };
static uint32_t memory[CELLS], truth[CELLS];            /* what the memory has; what was written last, in order */
static struct line second[CELLS], own[CELLS];           /* the shared cache; the cores' */
static uint32_t reg[0x4000 / 4], latest = 5, flushes, kept_ever, wrong;
struct chain { uint32_t id; int process, keep, slot, reads[3], writes[2]; uint32_t expect[3], gives[2]; };
static struct chain all[TOTAL + 1];
static unsigned ran, queued; static int plain;
static uint32_t seed = 11; static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 10) % n; }
static void everything(void) { for (int i = 0; i < CELLS; i++) { if (second[i].in && second[i].dirty) memory[i] = second[i].v; second[i].in = second[i].dirty = own[i].in = 0; } latest++; flushes++; }
static uint32_t look(int i) { if (own[i].in) return own[i].v; if (!second[i].in) { second[i].in = 1; second[i].dirty = 0; second[i].v = memory[i]; } own[i].in = 1; own[i].v = second[i].v; return own[i].v; }
static void job(uint32_t js)
{
	const uint32_t config = reg[(js + B2L_MALI_JS_CONFIG_NEXT) / 4], start = config >> 8 & 3, end = config >> 12 & 3; struct chain *c = &all[ran];
	assert(reg[(js + B2L_MALI_JS_HEAD_NEXT_LO) / 4] == 0x1000 + 64 * ran && ran < queued); ran++;
	assert((config & ~(3u << 8 | 3u << 12 | 1u << 14)) == (1u << 10 | 8u << 16) && start != 1 && (end == 3 || end == 0));
	assert(c->keep || (start == 3 && end == 3));            /* nobody who did not ask */
	if (plain) assert(config == (B2L_MALI_JS_CONFIG | B2L_MALI_JS_CONFIG_REDUCE) && reg[(js + B2L_MALI_JS_FLUSH_ID_NEXT) / 4] == c->id);
	if (start == 3 && !((config & B2L_MALI_JS_CONFIG_REDUCE) && latest != reg[(js + B2L_MALI_JS_FLUSH_ID_NEXT) / 4])) everything();
	else if (start == 2) for (int i = 0; i < CELLS; i++) own[i].in = 0;
	for (int i = 0; i < 3; i++) if (look(c->reads[i]) != c->expect[i]) wrong++;
	for (int i = 0; i < 2; i++) second[c->writes[i]] = (struct line){ 1, 1, c->gives[i] };          /* past the cores' own caches, which do not hear of it */
	if (end == 3) everything(); else kept_ever++;
	reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] |= B2L_MALI_JOB_DONE(c->slot);
}
static uint32_t rd(void *x, uint32_t o) { (void)x; return o == B2L_MALI_LATEST_FLUSH ? latest : reg[o / 4]; }
static void wr(void *x, uint32_t o, uint32_t v)
{ (void)x; if (o == B2L_MALI_JOB_IRQ_CLEAR) { reg[B2L_MALI_JOB_IRQ_RAWSTAT / 4] &= ~v; return; } reg[o / 4] = v;
  for (uint32_t s = 0; s < 2; s++) if (o == B2L_MALI_JS0 + s * B2L_MALI_JS_STRIDE + B2L_MALI_JS_COMMAND_NEXT && v == B2L_MALI_JS_START) job(B2L_MALI_JS0 + s * B2L_MALI_JS_STRIDE); }
static struct b2l_mali_chains c;
int main(int argc, char **argv)
{
	(void)argv; plain = argc > 1; struct b2l_mali_io io; memset(&io, 0, sizeof(io)); io.read = rd; io.write = wr;
	unsigned bursts = 0;
	while (c.taken < TOTAL) {
		const uint32_t what = rnd(10);
		if (what < 3 && queued - ran > 9) continue;     /* a client waits for its pictures: the queue stays short */
		if (what < 3) {                         /* a burst of chains of one process, after the processor's writes */
			const int process = 100 + (int)rnd(2), keep = !plain && rnd(8) != 0; unsigned n = 1 + rnd(12); bursts++;
			for (unsigned w = rnd(6); w > 0; w--) { const int i = (int)rnd(CELLS); int named = 0;
				for (unsigned q = ran; q < queued; q++) { for (int k = 0; k < 3; k++) named |= all[q].reads[k] == i; for (int k = 0; k < 2; k++) named |= all[q].writes[k] == i; }
				/* (what a chain left dirty in the caches belongs to it until the processor has waited for it) */
				if (!named && !(second[i].in && second[i].dirty)) memory[i] = truth[i] = rnd(1u << 20); }
			for (; n > 0 && queued < TOTAL; n--) { struct chain *q = &all[queued]; q->id = latest; q->process = process; q->keep = keep; q->slot = (int)rnd(2);
				for (int k = 0; k < 3; k++) { q->reads[k] = (int)rnd(CELLS); q->expect[k] = truth[q->reads[k]]; }
				for (int k = 0; k < 2; k++) { q->writes[k] = (int)rnd(CELLS); q->gives[k] = truth[q->writes[k]] = rnd(1u << 20); }
				q->gives[0] = truth[q->writes[0]]; queued++; }
		} else if (what < 6) {                  /* chainStage: what waits behind the running one */
			if (c.taken == 0) continue;
			unsigned n = 1 + rnd(7);
			while (n-- > 0 && c.staged < queued) { const struct chain *q = &all[c.staged]; if (!b2l_mali_chain_stage(&c, (unsigned)q->slot, 0x1000 + 64 * c.staged, 1, q->id)) break; if (q->keep) b2l_mali_chain_keeps(&c, q->process); }
		} else if (what < 9) {                  /* the interrupt, or the thread coming to its next chain */
			if (c.run != c.ended) (void)b2l_mali_chain_look(&c, &io, 1);
			if (c.ended > c.taken || (c.ended == c.taken && c.taken < queued)) { const struct chain *q = &all[c.taken]; (void)b2l_mali_chain_take(&c, &io, (unsigned)q->slot, 0x1000 + 64 * c.taken, 1, q->id, 1); }
		} else if (rnd(4) == 0) b2l_mali_chain_withdraw(&c);
		if (c.run == queued && c.run == c.ended) { assert(c.kept == 0); if (memcmp(memory, truth, sizeof(memory)) != 0) wrong++; }
		if (wrong) { printf("WRONG after %u chains\n", ran); return 1; }
	}
	printf("%u chains in %u bursts: %u flushes, %u left the caches to the next\n", ran, bursts, flushes, kept_ever);
	if (plain) assert(kept_ever == 0); else assert(kept_ever > TOTAL / 4);
	return 0;
}
'''


def run(core, chain, args, name=None):
    with tempfile.TemporaryDirectory() as d:
        place = Path(d)
        (place / 'b2l_mali_core.h').write_text(core, encoding='utf-8')
        (place / 'b2l_mali_chain.h').write_text(chain, encoding='utf-8')
        for h in ARM.glob('b2l_mali*.h'):
            if not (place / h.name).exists():
                (place / h.name).write_text(h.read_text(encoding='utf-8'), encoding='utf-8')
        (place / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Wno-unused-function'] + (['-Werror'] if name is None else ['-w']) +
                       ['-I', d, str(place / 't.c'), '-o', str(place / 't')], check=True)
        out = subprocess.run([str(place / 't')] + args, capture_output=True, text=True)
        if name is None:
            print(out.stdout.strip())
            assert out.returncode == 0, out.stdout + out.stderr
        else:
            assert out.returncode != 0, 'not told: ' + name


run(CORE, CHAIN, ['plain'])
run(CORE, CHAIN, [])
BROKEN = [
    ('c->kept == j->keep && j->flushed', 'c->kept == j->keep'), ('c->kept == j->keep && j->flushed', '1'),
    ('config = B2L_MALI_JS_CONFIG;\n', ';\n'), ('| B2L_MALI_JS_START_SHADERS', ''),
    ('c->staged > c->run && b2l_mali_chain_at(c, c->run + 1)->keep == j->keep', '1'),
    ('if (c->kept != 0) {             /*', 'if (0) {             /*'), ('\tj->keep = 0;\n', ''),
]
for old, new in BROKEN:
    assert CHAIN.count(old) == 1, old
    run(CORE, CHAIN.replace(old, new), [], old + ' -> ' + new)
print(f'chains that leave the caches: and {len(BROKEN)} rules left out are told: PASS')
