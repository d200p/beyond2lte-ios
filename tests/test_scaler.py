#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: iOS's own pictures on the panel, enlarged by the display controller (b2l_scaler.h, b2l_pages.h, B2LPages.h and the driver's
ring functions, as they are) against a model of the controller with its two channels and a window server with three pages: what is on the
panel is never drawn into, pictures come in their order, a page is read with everything set as it should be, what goes wrong ends it, and
with every load about as many pictures are seen as with the copies, with a busy GPU more. The weights against their formula. Round 177: the
memory put by for the three pages. Then the code broken in each way that matters."""
from pathlib import Path
import math, re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'
FB = (ARM / 'B2LFramebuffer.cpp').read_text(encoding='utf-8')

def sinc(x):
    return 1.0 if x == 0 else math.sin(math.pi * x) / (math.pi * x)

def weights(p, first, n, a):
    w = [sinc(k + first - p / 16) * sinc((k + first - p / 16) / a) if abs(k + first - p / 16) < a else 0.0 for k in range(n)]
    q = [round(512 * v / sum(w)) for v in w]
    if p == 8:
        q[-first], q[1 - first] = q[-first] + (512 - sum(q)) // 2, q[1 - first] + (512 - sum(q)) - (512 - sum(q)) // 2
    else:
        q[max(range(n), key=lambda i: q[i])] += 512 - sum(q)
    return q

header = (ARM / 'b2l_scaler.h').read_text(encoding='utf-8')
for name, first, n, a in (('across', -3, 8, 3), ('down', -1, 4, 2)):
    table = header[header.index(f'b2l_scaler_{name}[9]'):]
    rows = [[int(v) for v in r.split(',')] for r in re.findall(r'\{ (-?\d[^{}]*) \}', table[:table.index('};')])]
    assert rows == [weights(p, first, n, a) for p in range(9)] and all(sum(r) == 512 for r in rows), name

def function(name):
    at = FB.index(f'\nAppleCLCD::{name}(')
    at = FB.rindex('\n', 0, at) + 1
    return FB[at:FB.index('\n}\n', at) + 3]

DEFINES = '\n'.join(re.findall(r'^#define B2L_(?:DECON|DMA0|STILL)_\w+ .*$', FB, re.M))
MEMBERS = FB[FB.index('	enum { B2L_PAGES_UNTRIED'):FB.index('	void ringPump(void);', FB.index('	enum { B2L_PAGES_UNTRIED'))]
SRC = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_flip.h"
#include "b2l_pace.h"
#include "b2l_colours.h"
#include "b2l_pages.h"
#include "b2l_scaler.h"
#define NSEC_PER_MSEC 1000000ull
#define NSEC_PER_USEC 1000ull
#undef __unused          /* a Mac has its own */
#define __unused __attribute__((unused))
#define OSSafeReleaseNULL(p) do { if (p) (p)->release(); (p) = NULL; } while (0)
#define bzero(p, n) memset(p, 0, n)
#define IODelay(us) run_to(now_us + (us))
#define IOSleep(ms) go(now_us + 1000 * (ms))
#undef assert
#define assert(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
''' + DEFINES + r'''
typedef int IOReturn; typedef uint64_t IOByteCount;
enum { kIOMemoryKernelUserShared = 0x10000, kIOMemoryPhysicallyContiguous = 0x10 };
enum { kIOReturnSuccess = 0, kIOReturnBusy = (int)0xe00002d5, kIODirectionInOut = 3, kIOMapInhibitCache = 1, kIOMemoryMapperNone = 1 };
enum { W = 1179, H = 2556, ROW = 1216, OW = 1440, OH = 3040 };
static uint64_t now_us, next_us = 16694;
static uint32_t decon[0x2000 / 4], dma_regs[0x7000 / 4], dpp[0x1000 / 4], cm0[0x1000 / 4], cm1[0x1000 / 4], dpp0;
static struct { unsigned channel; uint32_t base; } panel;      /* what the controller reads */
static bool held_reset, no_settings, wrong_soon; static unsigned refreshes, channel1;
static void at_refresh();
static void settings() {        /* channel 1 as the hardware finds it */
	const uint32_t *d = dma_regs + 0x6000 / 4;
	assert((decon[0x218 / 4] >> 20 & 7) == 1);
	for (unsigned a = 0; a < 6; a++) for (unsigned b = 0; b < a; b++) assert((decon[0x218 / 4] >> 4 * a & 7) != (decon[0x218 / 4] >> 4 * b & 7));
	assert(d[0x18 / 4] == (H << 16 | W) && d[0x10 / 4] == (H << 16 | ROW) && d[0x14 / 4] == 0 && (d[8 / 4] >> 11 & 63) == 7 && !(d[8 / 4] & 0x80000788));
	assert(d[0xc / 4] >> 24 == 0xff && !(d[0] & 1u << 9) && !(d[0x58 / 4] & 0x7ffffff) && (d[8 / 4] & 0xffu << 19) == 0x40u << 19);
	assert(dpp[0x18 / 4] == (H << 16 | W) && dpp[0x2c / 4] == (OH << 16 | OW) && dpp[0x44 / 4] == 858521 && dpp[0x48 / 4] == 881631);
	assert(!(dpp[0] & 0x700) && (dpp[0] & 0x800) && !(dpp[8 / 4] & 0xf) && !(dpp[0xa54 / 4] & 0x7f) && (dpp[0xd00 / 4] & 1));
	for (unsigned c = 0; c < 2; c++) for (unsigned s = 0; s < 9; s++) {
		int across = 0, down = 0;
		for (unsigned t = 0; t < 8; t++) across += (int)(dpp[(0x290 + 4 * s + 0x24 * t + 0x200 * c) / 4] << 21) >> 21;
		for (unsigned t = 0; t < 4; t++) down += (int)(dpp[(0x200 + 4 * s + 0x24 * t + 0x200 * c) / 4] << 21) >> 21;
		assert(across == 512 && down == 512);
	}
	assert((cm1[0] == 0 && cm1[0x210 / 4] == 0x100) || (cm1[0] == 0xe1 && !memcmp(cm1 + 1, cm0 + 1, 0x210)));
}
static void run_to(uint64_t us) {
	while (next_us <= us) {
		if (!(decon[B2L_DECON_TRIG_CONTROL / 4] & B2L_DECON_TRIG_MASK)) {
			decon[B2L_DECON_FRAMES / 4]++; refreshes++;
			if (decon[B2L_DECON_UPDATE / 4] == B2L_DECON_UPDATE_ALL) {
				panel.channel = decon[0x218 / 4] >> 20 & 7;
				panel.base = dma_regs[(panel.channel == 1 ? 0x6040 : 0x1040) / 4];
				decon[B2L_DECON_UPDATE / 4] = 0;
			}
			if (panel.channel == 1) { channel1++; settings(); dma_regs[0x6004 / 4] |= 1u << 16; if (wrong_soon) { dma_regs[0x6004 / 4] |= 1u << 19; } }
			at_refresh();
		}
		next_us += 16694;
	}
	now_us = us;
	if (dma_regs[0x6000 / 4] & 1u << 24 && !held_reset) { memset(dma_regs + 0x6000 / 4, 0, 0x1000); dma_regs[0x6008 / 4] = 0x40u << 19; dma_regs[0x6058 / 4] = 0x7ffffff; dma_regs[0x6000 / 4] = 1u << 9; }
	if (dpp[0] & 1u << 24 && !held_reset) { memset(dpp, 0, sizeof(dpp)); dpp[0xa54 / 4] = 0x7f; dpp[0] = 0x700; }
}
typedef struct pump *thread_call_t; typedef void *thread_call_param_t;
#define THREAD_CALL_DELAY_SYS_CRITICAL 1
#define THREAD_CALL_DELAY_LEEWAY 2
static uint64_t pump_at;
static bool thread_call_enter_delayed_with_leeway(thread_call_t, thread_call_param_t, uint64_t deadline, uint64_t, unsigned) {
	pump_at = deadline / 1000; if (pump_at <= now_us) pump_at = now_us + 1; return false;
}
static void go(uint64_t us);
struct IOLock { bool held; };
static void IOLockLock(IOLock *l) { assert(!l->held); l->held = true; }
static void IOLockUnlock(IOLock *l) { assert(l->held); l->held = false; }
static uint64_t mach_absolute_time() { return now_us * 1000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static void clock_interval_to_absolutetime_interval(uint32_t n, uint64_t scale, uint64_t *out) { *out = n * scale; }
static unsigned off_lines, page_lines;
static void b2l_diag_record(const char *f, ...) { off_lines += strstr(f, "PAGES: off") != 0; page_lines += strstr(f, "PAGES: picture") != 0; }
static int arg = -1;
static void PE_parse_boot_argn(const char *n, void *v, unsigned) { assert(!strcmp(n, "b2l_pages")); if (arg >= 0) *(int *)v = arg; }
/* the kernel's memory, as far as the pieces put by go: how many are left, how many live, and that one is flushed after it is zeroed */
#ifndef FALSE
#define FALSE 0
#endif
typedef uint64_t addr64_t; static void *kernel_task; static int pieces_left, pieces_live; static const void *flushed;
static uint64_t round_page(uint64_t n) { return (n + 4095) & ~4095ull; }
static IOLock *IOLockAlloc() { static IOLock one; one.held = false; return &one; }
struct IOBufferMemoryDescriptor {
	int refs; uint64_t length; uint8_t *at;
	static IOBufferMemoryDescriptor *inTaskWithPhysicalMask(void *, int options, uint64_t bytes, uint64_t mask) {
		assert(options == (kIODirectionInOut | kIOMemoryKernelUserShared | kIOMemoryPhysicallyContiguous) && mask == 0xfffff000ull && bytes % 4096 == 0);
		if (pieces_left == 0) return nullptr;
		IOBufferMemoryDescriptor *m = (IOBufferMemoryDescriptor *)calloc(1, sizeof(*m)); m->refs = 1; pieces_left--; pieces_live++;
		m->length = bytes; m->at = (uint8_t *)malloc(bytes); memset(m->at, 0xa5, bytes); return m;
	}
	void retain() { refs++; } int getRetainCount() { return refs; } uint64_t getLength() { return length; } void *getBytesNoCopy() { return at; }
	void release() { assert(refs > 0); if (--refs == 0) { free(at); pieces_live--; free(this); } }
};
static void flush_dcache64(addr64_t at, unsigned n, int) { assert(((uint8_t *)at)[0] == 0 && ((uint8_t *)at)[n - 1] == 0); flushed = (const void *)at; }
struct IOMemoryMap { uint32_t *at; uint64_t getVirtualAddress() { return (uint64_t)at; } };
struct IOMemoryDescriptor {
	uint32_t *regs; IOMemoryMap m; uint64_t pa, piece;
	static IOMemoryDescriptor *withPhysicalAddress(uint64_t at, unsigned n, int) {
		static IOMemoryDescriptor d[2]; const bool second = at == 0x191C6000ull; assert((second || at == 0x19026000ull) && n == 0x1000);
		d[second].regs = second ? cm1 : dpp; return &d[second];
	}
	IOMemoryMap *map(int) { m.at = regs; return &m; }
	void release() {}
	uint64_t getPhysicalSegment(uint64_t at, IOByteCount *n, int) { *n = piece; return pa + at; }
};
struct B2LSurface {
	uint32_t id, width, height, bytesPerRow; uint64_t offset; IOMemoryDescriptor *memory; int refs;
	void retain() { refs++; } void release() { assert(refs > 1); refs--; }
};
/* Registers whose word of what happened (above bit 16) is forgotten where a one is written, as the hardware does it. */
struct Reg {
	volatile uint32_t *at; bool events;
	operator uint32_t() const { return *at; }
	void operator=(uint32_t v) const { if (no_settings && at == dpp + 0x2c / 4) return; *at = events ? (v & 0xffff) | (*at & ~v & 0xffff0000u) : v; }
};
struct Regs {
	volatile uint32_t *p; unsigned events;
	Reg operator[](size_t n) const { return { p + n, n == events }; }
	operator volatile uint32_t *() const { return p; }
	void operator=(volatile uint32_t *at) { p = at; events = 1; }
};
struct AppleCLCD {
	volatile uint32_t *fDecon = decon; Regs fDma = { dma_regs, 0x6004 / 4 };
	b2l_flip fFlip{}; B2LSurface *fRing[B2L_FLIP_BUFFERS]; uint32_t fRingBase[B2L_FLIP_BUFFERS]; uint64_t fFlipAsked = 0;
	b2l_pace_panel fSeen = { 0, 0 }; uint32_t fSeenFrame = 0;
	IOLock lock{}, *fRingLock = &lock; thread_call_t fRingCall = nullptr; uint64_t fRefreshSeen = 0, fRingLooked = 0;
	bool fPanelAsleep = false, fFlipped = false, fShadowValid = false, fScaled = true;
	uint64_t fPhys = 0; uint32_t fRowBytes = 0, fWidth = W, fHeight = H, fOutWidth = OW, fOutHeight = OH, fTopInset = 0, fPerfFallbacks = 0;
	void programChannel(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) { abort(); }
	bool ringTaken(); B2LSurface *ringTarget(unsigned *buffer); void ringShow(unsigned buffer); void pointAtPanel();
	void ringAsk(unsigned buffer); void ringPump(); void ringPumpLater(); void stillTouch() {} void ringBeside();
	bool fFlipBeside = false, fToldOn = false; void toldBefore(unsigned) { abort(); } void toldAfter() { abort(); }
	struct b2l_colours fColours{}; volatile uint32_t *fCm = nullptr, *fCmChannel = nullptr; bool fColoursOff = false;
''' + MEMBERS.replace('volatile uint32_t *fPageDpp, *fPageCm;', 'Regs fPageDpp; volatile uint32_t *fPageCm;') + r'''
};
static AppleCLCD *gB2LCLCD;
static unsigned gB2LFlipWanted = B2L_FLIP_QUEUE;
#include "B2LPages.h"
''' + FB[FB.index('static const char *\nb2l_flip_name('):FB.index('\n}\n', FB.index('b2l_flip_name(')) + 3] + ''.join(
    function(f) for f in ('ringTaken', 'ringAsk', 'ringBeside', 'ringTarget', 'ringShow', 'ringPumpLater', 'ringPump', 'pointAtPanel')).replace(
    '__asm__ volatile("dsb sy":::"memory");', '') + r'''
static AppleCLCD fb;
static IOMemoryDescriptor memory[4]; static B2LSurface page[4], ring[B2L_FLIP_BUFFERS];
static uint32_t in_page[4], in_ring[B2L_FLIP_BUFFERS];  /* the picture in it; 0 while it is drawn into */
static uint32_t base(unsigned b) { return 0xca000000u + b * 0x1200000u; }
static uint32_t shown_last, seen_pictures, violations, backwards;
static uint32_t on_panel() {
	if (panel.channel == 1) { for (unsigned i = 0; i < 4; i++) if (panel.base == memory[i].pa) return in_page[i]; }
	else for (unsigned b = 0; b < B2L_FLIP_BUFFERS; b++) if (panel.base == base(b)) return in_ring[b];
	assert(!"nobody's memory"); return 0;
}
static void look() { if (on_panel() == 0) violations++; }
static void at_refresh() {
	const uint32_t n = on_panel();
	if (n == 0) { violations++; return; }
	if (n < shown_last) backwards++;
	seen_pictures += n > shown_last; shown_last = n;
}
static void go(uint64_t us) {
	while (pump_at != 0 && pump_at + 60 <= us) { run_to(pump_at + 60 > now_us ? pump_at + 60 : now_us); pump_at = 0; fb.ringPump(); }
	run_to(us);
}
static void start(int wanted) {
	{ AppleCLCD fresh{}; memcpy((void *)&fb, (void *)&fresh, sizeof(fb)); fb.fRingLock = &fb.lock; }
	memset(decon, 0, sizeof(decon)); decon[B2L_DECON_TRIG_CONTROL / 4] = 0x1001; decon[0x218 / 4] = 0x00012345; memset(dma_regs, 0, sizeof(dma_regs));
	dma_regs[0x1008 / 4] = 3u << 11 | 0x40u << 19; dma_regs[0x6008 / 4] = 0x40u << 19; memset(dpp, 0, sizeof(dpp)); memset(cm1, 0, sizeof(cm1)); cm1[0] = 0x41;
	for (unsigned b = 0; b < B2L_FLIP_BUFFERS; b++) { fb.fRing[b] = &ring[b]; ring[b].refs = 1; fb.fRingBase[b] = base(b); in_ring[b] = 1; }
	for (unsigned i = 0; i < 4; i++) { memory[i].pa = 0x90000000u + i * 0x1000000u; memory[i].piece = (uint64_t)ROW * 4 * H; page[i] = { 10 + i, W, H, ROW * 4, 0, &memory[i], 1 }; in_page[i] = 1; }
	dma_regs[B2L_DMA0_BASE / 4] = panel.base = base(0); panel.channel = 0; gB2LCLCD = &fb; gB2LPages = -1; arg = wanted; gB2LFlipWanted = B2L_FLIP_QUEUE;
	pump_at = 0; shown_last = 1; seen_pictures = violations = backwards = channel1 = off_lines = page_lines = 0; held_reset = no_settings = wrong_soon = false;
	b2l_flip_start(&fb.fFlip, B2L_FLIP_BUFFERS, B2L_FLIP_QUEUE); fb.fFlipAsked = now_us * 1000;
}
/* runCopy()'s part of it: the picture of a page to the panel, 1.55 ms of the GPU when it is copied */
static bool present(unsigned p, uint32_t swap) {
	unsigned b = 9;
	fb.ringTarget(&b);
	const bool direct = fb.pageTake(&page[p], swap, &b);
	if (!direct) { assert(b < B2L_FLIP_BUFFERS); in_ring[b] = 0; for (unsigned i = 0; i < 31; i++) { go(now_us + 50); look(); } in_ring[b] = in_page[p]; }
	else assert(b >= B2L_FLIP_BUFFERS);
	fb.ringShow(b); fb.pagesAfter(b);
	return direct;
}
/* The window server: three pages, sixty times a second by its own clock; a page is asked for as 24B156 does; `cpu' of its own work, then
 * `gpu' of the GPU's, one picture after the other, one ahead at most. */
static unsigned lost, directs, phase = 500, period;      /* its clock: so long after the panel's refresh, or one of its own */
static void server(unsigned ticks, unsigned cpu, unsigned (*gpu)(unsigned)) {
	uint32_t swaps[3] = { 0, 0, 0 }, id = 100, picture = shown_last; unsigned last = 0; uint64_t busy = 0;
	struct { bool on; unsigned page; uint32_t swap, picture; uint64_t end; } job[2] = {};
	lost = directs = seen_pictures = 0;
	uint64_t due = period ? now_us + 1000 : next_us + phase;
	auto finish = [&](uint64_t until) {
		for (;;) {
			unsigned j = job[0].on && (!job[1].on || job[0].swap < job[1].swap) ? 0 : 1;
			if (!job[j].on || job[j].end > until) break;
			while (now_us < job[j].end) { go(now_us + 200 < job[j].end ? now_us + 200 : job[j].end); look(); }
			in_page[job[j].page] = job[j].picture;
			job[j].on = false;
			const uint64_t before = now_us;
			directs += present(job[j].page, job[j].swap);
			busy += busy > before ? now_us - before : 0; if (busy < now_us) busy = now_us;
			for (auto &o : job) if (o.on) o.end += now_us - before;
		}
	};
	for (unsigned t = 0; t < ticks; t++, due += period ? period : 16694) {
		finish(due);
		while (now_us < due) { go(now_us + 200 < due ? now_us + 200 : due); look(); }
		if (job[0].on && job[1].on) { lost++; continue; }
		const unsigned p = (last + 1) % 3, next = (p + 1) % 3;
		if (swaps[p] != 0 && swaps[next] > swaps[p] && fb.pageWait(swaps[next], 0x80000001u) != kIOReturnSuccess) { lost++; continue; }
		in_page[p] = 0; last = p; swaps[p] = ++id;
		const uint64_t from = now_us + cpu > busy ? now_us + cpu : busy;
		busy = from + gpu(t);
		job[job[0].on] = { true, p, id, ++picture, busy };
	}
	finish(now_us + 100000); go(now_us + 60000); look();
	assert(shown_last == picture);
}
static unsigned light(unsigned) { return 5000; } static unsigned middle(unsigned t) { return 9000 + t % 7 * 500; }
static unsigned heavy(unsigned) { return 13500; } static unsigned most(unsigned) { return 15800; } static unsigned over(unsigned) { return 19000; }
static unsigned jumps(unsigned t) { return t % 9 == 4 ? 26000 : 7000; } static unsigned rough(unsigned t) { return 4000 + (t * 7919u) % 17000; }
int main() {
	static unsigned (*const loads[])(unsigned) = { light, middle, heavy, most, over, jumps, rough };
	static const struct { unsigned phase, period; } clocks[] = { { 500, 0 }, { 4000, 0 }, { 11000, 0 }, { 0, 16667 }, { 0, 16720 } };
	unsigned all[2] = { 0, 0 };
	for (unsigned c = 0; c < 5; c++) for (unsigned l = 0; l < 7; l++) {
		unsigned seen[2];
		phase = clocks[c].phase; period = clocks[c].period;
		for (int with = 0; with < 2; with++) {
			start(with ? 2 : 1); server(1500, 1500, loads[l]); all[with] += seen[with] = seen_pictures;
			assert(violations == 0 && backwards == 0 && off_lines == 0);
			assert(with ? fb.fPages.shown == directs && page_lines == 3 : directs == 0 && channel1 == 0 && fb.fPageState == 0);
			for (unsigned i = 0; i < 4; i++) assert(page[i].refs <= 2);
		}
		if (SAY) printf("clock %u, load %u: %u of 1500 seen with copies, %u with pages (%u without a copy)\n", c, l, seen[0], seen[1], directs);
		if (c < 2) assert(seen[1] + 8 >= seen[0] && (l == 4 || directs >= 1490) && (l != 3 || seen[1] >= seen[0] + 40));
		assert(seen[1] * 100 >= seen[0] * 94 && directs == seen[1]);    /* round 177: every one without a copy */
	}
	if (SAY) printf("%u with copies, %u with pages\n", all[0], all[1]);
	assert(all[1] >= all[0] + 400);
	phase = 500; period = 0;
	/* the display goes dark and comes back: the panel's own memory, then pages again; nothing kept for long */
	start(2); server(60, 1500, light); assert(panel.channel == 1);
	in_ring[0] = 5000; fb.pointAtPanel(); go(now_us + 50000); assert(panel.channel == 0 && panel.base == base(0) && decon[0x218 / 4] == 0x00012345);
	memset(dpp, 0, sizeof(dpp)); memset(dma_regs + 0x6000 / 4, 0, 0x1000); dma_regs[0x6008 / 4] = 0x40u << 19; shown_last = 0;     /* the supply was gone */
	server(60, 1500, light); assert(panel.channel == 1 && off_lines == 0 && violations == 0);
	/* the colours, behind both channels */
	fb.fColours.has_light = true; for (unsigned i = 0; i < 9; i++) fb.fColours.light[i] = i % 4 ? 0 : B2L_COLOUR_ONE / 2;
	{ const b2l_cm_io io = { 0, [](void *, bool c, uint32_t at) { return c ? dpp0 : cm0[at / 4]; }, [](void *, bool c, uint32_t at, uint32_t v) { if (c) dpp0 = v; else cm0[at / 4] = v; } };
	  assert(b2l_colours_put(&fb.fColours, &io) == 1); }
	assert(fb.pagesColours() == 1 && cm1[0] == 0xe1 && fb.pagesColours() == 0); server(20, 1500, light); assert(channel1 > 60 && off_lines == 0);
	/* the hardware says that something is wrong: copies from then on, with nothing lost, and `pages on' does not bring it back */
	wrong_soon = true; server(60, 1500, light); assert(off_lines == 1 && directs <= 2 && panel.channel == 0 && violations == 0 && seen_pictures >= 59);
	{ uint64_t n[5]; assert(b2l_fb_pages_set(1, n) == -1 && n[0] == fb.fPages.shown); }
	/* off by the console, and on again; one buffer */
	start(1); server(30, 1500, light); { uint64_t n[5]; assert(b2l_fb_pages_set(-1, n) == 0 && b2l_fb_pages_set(1, n) == 1); }
	server(30, 1500, light); assert(directs >= 26); { uint64_t n[5]; assert(b2l_fb_pages_set(0, n) == 0); } server(30, 1500, light); assert(directs == 0 && panel.channel == 0 && page[0].refs + page[1].refs + page[2].refs == 3);
	{ uint64_t n[5]; b2l_fb_pages_set(1, n); } gB2LFlipWanted = B2L_FLIP_ONE; server(3, 1500, light); assert(directs == 0);
	/* memory in pieces; a channel that does not come out of its reset, or takes nothing; a controller set up otherwise */
	start(2); memory[1].piece = 4096; server(30, 1500, light); assert(violations == 0 && fb.fPages.broken >= 9 && directs >= 17);
	start(2); held_reset = true; server(30, 1500, light); assert(off_lines == 1 && directs == 0 && panel.channel == 0);
	start(2); no_settings = true; server(30, 1500, light); assert(off_lines == 1 && directs == 0 && panel.channel == 0);
	start(2); decon[0x218 / 4] = 0x00201345; server(30, 1500, light); assert(off_lines == 1 && directs == 0);
	start(2); dma_regs[0x1008 / 4] |= 1u << 7; server(30, 1500, light); assert(off_lines == 1 && directs == 0);
	start(0); { uint64_t n[5]; assert(b2l_fb_pages_set(1, n) == -2 && !b2l_fb_page_size(W, H)); } start(1); assert(b2l_fb_page_size(W, H) && !b2l_fb_page_size(H, W));
	/* the answers: not while an older one is read; a caller that waits gets it at the refresh; the panel asleep keeps nobody */
	start(2); in_page[0] = 7; assert(present(0, 50)); go(now_us + 40000); assert(fb.pageWait(50, 0x80000001u) == 0 && fb.pageWait(0, 2) == 0);
	{ const uint64_t t = now_us; assert(fb.pageWait(51, 0x80000001u) == kIOReturnBusy && now_us - t >= 16694 && now_us - t <= 19000 && fb.fPages.busy == 1); }
	in_page[1] = 8; assert(present(1, 51)); { const uint64_t t = now_us; assert(fb.pageWait(51, 1) == 0 && now_us - t <= 17500 && fb.fPages.late == 0); }
	{ const uint64_t t = now_us; assert(fb.pageWait(60, 1) == 0 && now_us - t >= 90000 && fb.fPages.late == 1); }
	fb.fPanelAsleep = true; assert(fb.pageWait(60, 0x80000001u) == 0);
	{ b2l_flip f{}; f.waiting = f.next = -1; assert(!b2l_pages_may(&f)); f.on = true; assert(b2l_pages_may(&f)); f.waiting = 1; assert(b2l_pages_may(&f)); f.next = 2; assert(!b2l_pages_may(&f)); }
	/* two have waited for a while: one question of thirteen is answered soon */
	{ b2l_pages p{}; b2l_flip f{}; f.on = true; f.next = 2; unsigned soon = 0; for (int i = 0; i < 130; i++) soon += b2l_pages_patience(&p, &f) < 5; assert(soon == 10);
	  for (int i = 0; i < 130; i++) { f.next = i % 12 ? 2 : -1; assert(b2l_pages_patience(&p, &f) == B2L_PAGES_REFRESH); } }
	/* a controller that shows nothing any more does not keep iOS for good, and the pages are off */
	start(2); in_page[0] = 7; assert(present(0, 50)); go(now_us + 40000); { unsigned n = 0; const uint64_t t = now_us; while (n < 1000 && fb.pageWait(51, 0x80000001u) != 0) n++; assert(n == B2L_PAGES_STUCK - 1 && now_us - t > 2000000 && off_lines == 1); }
	/* round 177: the memory put by. None with b2l_pages=0; fewer when the kernel has no more; one goes only to one, and again when nobody holds it */
	start(0); pieces_left = 9; b2l_pages_reserve(W, H); assert(pieces_live == 0 && gB2LPageLock == NULL && b2l_fb_page_memory(4096) == NULL); b2l_pages_unclaimed();
	start(1); b2l_pages_reserve(W, H); b2l_pages_reserve(W, H); assert(pieces_live == 3 && gB2LPageMemory[0]->length == 12435456);
	{ IOBufferMemoryDescriptor *a = b2l_fb_page_memory(12435456), *b = b2l_fb_page_memory(12435456);
	  assert(a && b && a != b && a->refs == 2 && flushed == b->at && a->at[5000000] == 0 && b2l_fb_page_memory(12435457) == NULL);
	  a->retain(); a->release(); a->at[7] = 9; a->release(); IOBufferMemoryDescriptor *again = b2l_fb_page_memory(4096); assert(again == a && a->at[7] == 0);
	  b2l_pages_unclaimed(); assert(pieces_live == 2 && b2l_fb_page_memory(4096) == NULL); a->release(); b->release(); b2l_pages_unclaimed(); assert(pieces_live == 2);
	  gB2LPageMemory[0]->release(); gB2LPageMemory[1]->release(); assert(pieces_live == 0); }
	memset(gB2LPageMemory, 0, sizeof(gB2LPageMemory)); memset(gB2LPageGiven, 0, sizeof(gB2LPageGiven)); gB2LPageLock = NULL; pieces_left = 1;
	b2l_pages_reserve(W, H); assert(pieces_live == 1); { IOBufferMemoryDescriptor *a = b2l_fb_page_memory(4096); assert(a && b2l_fb_page_memory(4096) == NULL); a->release(); } gB2LPageMemory[0]->release();
	printf("pages: PASS\n");
	return 0;
}
'''
FLIP, PAGES, SCALER, DRIVER = 'b2l_flip.h', 'b2l_pages.h', 'b2l_scaler.h', 'B2LPages.h'
BROKEN = {
    'the answer is always yes': (PAGES, '(int32_t)(p->of[i].swap - swap) < 0', 'false && (int32_t)(p->of[i].swap - swap) < 0'),
    'what waits does not count': (PAGES, 'return f->on && ((int)f->shown == number || f->waiting == number || f->next == number);', 'return f->on && (int)f->shown == number;'),
    'a third one waits': (PAGES, 'return f->on && f->next < 0;', 'return f->on && f->next < 9;'),
    'iOS waits two milliseconds, as before': (PAGES, 'define B2L_PAGES_REFRESH 17', 'define B2L_PAGES_REFRESH 2'),
    'it waits a refresh every time': (PAGES, 'if (p->full <= B2L_PAGES_FULL) {', 'if (p->full < 100000) {'),
    'iOS is kept for good': (DRIVER, 'return brief && !stuck ?', 'return brief ?'),
    'a piece in use is given again': (DRIVER, 'gB2LPageMemory[i]->getRetainCount() == 1 &&', '1 &&'),
    'a piece with an old picture in it': (DRIVER, 'bzero(memory->getBytesNoCopy(), memory->getLength());', ''),
    'a piece in use goes back': (DRIVER, 'gB2LPageMemory[i] != NULL && !gB2LPageGiven[i]', 'gB2LPageMemory[i] != NULL'),
    'a place in use is taken': (PAGES, 'if (!b2l_pages_used(f, i)) {', 'if (f->on && i == 0) {'),
    'the alpha counts': (SCALER, '*format = f | 4;', '*format = f;'),
    'two windows with one channel': (SCALER, 'if (w != window && (map >> (4 * w) & 7) == to) {', 'if (w == 9) {'),
    'the gates stay': (SCALER, '& ~B2L_SC_DPP_GATES;', '& ~0u;'),
    'the old picture of the colours': (SCALER, 'v | B2L_SC_DPP_COLOURS', 'v & ~B2L_SC_DPP_COLOURS'),
    'errors are not looked at': (SCALER, 'return (dma & B2L_SC_DMA_WRONG) |', 'return (dma & 0) |'),
    'settings are not looked at again': (DRIVER, 'if (!b2l_scaler_there(&fScaler, &io)) {\n\t\tb2l_scaler_put', 'if (fScaler.in_w == 0) {\n\t\tb2l_scaler_put'),
    'nothing is let go': (DRIVER, 'if (fPages.of[i].surface != NULL && !b2l_pages_used(&fFlip, i)) {', 'if (i > 9) {'),
    'the window stays with channel 1': (DRIVER, 'if (fDecon[B2L_DECON_WIN_MAP / 4] != fPageMap[channel]) {', 'if (channel == 1) {'),
    'memory in pieces is shown': (DRIVER, 'length >= bytes', 'length > 0'),
}
def build(folder, broken=None, say=0):
    for name in (FLIP, PAGES, SCALER, DRIVER, 'b2l_pace.h', 'b2l_colours.h'):
        text = (ARM / name).read_text(encoding='utf-8')
        if broken and broken[0] == name:
            assert text.count(broken[1]) == 1, broken
            text = text.replace(broken[1], broken[2])
        (folder / name).write_text(text.replace('__asm__ volatile("dsb sy":::"memory");', ''), encoding='utf-8')
    (folder / 't.cpp').write_text(SRC, encoding='utf-8')
    subprocess.run(['c++', '-std=c++17', '-O2', '-Wall', '-Wextra', '-Wno-class-memaccess', '-Wno-unknown-warning-option', '-Werror',
                    f'-DSAY={say}', f'-I{folder}', str(folder / 't.cpp'), '-o', str(folder / 't')], check=True)
    return subprocess.run([str(folder / 't')], capture_output=True, text=True, timeout=60)

with tempfile.TemporaryDirectory() as d:
    r = build(Path(d), say=int('-v' in sys.argv))
    print(r.stdout, end='')
    assert r.returncode == 0 and 'pages: PASS' in r.stdout, r.stdout + r.stderr
    for name, change in BROKEN.items():
        try:
            assert build(Path(d), change).returncode != 0, f'broken and not noticed: {name}'
        except subprocess.TimeoutExpired:
            pass
# the driver: a page's picture goes through the queue as the others, a panic finds the panel's own memory, iOS's question gets its answer
run = function('runCopy')
assert run.index('ringTarget(&buffer)') < run.index('pageTake(s, job.told.swap, &buffer)') < run.index('page || b2l_mali_present_scaled(')
assert run.index('ringShow(buffer);') < run.index('pagesAfter(buffer);')
panic = FB[FB.index('b2l_fb_panic_show(void)'):]
assert panic.index('fRingBase[0]') < panic.index('pagesChannel(0)') < panic.index('B2L_DECON_UPDATE_ALL')
wait = FB[FB.index('case kB2LFBSwapWait:'):]
assert wait.index('fFB->waitSwap((uint32_t)') < wait.index('ret = fFB->pageWait((uint32_t)args->scalarInput[0]') < wait.index('break;')
assert 'pagesColours() > 0 || put > 0' in (ARM / 'B2LColours.h').read_text(encoding='utf-8')
surface = (ARM / 'B2LSurface.cpp').read_text(encoding='utf-8')
assert 'strcmp(s->creator, "backboardd") == 0 && b2l_fb_page_size(s->width, s->height)' in surface
take = surface[surface.index('props->getObject("IOSurfaceName")'):]
assert take.index('name->isEqualTo("CA Framebuffer")') < take.index('mem = b2l_fb_page_memory(s->allocSize);') < take.index('if (mem == NULL) {') < take.index('inTaskWithPhysicalMask(')
begin = function('ringStart')
assert begin.index('b2l_flip_start(&fFlip, buffers, want);') < begin.index('if (fFlip.on && fScaled) {') < begin.index('b2l_pages_reserve(fWidth, fHeight);')
assert run.index('fGpuFrames++;') < run.index('IOLockUnlock(fLock);', run.index('fGpuFrames++;')) < run.index('if (fGpuFrames == B2L_PAGES_UNCLAIMED) b2l_pages_unclaimed();')
print('scaler and pages: PASS')
