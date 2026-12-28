/* SPDX-License-Identifier: MIT-0 */
/*
 * (S10 port: from Scion-Project/scion-kernel, unchanged but for this line; run by tests/test_haptic.py)
 * tools/haptic_request_test.c: drivers/haptic/hakios.haptic_request.h on a computer, under the address and
 * undefined-behaviour sanitizers (tools/haptic-request-test.sh), with limits of its own that no chip has, so that a rule
 * that forgot to ask the limits is seen.
 *
 * What is checked: the cap and the run cut for every kind of number asked for; the strength for every peak between the
 * floor and the cap, rising, to the numbers worked out by hand; the loudest sample, the most negative one included; a tap
 * held for exactly the time a write is worth; silence, a write from the future and a rest starting nothing; a run cut and
 * rested a quarter as long, and never more than four fifths of any window driven while iOS plays without a pause; the driver's own three
 * effects held to a driver's cap and cut.
 */
#include <stdio.h>
#include <string.h>

#include "hakios.haptic_request.h"

static unsigned long checks, failures;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { if (failures++ < 40) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } } while (0)

static const struct haptic_limits lim = {
	.floor = 1500, .cap_default = 7000, .active_us = 11000, .silent_below = 300,
	.run_ms_default = 200, .run_ms_hard = 400, .run_ms_least = 30,
};

static void
test_numbers(void)
{
	static const int16_t loud[] = { 5, -32768, 32767 }, quiet[] = { 3, -9, 4 };
	uint32_t last = 0;

	CHECK(haptic_cap(&lim, 0) == 7000 && haptic_cap(&lim, 1) == 1 && haptic_cap(&lim, 10000) == 10000, "a cap asked for");
	CHECK(haptic_cap(&lim, 10001) == 10000 && haptic_cap(&lim, ~0u) == 10000, "a cap over full");
	CHECK(haptic_run_ms(&lim, 0) == 200 && haptic_run_ms(&lim, 100) == 100, "a run asked for");
	CHECK(haptic_run_ms(&lim, 401) == 400 && haptic_run_ms(&lim, ~0u) == 400 && haptic_run_ms(&lim, 1) == 30, "a run clamped");
	for (uint32_t peak = 0; peak <= 40000; peak++) {
		uint32_t s = haptic_strength(&lim, peak, 7000);
		CHECK(s >= 1500 && s <= 7000 && s >= last, "peak %u: strength %u after %u", peak, s, last);
		last = s;
	}
	CHECK(haptic_strength(&lim, 16384, 7000) == 5000, "half as loud, half as strong");
	CHECK(haptic_strength(&lim, 32768, ~0u) == 10000 && haptic_strength(&lim, 90000, 10000) == 10000, "never over full");
	CHECK(haptic_strength(&lim, 0, 900) == 900, "the cap wins over the floor");
	CHECK(haptic_peak(loud, 3) == 32768 && haptic_peak(loud, 1) == 5 && haptic_peak(quiet, 3) == 9, "the loudest sample");
	CHECK(haptic_peak(loud, 0) == 0, "no samples");
}

static void
test_tap(void)
{
	struct haptic_run r = { 0 };
	uint32_t s = 0;

	CHECK(haptic_step(&lim, &r, 5000, 0, 9000, &s) == HAPTIC_STILL, "never heard");
	CHECK(haptic_step(&lim, &r, 5000, 5001, 9000, &s) == HAPTIC_STILL, "heard in the future");
	CHECK(haptic_step(&lim, &r, 5000, 4000, 300, &s) == HAPTIC_STILL && r.runs == 0, "silence");
	CHECK(haptic_step(&lim, &r, 5000, 5000, 301, &s) == HAPTIC_GO && s == 1500 && r.runs == 1, "a quiet tap at the floor");
	CHECK(haptic_step(&lim, &r, 15999, 5000, 32768, &s) == HAPTIC_GO && s == 7000 && r.runs == 1, "held, at the default cap");
	CHECK(haptic_step(&lim, &r, 16000, 5000, 32768, &s) == HAPTIC_STILL && !r.on && r.cuts == 0, "held no longer");
	CHECK(haptic_step(&lim, &r, 17000, 17000, 32768, &s) == HAPTIC_GO && r.runs == 2, "the next tap, with no rest");
	r.cap = 2000;
	CHECK(haptic_step(&lim, &r, 17001, 17000, 32768, &s) == HAPTIC_GO && s == 2000, "the driver's own cap");
	CHECK(haptic_step(&lim, &r, 16500, 16500, 32768, &s) == HAPTIC_GO, "a clock that went back");
}

/* iOS playing without a pause: every run exactly run_ms, every rest a quarter of it, at each length */
static void
test_cut(void)
{
	static const uint32_t asked[] = { 0, 1, 30, 100, 400, 9999 };

	for (unsigned i = 0; i < sizeof(asked) / sizeof(asked[0]); i++) {
		static uint8_t on[8000];
		struct haptic_run r = { .run_ms = asked[i] };
		uint32_t want = haptic_run_ms(&lim, asked[i]), s = 0, rest = (want + 3) / 4;
		unsigned length = 0;
		int before = HAPTIC_STILL;

		for (unsigned ms = 0; ms < 8000; ms++) {
			uint64_t t = 1000000u + ms * 1000u;
			int now = haptic_step(&lim, &r, t, t, 20000, &s);
			if (now != before && ms > 0) {
				CHECK(length == (before == HAPTIC_GO ? want : rest), "asked for %u ms: %s for %u ms", asked[i], before == HAPTIC_GO ? "a run" : "a rest", length);
				length = 0;
			}
			before = now;
			length++;
			CHECK(length <= want, "asked for %u ms: %u ms and going", asked[i], length);
			on[ms] = now == HAPTIC_GO;
		}
		CHECK(r.cuts >= 8000 / (want + rest) - 1 && r.runs >= r.cuts, "asked for %u ms: %u cuts of %u runs", asked[i], r.cuts, r.runs);
		for (unsigned w = 0; w + want + rest <= 8000; w++) {
			unsigned driven = 0;
			for (unsigned j = w; j < w + want + rest; j++) {
				driven += on[j];
			}
			CHECK(driven <= want, "asked for %u ms: driven %u of %u ms from %u", asked[i], driven, want + rest, w);
		}
	}
}

static void
test_effects(void)
{
	CHECK(HAPTIC_NEFFECTS == 3, "a tap, a click and a buzz");
	for (unsigned i = 0; i < HAPTIC_NEFFECTS; i++) {
		const struct haptic_effect *e = &haptic_effects[i];
		struct haptic_effect free = haptic_effect_limited(&lim, e, 10000, 400), held = haptic_effect_limited(&lim, e, 100, 1);
		struct haptic_effect usual = haptic_effect_limited(&lim, e, 0, 0);
		CHECK(e->strength > 0 && e->strength <= HAPTIC_FULL && e->ms > 0, "%s: %u for %u ms", e->name, e->strength, e->ms);
		CHECK(free.strength == e->strength && free.ms == e->ms && free.name == e->name, "%s: changed with room to spare", e->name);
		CHECK(held.strength == 100 && held.ms == 30, "%s: %u for %u ms past the driver's limits", e->name, held.strength, held.ms);
		CHECK(usual.strength <= 7000 && usual.ms <= 200, "%s: %u for %u ms past the usual limits", e->name, usual.strength, usual.ms);
	}
	CHECK(haptic_effects[0].strength < haptic_effects[1].strength && haptic_effects[2].ms > haptic_effects[1].ms,
	    "a click is harder than a tap, a buzz longer");
}

int
main(void)
{
	test_numbers();
	test_tap();
	test_cut();
	test_effects();
	printf("haptic_request_test: %lu checks, %lu failed\n", checks, failures);
	return failures != 0;
}
