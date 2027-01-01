/* SPDX-License-Identifier: BSD-2-Clause
 * Round 136: the battery's real temperature.
 *
 * The fuel gauge's Temp register (0x08) is only ever written by Android: the
 * stock phone measures the battery's thermistor with the application
 * processor's own converter and writes the result there. Under iOS nobody
 * wrote it, so the port reported whatever the last Android or recovery had
 * left (23.00 C for a whole boot, 36.80 C for five hours): iOS had no real
 * temperature for the battery, and neither had the torch's heat guard.
 *
 * The facts, from the stock device tree and the open driver of the converter
 * (read for the facts only; no code of theirs is here):
 *   - the converter is at 0x15C40000 (CMGP, always powered), 12 bits;
 *     CON1 0x00 (bit 0 start, bit 1 "not in reset", bit 2 reset),
 *     CON2 0x04 (bits [3:0] the channel, bits [6:4] the conversion time, 6),
 *     DAT 0x08 (bits [11:0] the value), INT_EN 0x10, INT_ST 0x14 (bit 0:
 *     a conversion ended; written 1 to clear);
 *   - one reading: reset, out of reset, the conversion time, the end-of-
 *     conversion bit enabled, the channel, start; wait for the bit (the stock
 *     driver waits up to 100 ms); read; clear; conversion time 0 and the bit
 *     disabled again;
 *   - its bus clock is the gate at CMU_CMGP 0x15C00000 + 0x2004: bit 20 says
 *     who decides (1: bit 21, the clock passes when set; 0: bit 28, automatic
 *     gating, the clock passes always when clear);
 *   - the stock kernel's clock of the converter is two such gates, +0x2004
 *     and +0x2008 (the block's two bus ports), and each port has a Q-channel
 *     word, +0x3008 and +0x300C (bit 0: the block and the clock controller
 *     agree on the clock between themselves; bit 1: the clock is asked for).
 *     Scion's driver for the Galaxy S9 (the same converter, read on a phone)
 *     sets bits 20 and 21 of both gates and bits 0 and 1 of both Q-channel
 *     words before the first conversion; the first version of this file
 *     opened the first gate only;
 *   - the S10's thermistors: channel 4 the battery's, 3 the charger's,
 *     1 the USB port's; each with its own table of 23 readings for
 *     90 C .. -20 C in steps of 5 C (the reading rises as it gets colder).
 *     The battery's table has an uneven step at 15 C; it is kept as the
 *     stock phone has it.
 *   - round 181: channel 0 is the board's, beside the processor, where the storage
 *     is too; the stock tree's table for it has the same 23 steps.
 *
 * Nothing here touches the hardware: the driver passes its own register
 * access in, so that the host test can play the converter.
 */
#ifndef B2L_THERMISTOR_H
#define B2L_THERMISTOR_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_ADC_PHYS            0x15C40000ull
#define B2L_ADC_CON1            0x00u
#define B2L_ADC_CON2            0x04u
#define B2L_ADC_DAT             0x08u
#define B2L_ADC_INT_EN          0x10u
#define B2L_ADC_INT_ST          0x14u
#define B2L_ADC_CON1_START      (1u << 0)
#define B2L_ADC_CON1_RUN        (1u << 1)
#define B2L_ADC_CON1_RESET      (1u << 2)
#define B2L_ADC_CON2_TIME       (7u << 4)
#define B2L_ADC_CON2_TIME_6     (6u << 4)
#define B2L_ADC_CON2_CHANNEL    0xfu
#define B2L_ADC_DAT_VALUE       0xfffu
#define B2L_ADC_DAT_FLAG        (1u << 31)      /* only said in the log: not relied on */

#define B2L_ADC_GATE_PAGE       0x15C02000ull   /* CMU_CMGP 0x15C00000 + 0x2000 */
#define B2L_ADC_GATE_OFF        0x004u
#define B2L_ADC_GATE2_OFF       0x008u
#define B2L_ADC_QCH_PAGE        0x15C03000ull   /* CMU_CMGP 0x15C00000 + 0x3000 */
#define B2L_ADC_QCH_OFF         0x008u
#define B2L_ADC_QCH2_OFF        0x00Cu
#define B2L_ADC_QCH_ON          0x3u            /* handshake on, clock asked for */
#define B2L_ADC_CLOCK_WORDS     4u              /* the two gates, then the two Q-channel words */
#define B2L_ADC_GATE_AUTO       (1u << 28)
#define B2L_ADC_GATE_PASS       (1u << 21)
#define B2L_ADC_GATE_MANUAL     (1u << 20)

#define B2L_THERM_BATTERY       0u
#define B2L_THERM_CHARGER       1u
#define B2L_THERM_USB           2u
#define B2L_THERM_BOARD         3u      /* beside the processor; the last: what it lacks costs the others nothing */
#define B2L_THERM_KINDS         4u

#define B2L_THERM_POINTS        23u
#define B2L_THERM_SAMPLES       5u      /* one reading is five conversions */
#define B2L_ADC_STEP_US         10u
#define B2L_ADC_WAIT_US         20000u  /* far more than a conversion takes */
#define B2L_THERM_RAW_SHORT     100u    /* under this the thermistor is shorted */
#define B2L_THERM_RAW_OPEN      3950u   /* over this there is no thermistor */
#define B2L_THERM_SPREAD        60u     /* five conversions further apart are not a reading */
#define B2L_THERM_AGREE_CENTI   2000    /* how far from the gauge's old value still agrees */

static const uint8_t b2l_therm_channel[B2L_THERM_KINDS] = { 4, 3, 1, 0 };

static const uint16_t b2l_therm_adc[B2L_THERM_KINDS][B2L_THERM_POINTS] = {
	{ 328, 378, 437, 504, 585, 680, 788, 914, 1059, 1224, 1407, 1608, 1828, 2058, 2291, 2425, 2747, 2963, 3153, 3321,
	  3467, 3590, 3689 },
	{ 282, 333, 392, 460, 541, 636, 745, 867, 1016, 1182, 1366, 1562, 1787, 2011, 2256, 2466, 2712, 2931, 3123, 3296,
	  3443, 3570, 3673 },
	{ 294, 346, 408, 482, 567, 667, 780, 911, 1058, 1224, 1405, 1604, 1816, 2039, 2259, 2473, 2688, 2884, 3060, 3213,
	  3346, 3445, 3544 },
	{ 251, 314, 371, 437, 521, 591, 702, 821, 965, 1135, 1324, 1517, 1726, 1947, 2178, 2415, 2649, 2881, 3071, 3264,
	  3406, 3516, 3633 },
};

/* What the gate has to hold for the converter's registers to answer. */
static inline uint32_t
b2l_adc_gate_open(uint32_t gate)
{
	return (gate & B2L_ADC_GATE_MANUAL) ? (gate | B2L_ADC_GATE_PASS) : (gate & ~B2L_ADC_GATE_AUTO);
}

/*
 * The four words between the bus and the converter, as they are (`was`) and as a reading needs them (`opened`):
 * the two gates as above, the two Q-channel words with their two low bits set. True when a word has to change;
 * the driver writes the ones that differ, reads, and puts them back in the opposite order.
 */
struct b2l_adc_clock {
	uint32_t was[B2L_ADC_CLOCK_WORDS], opened[B2L_ADC_CLOCK_WORDS];
};

static inline bool
b2l_adc_clock_plan(struct b2l_adc_clock *c, const uint32_t now[B2L_ADC_CLOCK_WORDS])
{
	bool change = false;

	for (unsigned i = 0; i < B2L_ADC_CLOCK_WORDS; i++) {
		c->was[i] = now[i];
		c->opened[i] = i < 2 ? b2l_adc_gate_open(now[i]) : (now[i] | B2L_ADC_QCH_ON);
		change |= c->opened[i] != c->was[i];
	}
	return change;
}

/* A reading in hundredths of a degree; false for a shorted or a missing thermistor. Beyond the table it is the
 * table's end (90 C or -20 C), as the stock phone has it. */
static inline bool
b2l_therm_centi(unsigned kind, unsigned raw, int *centi)
{
	if (kind >= B2L_THERM_KINDS || raw < B2L_THERM_RAW_SHORT || raw > B2L_THERM_RAW_OPEN) {
		return false;
	}
	const uint16_t *t = b2l_therm_adc[kind];
	if (raw <= t[0]) {
		*centi = 9000;
		return true;
	}
	for (unsigned i = 0; i + 1 < B2L_THERM_POINTS; i++) {
		if (raw < t[i + 1]) {
			const int span = (int)t[i + 1] - (int)t[i];
			*centi = 9000 - 500 * (int)i - (((int)raw - (int)t[i]) * 500) / span;
			return true;
		}
	}
	*centi = -2000;
	return true;
}

struct b2l_adc_io {
	uint32_t (*rd)(void *ctx, unsigned off);
	void (*wr)(void *ctx, unsigned off, uint32_t value);
	void (*wait_us)(void *ctx, unsigned us);
	void *ctx;
};

/* One conversion of one channel, the stock driver's steps. Returns the 12 bits, or -1 when the end of the
 * conversion never showed. `waited` is how long it took; `flag` whether DAT's bit 31 was set at the end. */
static inline int
b2l_adc_convert(const struct b2l_adc_io *io, unsigned channel, unsigned *waited, bool *flag)
{
	unsigned us = 0;
	uint32_t dat = 0;
	bool done = false;

	io->wr(io->ctx, B2L_ADC_CON1, B2L_ADC_CON1_RESET);
	io->wr(io->ctx, B2L_ADC_CON1, B2L_ADC_CON1_RUN);
	io->wr(io->ctx, B2L_ADC_CON2, B2L_ADC_CON2_TIME_6);
	io->wr(io->ctx, B2L_ADC_INT_EN, 1);
	io->wr(io->ctx, B2L_ADC_CON2, (io->rd(io->ctx, B2L_ADC_CON2) & ~B2L_ADC_CON2_CHANNEL) | (channel & B2L_ADC_CON2_CHANNEL));
	io->wr(io->ctx, B2L_ADC_CON1, io->rd(io->ctx, B2L_ADC_CON1) | B2L_ADC_CON1_START);
	for (;;) {
		if (io->rd(io->ctx, B2L_ADC_INT_ST) & 1u) {
			done = true;
			break;
		}
		if (us >= B2L_ADC_WAIT_US) {
			break;
		}
		io->wait_us(io->ctx, B2L_ADC_STEP_US);
		us += B2L_ADC_STEP_US;
	}
	dat = io->rd(io->ctx, B2L_ADC_DAT);
	io->wr(io->ctx, B2L_ADC_INT_ST, 1);
	io->wr(io->ctx, B2L_ADC_CON2, io->rd(io->ctx, B2L_ADC_CON2) & ~B2L_ADC_CON2_TIME);
	io->wr(io->ctx, B2L_ADC_INT_EN, 0);
	if (waited != NULL) {
		*waited = us;
	}
	if (flag != NULL) {
		*flag = (dat & B2L_ADC_DAT_FLAG) != 0;
	}
	return done ? (int)(dat & B2L_ADC_DAT_VALUE) : -1;
}

struct b2l_therm_reading {
	bool converted;         /* all five conversions ended */
	bool steady;            /* and they were close to each other */
	bool valid;             /* and there is a thermistor: `centi` holds */
	unsigned raw;           /* the mean of the three in the middle */
	unsigned lowest, highest;
	unsigned waited;        /* the longest conversion, in microseconds */
	bool flag;              /* DAT's bit 31 after the last conversion */
	int centi;
};

/* One reading: five conversions, the highest and the lowest left out, the mean of the other three. */
static inline void
b2l_therm_read(const struct b2l_adc_io *io, unsigned kind, struct b2l_therm_reading *r)
{
	unsigned sum = 0;

	r->converted = r->steady = r->valid = r->flag = false;
	r->raw = r->highest = r->waited = 0;
	r->lowest = B2L_ADC_DAT_VALUE;
	r->centi = 0;
	if (kind >= B2L_THERM_KINDS) {
		return;
	}
	for (unsigned i = 0; i < B2L_THERM_SAMPLES; i++) {
		unsigned waited = 0;
		const int v = b2l_adc_convert(io, b2l_therm_channel[kind], &waited, &r->flag);
		if (waited > r->waited) {
			r->waited = waited;
		}
		if (v < 0) {
			return;         /* one that never ends: the others would not either */
		}
		sum += (unsigned)v;
		if ((unsigned)v < r->lowest) {
			r->lowest = (unsigned)v;
		}
		if ((unsigned)v > r->highest) {
			r->highest = (unsigned)v;
		}
	}
	r->converted = true;
	r->raw = (sum - r->lowest - r->highest) / (B2L_THERM_SAMPLES - 2u);
	r->steady = r->highest - r->lowest <= B2L_THERM_SPREAD;
	r->valid = r->steady && b2l_therm_centi(kind, r->raw, &r->centi);
}

/*
 * Whether iOS is given the thermistor's temperature. The first good reading is compared with the gauge's
 * register, which holds what Android or the recovery last measured with this same thermistor: within 20 C the
 * channel and the table are taken as right for the rest of the boot; further apart nothing is given to iOS
 * (the register's old value stays, as before this round) and the log says both. `mode` is the boot-arg
 * b2l_batt_adc: 1 as described (the default), 2 measure and say only, 3 give it without the comparison.
 */
struct b2l_therm_watch {
	bool decided, trusted;
	unsigned failures;      /* readings in a row that were not one */
	bool off;               /* three of them at the start: the converter is left alone */
};

static inline bool
b2l_therm_trust(struct b2l_therm_watch *w, int mode, const struct b2l_therm_reading *r, bool gauge_valid, int gauge_centi)
{
	if (!r->valid) {
		if (!w->decided && ++w->failures >= 3) {
			w->off = true;
		}
		return false;
	}
	w->failures = 0;
	if (!w->decided) {
		const int apart = r->centi > gauge_centi ? r->centi - gauge_centi : gauge_centi - r->centi;
		w->decided = true;
		w->trusted = mode == 3 || (mode == 1 && gauge_valid && apart <= B2L_THERM_AGREE_CENTI);
	}
	return w->trusted;
}

#endif /* B2L_THERMISTOR_H */
