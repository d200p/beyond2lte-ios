#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The panel's buffers (xnu-overlay/iokit/Kernel/arm/b2l_flip.h, and the driver's own ring functions and pointAtPanel)
against a model of the display controller: nothing is ever drawn into the buffer it reads, a picture is shown whole or
not at all, a picture that comes early is shown after the one before it, and a controller that takes nothing ends the
flipping. Round 151: the controller sends nothing while the picture does not change, and misses none when it does."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
FB = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp').read_text(encoding='utf-8')

def function(name):
    at = FB.index(f'\nAppleCLCD::{name}(')
    at = FB.rindex('\n', 0, at) + 1
    return FB[at:FB.index('\n}\n', at) + 3]

DEFINES = '\n'.join(re.findall(r'^#define B2L_(?:DECON|DMA0|STILL)_\w+ .*$', FB, re.M))
CODE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_flip.h"
#include "b2l_pages.h"
#include "b2l_scaler.h"
#define B2L_DMA1 0x6000
#include "b2l_pace.h"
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
/* The driver's thread call: one, run when its time comes. */
typedef struct pump *thread_call_t;
typedef void *thread_call_param_t;
#define THREAD_CALL_DELAY_SYS_CRITICAL 1
#define THREAD_CALL_DELAY_LEEWAY 2
static uint64_t pump_at;
static unsigned pumps;
static bool thread_call_enter_delayed_with_leeway(thread_call_t, thread_call_param_t, uint64_t deadline, uint64_t, unsigned) {
	pump_at = deadline / 1000; if (pump_at <= now_us) pump_at = now_us + 1; return false;
}
static uint64_t still_at;
static bool thread_call_enter_delayed(thread_call_t, uint64_t deadline) { assert(still_at == 0); still_at = deadline / 1000; if (still_at <= now_us) still_at = now_us + 1; return false; }
#define __atomic_store_n(p, v, how) (*(p) = (v))
struct IOLock { bool held; };
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; }
static uint64_t mach_absolute_time() { return now_us * 1000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void clock_interval_to_absolutetime_interval(uint32_t n, uint64_t scale, uint64_t *out) { *out = n * scale; }
static void IODelay(unsigned us) { run_to(now_us + us); }
static unsigned lines, gave_up, taken_lines, changes;
__attribute__((format(printf, 1, 2))) static void b2l_diag_record(const char *f, ...) {
	lines++; gave_up += strstr(f, "does not take") != nullptr; taken_lines += strstr(f, "irq %08x, refresh") != nullptr;
	changes += strstr(f, "from now on %s") != nullptr;
}
struct B2LSurface { uint32_t id; };
struct AppleCLCD {
	uint32_t *fDecon = decon, *fDma = dma_regs;
	b2l_flip fFlip{}; B2LSurface *fRing[B2L_FLIP_BUFFERS]; uint32_t fRingBase[B2L_FLIP_BUFFERS]; uint64_t fFlipAsked = 0;
	b2l_pace_panel fSeen = { 0, 0 }; uint32_t fSeenFrame = 0;
	IOLock lock{}, *fRingLock = &lock; thread_call_t fRingCall = nullptr; uint64_t fRefreshSeen = 0, fRingLooked = 0;
	bool fPanelAsleep = false, fFlipped = false, fShadowValid = false;
	uint64_t fPhys = 0; uint32_t fRowBytes = 0, fOutWidth = 0, fOutHeight = 0, fTopInset = 0, fPerfFallbacks = 0;
	void programChannel(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { assert(!"the other way of flipping"); }
	bool ringTaken(); B2LSurface *ringTarget(unsigned *buffer); void ringShow(unsigned buffer); void pointAtPanel();
	void ringAsk(unsigned buffer); void ringPump(); void ringPumpLater();
	bool fHoldFrames = true, fHeldForPanel = false, fStillWanted = true, fStill = false, fStillSet = false;
	uint64_t fStillSince = 0, fStillBegan = 0, fStillTicks = 0; uint32_t fStillTimes = 0; thread_call_t fStillCall = nullptr;
	bool holdFrames(bool hold); void triggerApply(); void stillTouch(); void stillLook();
	bool fFlipBeside = false; void ringBeside();
	b2l_pages fPages{}; void pagesChannel(unsigned channel) { assert(channel == 0); }        /* tests/test_scaler.py */
	bool fToldOn = false; void toldBefore(unsigned) { abort(); } void toldAfter() { abort(); }     /* tests/test_told.py */
};
static unsigned gB2LFlipWanted = B2L_FLIP_QUEUE;
''' + FB[FB.index('static const char *\nb2l_flip_name('):FB.index('\n}\n', FB.index('b2l_flip_name(')) + 3] + ''.join(
    function(f) for f in ('ringTaken', 'ringAsk', 'ringBeside', 'ringTarget', 'ringShow', 'ringPumpLater', 'ringPump', 'pointAtPanel', 'holdFrames', 'triggerApply', 'stillTouch', 'stillLook')).replace(
    '__asm__ volatile("dsb sy":::"memory");', '') + r'''
static B2LSurface surfaces[B2L_FLIP_BUFFERS] = { { 1 }, { 2 }, { 3 }, { 4 } };
static AppleCLCD fb;
static uint32_t picture[B2L_FLIP_BUFFERS];     /* what each buffer holds; 0 while it is drawn into */
static uint32_t base(unsigned b) { return 0xca000000u + b * 0x1100000u; }
static unsigned on_panel() { for (unsigned b = 0; b < B2L_FLIP_BUFFERS; b++) if (reads == base(b)) return b; assert(!"no buffer of the ring"); return 0; }
/* Time goes on, and the thread call runs `slow` after it was due. */
static unsigned slow = 60;
static void go(uint64_t us) {
	for (;;) {
		const bool pump = pump_at != 0 && pump_at + slow <= us, still = still_at != 0 && still_at + slow <= us;
		if (!pump && !still) break;
		if (pump && (!still || pump_at <= still_at)) {
			run_to(pump_at + slow > now_us ? pump_at + slow : now_us);
			pump_at = 0; pumps++; fb.ringPump();
		} else {
			run_to(still_at + slow > now_us ? still_at + slow : now_us);
			still_at = 0; fb.stillLook();
			assert(!fb.fStill || (picture[on_panel()] != 0 && decon[B2L_DECON_UPDATE / 4] == 0 && fb.fFlip.next < 0));
		}
	}
	run_to(us);
}
static void start(unsigned buffers, unsigned mode) {
	memset(decon, 0, sizeof(decon)); decon[B2L_DECON_TRIG_CONTROL / 4] = 0x1001; decon[0] = B2L_DECON_GLOBAL_IDLE;
	for (unsigned b = 0; b < B2L_FLIP_BUFFERS; b++) { fb.fRing[b] = &surfaces[b]; fb.fRingBase[b] = base(b); picture[b] = 1; }
	dma_regs[B2L_DMA0_BASE / 4] = reads = base(0); fb.fPanelAsleep = dead = false; fb.fFlipAsked = 0;
	fb.fHeldForPanel = fb.fStill = fb.fStillSet = false; still_at = 0; fb.fStillSince = 0;
	gB2LFlipWanted = mode; pump_at = 0; fb.fRefreshSeen = fb.fRingLooked = 0;
	b2l_flip_start(&fb.fFlip, buffers, mode);
}
/* A picture as runCopy() presents it: `us` of drawing, during which the buffer must not reach the panel. */
static void present(uint32_t n, unsigned us) {
	unsigned b = 9;
	B2LSurface *s = fb.ringTarget(&b);
	assert(b < fb.fFlip.buffers && s == fb.fRing[b]);
	if (fb.fFlip.on) assert(on_panel() != b);
	picture[b] = 0;
	for (unsigned i = 0; i < us; i += 50) { go(now_us + 50); if (fb.fFlip.on) assert(picture[on_panel()] != 0); }
	picture[b] = n;
	if (fb.fFlip.on) fb.ringShow(b);
}
static uint32_t n = 1;
/* `count` pictures due every `period` us, late by late(i); the greatest step between two refreshes, how many refreshes
 * showed the picture before once more, and how many pictures were skipped. */
static struct { unsigned repeats, skips, worst; } seen;
static void run(unsigned count, uint64_t period, uint64_t (*late)(unsigned)) {
	const uint64_t from = now_us; const uint32_t first = n;
	uint32_t shown = 0; seen = {};
	b2l_pace_panel said = {};
	for (unsigned i = 0; i < count; ) {
		const uint64_t due = from + i * period + late(i), at = due > now_us ? due : now_us;
		/* the panel, refresh by refresh, up to the next picture */
		while (next_us <= at) {
			go(next_us);
			const uint32_t now = picture[on_panel()];
			if (shown != 0 && i > 8) {
				assert(now >= shown);
				if (now == shown) seen.repeats++;
				else { seen.skips += now - shown - 1; if (now - shown > seen.worst) seen.worst = now - shown; }
			}
			shown = now;
		}
		go(at);
		/* drawn before and only made ready here: the refreshes above are then all looked at */
		unsigned b; fb.ringTarget(&b); if (fb.fFlip.on) assert(on_panel() != b);
		picture[b] = ++n; if (fb.fFlip.on) fb.ringShow(b);
		if (++i == 9) said = fb.fSeen;
	}
	(void)first;
	/* round 151: what the driver says the panel showed, from its asking alone, is what was on it */
	if (fb.fFlip.on && count > 100) {
		const unsigned again = (unsigned)(fb.fSeen.again - said.again);
		assert(again <= seen.repeats + 2 && seen.repeats <= again + 2);
		assert(fb.fSeen.fresh - said.fresh + 2 + seen.skips + fb.fFlip.unseen >= count - 9 && fb.fSeen.fresh - said.fresh <= count);
	}
	for (unsigned i = 0; i < 4; i++) go(now_us + 16700);
	assert(picture[on_panel()] == n);       /* the last one always gets there */
}
static uint64_t on_time(unsigned) { return 3000; }
/* boot 143, scrolling: one in ten a refresh late, the next one on time again */
static uint64_t one_in_ten(unsigned i) { return i % 10 == 5 ? 3000 + 15500 : 3000; }
static uint64_t wobble(unsigned) { return 4000 + rand() % 3000; }

int main(void) {
	srand(5);
	/* one buffer: always the boot loader's, and the controller is left alone */
	start(1, B2L_FLIP_QUEUE); assert(!fb.fFlip.on);
	for (unsigned i = 0; i < 20; i++) { present(i + 2, 1700); assert(picture[0] == i + 2 && decon[B2L_DECON_UPDATE / 4] == 0 && reads == base(0)); }

	/* pictures at any pace, three buffers and four, the newest or the queue: whole ones only, in order, the last within
	 * three refreshes; nothing waits after the first four */
	for (unsigned kind = 0; kind < 3; kind++) {
		start(kind == 0 ? 3 : 4, kind == 2 ? B2L_FLIP_QUEUE : B2L_FLIP_NEWEST); lines = taken_lines = 0; n = 1;
		assert(fb.fFlip.on && fb.fFlip.queue == (kind == 2));
		uint32_t shown = 1;
		for (unsigned i = 0; i < 20000; i++) {
			slow = rand() % 40 == 0 ? rand() % 9000 : 60;
			const uint64_t before = now_us;
			present(++n, 1700);
			if (i >= 4) assert(now_us - before == 1700);
			for (unsigned gap = rand() % 5 == 0 ? rand() % 90000 : rand() % 18000, t = 0; t < gap; t += 100) {
				go(now_us + 100);
				assert(picture[on_panel()] >= shown); shown = picture[on_panel()];
				if (t > (kind == 2 ? 5 : 2) * 16667) assert(shown == n && pump_at == 0);
			}
		}
		assert(fb.fFlip.on && fb.fFlip.unseen > 100 && fb.fFlip.shows == 20000 && lines == 4 && taken_lines == 4 && !gave_up);
		assert(kind == 2 ? fb.fFlip.queued > 1000 : fb.fFlip.queued == 0 && pumps == 0);
	}
	slow = 60;

	/* at the panel's own pace none is lost and none queues */
	start(4, B2L_FLIP_QUEUE); go(next_us + 100); run(600, 16667, on_time);
	assert(fb.fFlip.unseen == 0 && seen.repeats == 0 && seen.skips == 0 && fb.fFlip.queued == 0);

	/* one picture in ten a refresh late, the next one on time: with the newest alone, as many jerks twice; with the
	 * queue the first one is felt and no other */
	start(3, B2L_FLIP_NEWEST); go(next_us + 100); run(600, 16667, one_in_ten);
	assert(seen.repeats >= 55 && seen.skips >= 55);
	start(4, B2L_FLIP_QUEUE); go(next_us + 100); pumps = 0; run(600, 16667, one_in_ten);
	assert(seen.repeats <= 1 && seen.skips == 0 && fb.fFlip.unseen == 0);
	assert(pumps < 600 * 6);                /* the looks: a few a picture */

	/* iOS a little faster than the panel (60.00 against 59.90), 60 s, each picture up to 3 ms early or late: the
	 * newest alone repeats and skips in bursts whenever the two cross; the queue only drops the six there are too many */
	start(3, B2L_FLIP_NEWEST); go(next_us + 100); run(3600, 16639, wobble);
	const unsigned bursts = seen.repeats + seen.skips;
	start(4, B2L_FLIP_QUEUE); go(next_us + 100); run(3600, 16639, wobble);
	assert(bursts > 12 && seen.skips >= 5 && seen.skips <= 8 && seen.repeats <= 1 && seen.worst == 2);

	/* Round 172, True Tone and Night Shift fading while something moves: at nearly every refresh the controller is also asked for
	 * other colours, just after it took a picture, just before, with one waiting or none. Not a picture more is lost or late, and
	 * nobody takes the controller for dead (build 160 did after eight pictures, a tenth of a second) */
	for (unsigned kind = 0; kind < 4; kind++) {
		start(4, B2L_FLIP_QUEUE); go(next_us + 100); n = 1;
		uint32_t shown = 0; unsigned skips = 0, again = 0;
		const b2l_pace_panel said = fb.fSeen;
		for (unsigned i = 0; i < 3000; i++) {
			const uint64_t refresh = next_us - 16667;
			const unsigned at = kind == 0 ? 200 : kind == 1 ? 6000 : kind == 2 ? 15000 : 100 + rand() % 16000;
			const unsigned picture_at = 3000 + rand() % 9000;
			for (unsigned step = 0; step < 2; step++) {
				if ((step == 0) == (at < picture_at)) {
					go(refresh + at > now_us ? refresh + at : now_us); fb.ringBeside();
				} else {
					go(refresh + picture_at > now_us ? refresh + picture_at : now_us);
					unsigned b; fb.ringTarget(&b); assert(on_panel() != b && fb.fFlip.on);
					picture[b] = ++n; fb.ringShow(b);
				}
			}
			go(refresh + 16667 + 50);
			const uint32_t now = picture[on_panel()];
			if (i > 8) { assert(now >= shown); skips += now > shown + 1; again += now == shown; }
			shown = now;
		}
		assert(!gave_up && fb.fFlip.on && skips == 0 && again == 0 && fb.fFlip.unseen == 0);
		assert(fb.fSeen.again - said.again <= 2 && fb.fSeen.fresh - said.fresh >= 2990);
		go(now_us + 34000);
	}

	/* the CPU and the wake's black go to the boot loader's buffer, before what queues, and the panel shows it */
	do { present(++n, 1700); go(now_us + 34000); } while (on_panel() == 0);         /* nothing waits, another buffer shows */
	present(++n, 100); present(++n, 100); present(++n, 100); assert(fb.fFlip.next >= 0);
	fb.pointAtPanel(); go(now_us + 34000); assert(reads == base(0) && pump_at == 0);
	const uint64_t shows = fb.fFlip.shows;
	fb.pointAtPanel(); assert(fb.fFlip.shows == shows);     /* it is there already */

	/* frames held while the panel sleeps: a request waits as long as that takes and is not a fault; the newest picture
	 * is the one that comes up, and nobody keeps looking */
	assert(fb.holdFrames(true)); fb.fPanelAsleep = true;
	for (unsigned i = 0; i < 40; i++) { present(++n, 1700); go(now_us + 60000); assert(reads == base(0) && pump_at == 0 && fb.fFlip.next < 0); }
	fb.fPanelAsleep = false; assert(fb.holdFrames(false));
	go(now_us + 17000); assert(picture[on_panel()] == n && fb.fFlip.on && !gave_up);
	for (unsigned i = 0; i < 40; i++) { present(++n, 1700); go(now_us + 17000); assert(picture[on_panel()] == n); }

	/* Round 151: a picture is sent some six times and then no more; the next one is there at the refresh after it, as fast as
	 * with the frames running, and so is what the CPU draws and what follows the panel's commands */
	const uint32_t &sent = decon[B2L_DECON_FRAMES / 4], &trigger = decon[B2L_DECON_TRIG_CONTROL / 4];
	for (unsigned i = 0; i < 400; i++) {
		present(++n, 1700);
		const uint32_t at = sent; const uint64_t asked = now_us;
		go(now_us + 16667);
		assert(picture[on_panel()] == n && sent == at + 1);
		const unsigned wait = 20000 + rand() % 500 * 1000;
		go(asked + wait);
		assert(wait < 120000 || (fb.fStill && sent - at >= 5 && sent - at <= 7 && still_at == 0 && (trigger & B2L_DECON_TRIG_MASK)));
		assert(trigger == (0x1001 | (fb.fStill ? B2L_DECON_TRIG_MASK : 0)));
		if (i % 7 == 3) {                       /* the CPU's way: the boot loader's buffer, there already or not */
			fb.pointAtPanel(); picture[0] = ++n;
			const uint32_t from = sent;
			go(now_us + 34000); assert(reads == base(0) && sent - from >= 2 && sent - from <= 3 && !fb.fStill);
			go(now_us + 120000); assert(fb.fStill);
			fb.pointAtPanel(); assert(!fb.fStill && !(trigger & B2L_DECON_TRIG_MASK));
		} else if (i % 7 == 5) {                /* the brightness: held, sent, let go, and still again afterwards */
			assert(fb.holdFrames(true) && (trigger & B2L_DECON_TRIG_MASK));
			go(now_us + 250000); assert(trigger & B2L_DECON_TRIG_MASK);
			assert(fb.holdFrames(false) && !(trigger & B2L_DECON_TRIG_MASK));
			go(now_us + 250000); assert(fb.fStill && picture[on_panel()] == n);
		}
	}
	printf("  still %u times, %u ms in all\n", fb.fStillTimes, (unsigned)(fb.fStillTicks / 1000000));
	assert(fb.fStillTimes > 250 && fb.fStillTicks > 30000000000ull);
	/* the controller takes nothing for a fifth of a second: the frames go on until it did */
	present(++n, 1700); dead = true; go(now_us + 200000); assert(!fb.fStill && !(trigger & B2L_DECON_TRIG_MASK));
	dead = false; go(now_us + 17000); assert(picture[on_panel()] == n); go(now_us + 250000); assert(fb.fStill && fb.fFlip.on && !gave_up);
	fb.fStillWanted = false; present(++n, 1700); go(now_us + 1000000); assert(!fb.fStill && !(trigger & B2L_DECON_TRIG_MASK));
	fb.fStillWanted = true;

	/* the console's `flip` at any moment: every picture whole, in order, and each way in force within a few pictures */
	changes = 0;
	for (unsigned i = 0; i < 300; i++) {
		gB2LFlipWanted = i % 3 == 0 ? B2L_FLIP_ONE : i % 3 == 1 ? B2L_FLIP_QUEUE : B2L_FLIP_NEWEST;
		uint32_t shown = 0;
		for (unsigned k = 0; k < 12; k++) {
			present(++n, 1700);
			for (unsigned t = 0, gap = 9000 + rand() % 9000; t < gap; t += 100) {
				go(now_us + 100);
				if (fb.fFlip.on) { assert(picture[on_panel()] >= shown); shown = picture[on_panel()]; }
			}
		}
		assert(gB2LFlipWanted == B2L_FLIP_ONE ? !fb.fFlip.on && reads == base(0) : fb.fFlip.on && fb.fFlip.queue == (gB2LFlipWanted == B2L_FLIP_QUEUE));
	}
	assert(changes == 300 && !gave_up);

	/* a controller that takes nothing: given up on within a second, back to one buffer, and drawing goes on there */
	start(4, B2L_FLIP_QUEUE); dead = true;
	const uint64_t from = now_us;
	unsigned tries = 0;
	while (fb.fFlip.on) { present(++n, 1700); go(now_us + 15000); assert(++tries < 60); }
	assert(gave_up == 1 && now_us - from < 1100000 && dma_regs[B2L_DMA0_BASE / 4] == base(0) && gB2LFlipWanted == B2L_FLIP_ONE);
	present(++n, 1700); assert(picture[0] == n && gave_up == 1);
	gB2LFlipWanted = B2L_FLIP_QUEUE; present(++n, 1700); assert(!fb.fFlip.on);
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
print('PASS: the buffers of the panel: none is drawn into while it is read, and an early picture queues')
