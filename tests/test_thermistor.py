#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 136: the battery's thermistor. The actual b2l_thermistor.h against a played converter, and the
driver's wiring: the clock gate put back, the first read said before it is made, nothing given to iOS that
does not agree with what Android last measured."""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / 'xnu-overlay/iokit/Kernel/arm'
driver = (HEADER_DIR / 'B2LBattery.cpp').read_text(encoding='utf-8')
header = (HEADER_DIR / 'b2l_thermistor.h').read_text(encoding='utf-8')

# The driver: mapped only when asked, read late, the gate restored, the first read announced first.
assert '#include "b2l_thermistor.h"' in driver
assert 'PE_parse_boot_argn("b2l_batt_adc", &thermMode, sizeof(thermMode));' in driver
assert re.search(r'thermMode = 1;\s*PE_parse_boot_argn', driver)
assert 'if (thermMode != 0) {\n\t\tadcMap = mapPage(B2L_ADC_PHYS);\n\t\tgateMap = mapPage(B2L_ADC_GATE_PAGE);' in driver
assert 'if (adc != NULL && gate != NULL && qch != NULL && !thermWatch.off && uptimeUS() >= B2L_BAT_THERM_AFTER_US) {' in driver
assert 'qchMap = mapPage(B2L_ADC_QCH_PAGE);' in driver
body = driver[driver.index('B2LBattery::thermistor(struct b2l_battery_state *s)'):]
body = body[:body.index('/* The last plausible battery temperature')]
planned, said, opened, read, closed = (body.index(x) for x in (
    'const bool change = b2l_adc_clock_plan(&words4, now);', 'reading the converter for the first time',
    '*word[i] = words4.opened[i];', 'b2l_therm_read(&io, k, &got[k]);', '*word[i] = words4.was[i];'))
assert planned < said < opened < read < closed
# every write of a clock word is one of those two, each only where the word has to change; put back last word first
assert len(re.findall(r'\*word\[i\] = ', body)) == 2 and body.count('if (words4.opened[i] != words4.was[i]) {') == 2
assert 'for (unsigned i = B2L_ADC_CLOCK_WORDS; i-- > 0;) {' in body[read:closed]
assert '(volatile uint32_t *)(gate + B2L_ADC_GATE_OFF), (volatile uint32_t *)(gate + B2L_ADC_GATE2_OFF),' in body
assert '(volatile uint32_t *)(qch + B2L_ADC_QCH_OFF), (volatile uint32_t *)(qch + B2L_ADC_QCH2_OFF),' in body
assert 'if (thermWatch.trusted && thermHave) {\n\t\ts->temp_centi_c = thermLast;\n\t\ts->temp_valid = true;' in body
assert 'b2l_therm_trust(&thermWatch, thermMode, b, s->temp_valid, s->temp_centi_c)' in body
# No address of the gate or of the converter other than the stock ones.
assert '0x15C40000ull' in header and '0x15C02000ull' in header and 'B2L_ADC_GATE_OFF        0x004u' in header
assert 'B2L_ADC_GATE2_OFF       0x008u' in header and '0x15C03000ull' in header
assert 'B2L_ADC_QCH_OFF         0x008u' in header and 'B2L_ADC_QCH2_OFF        0x00Cu' in header

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_thermistor.h"

/* The played converter: a conversion ends `takes` microseconds after its start (never when `stuck`). */
static uint32_t reg[0x20];
static unsigned takes = 30, clock_us, started_at, n_values, next_value, writes, waits;
static int values[64];
static bool running, stuck, flag_on;
static char trace[4096];

static uint32_t rd(void *ctx, unsigned off)
{
	assert(ctx == (void *)reg && off < 0x20 && (off & 3) == 0);
	if (running && !stuck && clock_us - started_at >= takes) {
		running = false;
		reg[B2L_ADC_INT_ST] |= reg[B2L_ADC_INT_EN] & 1u;
		assert(next_value < n_values);
		reg[B2L_ADC_DAT] = (uint32_t)values[next_value++] | (flag_on ? B2L_ADC_DAT_FLAG : 0);
	}
	return reg[off];
}

static void wr(void *ctx, unsigned off, uint32_t v)
{
	assert(ctx == (void *)reg && off < 0x20 && (off & 3) == 0);
	writes++;
	if (strlen(trace) < sizeof(trace) - 40) {
		snprintf(trace + strlen(trace), 40, "%x=%x ", off, v);
	}
	if (off == B2L_ADC_INT_ST) {
		reg[off] &= ~v;
		return;
	}
	if (off == B2L_ADC_CON1 && (v & B2L_ADC_CON1_RESET)) {
		reg[B2L_ADC_CON2] = reg[B2L_ADC_DAT] = reg[B2L_ADC_INT_EN] = reg[B2L_ADC_INT_ST] = 0;
		running = false;
	}
	if (off == B2L_ADC_CON1 && (v & B2L_ADC_CON1_START)) {
		assert(v & B2L_ADC_CON1_RUN);
		assert((reg[B2L_ADC_CON2] & B2L_ADC_CON2_TIME) == B2L_ADC_CON2_TIME_6 && (reg[B2L_ADC_INT_EN] & 1u));
		running = true;
		started_at = clock_us;
		v &= ~B2L_ADC_CON1_START;
	}
	reg[off] = v;
}

static void wait_us(void *ctx, unsigned us)
{
	assert(ctx == (void *)reg);
	clock_us += us;
	waits++;
}

static const struct b2l_adc_io io = { rd, wr, wait_us, reg };

static void play(const int *v, unsigned n)
{
	memcpy(values, v, n * sizeof(v[0]));
	n_values = n;
	next_value = 0;
	trace[0] = 0;
}

int main(void)
{
	int c = 0;

	/* The gate: who decides, and what lets the clock pass. */
	assert(b2l_adc_gate_open(B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_PASS | 0x7u) == (B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_PASS | 0x7u));
	assert(b2l_adc_gate_open(B2L_ADC_GATE_MANUAL | 0x7u) == (B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_PASS | 0x7u));
	assert(b2l_adc_gate_open(B2L_ADC_GATE_AUTO | B2L_ADC_GATE_PASS) == B2L_ADC_GATE_PASS);
	assert(b2l_adc_gate_open(B2L_ADC_GATE_AUTO) == 0 && b2l_adc_gate_open(0x3u) == 0x3u);
	assert(b2l_adc_gate_open(B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_AUTO) == (B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_AUTO | B2L_ADC_GATE_PASS));
	{
		/* The four words: nothing to write when all let the clock pass; else each as a reading needs it. */
		struct b2l_adc_clock c;
		const uint32_t open_words[4] = { B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_PASS, 0, 0x10003u, 0x3u };
		const uint32_t shut[4] = { B2L_ADC_GATE_MANUAL, B2L_ADC_GATE_AUTO | B2L_ADC_GATE_PASS, 0x10000u, 0x1u };
		assert(!b2l_adc_clock_plan(&c, open_words) && !memcmp(c.was, c.opened, sizeof(c.was)));
		assert(b2l_adc_clock_plan(&c, shut) && !memcmp(c.was, shut, sizeof(shut)));
		assert(c.opened[0] == (B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_PASS) && c.opened[1] == B2L_ADC_GATE_PASS);
		assert(c.opened[2] == 0x10003u && c.opened[3] == 0x3u);
		const uint32_t one[4] = { B2L_ADC_GATE_MANUAL | B2L_ADC_GATE_PASS, 0, 0x3u, 0x2u };
		assert(b2l_adc_clock_plan(&c, one) && c.opened[3] == 0x3u && c.opened[2] == c.was[2]);
	}

	/* The tables: the stock points, between them, their ends, a short and no thermistor. */
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 1828, &c) && c == 3000);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 2058, &c) && c == 2500);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 1943, &c) && c == 2750);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 1224, &c) && c == 4500);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 3153, &c) && c == 0);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 3237, &c) && c == -250);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 328, &c) && c == 9000);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 100, &c) && c == 9000);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 3689, &c) && c == -2000);
	assert(b2l_therm_centi(B2L_THERM_BATTERY, 3950, &c) && c == -2000);
	assert(!b2l_therm_centi(B2L_THERM_BATTERY, 99, &c) && !b2l_therm_centi(B2L_THERM_BATTERY, 3951, &c));
	assert(!b2l_therm_centi(B2L_THERM_BATTERY, 0, &c) && !b2l_therm_centi(B2L_THERM_BATTERY, 4095, &c));
	assert(!b2l_therm_centi(B2L_THERM_KINDS, 2000, &c));
	assert(b2l_therm_centi(B2L_THERM_CHARGER, 2011, &c) && c == 2500);
	assert(b2l_therm_centi(B2L_THERM_USB, 2039, &c) && c == 2500);
	assert(b2l_therm_channel[B2L_THERM_BATTERY] == 4 && b2l_therm_channel[B2L_THERM_CHARGER] == 3 &&
	    b2l_therm_channel[B2L_THERM_USB] == 1 && b2l_therm_channel[B2L_THERM_BOARD] == 0);
	/* round 181: what the stock system said on the phone, 26.0 C for a reading of 1906; and the board is asked last */
	assert(b2l_therm_centi(B2L_THERM_BOARD, 1906, &c) && c >= 2590 && c <= 2600 && B2L_THERM_BOARD == B2L_THERM_KINDS - 1);
	for (unsigned k = 0; k < B2L_THERM_KINDS; k++) {
		int last = 9001;
		for (unsigned i = 0; i + 1 < B2L_THERM_POINTS; i++) {
			assert(b2l_therm_adc[k][i] < b2l_therm_adc[k][i + 1]);
		}
		for (unsigned raw = B2L_THERM_RAW_SHORT; raw <= B2L_THERM_RAW_OPEN; raw++) {
			assert(b2l_therm_centi(k, raw, &c) && c <= last && c >= -2000 && c <= 9000);   /* colder as it rises */
			last = c;
		}
		assert(last == -2000);
	}

	/* One conversion: the stock steps, in their order, and the registers left quiet. */
	{
		const int one[] = { 1943 };
		unsigned waited = 0;
		bool flag = true;
		play(one, 1);
		assert(b2l_adc_convert(&io, 4, &waited, &flag) == 1943 && waited == 30 && !flag);
		assert(strcmp(trace, "0=4 0=2 4=60 10=1 4=64 0=3 14=1 4=4 10=0 ") == 0);
		assert(reg[B2L_ADC_INT_EN] == 0 && reg[B2L_ADC_INT_ST] == 0 && (reg[B2L_ADC_CON2] & B2L_ADC_CON2_TIME) == 0);
		flag_on = true;
		play(one, 1);
		assert(b2l_adc_convert(&io, 1, NULL, &flag) == 1943 && flag);       /* bit 31 never reaches the value */
		flag_on = false;
	}
	/* One that never ends: given up after 20 ms, said as such, the registers still left quiet. */
	{
		unsigned waited = 0;
		const unsigned before = clock_us;
		stuck = true;
		play(NULL, 0);
		assert(b2l_adc_convert(&io, 4, &waited, NULL) == -1 && waited == B2L_ADC_WAIT_US && clock_us - before == B2L_ADC_WAIT_US);
		assert(reg[B2L_ADC_INT_EN] == 0 && (reg[B2L_ADC_CON2] & B2L_ADC_CON2_TIME) == 0);
		struct b2l_therm_reading r;
		const unsigned w = writes;
		b2l_therm_read(&io, B2L_THERM_BATTERY, &r);
		assert(!r.converted && !r.steady && !r.valid && r.waited == B2L_ADC_WAIT_US && writes - w == 9);   /* one try only */
		stuck = false;
	}
	/* A reading: five conversions, the highest and the lowest left out. */
	{
		const int five[] = { 1940, 1990, 1943, 1946, 1935 };
		const int apart[] = { 1940, 2001, 1943, 1946, 1940 };
		const int open[] = { 4095, 4094, 4095, 4095, 4093 };
		const int shorted[] = { 3, 0, 2, 5, 1 };
		struct b2l_therm_reading r;
		play(five, 5);
		b2l_therm_read(&io, B2L_THERM_BATTERY, &r);
		assert(r.converted && r.steady && r.valid && r.raw == 1943 && r.lowest == 1935 && r.highest == 1990 && r.centi == 2750);
		assert(r.waited == 30 && next_value == 5);
		assert(strstr(trace, "4=64 ") && !strstr(trace, "4=63 ") && !strstr(trace, "4=61 "));
		play(five, 5);
		b2l_therm_read(&io, B2L_THERM_USB, &r);
		assert(r.valid && strstr(trace, "4=61 ") && !strstr(trace, "4=64 "));
		play(five, 5);
		b2l_therm_read(&io, B2L_THERM_CHARGER, &r);
		assert(r.valid && strstr(trace, "4=63 "));
		play(apart, 5);
		b2l_therm_read(&io, B2L_THERM_BATTERY, &r);
		assert(r.converted && !r.steady && !r.valid && r.lowest == 1940 && r.highest == 2001);
		play(open, 5);
		b2l_therm_read(&io, B2L_THERM_BATTERY, &r);
		assert(r.converted && r.steady && !r.valid && r.raw == 4094);
		play(shorted, 5);
		b2l_therm_read(&io, B2L_THERM_BATTERY, &r);
		assert(r.converted && r.steady && !r.valid);
		b2l_therm_read(&io, B2L_THERM_KINDS, &r);
		assert(!r.converted && !r.valid);
	}
	/* Whether iOS is given it. */
	{
		struct b2l_therm_reading good = { .converted = true, .steady = true, .valid = true, .raw = 1943, .centi = 2750 };
		struct b2l_therm_reading hot = good, none = { .converted = true, .steady = true };
		hot.centi = 4600;
		struct b2l_therm_watch w = { 0 };
		/* It agrees with what Android last measured (23.00 C): trusted, and stays so at any temperature. */
		assert(b2l_therm_trust(&w, 1, &good, true, 2300) && w.decided && w.trusted);
		assert(b2l_therm_trust(&w, 1, &hot, true, 2300));
		assert(!b2l_therm_trust(&w, 1, &none, true, 2300) && w.trusted && !w.off && w.failures == 0);
		/* Exactly 20 C apart still agrees; a hundredth more does not, for the whole boot. */
		w = (struct b2l_therm_watch){ 0 };
		assert(b2l_therm_trust(&w, 1, &good, true, 4750));
		w = (struct b2l_therm_watch){ 0 };
		assert(!b2l_therm_trust(&w, 1, &good, true, 4751) && w.decided && !w.trusted);
		assert(!b2l_therm_trust(&w, 1, &good, true, 2750));
		w = (struct b2l_therm_watch){ 0 };
		assert(!b2l_therm_trust(&w, 1, &good, true, 749) && b2l_therm_trust(&(struct b2l_therm_watch){ 0 }, 1, &good, true, 750));
		/* No register to compare with: not given. */
		w = (struct b2l_therm_watch){ 0 };
		assert(!b2l_therm_trust(&w, 1, &good, false, 2750) && w.decided);
		/* Said only; and given without the comparison. */
		w = (struct b2l_therm_watch){ 0 };
		assert(!b2l_therm_trust(&w, 2, &good, true, 2750) && w.decided && !w.trusted);
		w = (struct b2l_therm_watch){ 0 };
		assert(b2l_therm_trust(&w, 3, &good, false, 0) && w.trusted);
		/* Three that are not readings at the start: the converter is left alone. One good one starts the count again. */
		w = (struct b2l_therm_watch){ 0 };
		assert(!b2l_therm_trust(&w, 1, &none, true, 2300) && !b2l_therm_trust(&w, 1, &none, true, 2300) && !w.off);
		assert(!b2l_therm_trust(&w, 1, &none, true, 2300) && w.off && !w.decided);
		w = (struct b2l_therm_watch){ 0 };
		assert(!b2l_therm_trust(&w, 1, &none, true, 2300) && !b2l_therm_trust(&w, 1, &none, true, 2300));
		assert(b2l_therm_trust(&w, 1, &good, true, 2300) && w.failures == 0 && !w.off);
	}
	puts("Thermistor: the gate, the stock tables, one conversion's steps, five conversions a reading, what iOS is given PASS");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 't.c').write_text(PROGRAM)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(HEADER_DIR), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
