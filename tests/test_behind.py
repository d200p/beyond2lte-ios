#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the picture drawn onto the panel after SwapEnd has returned (xnu-overlay/iokit/Kernel/arm/b2l_behind.h).

B2LFramebuffer.cpp's own swap(), waitSwap(), behindRun() and runCopy() run here with a window server that has three
pages and waits as QuartzCore's does: before it draws into a page it asks for the swap of the page after it. The
thread that draws onto the panel runs when somebody sleeps, or at any moment in between, by the dice. Checked: SwapEnd
returns before the picture is on the panel; a page is never drawn into while the panel is being drawn from it; every
picture gets there, in order, whole; asking for an older swap does not wait for the one in hand, asking for that one
does; the processor's way, a display that is off and a GPU that fails are never left to the thread twice; and not
before the 3000th picture, nor with the switch at 0, nor after two tries that never ended.

Round 148 (b2l_ahead.h): all of it once more with SwapEnd coming while the GPU still draws the picture. It is shown only
after that; what was queued after it is let go exactly once, whatever becomes of the picture; it counts as drawn when it is;
and the try behind its own mark stops when the process that draws goes away.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
FB = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp').read_text(encoding='utf-8')
get = FB[FB.index('static uint32_t\nget32('):]
get = get[:get.index('\n}\n') + 3]
behind = FB[FB.index('/* Round 144 (b2l_behind.h): one picture handed over by swap()'):FB.index('/* Wait until no presentation is queued or being copied. */')]
rest = FB[FB.index('/* Copy the queued layers into the panel, then release them and go idle. */'):FB.index('\nbool\nIOMobileFramebufferUserClient::initWithTask')]
SRC = r'''
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "B2LBlit.h"
#include "b2l_flip.h"
#include "b2l_behind.h"
#include "b2l_ahead.h"
#include "b2l_told.h"
#include "b2l_early.h"
struct b2l_fb_picture { uint64_t from, chains; };
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define NSEC_PER_SEC 1000000000ull
#define B2L_FB_LAYERS 4
#define B2L_FB_FORMAT_BGRA 0x42475241
#define THREAD_UNINT 0
#define KERN_SUCCESS 0
typedef void *thread_call_param_t;
typedef struct call *thread_call_t;
typedef int thread_t, wait_result_t;
struct Memory { uint64_t length; uint64_t getLength() { return length; } };
struct B2LSurface {
	uint32_t id = 0, width = 4, height = 3, bytesPerRow = 16, offset = 0, pixelFormat = B2L_FB_FORMAT_BGRA;
	uint32_t bytesPerElement = 4, elementWidth = 1, elementHeight = 1;
	Memory backing{48};
	Memory *memory = &backing;
	int refs = 0;
	unsigned holds = 0;                             /* the picture drawn into it */
	uintptr_t kernelAddress() { return 0; }
	void release() { assert(refs > 0); --refs; }
};
static B2LSurface pages[6], panel;
static B2LSurface *b2l_surface_copy(uint32_t id) { if (id < 1 || id > 5) return nullptr; ++pages[id].refs; pages[id].id = id; return &pages[id]; }
#define OSSafeReleaseNULL(p) do { if (p) { p->release(); p = nullptr; } } while (0)
static uint32_t dice = 1;
static uint32_t roll(uint32_t n) { dice = dice * 1103515245u + 12345u; return (dice >> 16) % n; }
static uint64_t now;
static uint64_t mach_absolute_time() { return now += 10; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static char said[8][300];
static unsigned lines;
#define B2L_PAGES_UNCLAIMED 10000       /* round 177: test_scaler.py */
static void b2l_pages_unclaimed() {}
__attribute__((format(printf, 1, 2))) static void b2l_diag_record(const char *f, ...)
{
	va_list a;
	va_start(a, f);
	const int n = vsnprintf(said[lines++ % 8], sizeof(said[0]), f, a);
	va_end(a);
	assert(n < 255);                                /* the kernel's lines are cut there */
}
static unsigned locks;
static void IOLockLock(void *) { assert(locks == 0); ++locks; }
static void IOLockUnlock(void *) { assert(locks == 1); --locks; }
static void b2l_early_gui_present() {}
static void IOLog(const char *, ...) {}
/* the pictures' figures, and the GPU's queue as swap() and runCopy() see it */
static int b2l_fb_pace_pid = 66;
static bool b2l_fb_ahead_on, still_drawing, gpu_ends = true;
static uint64_t chain_queued, chain_done, chain_due;
static unsigned noted, taken_still, waited_for, let_go;
static b2l_fb_picture b2l_fb_pace_taken(bool still) { taken_still += still; return { ++now, 45 }; }
static void b2l_fb_swap_note(const b2l_fb_picture *p) { assert(p->chains == 45); ++noted; }
static uint64_t b2l_mali_drawn_chain()
{
	if (!still_drawing) return 0;
	return chain_queued += 45;
}
static bool b2l_mali_chain_done(uint64_t seq, uint64_t ms)
{
	assert(ms == B2L_AHEAD_WAIT_MS && seq > chain_done);
	now += 9000000;
	++waited_for;
	if (!gpu_ends) return false;
	chain_done = seq;
	return true;
}
static void b2l_mali_picture_due(uint64_t seq, bool due)
{
	if (due) {
		assert(chain_due == 0 && seq == chain_queued);
		chain_due = seq;
	} else if (chain_due == seq) {
		chain_due = 0;
		++let_go;
	}
}
static void b2l_fb_copy_note(uint64_t) {}
static uint32_t b2l_fb_odd_frames, b2l_fb_swaps_logged = 16;
static bool thread_call_enter(thread_call_t) { abort(); return false; }
static bool in_thread;                                  /* the thread that draws has the processor */
static void run_thread();
static unsigned sleeps;
static void IOLockSleep(void *, void *, int) { assert(locks == 1 && !in_thread); ++sleeps; --locks; run_thread(); ++locks; }
static void IOLockWakeup(void *, void *, bool) { assert(locks == 1); }
static int wanted_arg = 1, ahead_arg = 0;
static void PE_parse_boot_argn(const char *name, void *value, unsigned size)
{
	assert(size == sizeof(int));
	if (strcmp(name, "b2l_gpu_ahead") == 0) {
		memcpy(value, &ahead_arg, size);
		return;
	}
	assert(strcmp(name, "b2l_fb_behind") == 0 || strcmp(name, "b2l_early") == 0);
	memcpy(value, &wanted_arg, size);
}
class AppleCLCD {
public:
	uintptr_t fPixels = 0, fPanelPixels = 0;
	uint32_t fTopInset = 0, fWidth = 4, fHeight = 3, fRowBytes = 16, fSwapID = 0;
	B2LSurface *fSurface = &panel;
	void *fLock = nullptr;
	bool fConsolePaused = true;
	uint32_t fPerfSwaps = 0, fPerfCopies = 0, fPerfFull = 0, fPerfWaits = 0, fCopyLogs = 64;
	uint64_t fPerfPixels = 0, fPerfTicks = 0, fPerfMaxTicks = 0, fPerfWritten = 0, fPerfWaitTicks = 0;
	struct Layer { B2LSurface *s; int32_t sx, sy, dx, dy, w, h; };
	struct Job { uint32_t count; Layer layer[B2L_FB_LAYERS]; uint64_t chain; b2l_fb_picture begun; b2l_told_picture told; };
	Job fJob{};
	bool fBusy = false;
	thread_call_t fCopyCall = nullptr;
	bool fBehindOn = false, fBehindJob = false;
	uint32_t fJobSwap = 0, fBehindRuns = 0, fBehindWaits = 0;
	uint64_t fBehindTicks = 0, fBehindMaxTicks = 0, fBehindWaitTicks = 0;
	uint32_t fAheadRuns = 0, fAheadLate = 0;
	uint64_t fAheadLast = 0, fAheadTicks = 0, fAheadMaxTicks = 0;
	void aheadWait(const Job *job);
	void aheadTry(bool early);
	uint8_t *fShadow = nullptr;
	bool fShadowValid = false;
	b2l_flip fFlip{};
	bool fBlanked = false, fScaled = true, fGpuPresent = true;
	uint32_t fShadowStride = 16, fOutWidth = 5, fOutHeight = 4, fGpuLogs = 12, fGpuFallbacks = 0;
	uint32_t fLastSeed = 0;
	uint64_t fGpuFrames = 0, fLastGpuFrame = 0;
	B2LSurface *fLastSource = nullptr;
	void swap(const uint8_t *rec);
	void runCopy(void);
	void behindRun(void);
	void waitSwap(uint32_t id);
	static void behindMain(void *owner, wait_result_t result);
	static void behindTrial(void *owner, wait_result_t result);
	bool flipTo(B2LSurface *, const Layer *) { return false; }
	void pointAtPanel() {}
	B2LSurface *ringTarget(unsigned *b) { *b = 1; return &panel; }
	bool pageTake(B2LSurface *, uint32_t, unsigned *) { return false; } void pagesAfter(unsigned) {}        /* tests/test_scaler.py */
	/* round 166 (tests/test_told.py): every picture ends once, on the panel or told of at once, with its own swap's number */
	struct b2l_told fTold{};
	uint32_t last_ended = 0, ended = 0;
	void end(uint32_t swap) { assert(swap > last_ended); last_ended = swap; ended++; }
	void ringShow(unsigned b) { end(fTold.in[b].swap); }
	void toldNow(const Job *job) { if (job->count != 0) end(job->told.swap); }
	bool copyScaled(B2LSurface *s, const Layer *, bool, uint64_t *, uint64_t *, bool *cover);
};
static AppleCLCD fb;
static void b2l_surface_cpu_access(B2LSurface *) {}
static uint32_t b2l_surface_current_seed(B2LSurface *) { return 0; }

/* The window server between two of its own steps: the other thread may be anywhere in its work. */
static unsigned drawn_by_thread, drawn_by_swap, last_drawn, by_processor;
static bool gpu_works = true, server_may_run;
static B2LSurface *being_drawn;
static void server_step();
static void draw(B2LSurface *s)
{
	assert(locks == 0 && being_drawn == nullptr);
	/* the GPU has drawn it; the picture after it may be queued by now, and held */
	assert(!still_drawing || !gpu_ends || (chain_due != 0 ? chain_done == chain_due : chain_done + 45 >= chain_queued));
	being_drawn = s;
	const unsigned holds = s->holds;
	if (server_may_run && in_thread) server_step();         /* meanwhile */
	assert(s->holds == holds && holds > last_drawn);        /* whole, and in order */
	last_drawn = holds;
	being_drawn = nullptr;
	(in_thread ? drawn_by_thread : drawn_by_swap)++;
}
static bool b2l_mali_present_scaled(uint32_t source, uint32_t, uint32_t, uint32_t, uint64_t *)
{
	if (!gpu_works) return false;
	draw(&pages[source]);
	return true;
}
bool AppleCLCD::copyScaled(B2LSurface *s, const Layer *, bool, uint64_t *, uint64_t *, bool *cover) { by_processor++; draw(s); return *cover = true; }

/* bsd/dev/b2l_try.c, the clock and the threads, as the trial needs them */
static bool try_allowed = true;
static unsigned begun, ended, started, slept_for, ahead_begun, ahead_ended;
/* the marks on the disk: what a start before this one left (b2l_early.h) */
static bool chain_proven, behind_proven, ahead_proven, early_allowed = true;
static unsigned early_begun, early_ended, looked_up;
static bool b2l_try_done(const char *path)
{
	assert(locks == 0);
	looked_up++;
	return strcmp(path, B2L_CHAIN_MARK_PATH) == 0 ? chain_proven : strcmp(path, B2L_BEHIND_MARK_PATH) == 0 ? behind_proven :
	    strcmp(path, B2L_AHEAD_MARK_PATH) == 0 ? ahead_proven : (assert(!"another mark"), false);
}
static bool b2l_try_begin(const char *path)
{
	if (strcmp(path, B2L_EARLY_MARK_PATH) == 0) { ++early_begun; return early_allowed; }
	if (strcmp(path, B2L_AHEAD_MARK_PATH) == 0) { ++ahead_begun; return try_allowed; }
	assert(strcmp(path, "/usr/local/lib/.b2l-behind") == 0);
	++begun;
	return try_allowed;
}
static void b2l_try_end(const char *path) { if (strcmp(path, B2L_EARLY_MARK_PATH) == 0) { ++early_ended; return; } ++(strcmp(path, B2L_AHEAD_MARK_PATH) == 0 ? ahead_ended : ended); }
static unsigned ahead_a_sleep, goes_away_at;
static unsigned pictures_a_sleep;
static void IOSleep(unsigned ms) { slept_for += ms; fb.fAheadRuns += ahead_a_sleep; if (goes_away_at != 0 && fb.fAheadRuns >= goes_away_at) b2l_fb_pace_pid = 67; fb.fGpuFrames += pictures_a_sleep; if (started) fb.fBehindRuns += pictures_a_sleep; }
static int kernel_thread_start(void (*f)(void *, wait_result_t), void *owner, thread_t *) { assert(f == &AppleCLCD::behindMain && owner == &fb); ++started; return KERN_SUCCESS; }
static void thread_deallocate(thread_t) {}
static void thread_set_thread_name(thread_t, const char *name) { assert(!strcmp(name, "b2l display")); }
static int current_thread() { return 0; }
static void thread_terminate(int) {}
''' + get + behind + rest.replace('__asm__ volatile("dsb sy":::"memory");', '/* host: no ARM barrier */') + r'''
/* One picture by the thread, if there is one to draw. */
static void run_thread()
{
	if (!fb.fBehindOn || !fb.fBehindJob || in_thread) return;
	in_thread = true;
	IOLockLock(nullptr);
	fb.behindRun();
	IOLockUnlock(nullptr);
	in_thread = false;
}
/* ---- a window server with three pages ---- */
static uint32_t page_swap[4];                           /* the swap that showed each page */
static unsigned pictures, returned_early;
static uint8_t client[0x18 + 0x588];
static void put(unsigned at, uint32_t v) { memcpy(client + 0x18 + at, &v, 4); }
static bool in_picture;                                 /* the window server is in the middle of its next one */
static void picture(unsigned page, unsigned layers = 1)
{
	in_picture = true;
	const unsigned next = page % 3 + 1;
	if (page_swap[page] != 0 && page_swap[next] > page_swap[page]) fb.waitSwap(page_swap[next]);
	assert(being_drawn != &pages[page]);            /* or half of the next picture is on the panel */
	for (unsigned i = 0; fb.fBusy && fb.fBehindJob && i < fb.fJob.count; i++) assert(fb.fJob.layer[i].s != &pages[page]);
	pages[page].holds = ++pictures;
	const uint32_t id = page_swap[page] = ++fb.fSwapID;
	memset(client, 0, sizeof(client));
	put(0x98, id);
	for (unsigned l = 0; l < layers; l++) {
		put(0x14c, (1u << layers) - 1);
		put(0x9c + 4 * l, page);
		put(0x10c + 16 * l + 8, 4);
		put(0x10c + 16 * l + 12, 3);
	}
	fb.swap(client + 0x18);
	returned_early += fb.fBusy;
	in_picture = false;
}
static unsigned steps;
static void server_step()
{
	/* While the thread is drawing, the server may go on until it has to sleep: here, only as far as a page that is free
	 * and a look at an older swap, neither of which may sleep. */
	if (in_picture) return;                         /* it sleeps, waiting for this very picture */
	in_picture = true;
	steps++;
	const unsigned before = sleeps;
	unsigned newest = 1;
	for (unsigned p = 2; p <= 3; p++) if (page_swap[p] > page_swap[newest]) newest = p;
	const unsigned page = newest % 3 + 1, next = page % 3 + 1;
	fb.waitSwap(page_swap[next]);
	assert(sleeps == before && being_drawn != &pages[page]);
	pages[page].holds = pictures + 1;               /* drawn into while the panel's copy is at work */
	in_picture = false;
}
int main()
{
	fb.fFlip.on = true;
	/* As before: SwapEnd draws. */
	unsigned page = 0;
	for (unsigned i = 0; i < 10; i++) picture(page = page % 3 + 1);
	assert(drawn_by_swap == 10 && drawn_by_thread == 0 && returned_early == 0);
	/* The trial: not wanted; two tries that never ended; one that goes. */
	wanted_arg = 0;
	AppleCLCD::behindTrial(&fb, 0);
	assert(begun == 0 && started == 0 && slept_for == 0 && strstr(said[(lines - 1) % 8], "b2l_fb_behind=0") != nullptr);
	wanted_arg = 1;
	try_allowed = false;
	pictures_a_sleep = 100;
	fb.fLastGpuFrame = fb.fGpuFrames = 10;
	AppleCLCD::behindTrial(&fb, 0);
	assert(begun == 1 && started == 0 && ended == 0 && fb.fGpuFrames >= 3000 && strstr(said[(lines - 1) % 8], "TWO TRIES") != nullptr);
	try_allowed = true;
	AppleCLCD::behindTrial(&fb, 0);
	assert(begun == 2 && started == 1 && ended == 1 && fb.fBehindRuns >= 3000);
	fb.fBehindRuns = 0;
	fb.fLastGpuFrame = fb.fGpuFrames;

	/* Round 151: this build got through all three in a start before: they begin with the first pictures, behind one mark. */
	const unsigned begun_before = begun, ended_before = ended, ahead_before = ahead_begun;
	const auto again = [&](unsigned from) { gB2LEarly = B2L_EARLY_UNKNOWN; fb.fLastGpuFrame = fb.fGpuFrames = from; fb.fBehindRuns = 0; fb.fAheadRuns = 0;
		b2l_fb_ahead_on = false; b2l_fb_pace_pid = 66; goes_away_at = 0; pictures_a_sleep = 15; ahead_a_sleep = 60; };
	chain_proven = behind_proven = ahead_proven = true;
	ahead_arg = 1;
	again(0);
	AppleCLCD::behindTrial(&fb, 0);
	assert(started == 2 && b2l_fb_ahead_on && early_begun == 1 && early_ended == 1 && fb.fAheadRuns >= 1500 && fb.fGpuFrames < 1000);
	assert(begun == begun_before && ended == ended_before && ahead_begun == ahead_before);     /* their own marks stay as they are */
	const unsigned asked = looked_up;
	assert(b2l_early() && b2l_early() && looked_up == asked);                                   /* once in a start: for the chains too */
	/* the window server goes away in the middle of it: off, and the mark stays */
	again(0); goes_away_at = 600;
	AppleCLCD::behindTrial(&fb, 0);
	assert(!b2l_fb_ahead_on && early_begun == 2 && early_ended == 1);
	/* any one of the three not got through, two starts that never ended it, b2l_early=0 ... : late, each behind its own mark */
	for (unsigned k = 0; k < 4; k++) {
		chain_proven = k != 0; behind_proven = k != 1; ahead_proven = k != 2; early_allowed = k != 3;
		again(0); pictures_a_sleep = 100; ahead_a_sleep = 100;
		const unsigned b = begun, e = ended, a = ahead_begun, y = early_ended;
		AppleCLCD::behindTrial(&fb, 0);
		assert(fb.fGpuFrames >= 3000 && begun == b + 1 && ended == e + 1 && ahead_begun == a + 1 && early_ended == y && !b2l_early());
	}
	assert(early_begun == 3);
	ahead_arg = 0;
	begun = 2; ended = 1; started = 1; ahead_begun = ahead_ended = 0; ahead_a_sleep = 0; goes_away_at = 0; b2l_fb_ahead_on = false;
	fb.fBehindRuns = 0; fb.fAheadRuns = 0;
	fb.fLastGpuFrame = fb.fGpuFrames;

	/* The thread draws, whenever it gets to it. */
	fb.fBehindOn = true;
	server_may_run = true;
	for (unsigned i = 0; i < 4000; i++) {
		picture(page = page % 3 + 1);
		if (roll(3) != 0) run_thread();
	}
	run_thread();
	assert(steps > 1000);
	assert(drawn_by_swap == 10 && drawn_by_thread == 4000 && last_drawn == pictures && returned_early == 4000 && !fb.fBusy);
	assert(fb.fBehindRuns == 4000 && strstr(said[(lines - 1) % 8], "B2L FB BEHIND: 4000 pictures") != nullptr);

	/* The swap in hand is waited for, the one before it is not. */
	picture(page = page % 3 + 1);
	unsigned before = sleeps;
	fb.waitSwap(fb.fSwapID - 1);
	assert(sleeps == before && fb.fBusy);
	fb.waitSwap(fb.fSwapID);
	assert(sleeps == before + 1 && !fb.fBusy && last_drawn == pictures);
	picture(page = page % 3 + 1);
	fb.waitSwap(0);                                 /* no swap named: until nothing is being drawn, as before */
	assert(!fb.fBusy);
	picture(page = page % 3 + 1);
	fb.waitSwap(fb.fSwapID + 1);                    /* one that has not come: the same */
	assert(!fb.fBusy);
	assert(b2l_behind_done(5, 0xfffffff0u) && !b2l_behind_done(0xfffffff0u, 5));       /* the number comes round */

	/* Two layers, a display that is off, a GPU that fails: SwapEnd itself. */
	unsigned by_swap = drawn_by_swap;
	fb.fBlanked = true;
	picture(page = page % 3 + 1);
	assert(!fb.fBusy && fb.fBehindJob == false);
	fb.fBlanked = false;
	gpu_works = false;
	const unsigned by_thread = drawn_by_thread;
	picture(page = page % 3 + 1);                   /* the thread finds out, and the processor draws */
	fb.waitSwap(0);
	assert(by_processor == 1 && drawn_by_thread == by_thread + 1);
	for (unsigned i = 0; i < 5; i++) {
		picture(page = page % 3 + 1);
		assert(!fb.fBusy);
	}
	assert(drawn_by_swap == by_swap + 5 && by_processor == 6);
	gpu_works = true;
	picture(page = page % 3 + 1);                   /* the GPU's way again, first inside SwapEnd */
	assert(!fb.fBusy && drawn_by_swap == by_swap + 6);
	picture(page = page % 3 + 1);
	assert(fb.fBusy);
	fb.waitSwap(0);
	assert(drawn_by_thread == by_thread + 2 && last_drawn == pictures);
	assert(noted == pictures && taken_still == 0 && waited_for == 0 && let_go == 0 && fb.fAheadRuns == 0);

	/* ---- round 148: the try. Not wanted; two that never ended; the process that draws goes away; one that goes */
	ahead_arg = 0;
	fb.aheadTry(false);
	assert(ahead_begun == 0 && !b2l_fb_ahead_on && strstr(said[(lines - 1) % 8], "b2l_gpu_ahead=0") != nullptr);
	ahead_arg = 1;
	try_allowed = false;
	fb.aheadTry(false);
	assert(ahead_begun == 1 && !b2l_fb_ahead_on && strstr(said[(lines - 1) % 8], "TWO TRIES") != nullptr);
	try_allowed = true;
	ahead_a_sleep = 50;
	pictures_a_sleep = 0;
	goes_away_at = 1000;
	fb.aheadTry(false);
	assert(ahead_begun == 2 && ahead_ended == 0 && !b2l_fb_ahead_on && strstr(said[(lines - 1) % 8], "WENT AWAY") != nullptr);
	goes_away_at = 0;
	fb.fAheadRuns = 0;
	fb.aheadTry(false);                                  /* the process there is now */
	assert(ahead_begun == 3 && ahead_ended == 1 && b2l_fb_ahead_on && fb.fAheadRuns == B2L_AHEAD_TRIAL);
	fb.fAheadRuns = 0;

	/* the same window server, the GPU 9 ms behind it */
	still_drawing = true;
	const unsigned noted_before = noted, drawn_before = drawn_by_thread;
	fb.fBehindRuns = 0; fb.fBehindTicks = 0;
	for (unsigned i = 0; i < 4000; i++) {
		picture(page = page % 3 + 1);
		assert(chain_due == (fb.fBusy ? chain_queued : 0));     /* what comes after it waits, until it is there */
		if (roll(3) != 0) run_thread();
	}
	run_thread();
	assert(drawn_by_thread - drawn_before == 4000 && last_drawn == pictures && !fb.fBusy && chain_due == 0);
	assert(noted - noted_before == 4000 && waited_for == 4000 && let_go == 4000 && fb.fAheadRuns == 4000 && fb.fAheadLate == 0);
	unsigned behind_line = 0, ahead_line = 0;
	for (unsigned i = 0; i < 8; i++) {
		ahead_line += strstr(said[i], "B2L FB AHEAD: 4000 pictures") != nullptr && strstr(said[i], "for 9000 us more each, 9000 at most") != nullptr;
		behind_line += strstr(said[i], "B2L FB BEHIND: 4000 pictures") != nullptr;
	}
	assert(ahead_line == 1 && behind_line == 1);
	assert(fb.fBehindTicks < 9000000);              /* the thread's own work, without the GPU's drawing */

	/* a display that is off, a GPU that cannot put it onto the panel, a chain that never ends: what waits is let go */
	fb.fBlanked = true;
	picture(page = page % 3 + 1);
	assert(!fb.fBusy && chain_due == 0 && waited_for == 4001);
	fb.fBlanked = false;
	picture(page = page % 3 + 1);
	fb.waitSwap(0);
	gpu_works = false;
	const unsigned processor = by_processor;
	picture(page = page % 3 + 1);
	fb.waitSwap(0);
	assert(by_processor == processor + 1 && chain_due == 0 && !fb.fBusy);
	gpu_works = true;
	for (unsigned i = 0; i < 3; i++) picture(page = page % 3 + 1);
	fb.waitSwap(0);
	gpu_ends = false;
	picture(page = page % 3 + 1);
	fb.waitSwap(0);
	assert(fb.fAheadLate == 1 && chain_due == 0 && last_drawn == pictures && strstr(said[(lines - 1) % 8], "not done after 1000 ms") != nullptr);
	/* a swap with no page in it counts there and then */
	const unsigned noted_now = noted, waits_now = waited_for;
	memset(client, 0, sizeof(client));
	put(0x98, ++fb.fSwapID);
	fb.swap(client + 0x18);
	fb.waitSwap(0);
	assert(noted == noted_now + 1 && waited_for <= waits_now + 1 && chain_due == 0 && !fb.fBusy);

	OSSafeReleaseNULL(fb.fLastSource);
	for (unsigned i = 1; i <= 5; i++) assert(pages[i].refs == 0);
	puts("the picture behind SwapEnd: 4000 pictures in order and whole, the waits, the way back; and 4000 ahead of the GPU PASS");
	return 0;
}
'''
assert 'if (args->scalarInputCount >= 1 && args->scalarInput != NULL) {\n\t\t\tfFB->waitSwap((uint32_t)args->scalarInput[0]);' in FB and 'fFB->waitSwap(0);' in FB
assert 'kernel_thread_start(&AppleCLCD::behindTrial, this, &thread)' in FB
with tempfile.TemporaryDirectory(prefix='b2l-behind-') as tmp:
    tmp = Path(tmp)
    (tmp / 'check.cpp').write_text(SRC)
    subprocess.run(['clang++', '-std=c++17', '-g', '-O1', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-variable', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'xnu-overlay/iokit/Kernel/arm'), str(tmp / 'check.cpp'), '-o', str(tmp / 'check')], check=True)
    print(subprocess.run([str(tmp / 'check')], check=True, capture_output=True, text=True).stdout, end='')
