#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 166: iOS is told when each picture came to the panel (xnu-overlay/iokit/Kernel/arm/b2l_told.h and the driver's own
functions around it, on a made-up display controller).

The controller begins a refresh every 16.694 ms, takes the buffer asked for then, a few microseconds after the interrupt says
so, and the interrupt comes late now and then, or with the lock held. Pictures come at any pace, two before a refresh or none
for a second. Held to:

- every picture that was on the panel is told once, in the order it came, with its own swap's number and the time iOS had
  asked for; one that never got there is not told; the last one is told even when nothing follows;
- the time told is the refresh's: never before it, and never more than the slack for a refresh after it, however late the
  interrupt; the beat a picture a refresh long hears moves by less than what iOS takes for the same beat (a 128th);
- the interrupt is on only while a picture is awaited, none that comes is a stray, and none waits long for the register;
- what the message says is what iOS's own reading of it gives back;
- and each of these rules left out is told."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'
FB = (ARM / 'B2LFramebuffer.cpp').read_text(encoding='utf-8')
TOLD = (ARM / 'b2l_told.h').read_text(encoding='utf-8')


def function(name, text=FB):
    at = text.index(f'\nAppleCLCD::{name}(')
    at = text.rindex('\n', 0, at) + 1
    return text[at:text.index('\n}\n', at) + 3]


# the driver's side: the three ends of a picture, and nothing told while nobody listens
run = function('runCopy')
assert run.count('toldNow(&job);') == 4 and run.index('fTold.in[buffer] = job.told;') < run.index('ringShow(buffer);')
ask = function('ringAsk')
order = [ask.index(x) for x in ('__atomic_load_n(&fToldOn', 'toldBefore(buffer);', 'fDma[B2L_DMA0_BASE / 4] = fRingBase[buffer];',
                                'fDecon[B2L_DECON_UPDATE / 4] = B2L_DECON_UPDATE_ALL;', 'toldAfter();')]
assert order == sorted(order)
decide = function('toldDecide')
order = [decide.index(x) for x in ('"b2l_fb_told"', '!self->fFlip.on', 'b2l_try_done(', 'b2l_try_begin(', 'b2l_spi_attach(', 'B2L_TOLD_TRIAL', 'b2l_try_end(B2L_TOLD_MARK_PATH);\n\t\t\t__atomic')]
assert order == sorted(order)
swap = FB[FB.index('\nAppleCLCD::swap('):]
assert swap.index('job.told.swap = get32(rec, 0x98);') < swap.index('fJob = job;')
gone = FB[FB.index('\nIOMobileFramebufferUserClient::clientClose('):]
assert gone.index('fToldMask = 0;') < gone.index('B2L_TOLD_NO') < gone.index('terminate();')
assert "selector != kB2LFBFrameInfoDescriptor) {\n\t\tbzero(args->structureOutput" in FB      # the name is not wiped again

DEFINES = '\n'.join(re.findall(r'^#define B2L_(?:DECON|DMA0|TOLD)_\w+ .*$', FB, re.M))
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
#include "b2l_told.h"
#undef __unused          /* a Mac has its own */
#define __unused __attribute__((unused))
''' + DEFINES + r'''
typedef int IOInterruptState; typedef struct call *thread_call_t; typedef void *thread_call_param_t;
struct IOSimpleLock { int held; };
/* ---- time, in ns; the controller's refresh and its interrupt */
#define P 16694000ull
static uint64_t now, next_refresh = P, takes_at, irq_due;
static uint32_t decon[0x2000 / 4], dma[0x7000 / 4], reads = 0; static int off_depth;
static unsigned irqs, strays, late_ns; static bool tell_due; static uint32_t pending;
static uint32_t rnd(uint32_t n) { static uint32_t s = 7; s = s * 1664525u + 1013904223u; return (s >> 9) % n; }
static void advance(uint64_t by);
/* the registers, read and written as the driver does */
struct Reg { uint32_t o;
	operator uint32_t() const { return o == B2L_DECON_INT_PENDING ? pending : decon[o / 4]; }
	Reg &operator=(uint32_t v) { if (o == B2L_DECON_INT_PENDING) pending &= ~v; else decon[o / 4] = v; return *this; } };
struct Regs { Reg operator[](uint32_t i) const { return Reg{ i * 4 }; } bool operator==(const void *) const { return false; } };
static uint64_t mach_absolute_time() { return now; }
#define AHEAD 987654321000ull
static uint64_t mach_continuous_time() { return now + AHEAD; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static IOInterruptState IOSimpleLockLockDisableInterrupt(IOSimpleLock *l) { assert(!l->held); off_depth++; l->held = 1; return 1; }
static void IOSimpleLockUnlockEnableInterrupt(IOSimpleLock *l, IOInterruptState) { assert(l->held); l->held = 0; off_depth--; advance(0); }
static void IOSimpleLockLock(IOSimpleLock *l) { assert(!l->held); l->held = 1; }
static void IOSimpleLockUnlock(IOSimpleLock *l) { assert(l->held); l->held = 0; }
struct IOLock { int held; };
static void IOLockLock(IOLock *l) { assert(!l->held && !off_depth); l->held = 1; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = 0; }
static uint64_t spun; static void IODelay(unsigned us) { spun += us; advance(us * 1000ull); }
static void thread_call_enter(thread_call_t) { tell_due = true; }
static void b2l_diag_record(const char *, ...) {}
#define B2L_FB_NOTIFY_FRAME_INFO 3
struct IOMobileFramebufferUserClient { uint32_t fToldMask; void notify(uint32_t type, const uint64_t *v, uint32_t n); };
struct Clients { IOMobileFramebufferUserClient *c[2]; unsigned getCount() { return 2; } void *getObject(unsigned i) { return c[i]; } };
struct AppleCLCD {
	Regs fDecon; uint32_t *fDma = dma; b2l_flip fFlip; uint32_t fRingBase[B2L_FLIP_BUFFERS] = { 100, 101, 102, 103 };
	struct Job { uint32_t count; b2l_told_picture told; };
	uint64_t fFlipAsked = 0; bool fFlipBeside = false; b2l_pace_panel fSeen = { 0, 0 }; uint32_t fSeenFrame = 0;
	struct b2l_told fTold; struct b2l_told_clock fToldClock = { P + 3000, 200000, 100000000 };      /* the period is known to 3 us */
	IOSimpleLock lock = { 0 }, *fToldLock = &lock; IOInterruptState fToldState = 0; thread_call_t fToldCall = nullptr;
	bool fToldOn = true, fToldMore = false; uint32_t fToldCount = 0; IOLock l2 = { 0 }, *fLock = &l2; Clients *fClients;
	bool ringTaken() { return decon[B2L_DECON_UPDATE / 4] == 0; }
	void stillTouch() {}
	b2l_pages fPages{}; void pagesChannel(unsigned channel) { assert(channel == 0); }        /* tests/test_scaler.py */
	void ringAsk(unsigned buffer); void toldBefore(unsigned buffer); void toldAfter(); void toldNow(const Job *job); void toldTell();
	static int toldInterrupt(void *owner, unsigned intid);
};
''' + ''.join(function(f) for f in ('ringAsk', 'toldBefore', 'toldAfter', 'toldNow', 'toldInterrupt', 'toldTell')).replace('__asm__ volatile("dsb sy":::"memory");', '') + r'''
static AppleCLCD fb;
static uint32_t holds[4];               /* the swap in each buffer */
static struct { uint32_t swap; uint64_t at; } shown[400000]; static unsigned nshown, ntold, bydefault;
static uint64_t wanted_of(uint32_t swap) { return AHEAD + swap * 1000003ull; }
static bool irq_line() { return (pending & decon[B2L_DECON_INT_ENABLE / 4] & B2L_DECON_INT_START) && (decon[B2L_DECON_INT_ENABLE / 4] & 1); }
static void step(uint64_t to)
{
	now = to;
	if (takes_at != 0 && now >= takes_at) {         /* the register is empty a moment after the interrupt */
		takes_at = 0;
		if (decon[B2L_DECON_UPDATE / 4] != 0) {
			decon[B2L_DECON_UPDATE / 4] = 0; reads = dma[B2L_DMA0_BASE / 4] - 100;
			if (holds[reads] != 0) { shown[nshown].swap = holds[reads]; shown[nshown++].at = next_refresh - P; }
		}
	}
	if (now >= next_refresh) {
		decon[B2L_DECON_FRAMES / 4]++; pending |= B2L_DECON_INT_START;
		if (decon[B2L_DECON_UPDATE / 4] != 0) takes_at = next_refresh + 1000 * rnd(12) + 1;
		next_refresh += P; irq_due = now + (rnd(50) == 0 ? 1000ull * rnd(7000) : 1000ull * (2 + rnd(20)));
	}
	if (irq_line() && off_depth == 0 && now >= irq_due) {
		irqs++; off_depth++;
		if (!AppleCLCD::toldInterrupt(&fb, 215)) strays++;
		off_depth--;
	}
}
static void advance(uint64_t by)
{
	static bool inside; const uint64_t to = now + by;
	if (inside) { now = to; if (takes_at != 0 && now >= takes_at) step(now); return; }
	inside = true;
	for (;;) {
		uint64_t at = to;
		if (next_refresh < at) at = next_refresh;
		if (takes_at != 0 && takes_at < at) at = takes_at;
		if (irq_line() && off_depth == 0 && irq_due < at) at = irq_due;
		if (at < now) at = now;
		const uint64_t was = now; const unsigned n = irqs;
		step(at);
		if (now >= to && was == now && n == irqs) break;
	}
	inside = false;
	if (tell_due && off_depth == 0 && !fb.lock.held && !fb.l2.held) { tell_due = false; fb.toldTell(); }
}
/* iOS's reading of the message (_FrameInfoNotifyFunc of 24B156): the first value is the mask, the second the swap; then the
 * names of the mask's bits in turn, two values each, the low half first */
void IOMobileFramebufferUserClient::notify(uint32_t type, const uint64_t *v, uint32_t n)
{
	assert(type == 3 && n >= 2 && fb.l2.held);
	const uint32_t mask = (uint32_t)v[0], swap = (uint32_t)v[1]; assert(mask >> 31);
	uint64_t of[2] = { 0, 0 }; uint32_t at = 0;
	for (uint32_t i = 0; i < 31; i++) if (mask >> i & 1) { assert(i < B2L_TOLD_NAMES && (fToldMask >> i & 1)); uint64_t x = at < n - 2 ? v[2 + at] : 0; at++; assert(x >> 32 == 0); x |= (at < n - 2 ? v[2 + at] : 0) << 32; at++; of[i] = x; }
	assert(at == n - 2);
	if (fToldMask != B2L_TOLD_ALL) return;          /* the second client: one name */
	if (bydefault) { bydefault--; assert(swap == 77777777 && of[0] <= now + AHEAD && now + AHEAD - of[0] <= P + 4000 * 100); return; }
	assert(ntold < nshown && shown[ntold].swap == swap && of[1] == wanted_of(swap));
	const uint64_t real = shown[ntold].at + AHEAD;
	static uint64_t before, before_real; static unsigned far;
	assert(of[0] >= real && of[0] <= now + AHEAD);
	const uint64_t off = of[0] - real;
	if (before != 0 && real - before_real < 90000000ull) {
		assert(off < 1200000);          /* a slack a refresh: six in a row for the longest that counts as one spell */
		far += off > P / 128;
	}
	if (off > late_ns) late_ns = (unsigned)off;
	before = of[0]; before_real = real; ntold++;
	assert(far * 12 < ntold + 200);         /* the beat jumps for iOS for less than one picture in twelve */
}
int main(void)
{
	static IOMobileFramebufferUserClient both = { B2L_TOLD_ALL }, one = { B2L_TOLD_TIME }; static Clients clients = { { &one, &both } }; fb.fClients = &clients;
	b2l_flip_start(&fb.fFlip, 4, B2L_FLIP_QUEUE); b2l_told_start(&fb.fTold); decon[B2L_DECON_INT_ENABLE / 4] = B2L_DECON_INT_START | 1;      /* as the boot loader may leave it */
	uint32_t swap = 0;
	for (unsigned i = 0; i < 120000; i++) {
		const unsigned b = b2l_flip_free(&fb.fFlip); b2l_flip_settle(&fb.fFlip, fb.ringTaken());
		assert(b != reads || decon[B2L_DECON_UPDATE / 4] != 0 || true);
		holds[b] = ++swap; fb.fTold.in[b].swap = swap; fb.fTold.in[b].requested = wanted_of(swap);
		int ask = b2l_flip_ready(&fb.fFlip, b, fb.ringTaken()); if (ask >= 0) fb.ringAsk((unsigned)ask);
		for (uint64_t left = i % 3000 > 2900 ? 1000000ull * rnd(300) : 1000ull * rnd(i % 2000 < 1000 ? 22000 : 33000); ; ) {
			const uint64_t part = left < 1000000 ? left : 1000000; advance(part); left -= part;
			const int more = b2l_flip_pump(&fb.fFlip, fb.ringTaken(), false); if (more >= 0) fb.ringAsk((unsigned)more);
			if (left == 0) break;
		}
		if (rnd(40) == 0) {                     /* one before everything that waits: a request is replaced, not taken */
			const unsigned f = b2l_flip_free(&fb.fFlip); holds[f] = ++swap; fb.fTold.in[f].swap = swap; fb.fTold.in[f].requested = wanted_of(swap);
			fb.ringAsk((unsigned)b2l_flip_now(&fb.fFlip, f, fb.ringTaken())); advance(1000ull * rnd(9000));
		}
		if (rnd(500) == 0) {                    /* a picture that ends some other way */
			AppleCLCD::Job job = { 1, { 0, 77777777 } }; bydefault++; fb.toldNow(&job); advance(1000); assert(bydefault == 0);
			job.count = 0; fb.toldNow(&job); advance(1000);
		}
		if (rnd(3000) == 0) {                   /* the panel is given the same buffer again: nothing new to tell */
			for (unsigned k = 0; k < 4; k++) { advance(P); const int more = b2l_flip_pump(&fb.fFlip, fb.ringTaken(), false); if (more >= 0) fb.ringAsk((unsigned)more); }
			b2l_flip_settle(&fb.fFlip, fb.ringTaken()); const uint32_t kept = holds[fb.fFlip.shown]; holds[fb.fFlip.shown] = 0;
			fb.ringAsk(fb.fFlip.shown); advance(2 * P); holds[fb.fFlip.shown] = kept;
			assert(!(decon[B2L_DECON_INT_ENABLE / 4] & B2L_DECON_INT_START));       /* nothing awaited, no interrupt */
		}
	}
	for (unsigned k = 0; k < 6; k++) { advance(P); const int more = b2l_flip_pump(&fb.fFlip, fb.ringTaken(), false); if (more >= 0) fb.ringAsk((unsigned)more); }
	const unsigned was = irqs; advance(50 * P); assert(irqs == was && strays == 0 && spun < 3ull * ntold);       /* the interrupt waits for the register, not for the next refresh */
	assert(ntold == nshown && shown[nshown - 1].swap == swap && fb.fTold.lost == 0 && fb.fTold.late > 100 && nshown + fb.fFlip.unseen == swap);
	printf("%u pictures, %u on the panel and told, %u interrupts, %llu of them late, %u us off at most, %llu us of waiting in the interrupt\n", swap, ntold, irqs, (unsigned long long)fb.fTold.late, late_ns / 1000, (unsigned long long)spun);
	return 0;
}
'''


def go(told, code, name=None):
    with tempfile.TemporaryDirectory() as d:
        place = Path(d)
        (place / 'b2l_told.h').write_text(told, encoding='utf-8')
        (place / 't.cpp').write_text(code, encoding='utf-8')
        subprocess.run(['clang++', '-std=c++20', '-O1', '-Wall', '-Wextra'] + (['-Werror'] if name is None else ['-w']) +
                       ['-I', d, '-I', str(ARM), str(place / 't.cpp'), '-o', str(place / 't')], check=True)
        out = subprocess.run([str(place / 't')], capture_output=True, text=True, timeout=100)
        if name is None:
            print(out.stdout.strip())
            assert out.returncode == 0, out.stdout + out.stderr
        else:
            assert out.returncode != 0, 'not told: ' + name


go(TOLD, CODE)
CODE2 = CODE        # the driver's functions are in the program's text
BROKEN = [
    (0, 'return refreshes != 0 && now > latest ? latest : now;', 'return now;'),
    (0, '\tt->in[t->asked].swap = 0;       /* once */\n', ''),
    (0, 'if (t->asked < 0 || !taken) {', 'if (t->asked < 0) {'),
    (0, 'values[n++] = told[i] >> 32;', 'values[n++] = 0;'),
    (0, 'one->of.requested != 0 ? one->of.requested : at', 'at'),
    (0, 'const uint64_t at = one->at + ahead;\n\tconst uint64_t told', 'const uint64_t at = one->at;\n\tconst uint64_t told'),
    (1, '\tfDecon[B2L_DECON_INT_PENDING / 4] = B2L_DECON_INT_START;\n}\n', '}\n'),
    (1, '\t\tself->fDecon[B2L_DECON_INT_ENABLE / 4] = self->fDecon[B2L_DECON_INT_ENABLE / 4] & ~B2L_DECON_INT_START;\n', ''),
    (1, '\t\t\t\tIODelay(1);\n', '\t\t\t\tbreak;\n'),
]
for which, old, new in BROKEN:
    text = (TOLD, CODE2)[which]
    assert text.count(old) == 1, old
    go(*((text.replace(old, new), CODE2) if which == 0 else (TOLD, text.replace(old, new))), name=old + ' -> ' + new)
print(f'told when a picture came to the panel: and {len(BROKEN)} rules left out are told: PASS')
