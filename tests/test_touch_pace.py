#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 140: a moving finger told to iOS at even steps (xnu-overlay/iokit/Kernel/arm/b2l_touch_pace.h), against the
panel's reports passed on as the driver finds them: a page scrolled at a constant speed, seen at iOS's frames."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
PROGRAM = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_touch_pace.h"
#include "b2l_touch_bus.h"

static struct b2l_touch_pace p;
static uint64_t now;
static struct { int finger, down, x, y; uint64_t us; } told[70000];
static unsigned count;
static void tell(int finger, int down, int x, int y)
{
	assert(count < sizeof(told) / sizeof(told[0]) && x >= 0 && x <= 4095 && y >= 0 && y <= 4095);
	told[count].finger = finger; told[count].down = down; told[count].x = x; told[count].y = y; told[count].us = now;
	count++;
}
static void begin(unsigned hz) { memset(&p, 0, sizeof(p)); p.hz = hz; count = 0; now = 5000000; }
/* The driver's timer up to `us`. */
static void wait_to(uint64_t us)
{
	while (now < us) {
		uint64_t next = now + b2l_touch_pace_wait(&p, now) + (unsigned)rand() % 60;
		now = next < us ? next : us;
		b2l_touch_pace_step(&p, now, tell);
	}
}

/* 20 s of a finger down the screen at `speed` thousandths of a unit a microsecond, back at the top when it is at the
 * bottom (a new touch); at every frame of iOS the newest position. How many frames in a thousand moved by a quarter
 * more or less than they should, and the lag.
 *
 * `line`: how the driver finds a report. IDEAL, at its first look after the panel's. For the others the interrupt line
 * drops 1.5 ms after the report can be read: BOOT145 asks every 7 ms until it believes the line, which that keeps it
 * from; LEARNED is b2l_touch_line_read (round 141). */
enum { IDEAL, BOOT145, LEARNED };
static unsigned
uneven(unsigned hz, unsigned speed, int line, uint64_t *lag)
{
	unsigned bad = 0, frames = 0;
	uint64_t lags = 0;
	/* iOS's frames begin at any moment of the steps: eight of them, 5 s each */
	for (unsigned phase = 0; phase < 8; phase++) {
		unsigned e = 0;
		uint64_t scan, look, frame;
		begin(hz);
		const uint64_t from = now, end = now + 5000000;
		scan = from; look = from; frame = from + 9000 + phase * 521;
		bool down = false, have = false;
		int before = 0;
		uint64_t pressed = 0, reported = 0, arrived = 0;
		struct b2l_touch_line pin = { 0 };
#define PLACE(us) ((int)(300 + ((us) - pressed) * speed / 1000 / 1000))
		while (now < end) {
			/* the panel's look at the finger, 8.33 ms by its clock */
			while (scan <= now) {
				if (down && PLACE(scan) > 3700) { b2l_touch_pace_report(&p, 0, false, p.t[0].s[0].x, p.t[0].s[0].y, now, tell); down = false; }
				if (!down) { pressed = scan; down = have = true; }
				if (!have || arrived == 0) arrived = scan;
				reported = scan; have = true;
				scan += B2L_TOUCH_SCAN_US;
			}
			/* the driver's: every millisecond at the line, or every 8.6 ms with a read */
			if (now >= look) {
				const bool low = have && now >= arrived + 1500;
				bool ask = true;
				if (line == BOOT145) {
					ask = b2l_touch_line_believed(&pin) ? low : now - pin.last_read_us >= 7000;
					if (ask) pin.last_read_us = now;
				} else if (line == LEARNED) {
					ask = b2l_touch_line_read(&pin, low, true, now);
				}
				if (ask && have) {
					b2l_touch_line_event(&pin, low);
					b2l_touch_pace_report(&p, 0, true, 700, PLACE(reported), now, tell);
					have = false; arrived = 0;
				}
				if (hz == 0) look = now + 8450 + (unsigned)rand() % 400;
			}
			b2l_touch_pace_step(&p, now, tell);
			while (frame <= now) {
				while (e < count && told[e].us <= frame) e++;
				if (e > 0 && told[e - 1].down) {
					const int y = told[e - 1].y, step = y - before, right = (int)(16667ull * speed / 1000000);
					if (frame - pressed > 60000 && frame > pressed) {
						frames++;
						bad += step * 4 > right * 5 || step * 4 < right * 3;
						lags += (uint64_t)(PLACE(frame) - y) * 1000000 / speed;
					}
					before = y;
				}
				frame += 16667;
			}
			now += hz == 0 ? 100 : b2l_touch_pace_wait(&p, now) + (unsigned)rand() % 80;
		}
	}
	assert(frames > 900);
	*lag = lags / frames;
	return bad * 1000 / frames;
}

int main(void)
{
	srand(3);
	/* As before, hz 0: every report, when it comes. */
	begin(0);
	b2l_touch_pace_report(&p, 0, true, 100, 200, now, tell); now += 8000;
	b2l_touch_pace_step(&p, now, tell);
	b2l_touch_pace_report(&p, 0, true, 110, 220, now, tell); now += 8000;
	b2l_touch_pace_report(&p, 0, false, 111, 222, now, tell);
	b2l_touch_pace_report(&p, 0, true, 5, 5, now, tell);
	assert(count == 4 && told[1].x == 110 && told[2].down == 0 && told[2].x == 111 && told[3].down == 1 && told[3].us == now);

	/* A tap: down at once, up at once, one place. */
	begin(240);
	b2l_touch_pace_report(&p, 3, true, 1000, 2000, now, tell); assert(count == 1 && told[0].finger == 3 && told[0].down);
	wait_to(now + 60000); assert(count == 1);
	b2l_touch_pace_report(&p, 3, false, 1000, 2000, now, tell); assert(count == 2 && !told[1].down && told[1].us == now && !b2l_touch_pace_any(&p));
	assert(told[1].x == 1000 && told[1].y == 2000);
	/* A report of a finger that never came down, and a finger past the last one: nothing. */
	b2l_touch_pace_report(&p, 4, false, 1, 1, now, tell); b2l_touch_pace_report(&p, 10, true, 1, 1, now, tell); assert(count == 2);

	/* A swipe: always forward, in steps no longer than the finger's own, told every 4.2 ms, 5 ms behind; it lifts where
	 * it was last told to be, and nothing is told after that. */
	begin(240);
	uint64_t t0 = now;
	b2l_touch_pace_report(&p, 0, true, 500, 1000, now, tell);
	for (unsigned i = 1; i <= 12; i++) { wait_to(t0 + i * 8333); b2l_touch_pace_report(&p, 0, true, 500, 1000 + (int)i * 80, now, tell); }
	wait_to(now + 9300);
	b2l_touch_pace_report(&p, 0, false, 500, 1960, now, tell);
	assert(!told[count - 1].down && told[count - 1].y == told[count - 2].y && told[count - 1].us == now);
	const unsigned swipe = count; wait_to(now + 100000); assert(count == swipe);
	unsigned steady = 0;
	for (unsigned i = 2; i + 1 < count; i++) {
		assert(told[i].down && told[i].y > told[i - 1].y && told[i].y - told[i - 1].y <= 62);
		assert(told[i].us - told[i - 1].us >= 3000 && told[i].us - told[i - 1].us <= 5500);
		const int want = 1000 + (int)((told[i].us - 5000 - t0) * 80 / 8333);
		assert(told[i].y - want <= 2 && want - told[i].y <= 2);
		steady++;
	}
	assert(steady >= 22 && steady <= 26);

	/* A release that brings a new place: the finger is told to get there first, and then to lift there. */
	begin(240);
	b2l_touch_pace_report(&p, 0, true, 500, 1000, now, tell); wait_to(now + 8333);
	b2l_touch_pace_report(&p, 0, true, 500, 1200, now, tell); wait_to(now + 8333);
	b2l_touch_pace_report(&p, 0, false, 500, 1400, now, tell);
	const uint64_t left = now; assert(told[count - 1].down); wait_to(now + 12000);
	assert(!told[count - 1].down && told[count - 1].y == 1400 && told[count - 2].down && told[count - 2].y == 1400);
	assert(told[count - 1].us - left >= 5000 && told[count - 1].us - left < 10000 && !b2l_touch_pace_any(&p));

	/* The same finger pressed again before its release was told: up, then down, at once. */
	begin(240);
	b2l_touch_pace_report(&p, 0, true, 500, 1000, now, tell); wait_to(now + 8333);
	b2l_touch_pace_report(&p, 0, true, 500, 1200, now, tell); wait_to(now + 8333);
	b2l_touch_pace_report(&p, 0, false, 500, 1400, now, tell); now += 500;
	b2l_touch_pace_report(&p, 0, true, 3000, 100, now, tell);
	assert(!told[count - 2].down && told[count - 1].down && told[count - 1].x == 3000 && told[count - 1].us == now);
	wait_to(now + 50000); assert(told[count - 1].x == 3000);

	/* It stops: a little past the last report, then back to it, and no more. */
	begin(240);
	b2l_touch_pace_report(&p, 0, true, 500, 1000, now, tell);
	for (unsigned i = 1; i <= 5; i++) { wait_to(now + 8333); b2l_touch_pace_report(&p, 0, true, 500, 1000 + (int)i * 60, now, tell); }
	wait_to(now + 18000); assert(told[count - 1].y > 1300 && told[count - 1].y <= 1300 + 60 * 4500 / 8333 + 1);
	wait_to(now + 10000); assert(told[count - 1].y == 1300);
	const unsigned stopped = count; wait_to(now + 300000); assert(count == stopped);
	/* and goes on after a rest: from where it was, no leap over the time it rested */
	b2l_touch_pace_report(&p, 0, true, 500, 1360, now, tell);
	wait_to(now + 4500); assert(told[count - 1].y > 1300 && told[count - 1].y < 1360);

	/* The edge of the glass: never past it. */
	begin(240);
	b2l_touch_pace_report(&p, 0, true, 4000, 100, now, tell); wait_to(now + 8333);
	b2l_touch_pace_report(&p, 0, true, 4094, 1, now, tell); wait_to(now + 9500);
	assert(told[count - 1].x == 4095 && told[count - 1].y == 0);

	/* Two fingers, each its own way, and the screen that goes dark lifts both, once. */
	begin(240);
	b2l_touch_pace_report(&p, 0, true, 1000, 1000, now, tell); b2l_touch_pace_report(&p, 1, true, 2000, 3000, now, tell);
	for (int i = 1; i < 10; i++) {
		wait_to(now + 8333);
		b2l_touch_pace_report(&p, 0, true, 1000 - 20 * i, 1000, now, tell); b2l_touch_pace_report(&p, 1, true, 2000 + 20 * i, 3000, now, tell);
	}
	wait_to(now + 3000);
	assert(p.t[0].x < 900 && p.t[1].x > 2100 && p.t[0].x + p.t[1].x == 3000);
	const unsigned dark = count;
	for (unsigned f = 0; f < B2L_TOUCH_TRACKS; f++) (void)b2l_touch_pace_off(&p, f, tell);
	assert(count == dark + 2 && !told[dark].down && told[dark + 1].finger == 1 && !b2l_touch_pace_any(&p));
	wait_to(now + 50000); assert(count == dark + 2);

	/* The scroll: today's way against the even steps, at three speeds. */
	for (unsigned speed = 1000; speed <= 4000; speed *= 2) {
		uint64_t lag0, lag120, lag240, lag145, lagline;
		const unsigned raw = uneven(0, speed, IDEAL, &lag0), even120 = uneven(120, speed, IDEAL, &lag120), even = uneven(240, speed, IDEAL, &lag240);
		printf("%u units a ms: uneven frames in a thousand: as they come %u (%llu us behind), 120 a second %u (%llu), 240 %u (%llu)\n",
		    speed / 1000, raw, (unsigned long long)lag0, even120, (unsigned long long)lag120, even, (unsigned long long)lag240);
		assert(raw >= 80 && even <= raw / 4 && lag240 < lag0 + 1000);
		const unsigned was = uneven(240, speed, BOOT145, &lag145), is = uneven(240, speed, LEARNED, &lagline);
		printf("  with the line as it is: boot 145 %u (%llu), now %u (%llu)\n", was, (unsigned long long)lag145, is, (unsigned long long)lagline);
		assert(was >= 4 * is && is <= 20);
	}
	puts("ok");
	return 0;
}
"""
with tempfile.TemporaryDirectory(prefix='b2l-touch-pace-') as tmp:
    src = pathlib.Path(tmp) / 'pace.c'
    src.write_text(PROGRAM, encoding='utf-8')
    exe = pathlib.Path(tmp) / 'pace'
    subprocess.run(['clang', '-std=c11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'xnu-overlay/iokit/Kernel/arm'), str(src), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True, timeout=120)
print('PASS: a moving finger is told at even steps')
