/* SPDX-License-Identifier: MIT-0 */
/*
 * (S10 port: from Scion-Project/scion-kernel; the most the motor is driven is 75 % here, the S10's, not 70 %; run by
 * tests/test_haptic.py)
 * tools/max77705_haptic_test.c: drivers/haptic/max77705/hakios.max77705_haptic.h on a computer, under the address and
 * undefined-behaviour sanitizers (tools/max77705-haptic-test.sh). The rules of the Galaxy S9's vibration motor on iOS 27
 * (the fork's bsd/dev/starlte_haptic.c, haptics=1).
 *
 * What is checked:
 *   - the allow-list, exhaustively: of every 7-bit address, every register and every mask, only MAINCTRL1 bit 7 and
 *     MCONFIG bits 7, 6 and 1 of the top block (0x66) may be changed; nothing at the charger (0x69), the fuel gauge (0x36)
 *     or the USB-C switch (0x25), nothing else at 0x66 (MCONFIG bit 5, the internal PWM, included);
 *   - the write helper on a pretend bus that records every access: a change off the list is refused with NO access at all
 *     (not even a read), for every register of the charger, the gauge and the switch and every other one; a change on the
 *     list reads, writes the other bits as read, reads back; a register already as wanted is not written; a read-back that
 *     differs and a bus error are reported;
 *   - the strength: within the floor and the cap for every peak, the cap never above Samsung's maximum whatever haptics_max=
 *     says, rising with the peak; a spread of quiet to loud peaks within the floor and the default cap;
 *   - the PWM: for every period from the least usable to 100000 ticks and every strength up to twice the maximum, the duty
 *     between 50 % and 75 % (to a tick), 50 % at strength 0; a period too coarse refused;
 *   - when the motor runs: a tap holds it for 30 ms and no longer; silence and a quiet waveform do not start it; a time going
 *     backwards does not; iOS playing without a pause for 20 s: no run longer than the cut, a rest after each cut as long
 *     as the run, at most half of any 2 s window driven; haptics_ms= clamped to 20-1000 ms.
 */
#include <stdio.h>
#include <string.h>

#include "hakios.max77705_haptic.h"

static unsigned long checks, failures;

#define CHECK(cond, ...) do { checks++; if (!(cond)) { if (failures++ < 60) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
	printf(__VA_ARGS__); printf("\n"); } } } while (0)

/* ---- a pretend bus: 128 addresses of 256 registers, every access counted ---- */

struct fake {
	uint8_t regs[128][256];
	unsigned reads, writes;
	int fail_read_at, fail_write;   /* the n-th read fails (1-based; 0 never); every write fails */
	int stuck;                      /* writes are dropped (the register keeps its value) */
};

static int
fake_read(void *ctx, uint8_t addr, uint8_t reg, uint8_t *v)
{
	struct fake *f = ctx;

	f->reads++;
	if (f->fail_read_at != 0 && (int)f->reads == f->fail_read_at) {
		return -1;
	}
	*v = f->regs[addr & 0x7f][reg];
	return 0;
}

static int
fake_write(void *ctx, uint8_t addr, uint8_t reg, uint8_t v)
{
	struct fake *f = ctx;

	f->writes++;
	if (f->fail_write) {
		return -1;
	}
	if (!f->stuck) {
		f->regs[addr & 0x7f][reg] = v;
	}
	return 0;
}

static void
fake_init(struct fake *f, struct max77705_haptic_bus *bus)
{
	memset(f, 0, sizeof(*f));
	for (int a = 0; a < 128; a++) {
		for (int r = 0; r < 256; r++) {
			f->regs[a][r] = (uint8_t)(a * 7 + r * 13 + 1);
		}
	}
	bus->ctx = f;
	bus->read = fake_read;
	bus->write = fake_write;
}

static bool
allowed_by_hand(unsigned addr, unsigned reg, unsigned mask)
{
	if (mask == 0 || addr != 0x66) {
		return false;
	}
	return (reg == 0x02 && (mask & ~0x80u) == 0) || (reg == 0x10 && (mask & ~0xC2u) == 0);
}

static void
test_allow_list(void)
{
	unsigned yes = 0;

	for (unsigned addr = 0; addr < 128; addr++) {
		for (unsigned reg = 0; reg < 256; reg++) {
			for (unsigned mask = 0; mask < 256; mask++) {
				bool may = max77705_haptic_may_write((uint8_t)addr, (uint8_t)reg, (uint8_t)mask);

				yes += may;
				CHECK(may == allowed_by_hand(addr, reg, mask), "addr %#x reg %#x mask %#x: %d", addr, reg, mask, may);
				if (addr == MAX77705_CHARGER || addr == MAX77705_GAUGE || addr == MAX77705_MUIC) {
					CHECK(!may, "a write to the charger, gauge or switch (%#x reg %#x) allowed", addr, reg);
				}
			}
		}
	}
	CHECK(yes == 1 + 7, "%u (address, register, mask) allowed, want 8 (bit 7 of MAINCTRL1; 7 subsets of MCONFIG 0xC2)", yes);
	CHECK(!max77705_haptic_may_write(0x66, 0x10, 0x20), "MCONFIG bit 5 (the internal PWM) allowed");
	CHECK(!max77705_haptic_may_write(0x66, 0x02, 0x7f), "MAINCTRL1's other bits allowed");
}

static void
test_write_helper(void)
{
	struct max77705_haptic_bus bus;
	struct fake f;
	uint8_t was, now;
	int r;

	/* a write outside the list: refused, and the bus not touched at all */
	{
		static const uint8_t charger[] = { 0xB7, 0xB9, 0xBB, 0xBD, 0xC0 };      /* CNFG_00, _02, _04, _06, _09 */

		for (unsigned i = 0; i < sizeof(charger); i++) {
			fake_init(&f, &bus);
			r = max77705_haptic_set_bits(&bus, MAX77705_CHARGER, charger[i], 0xff, 0x00, &was, &now);
			CHECK(r == MAX77705_HAPTIC_REFUSED && f.reads == 0 && f.writes == 0,
			    "charger reg %#x: result %d, %u reads, %u writes", charger[i], r, f.reads, f.writes);
		}
	}
	fake_init(&f, &bus);
	for (unsigned addr = 0; addr < 128; addr++) {
		for (unsigned reg = 0; reg < 256; reg++) {
			uint8_t masks[] = { 0x01, 0x20, 0x80, 0xC2, 0xff };

			for (unsigned m = 0; m < sizeof(masks); m++) {
				if (allowed_by_hand(addr, reg, masks[m])) {
					continue;
				}
				f.reads = f.writes = 0;
				r = max77705_haptic_set_bits(&bus, (uint8_t)addr, (uint8_t)reg, masks[m], 0xff, NULL, NULL);
				CHECK(r == MAX77705_HAPTIC_REFUSED && f.reads == 0 && f.writes == 0,
				    "addr %#x reg %#x mask %#x: result %d, %u reads, %u writes", addr, reg, masks[m], r, f.reads, f.writes);
			}
		}
	}

	/* on the list: read, the other bits kept, written, read back */
	fake_init(&f, &bus);
	f.regs[0x66][0x10] = 0x35;
	r = max77705_haptic_set_bits(&bus, 0x66, 0x10, 0xC2, 0x82, &was, &now);
	CHECK(r == MAX77705_HAPTIC_OK && was == 0x35 && now == ((0x35 & ~0xC2) | 0x82) && f.reads == 2 && f.writes == 1,
	    "MCONFIG: result %d, %#x -> %#x, %u reads, %u writes", r, was, now, f.reads, f.writes);
	CHECK(f.regs[0x69][0xB7] == (uint8_t)(0x69 * 7 + 0xB7 * 13 + 1), "the charger's CNFG_00 changed");

	/* already as wanted: not written */
	fake_init(&f, &bus);
	f.regs[0x66][0x02] = 0x81;
	r = max77705_haptic_set_bits(&bus, 0x66, 0x02, 0x80, 0x80, &was, &now);
	CHECK(r == MAX77705_HAPTIC_OK && f.writes == 0 && now == 0x81, "MAINCTRL1 already set: %d, %u writes", r, f.writes);

	/* the write does not take */
	fake_init(&f, &bus);
	f.stuck = 1;
	f.regs[0x66][0x10] = 0x00;
	r = max77705_haptic_set_bits(&bus, 0x66, 0x10, 0xC0, 0xC0, &was, &now);
	CHECK(r == MAX77705_HAPTIC_READBACK && now == 0x00, "a write that does not read back: %d", r);

	/* bus errors */
	fake_init(&f, &bus);
	f.fail_read_at = 1;
	CHECK(max77705_haptic_set_bits(&bus, 0x66, 0x10, 0xC0, 0xC0, NULL, NULL) == MAX77705_HAPTIC_BUS && f.writes == 0,
	    "the first read failing: no write");
	fake_init(&f, &bus);
	f.fail_write = 1;
	CHECK(max77705_haptic_set_bits(&bus, 0x66, 0x10, 0xC0, 0xC0, NULL, NULL) == MAX77705_HAPTIC_BUS, "the write failing");
	fake_init(&f, &bus);
	f.fail_read_at = 2;
	f.regs[0x66][0x10] = 0x00;
	CHECK(max77705_haptic_set_bits(&bus, 0x66, 0x10, 0xC0, 0xC0, NULL, NULL) == MAX77705_HAPTIC_BUS, "the read-back failing");
}

static void
test_strength(void)
{
	static const uint32_t caps[] = { 0, 1, 1000, 2999, 3000, 6000, 10000, 10001, 20000, 0xffffffffu };
	/* a spread of peaks, quiet to loud (made up for the test, not recorded) */
	static const uint32_t seen[] = { 138, 674, 906, 1181, 1847, 2072, 2355, 3022, 3485, 4318, 7654, 8780 };

	CHECK(max77705_haptic_cap(0) == MAX77705_HAPTIC_CAP_DEFAULT, "the default cap");
	for (unsigned c = 0; c < sizeof(caps) / sizeof(caps[0]); c++) {
		uint32_t cap = max77705_haptic_cap(caps[c]), last = 0;

		CHECK(cap <= MAX77705_HAPTIC_FULL && cap > 0, "haptics_max=%u kept as %u", caps[c], cap);
		for (uint32_t peak = 0; peak <= 70000; peak += 7) {
			uint32_t s = max77705_haptic_strength(peak, cap);

			CHECK(s <= cap && s <= MAX77705_HAPTIC_FULL, "peak %u cap %u: %u", peak, cap, s);
			CHECK(s >= (cap < MAX77705_HAPTIC_FLOOR ? cap : MAX77705_HAPTIC_FLOOR), "peak %u cap %u: %u under the floor",
			    peak, cap, s);
			CHECK(s >= last, "peak %u cap %u: %u after %u (not rising)", peak, cap, s, last);
			last = s;
		}
	}
	for (unsigned i = 0; i < sizeof(seen) / sizeof(seen[0]); i++) {
		uint32_t s = max77705_haptic_strength(seen[i], max77705_haptic_cap(0));

		CHECK(s >= MAX77705_HAPTIC_FLOOR && s <= MAX77705_HAPTIC_CAP_DEFAULT, "seen peak %u: %u", seen[i], s);
	}
	CHECK(max77705_haptic_strength(32768, 0xffffffffu) == MAX77705_HAPTIC_FULL, "the loudest at the largest cap");
	{
		int16_t w[] = { 0, -32768, 5, 32767, -3 };

		CHECK(max77705_haptic_peak(w, 5) == 32768, "the peak of -32768");
		CHECK(max77705_haptic_peak(w, 1) == 0, "the peak of silence");
	}
}

static void
test_pwm(void)
{
	uint32_t a, b;

	CHECK(!max77705_haptic_pwm(5000, MAX77705_HAPTIC_MIN_COUNT - 1, &a, &b), "a period too coarse taken");
	CHECK(max77705_haptic_count(26000000) == 1270, "the period at 26 MHz: %u ticks", max77705_haptic_count(26000000));
	for (uint32_t count = MAX77705_HAPTIC_MIN_COUNT; count <= 100000; count = count < 2000 ? count + 1 : count + 97) {
		for (uint32_t s = 0; s <= 2 * MAX77705_HAPTIC_FULL; s += 250) {
			uint32_t duty_ticks;

			CHECK(max77705_haptic_pwm(s, count, &a, &b), "count %u refused", count);
			CHECK(a == count - 1 && b < count, "count %u strength %u: TCNTB %u TCMPB %u", count, s, a, b);
			duty_ticks = count - 1 - b;
			/* 75 % at most, to a tick */
			CHECK((uint64_t)duty_ticks * 100 <= (uint64_t)count * 75 + 100, "count %u strength %u: duty %u of %u ticks",
			    count, s, duty_ticks, count);
			CHECK((uint64_t)duty_ticks * 100 + 100 >= (uint64_t)count * 50, "count %u strength %u: duty %u under 50 %%",
			    count, s, duty_ticks);
			if (s == 0) {
				CHECK(duty_ticks * 2 <= count + 2 && duty_ticks * 2 + 2 >= count, "count %u: strength 0 not 50 %%", count);
			}
		}
	}
}

static void
test_runs(void)
{
	struct max77705_haptic_state st;
	uint32_t strength = 0;

	CHECK(max77705_haptic_run_ms(0) == MAX77705_HAPTIC_RUN_MS_DEFAULT, "the default run");
	CHECK(max77705_haptic_run_ms(5000) == MAX77705_HAPTIC_RUN_MS_HARD, "haptics_ms=5000 not cut to 1000");
	CHECK(max77705_haptic_run_ms(1) == MAX77705_HAPTIC_RUN_MS_LEAST, "haptics_ms=1 not raised to 20");

	/* a tap: one write at t=1000000 us; the motor runs until 30 ms after it, not longer */
	memset(&st, 0, sizeof(st));
	{
		uint64_t heard = 1000000, last_on = 0;

		for (uint64_t t = 1000000; t < 1100000; t += 500) {
			if (max77705_haptic_step(&st, t, heard, 4000, &strength) == MAX77705_HAPTIC_GO) {
				last_on = t;
			}
		}
		CHECK(last_on >= heard + 29000 && last_on < heard + MAX77705_HAPTIC_ACTIVE_US, "a tap held until %llu",
		    (unsigned long long)(last_on - heard));
		CHECK(st.runs == 1 && st.cuts == 0, "a tap: %u runs %u cuts", st.runs, st.cuts);
	}
	/* never heard, silence, a quiet waveform, a time from the future */
	memset(&st, 0, sizeof(st));
	CHECK(max77705_haptic_step(&st, 5000, 0, 30000, &strength) == MAX77705_HAPTIC_STILL, "never heard: GO");
	CHECK(max77705_haptic_step(&st, 5000, 4000, MAX77705_HAPTIC_SILENT_BELOW, &strength) == MAX77705_HAPTIC_STILL,
	    "a quiet waveform: GO");
	CHECK(max77705_haptic_step(&st, 5000, 6000, 30000, &strength) == MAX77705_HAPTIC_STILL, "heard in the future: GO");

	/* iOS playing without a pause for 20 s, at every cap and run length */
	{
		static const uint32_t runs[] = { 0, 20, 100, 1000, 5000 };

		for (unsigned r = 0; r < sizeof(runs) / sizeof(runs[0]); r++) {
			uint32_t run_ms = max77705_haptic_run_ms(runs[r]);
			static uint8_t on[20000];
			uint64_t since = 0, longest = 0;
			bool was_on = false;

			memset(&st, 0, sizeof(st));
			st.run_ms = runs[r];
			st.cap = 20000;
			for (uint64_t ms = 0; ms < 20000; ms++) {
				uint64_t t = 1000000 + ms * 1000;
				int a = max77705_haptic_step(&st, t, t, 32768, &strength);

				on[ms] = a == MAX77705_HAPTIC_GO;
				if (on[ms]) {
					CHECK(strength <= MAX77705_HAPTIC_FULL, "strength %u", strength);
					if (!was_on) {
						since = ms;
					}
					longest = ms - since + 1 > longest ? ms - since + 1 : longest;
				}
				was_on = on[ms];
			}
			CHECK(longest <= run_ms, "haptics_ms=%u: a run of %llu ms", runs[r], (unsigned long long)longest);
			CHECK(st.cuts > 0, "haptics_ms=%u: never cut", runs[r]);
			for (unsigned w = 0; w + 2000 <= 20000; w += 100) {
				unsigned driven = 0;

				for (unsigned i = w; i < w + 2000; i++) {
					driven += on[i];
				}
				CHECK(driven <= 1000 + run_ms, "haptics_ms=%u: %u ms of 2000 driven from %u ms", runs[r], driven, w);
			}
		}
	}
}

int
main(void)
{
	test_allow_list();
	test_write_helper();
	test_strength();
	test_pwm();
	test_runs();
	printf("max77705_haptic_test: %lu checks, %lu failed\n", checks, failures);
	return failures != 0;
}
