#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The panel's three buffers (xnu-overlay/iokit/Kernel/arm/b2l_flip.h, and the driver's own ringTarget, ringShow and
pointAtPanel) against a model of the display controller: nothing is ever drawn into the buffer it reads, a picture is
shown whole or not at all, and a controller that takes nothing ends the flipping."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
FB = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp').read_text(encoding='utf-8')

def function(name):
    at = FB.index(f'\nAppleCLCD::{name}(')
    at = FB.rindex('\n', 0, at) + 1
    return FB[at:FB.index('\n}\n', at) + 3]

DEFINES = '\n'.join(re.findall(r'^#define B2L_D(?:ECON|MA0)_\w+ .*$', FB, re.M))
CODE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_flip.h"
#define NSEC_PER_MSEC 1000000ull
#define NSEC_PER_USEC 1000ull
''' + DEFINES + r'''
/* The controller: a refresh every 16.67 ms takes the address asked for, unless its frames are held. */
static uint64_t now_us, next_us = 16667;
static uint32_t decon[0x2000 / 4], dma_regs[0x7000 / 4], reads;        /* `reads`: the address on the panel */
static bool dead;
static void run_to(uint64_t us) {
	while (next_us <= us) {
		if (!(decon[B2L_DECON_TRIG_CONTROL / 4] & B2L_DECON_TRIG_MASK) && !dead) {
			decon[B2L_DECON_FRAMES / 4]++;
			if (decon[B2L_DECON_UPDATE / 4] == B2L_DECON_UPDATE_ALL) {
				reads = dma_regs[B2L_DMA0_BASE / 4];
				decon[B2L_DECON_UPDATE / 4] = 0;
			}
		}
		next_us += 16667;
	}
	now_us = us;
}
static uint64_t mach_absolute_time() { return now_us * 1000; }
static void clock_interval_to_absolutetime_interval(uint32_t n, uint64_t scale, uint64_t *out) { *out = n * scale; }
static void IODelay(unsigned us) { run_to(now_us + us); }
static unsigned lines, gave_up, taken_lines;
__attribute__((format(printf, 1, 2))) static void b2l_diag_record(const char *f, ...) {
	lines++; gave_up += strstr(f, "does not take") != nullptr; taken_lines += strstr(f, "irq %08x, refresh") != nullptr;
}
struct B2LSurface { uint32_t id; };
struct AppleCLCD {
	uint32_t *fDecon = decon, *fDma = dma_regs;
	b2l_flip fFlip{}; B2LSurface *fRing[B2L_FLIP_BUFFERS]; uint32_t fRingBase[B2L_FLIP_BUFFERS]; uint64_t fFlipAsked = 0;
	bool fPanelAsleep = false, fFlipped = false, fShadowValid = false;
	uint64_t fPhys = 0; uint32_t fRowBytes = 0, fOutWidth = 0, fOutHeight = 0, fTopInset = 0, fPerfFallbacks = 0;
	void programChannel(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { assert(!"the other way of flipping"); }
	bool ringTaken(); B2LSurface *ringTarget(unsigned *buffer); void ringShow(unsigned buffer); void pointAtPanel();
};
''' + (function('ringTaken') + function('ringTarget') + function('ringShow') + function('pointAtPanel')).replace(
    '__asm__ volatile("dsb sy":::"memory");', '') + r'''
static B2LSurface surfaces[3] = { { 1 }, { 2 }, { 3 } };
static AppleCLCD fb;
static uint32_t picture[3];     /* what each buffer holds; 0 while it is drawn into */
static uint32_t base(unsigned b) { return 0xca000000u + b * 0x1100000u; }
static unsigned on_panel() { for (unsigned b = 0; b < 3; b++) if (reads == base(b)) return b; assert(!"no buffer of the ring"); return 0; }
static void start(bool on) {
	memset(decon, 0, sizeof(decon)); decon[B2L_DECON_TRIG_CONTROL / 4] = 0x1001;
	for (unsigned b = 0; b < 3; b++) { fb.fRing[b] = &surfaces[b]; fb.fRingBase[b] = base(b); picture[b] = 1; }
	dma_regs[B2L_DMA0_BASE / 4] = reads = base(0); fb.fPanelAsleep = dead = false; fb.fFlipAsked = 0;
	b2l_flip_start(&fb.fFlip, on);
}
/* A picture as runCopy() presents it: `us` of drawing, during which the buffer must not reach the panel. */
static void present(uint32_t n, unsigned us) {
	unsigned b = 9;
	B2LSurface *s = fb.ringTarget(&b);
	assert(b < 3 && s == fb.fRing[b]);
	if (fb.fFlip.on) assert(on_panel() != b);
	picture[b] = 0;
	for (unsigned i = 0; i < us; i += 50) { run_to(now_us + 50); if (fb.fFlip.on) assert(picture[on_panel()] != 0); }
	picture[b] = n;
	if (fb.fFlip.on) fb.ringShow(b);
}
int main(void) {
	srand(5);
	/* one buffer: always the boot loader's, and the controller is left alone */
	start(false);
	for (unsigned i = 0; i < 20; i++) { present(i + 2, 1700); assert(picture[0] == i + 2 && decon[B2L_DECON_UPDATE / 4] == 0 && reads == base(0)); }

	/* pictures at any pace: whole ones only, in order, the newest within two refreshes; nothing waits after the first four */
	start(true); lines = 0;
	uint32_t seen = 1, n = 1;
	for (unsigned i = 0; i < 20000; i++) {
		const uint64_t before = now_us;
		present(++n, 1700);
		if (i >= 4) assert(now_us - before == 1700);
		for (unsigned gap = rand() % 5 == 0 ? rand() % 60000 : rand() % 18000, t = 0; t < gap; t += 100) {
			run_to(now_us + 100);
			assert(picture[on_panel()] >= seen); seen = picture[on_panel()];
			if (t > 2 * 16667) assert(seen == n);
		}
	}
	assert(fb.fFlip.on && fb.fFlip.unseen > 100 && fb.fFlip.shows == 20000 && lines == 4 && taken_lines == 4 && !gave_up);

	/* at the panel's own pace none is lost */
	start(true);
	for (unsigned i = 0; i < 600; i++) { run_to(next_us + 3000); present(++n, 1700); }
	assert(fb.fFlip.unseen == 0);

	/* the CPU and the wake's black go to the boot loader's buffer, and the panel shows it */
	do { present(++n, 1700); run_to(now_us + 17000); } while (on_panel() == 0);     /* nothing waits, another buffer shows */
	fb.pointAtPanel(); run_to(now_us + 17000); assert(reads == base(0));
	const uint64_t shows = fb.fFlip.shows;
	fb.pointAtPanel(); assert(fb.fFlip.shows == shows);     /* it is there already */

	/* frames held while the panel sleeps: a request waits as long as that takes and is not a fault */
	fb.fPanelAsleep = true; decon[B2L_DECON_TRIG_CONTROL / 4] |= B2L_DECON_TRIG_MASK;
	for (unsigned i = 0; i < 40; i++) { present(++n, 1700); run_to(now_us + 40000); assert(reads == base(0)); }
	fb.fPanelAsleep = false; decon[B2L_DECON_TRIG_CONTROL / 4] &= ~B2L_DECON_TRIG_MASK;
	run_to(now_us + 17000); assert(picture[on_panel()] == n && fb.fFlip.on && !gave_up);
	for (unsigned i = 0; i < 40; i++) { present(++n, 1700); run_to(now_us + 17000); assert(picture[on_panel()] == n); }

	/* a controller that takes nothing: given up on within a second, back to one buffer, and drawing goes on there */
	start(true); dead = true;
	const uint64_t from = now_us;
	unsigned tries = 0;
	while (fb.fFlip.on) { present(++n, 1700); run_to(now_us + 15000); assert(++tries < 40); }
	assert(gave_up == 1 && now_us - from < 1000000 && dma_regs[B2L_DMA0_BASE / 4] == base(0));
	present(++n, 1700); assert(picture[0] == n && gave_up == 1);
	puts("ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-flip-') as tmp:
    src = Path(tmp) / 'flip.cpp'
    src.write_text(CODE, encoding='utf-8')
    exe = Path(tmp) / 'flip'
    subprocess.run(['clang++', '-std=c++20', '-g', '-O1', '-Wall', '-Wextra', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'xnu-overlay/iokit/Kernel/arm'), str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=120)
print('PASS: three buffers for the panel: none is drawn into while it is read')
