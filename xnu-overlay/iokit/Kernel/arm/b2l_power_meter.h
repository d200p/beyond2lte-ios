/* SPDX-License-Identifier: BSD-2-Clause
 * Round 151: what each part of the phone draws, measured by the PMICs themselves.
 *
 * Both PMICs of this phone have a power meter: a converter that goes round a few chosen supplies and keeps the mean power of
 * each. The S2MPS19 (the main one, speedy channel 0) follows eight, the S2MPS20 (the second one, channel 1) three. Which
 * registers, bits and units: Samsung's published drivers of the two meters, read for their facts (GPL: nothing copied). Which
 * supply feeds what: found on 25/12/2026 on this phone, in the recovery, by loading one part at a time and reading Samsung's
 * own meter files. A supply that no load moved has only its number for a name.
 *
 * Only the four registers of each meter are ever written (b2l_meter_may_write), never a supply's.
 * No kernel types here: the kernel and the host test share the file.
 */
#ifndef B2L_POWER_METER_H
#define B2L_POWER_METER_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_METER_CHIPS         2
#define B2L_METER_MAIN          0
#define B2L_METER_SUB           1
#define B2L_METER_RAILS         8       /* at most, of one chip */
#define B2L_METER_GPU           0       /* the second chip's first */
#define B2L_METER_DISK          7       /* the main chip's last: 37 mW with the disk's link asleep, some 460 awake, 540 at full speed */

#define B2L_METER_ENABLE        0x80    /* CTRL3 */
#define B2L_METER_POINTER       0x3f    /* CTRL3: which byte DATA is */
#define B2L_METER_LATCH         0x80    /* CTRL2: the means as they are now, to be read; the chip clears it */
#define B2L_METER_CALIBRATED    0x40    /* CTRL2 */
#define B2L_METER_MEANS         0x2b    /* CTRL1: the means are made by the chip on its own, as in the stock device tree */
#define B2L_METER_LATCH_US      2000
#define B2L_METER_FIRST_MS      20000   /* the main chip needs some 16 s for its first round, the second one 6 */

struct b2l_meter_chip {
	uint8_t speedy, ctrl1, ctrl2, ctrl3, data;
	uint8_t select_at, power_at;    /* the pointers of the first supply's number, and of its power's low byte */
	uint8_t rails;
	struct {
		const char *name;
		uint8_t number;         /* as the chip counts: 1 to 12 its bucks */
		uint8_t unit;           /* milliwatts for 256 counts: 25, or 50 for a double or a high-voltage one */
	} rail[B2L_METER_RAILS];
};

static const struct b2l_meter_chip b2l_meter_chips[B2L_METER_CHIPS] = {
	{ 0, 0xbf, 0xc0, 0xc1, 0xc2, 0x20, 0x10, 8, {
	    { "memory", 1, 25 }, { "large", 2, 50 }, { "middle", 3, 25 }, { "little", 4, 25 },        /* its controller; the cores */
	    { "bus", 5, 25 }, { "buck 6", 6, 50 }, { "1.3 V", 0x0b, 25 }, { "storage+2 V", 0x0c, 50 } } },
	{ 1, 0x49, 0x4a, 0x4b, 0x4c, 0x10, 0x06, 3, {
	    { "GPU", 1, 50 }, { "RAM", 2, 25 }, { "2nd buck 3", 3, 25 } } },
};

/* One register: read into *read when mask is 0, else the bits of mask set to value's. 0 when the chip said it was done. */
typedef int (*b2l_meter_reg)(void *ctx, uint8_t speedy, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read);
typedef void (*b2l_meter_wait)(void *ctx, uint32_t us);

/* What the PMICs' door lets through of this: any of the meters' registers to be read, and these to be written. */
static inline bool
b2l_meter_may_write(uint8_t speedy, uint8_t reg)
{
	return speedy < B2L_METER_CHIPS && reg >= b2l_meter_chips[speedy].ctrl1 && reg <= b2l_meter_chips[speedy].data;
}

/* Milliwatts are too coarse for a phone at rest: microwatts. */
static inline uint32_t
b2l_meter_microwatts(const struct b2l_meter_chip *c, unsigned rail, uint16_t counts)
{
	return (uint32_t)((uint64_t)counts * c->rail[rail].unit * 1000u / 256u);
}

/*
 * Round 171: the supplies nobody ever measured. The meters follow the ones of the table above, eleven of fifty-six; a night
 * drew 340 mW of the battery and those eleven told of 60. Once in a long dark (B2LSensors.cpp) they go round all of them, eight
 * and three at a time. This is the number of a chip's `i'th supply as its meter counts, 0 when there are no more.
 */
#define B2L_METER_EVERY         41u     /* the main chip's: 12 bucks and 29 linear ones; the second has 3 and 12 */
static inline uint8_t
b2l_meter_number(unsigned chip, unsigned i)
{
	const unsigned bucks = chip == B2L_METER_MAIN ? 12 : 3, linear = chip == B2L_METER_MAIN ? 29 : 12;

	return (uint8_t)(i < bucks ? i + 1 : i < bucks + linear ? (chip == B2L_METER_MAIN ? 0x41 : 0x11) + i - bucks : 0);
}

/* Set going, off first, as the stock driver does: on the table's supplies, or (`from' not negative) on the chip's own from there on. */
static inline bool
b2l_meter_start_at(unsigned chip, int from, b2l_meter_reg reg, void *ctx)
{
	const struct b2l_meter_chip *const c = &b2l_meter_chips[chip];

	if (reg(ctx, c->speedy, c->ctrl3, 0, B2L_METER_ENABLE, 0) != 0 ||
	    reg(ctx, c->speedy, c->ctrl1, B2L_METER_MEANS, 0xff, 0) != 0 ||
	    reg(ctx, c->speedy, c->ctrl2, B2L_METER_CALIBRATED, B2L_METER_CALIBRATED, 0) != 0) {
		return false;
	}
	for (unsigned i = 0; i < c->rails; i++) {
		const uint8_t own = from < 0 ? c->rail[i].number : b2l_meter_number(chip, (unsigned)from + i);
		if (own == 0) {
			break;
		}
		if (reg(ctx, c->speedy, c->ctrl3, (uint8_t)(c->select_at + i), B2L_METER_POINTER, 0) != 0 ||
		    reg(ctx, c->speedy, c->data, own, 0xff, 0) != 0) {
			return false;
		}
	}
	return reg(ctx, c->speedy, c->ctrl3, B2L_METER_ENABLE, B2L_METER_ENABLE, 0) == 0;
}

static inline bool
b2l_meter_start(unsigned chip, b2l_meter_reg reg, void *ctx)
{
	return b2l_meter_start_at(chip, -1, reg, ctx);
}

/* The means of the first `rails` supplies as the chip counts them. False, and nothing to be believed: a register did not answer. */
static inline bool
b2l_meter_counts(unsigned chip, unsigned rails, b2l_meter_reg reg, b2l_meter_wait wait, void *ctx, uint16_t *counts)
{
	const struct b2l_meter_chip *const c = &b2l_meter_chips[chip];

	if (reg(ctx, c->speedy, c->ctrl2, B2L_METER_LATCH, B2L_METER_LATCH, 0) != 0) {
		return false;
	}
	wait(ctx, B2L_METER_LATCH_US);
	for (unsigned i = 0; i < rails && i < c->rails; i++) {
		uint8_t half[2] = { 0, 0 };
		for (unsigned h = 0; h < 2; h++) {
			if (reg(ctx, c->speedy, c->ctrl3, (uint8_t)((c->power_at + 2 * i + h) | B2L_METER_ENABLE),
			    B2L_METER_POINTER | B2L_METER_ENABLE, 0) != 0 || reg(ctx, c->speedy, c->data, 0, 0, &half[h]) != 0) {
				return false;
			}
		}
		counts[i] = (uint16_t)(half[1] << 8 | half[0]);
	}
	return true;
}

/* The same in microwatts, of the table's supplies. */
static inline bool
b2l_meter_read(unsigned chip, unsigned rails, b2l_meter_reg reg, b2l_meter_wait wait, void *ctx, uint32_t *microwatts)
{
	uint16_t counts[B2L_METER_RAILS];

	if (!b2l_meter_counts(chip, rails, reg, wait, ctx, counts)) {
		return false;
	}
	for (unsigned i = 0; i < rails && i < b2l_meter_chips[chip].rails; i++) {
		microwatts[i] = b2l_meter_microwatts(&b2l_meter_chips[chip], i, counts[i]);
	}
	return true;
}

/*
 * What was drawn since the start, and in the stretch of now (the display on, or off), for the log and for iOS's reports: the
 * mean of a reading holds for the time since the one before it.
 */
struct b2l_meter_sum {
	uint64_t total_nj[B2L_METER_CHIPS][B2L_METER_RAILS];
	uint64_t stretch_nj[B2L_METER_CHIPS][B2L_METER_RAILS];
	uint64_t stretch_ms[B2L_METER_CHIPS];
};

static inline void
b2l_meter_add(struct b2l_meter_sum *s, unsigned chip, unsigned rails, const uint32_t *microwatts, uint32_t ms)
{
	for (unsigned i = 0; i < rails && i < b2l_meter_chips[chip].rails; i++) {
		const uint64_t nj = (uint64_t)microwatts[i] * ms;
		s->total_nj[chip][i] += nj;
		s->stretch_nj[chip][i] += nj;
	}
	s->stretch_ms[chip] += ms;
}

/* The mean of a supply over the stretch, in milliwatts and tenths of one. */
static inline uint32_t
b2l_meter_mean_tenths(const struct b2l_meter_sum *s, unsigned chip, unsigned rail)
{
	return s->stretch_ms[chip] == 0 ? 0 : (uint32_t)(s->stretch_nj[chip][rail] / s->stretch_ms[chip] / 100u);
}

/* What the GPU did since the start (B2LMali.cpp): the time of its jobs, the time its cores were on, its clock now (0: off). */
struct b2l_gpu_numbers {
	uint64_t tiler_ns, fragment_ns, on_ns, bytes;
	uint32_t khz, recovered;
};

/* Percent of `ms` that `ns` is. */
static inline unsigned
b2l_gpu_percent(uint64_t ns, uint64_t ms)
{
	const uint64_t p = ms != 0 ? ns / 10000u / ms : 0;
	return p > 100 ? 100 : (unsigned)p;
}

static inline void
b2l_meter_stretch_ends(struct b2l_meter_sum *s)
{
	for (unsigned c = 0; c < B2L_METER_CHIPS; c++) {
		s->stretch_ms[c] = 0;
		for (unsigned i = 0; i < B2L_METER_RAILS; i++) {
			s->stretch_nj[c][i] = 0;
		}
	}
}
#endif
