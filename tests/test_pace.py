#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 139: how evenly pictures reach the panel (xnu-overlay/iokit/Kernel/arm/b2l_pace.h).

Round 144: and what the late ones were late for, by B2LFramebuffer.cpp's own counters: a clock that moves twenty times a
second is not drawn late, a picture that takes the GPU 40 ms is.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_pace.h"
#define REFRESH 16666667ull
int main(void)
{
	/* n refreshes, a third of one early or late: 1 on time, 2 one late, 3 and 4 two or three late, then stuck */
	static const unsigned want[] = { 0, B2L_PACE_ON_TIME, B2L_PACE_ONE_LATE, B2L_PACE_FEW_LATE, B2L_PACE_FEW_LATE, B2L_PACE_STUCK, B2L_PACE_STUCK };
	for (unsigned n = 1; n < 7; n++) {
		assert(b2l_pace_class(n * REFRESH) == want[n]);
		assert(b2l_pace_class(n * REFRESH - REFRESH / 3) == want[n] && b2l_pace_class(n * REFRESH + REFRESH / 3) == want[n]);
	}
	assert(b2l_pace_class(0) == B2L_PACE_ON_TIME);
	/* what the panel itself showed: a picture each refresh, one that stayed for two, a stop; and a picture that took the
	 * place of another within a refresh is no refresh more */
	struct b2l_pace_panel panel = { 0, 0 };
	for (int i = 0; i < 99; i++) b2l_pace_shown(&panel, 1, REFRESH);
	assert(panel.fresh == 99 && panel.again == 0 && b2l_pace_seen10(panel.fresh, panel.again) == 600);
	b2l_pace_shown(&panel, 2, 2 * REFRESH);
	b2l_pace_shown(&panel, 0, REFRESH / 9);
	b2l_pace_shown(&panel, 3, B2L_PACE_STILL_NS + 1);
	assert(panel.fresh == 100 && panel.again == 1 && b2l_pace_seen10(panel.fresh, panel.again) == 594 && b2l_pace_seen10(0, 0) == 0);
	assert(b2l_pace_class(B2L_PACE_STILL_NS) == B2L_PACE_STUCK && b2l_pace_class(B2L_PACE_STILL_NS + 1) == B2L_PACE_STILL);
	assert(b2l_pace_class(~0ull) == B2L_PACE_STILL && B2L_PACE_STILL == B2L_PACE_CLASSES);
	assert(b2l_pace_rate10(0, 0) == 0 && b2l_pace_rate10(60, 1000000000ull) == 600 && b2l_pace_rate10(1608, 30000000000ull) == 536);
	assert(b2l_pace_rate10(1800, 30000006000ull) == 600);
	/* a picture's beginning: the asking for its page, unless that is too old, was not made, or came after the first chain */
	assert(b2l_pace_began(5000000, 8000000) == 5000000 && b2l_pace_began(0, 8000000) == 8000000);
	assert(b2l_pace_began(9000000, 8000000) == 8000000 && b2l_pace_began(5000000, 0) == 0 && b2l_pace_began(0, 0) == 0);
	assert(b2l_pace_began(1, 1 + REFRESH) == 1 && b2l_pace_began(1, 2 + REFRESH) == 2 + REFRESH);
	puts("pictures a second while something moves: the classes of the gaps, the rate PASS");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"),
                    str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
    print(subprocess.run([str(tmp / "t")], check=True, capture_output=True, text=True).stdout, end="")
fb = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp").read_text(encoding="utf-8")
CAUSES = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "b2l_pace.h"
#define NSEC_PER_MSEC 1000000ull
struct b2l_fb_picture { uint64_t from, chains; };
''' + fb[fb.index("static uint64_t b2l_fb_pace[B2L_PACE_CLASSES]"):fb.index('extern "C" void\nb2l_fb_swap_snapshot(')] + r'''
#define US 1000ull
static uint64_t now = 1000000000;
/* One picture: `idle` until its first chain, the last `encoding` of that from asking for the page on (0: it does not ask),
 * `drawing` from there to its end, `gpu` of it on the GPU, half of that somebody else's. Round 148: SwapEnd is `after`
 * before that end, and the first chain of the next picture may be there by then. */
static void picture(uint64_t idle, uint64_t drawing, uint64_t gpu, unsigned chains, uint64_t encoding = 0, uint64_t after = 0)
{
	const uint64_t last = now;
	b2l_fb_pace_ran(9, 5000 * US);                  /* another process, before this one began: not its affair */
	assert(!b2l_fb_pace_queued(9, now + 1) && !b2l_fb_pace_queued(0, now + 1));
	b2l_fb_pace_asked(9, now + 1);
	if (encoding != 0) {
		b2l_fb_pace_asked(66, now + idle - encoding);
		b2l_fb_pace_asked(66, now + idle - 1);  /* a second look does not move the beginning */
	}
	now += idle;
	for (unsigned i = 0; i < chains; i++) assert(b2l_fb_pace_queued(66, now + i));
	b2l_fb_picture taken = {};
	if (after != 0) {
		taken = b2l_fb_pace_taken(true);
		b2l_fb_pace_asked(9, now + 1);
	}
	b2l_fb_pace_ran(66, gpu - gpu / 2);
	b2l_fb_pace_ran(9, chains != 0 ? gpu / 2 : 0);
	now += drawing;
	const unsigned pace = b2l_pace_class(now - last);
	if (after == 0) taken = b2l_fb_pace_taken(false);
	b2l_fb_pace_drawn(now, now - last, pace, &taken);
	if (pace < B2L_PACE_CLASSES) { b2l_fb_pace[pace]++; b2l_fb_pace_moving_ns += now - last; }
}
int main()
{
	uint64_t pace[6], out[16];
	b2l_fb_pace_pid = 66;
	for (unsigned i = 0; i < 600; i++) picture(10000 * US, 6667 * US, 4000 * US, 30);
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	assert(pace[0] == 600 && pace[5] == 600 && out[0] + out[1] + out[2] == 0 && out[6] == 600);
	assert(out[7] == 6667 && out[8] == 4000 && out[9] == 300 && out[10] == 0 && out[11] == 2000);     /* half of the GPU time was others' */
	/* the clock's hand with the same drawing: the old figure falls, the new one does not */
	for (unsigned i = 0; i < 600; i++) picture(10000 * US, 6667 * US, 4000 * US, 30);
	for (unsigned i = 0; i < 40; i++) picture(43000 * US, 7000 * US, 4000 * US, 30);
	for (unsigned i = 0; i < 3; i++) picture(40000 * US, 0, 0, 0);          /* a swap with nothing drawn for it */
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	assert(pace[5] < 535 && out[0] == 43 && out[1] == 0 && out[2] == 0 && out[3] == 2120 && out[6] == 600 && out[10] == 0);
	/* late by the drawing: the GPU's and the processor's; the worst of them, not of those begun late */
	for (unsigned i = 0; i < 10; i++) picture(3000 * US, 30000 * US, 20000 * US, 60);
	for (unsigned i = 0; i < 5; i++) picture(3000 * US, 30000 * US, 5000 * US, 60);
	picture(10000 * US, 90000 * US, 80000 * US, 77);
	picture(200000 * US, 5000 * US, 4000 * US, 2);
	picture(900000 * US, 40000 * US, 40000 * US, 2);        /* the screen at rest before it: counts for nothing */
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	assert(out[0] == 1 && out[1] == 11 && out[2] == 5 && out[4] == 430 && out[5] == 165);
	assert(out[10] >> 48 == 100 && (out[10] >> 32 & 0xffff) == 90 && (out[10] >> 16 & 0xffff) == 80 && (out[10] & 0xffff) == 77);
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	for (unsigned i = 0; i < 16; i++) assert(out[i] == 0);
	/* 19 ms from the page to SwapEnd, 3 of them before the first chain: each is a refresh late, and by the drawing */
	for (unsigned i = 0; i < 100; i++) picture(17333 * US, 16000 * US, 9000 * US, 45, 3000 * US);
	picture(35000 * US, 5000 * US, 4000 * US, 30, 34000 * US);      /* it asked, drew nothing, and went on much later */
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	assert(pace[1] == 101 && out[0] == 1 && out[1] == 0 && out[2] == 100 && out[6] == 300);
	/* boot 175: 19 ms of drawing, and nobody had asked for that picture for 196 ms: not the processor's fault */
	for (unsigned i = 0; i < 5; i++) picture(196000 * US, 19000 * US, 8000 * US, 24);
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	assert(pace[3] == 5 && out[0] == 5 && out[1] == 0 && out[2] == 0 && out[10] == 0);
	/* round 170: a list caught by a finger, and let go: one refresh without a picture each time, and one more in between that has no such
	 * reason; one the GPU was late for has none either, finger or not */
	for (unsigned i = 0; i < 10; i++) {
		for (unsigned k = 0; k < 40; k++) picture(10000 * US, 6667 * US, 4000 * US, 30);
		b2l_fb_finger_ns[1] = now + 3000 * US;
		picture(26667 * US, 6667 * US, 4000 * US, 30);
		for (unsigned k = 0; k < 10; k++) picture(10000 * US, 6667 * US, 4000 * US, 30);
		b2l_fb_finger_ns[0] = now - 10000 * US;         /* it left while the last one was drawn */
		picture(26667 * US, 6667 * US, 4000 * US, 30);
		for (unsigned k = 0; k < 10; k++) picture(10000 * US, 6667 * US, 4000 * US, 30);
		picture(26667 * US, 6667 * US, 4000 * US, 30);
		b2l_fb_finger_ns[1] = now + 1000 * US;
		picture(3000 * US, 30000 * US, 20000 * US, 60);
	}
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	assert(out[0] == 30 && out[1] == 10 && out[13] == 10 && out[12] == 10 && out[14] == 666 && out[15] > pace[5] && out[15] < out[6]);
	b2l_fb_finger_ns[0] = b2l_fb_finger_ns[1] = 0;
	/* round 148: SwapEnd comes before the GPU is done. The figures are the picture's own, to its real end */
	for (unsigned i = 0; i < 600; i++) picture(5000 * US, 11667 * US, 9500 * US, 45, 3000 * US, 9000 * US);
	b2l_fb_pace_snapshot(pace);
	b2l_fb_pace_causes(pace, out);
	assert(pace[0] == 600 && out[6] == 600 && out[7] == 14667 && out[8] == 9500 && out[9] == 450);
	assert(b2l_fb_drawing_gpu == 0 && !b2l_fb_drawing_still);
	/* and who may go on while its pictures are drawn: the process that shows them, once the try has begun */
	assert(!b2l_fb_ahead(66));
	b2l_fb_ahead_on = true;
	assert(b2l_fb_ahead(66) && !b2l_fb_ahead(9) && !b2l_fb_ahead(0));
	puts("what the late pictures were late for PASS");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "late.cpp").write_text(CAUSES)
    subprocess.run(["clang++", "-std=c++17", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"),
                    str(tmp / "late.cpp"), "-o", str(tmp / "late")], check=True)
    print(subprocess.run([str(tmp / "late")], check=True, capture_output=True, text=True).stdout, end="")
mali = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LMali.cpp").read_text(encoding="utf-8")
assert "b2l_fb_pace_asked(proc_selfpid(), b2l_fb_now_ns());\n\t\tfFB->waitSwap(" in fb      # before the wait: it is the picture's too
assert "b2l_fb_pace_queued(job.pid, job.queuedNS)" in mali and "b2l_fb_pace_ran(jobPid, ran);" in mali
log = (ROOT / "xnu-overlay/osfmk/arm64/b2l_persistent_log.c").read_text(encoding="utf-8")
assert '#include "b2l_pace.h"' in fb and "b2l_fb_pace_snapshot(uint64_t out[6])" in fb and "b2l_fb_pace_snapshot(uint64_t out[6])" in log
