/* SPDX-License-Identifier: BSD-2-Clause
 * b2l_haptic_shape.h (round 171): what the motor does, 2 ms after 2 ms, for the things iOS plays. */
#include <stdio.h>
#include <string.h>
#include "b2l_haptic_shape.h"
static unsigned failures;
#define CHECK(c, ...) do { if (!(c)) { if (failures++ < 20) { printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static const struct haptic_limits lim = { .floor = 3000, .cap_default = 6000, .active_us = 30000, .silent_below = 256,
    .run_ms_default = 2000, .run_ms_hard = 5000, .run_ms_least = 20 };
static struct b2l_shape s;
static struct haptic_run run;
#define STEPS 4000
static int32_t did[STEPS];
/* `ms` of a waveform, a write every `cycle` frames, each late by up to `late` us; from the start of the run */
static int16_t wave[STEPS * 96];
static void feel(unsigned frames, unsigned cycle, unsigned late, uint64_t start)
{
	unsigned written = 0, n = 0;

	memset(&s, 0, sizeof(s)); memset(&run, 0, sizeof(run));
	for (unsigned step = 0; step < STEPS; step++) {
		const uint64_t now = start + step * 2000u + 700;

		while (written < frames && start + (uint64_t)written * 1000 / 48 + (n % 3 ? late : 0) <= now) {
			unsigned k = frames - written < cycle ? frames - written : cycle, done = 0;
			while (done < k) {              /* as the device takes it: 256 at a time */
				const unsigned part = k - done < 256 ? k - done : 256;
				(void)b2l_shape_put(&s, &lim, now, wave + written + done, part);
				done += part;
			}
			written += k; n++;
		}
		did[step] = b2l_shape_step(&s, &lim, &run, now);
	}
}
static void silence(void) { memset(wave, 0, sizeof(wave)); }
/* a square note of `hz`, `loud`, for `ms` from `from` */
static void note(unsigned from, unsigned ms, unsigned hz, int loud)
{
	for (unsigned i = 0; i < ms * 48; i++) wave[from * 48 + i] = (int16_t)(i * hz * 2 / 48000 % 2 ? -loud : loud);
}
static unsigned count(int sign) { unsigned n = 0; for (unsigned i = 0; i < STEPS; i++) n += sign > 0 ? did[i] > 0 : did[i] < 0; return n; }
static unsigned runs(void) { unsigned n = 0; for (unsigned i = 0; i < STEPS; i++) n += did[i] > 0 && (i == 0 || did[i - 1] <= 0); return n; }

int main(void)
{
	static const unsigned cycles[] = { 96, 480, 512, 1024, 4096 };

	for (unsigned c = 0; c < 5; c++) {
		for (unsigned odd = 0; odd < 3; odd++) {
			const uint64_t at = 7000000 + odd * 650;
			/* nothing: still */
			silence(); feel(48000, cycles[c], 0, at);
			CHECK(!count(1) && !count(-1), "silence felt");
			/* a click of 10 ms: about that, then held back for less than that, at the same strength */
			silence(); note(100, 10, 200, 20000); feel(48000, cycles[c], 0, at);
			CHECK(runs() == 1 && count(1) >= 5 && count(1) <= 8, "a click of 10 ms: %u ms (cycle %u)", 2 * count(1), cycles[c]);
			CHECK(count(-1) >= 3 && count(-1) <= 4, "held back for %u ms", 2 * count(-1));
			for (unsigned i = 1; i < STEPS; i++) if (did[i] < 0) CHECK(did[i - 1] == -did[i] || did[i - 1] == did[i], "not after the run, or stronger");
			/* a very short one is held back for less */
			silence(); note(100, 4, 250, 20000); feel(48000, cycles[c], 0, at);
			CHECK(runs() == 1 && count(-1) * 10 <= count(1) * 6 + 10, "%u ms held back for %u", 2 * count(1), 2 * count(-1));
			/* two, 40 ms apart: two (they were one buzz of 80) */
			silence(); note(100, 10, 200, 20000); note(140, 10, 200, 20000); feel(48000, cycles[c], 0, at);
			CHECK(runs() == 2 && count(1) <= 16, "two clicks: %u, %u ms", runs(), 2 * count(1));
			/* a low note, whose waveform crosses zero for long: no holes in it */
			silence(); note(50, 300, 90, 12000); feel(48000, cycles[c], 4000, at);
			CHECK(runs() == 1 && count(1) >= 149 && count(1) <= 154, "300 ms of 90 Hz in %u runs, %u ms (cycle %u)", runs(), 2 * count(1), cycles[c]);
			/* a slow one that rises and falls: as strong all along */
			silence();
			for (unsigned i = 0; i < 200 * 48; i++) { const int k = (int)(i % 800); wave[4800 + i] = (int16_t)((k < 200 ? k : k < 600 ? 400 - k : k - 800) * 90); }
			feel(48000, cycles[c], 0, at);
			{ int32_t m = 6000; unsigned first = 0; while (did[first] <= 0) first++; for (unsigned i = first + 4; i < first + 90; i++) m = did[i] < m ? did[i] : m; CHECK(m >= 3600, "60 Hz: down to %d of 5490", m); }
			/* a tap that dies away: its tail is not felt */
			silence();
			for (unsigned k = 0; k < 60; k++) note(100 + 4 * k, 4, 250, 30000 >> (k / 3 > 14 ? 14 : k / 3));
			feel(48000, cycles[c], 0, at);
			CHECK(runs() == 1 && count(1) >= 18 && count(1) <= 32, "a dying tap: %u ms in %u runs", 2 * count(1), runs());
			/* strengths: in proportion, at the floor, at the cap */
			silence(); note(100, 50, 200, 32767); feel(48000, cycles[c], 0, at); { int32_t m = 0; for (unsigned i = 0; i < STEPS; i++) m = did[i] > m ? did[i] : m; CHECK(m == 6000, "the cap: %d", m); }
			silence(); note(100, 50, 200, 16384); feel(48000, cycles[c], 0, at); { int32_t m = 0; for (unsigned i = 0; i < STEPS; i++) m = did[i] > m ? did[i] : m; CHECK(m == 5000, "half: %d", m); }
			silence(); note(100, 50, 200, 300); feel(48000, cycles[c], 0, at); { int32_t m = 0; for (unsigned i = 0; i < STEPS; i++) m = did[i] > m ? did[i] : m; CHECK(m == 3000, "the floor: %d", m); }
		}
	}
	/* seven seconds without a pause: two on, half of one off */
	silence(); note(0, 7000, 170, 20000); feel(7000 * 48, 512, 3000, 9000000);
	CHECK(run.cuts >= 2 && run.cuts <= 3 && runs() == 3 && count(1) >= 2990 && count(1) <= 3010, "seven seconds: %u cuts, %u ms", run.cuts, 2 * count(1));
	/* the count of windows going round zero, a clock that goes back, a write far too long: nothing out of place, and all of it ends */
	silence(); note(100, 10, 200, 20000); feel(48000, 512, 0, 2000ull * 0xffffffffull - 150000);
	CHECK(runs() == 1 && count(1) <= 8, "round zero: %u runs", runs());
	memset(&s, 0, sizeof(s)); memset(&run, 0, sizeof(run)); note(0, 4000, 200, 20000);
	(void)b2l_shape_put(&s, &lim, 50000000, wave, 4000 * 48);
	unsigned on = 0; uint64_t t = 50000000;
	while (b2l_shape_more(&s, t)) { on += b2l_shape_step(&s, &lim, &run, t) > 0; t += 2000; CHECK(t < 51000000, "never ends"); if (t >= 51000000) break; }
	CHECK(on >= 115 && on <= 128, "a write of four seconds: %u ms of it", 2 * on);
	/* a tap, and silence written on and on: it is over with the tap. A faint one half a second later is felt, though nobody looked meanwhile */
	memset(&s, 0, sizeof(s)); memset(&run, 0, sizeof(run)); silence(); note(0, 10, 200, 32000); note(500, 10, 200, 2000);
	unsigned steps = 0; on = 0;
	for (unsigned w = 0; w < 1000; w++) {
		const uint64_t now = 60000000 + w * 2000u;
		(void)b2l_shape_put(&s, &lim, now, wave + w * 96, 96);
		if (b2l_shape_more(&s, now)) { steps++; on += b2l_shape_step(&s, &lim, &run, now) > 0; }
	}
	CHECK(run.runs == 2 && on >= 10 && on <= 16 && steps <= 36, "two taps in two seconds of writes: %u runs, %u ms, %u steps", run.runs, 2 * on, steps);
	(void)b2l_shape_put(&s, &lim, 40000000, wave, 480); CHECK(b2l_shape_step(&s, &lim, &run, 40010000) >= 0, "a clock that went back");
	printf("the shape of what is felt: %u failed\n", failures);
	return failures != 0;
}
