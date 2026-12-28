/* SPDX-License-Identifier: MIT-0 */
/*
 * The Galaxy S9's vibration motor on iOS 27: the rules of the MAX77705's haptic block, in plain C with no kernel. The iOS 27
 * fork's driver (bsd/dev/starlte_haptic.c, boot-arg haptics=1) asks these functions; tools/max77705_haptic_test.c checks them
 * on a computer (tools/max77705-haptic-test.sh). The facts are those of the iOS 16.5 driver's motor block
 * (drivers/power/max77705/hakios.max77705.c, max77705_haptic=1, felt on a phone on 1 November 2026), which came from the
 * phone's device tree (/haptic, its PWM and pins) and the S9 kernel's max77705_haptic.c, sec_haptic.c and pwm-samsung.c
 * (GPL: read for the facts, not copied).
 *
 * The motor is an LRA driven by the haptic block of the MAX77705 (the chip's "top", I2C 0x66), its strength the duty of a
 * PWM of the SoC: channel 1 of pwm@10510000 at 20.48 kHz (a period of 48828 ns), which the block divides by 128 to drive
 * the motor at 160 Hz. 50 % duty does not drive it; the further from 50 %, the stronger; 70 % (34179 ns) is as far as
 * Samsung goes.
 *
 * THE MAX77705 IS ALSO THE PHONE'S CHARGER (0x69), FUEL GAUGE (0x36) AND USB-C SWITCH (MUIC, 0x25). This file names the
 * only register bits the motor's driver may change, and max77705_haptic_set_bits() is the only way it changes any:
 *     top 0x66, MAINCTRL1 0x02, bit 7        the haptic block's bias
 *     top 0x66, MCONFIG   0x10, bits 7, 6, 1 the motor an LRA, the block enabled, the PWM divided by 128
 * A change of any other address, register or bit is refused before the bus is touched (no read, no write). Every change
 * is read first, written with the other bits as read, and read back; one that does not read back is reported, and the
 * driver stops using the motor for the run.
 *
 * The limits, whatever iOS plays:
 *   - strength 0 to 10000 is 50 % to 70 % duty; the driver's cap is MAX77705_HAPTIC_CAP_DEFAULT unless haptics_max= gives a
 *     lower or higher one, never above 10000 (Samsung's own maximum);
 *   - a run of the motor (iOS playing without a pause of 30 ms) is cut at MAX77705_HAPTIC_RUN_MS_DEFAULT unless haptics_ms=
 *     gives another, never above MAX77705_HAPTIC_RUN_MS_HARD; after a cut the motor stays still for a quarter as long, whatever
 *     iOS plays. (Round 171: it was cut at 500 ms and still for 500: a ringing telephone stammered. Samsung lets this motor run for
 *     ten seconds, at up to 75 % duty; here two, at the cap of 62.)
 * The rules themselves (how iOS's sound becomes "run at a strength" or "be still") are every motor's, in
 * hakios.haptic_request.h; here are this chip's numbers for them, and the names the fork's driver calls them by.
 *
 * S10 port, round 136: from Scion-Project/scion-kernel (drivers/haptic/max77705, MIT-0). The Galaxy S10 has the same chip
 * on the same address, the same PWM channel, pin and boost pin (its device tree: /haptic, vib-pwm, motor-boost-en). What
 * differs is the furthest its maker drives the motor: 36621 of 48828 ns, 75 % duty, where the S9 has 70 %. Only
 * MAX77705_HAPTIC_MAX_DUTY_NS was changed for it; "70 %" in the text here is 75 % on this phone.
 */
#ifndef HAKIOS_MAX77705_HAPTIC_H
#define HAKIOS_MAX77705_HAPTIC_H

#include <stdbool.h>
#include <stdint.h>
#include "hakios.haptic_request.h"

/* ---- the chip: the only bits the motor's driver may change ------------------------------------------------------ */

#define MAX77705_HAPTIC_TOP             0x66    /* the chip's top (PMIC) block */
#define MAX77705_HAPTIC_MAINCTRL1       0x02    /* bit 7: the haptic block's bias */
#define MAX77705_HAPTIC_MCONFIG         0x10    /* bit 7 LRA, bit 6 enabled, bit 5 internal PWM (kept clear), bit 1 /128 */
#define MAX77705_HAPTIC_BIAS            0x80
#define MAX77705_HAPTIC_LRA             0x80
#define MAX77705_HAPTIC_ENABLE          0x40
#define MAX77705_HAPTIC_DIV128          0x02

/* the other blocks of the chip, named only so that the test can show they are refused */
#define MAX77705_CHARGER                0x69
#define MAX77705_GAUGE                  0x36
#define MAX77705_MUIC                   0x25

struct max77705_haptic_reg {
	uint8_t addr, reg, mask;
};

static const struct max77705_haptic_reg max77705_haptic_allowed[] = {
	{ MAX77705_HAPTIC_TOP, MAX77705_HAPTIC_MAINCTRL1, MAX77705_HAPTIC_BIAS },
	{ MAX77705_HAPTIC_TOP, MAX77705_HAPTIC_MCONFIG, MAX77705_HAPTIC_LRA | MAX77705_HAPTIC_ENABLE | MAX77705_HAPTIC_DIV128 },
};
#define MAX77705_HAPTIC_NALLOWED (sizeof(max77705_haptic_allowed) / sizeof(max77705_haptic_allowed[0]))

/* true when every bit of `mask` is one the motor's driver may change at `addr`/`reg` (an empty mask changes nothing: false) */
static inline bool
max77705_haptic_may_write(uint8_t addr, uint8_t reg, uint8_t mask)
{
	if (mask == 0) {
		return false;
	}
	for (unsigned i = 0; i < MAX77705_HAPTIC_NALLOWED; i++) {
		const struct max77705_haptic_reg *a = &max77705_haptic_allowed[i];

		if (a->addr == addr && a->reg == reg && (mask & (uint8_t)~a->mask) == 0) {
			return true;
		}
	}
	return false;
}

/*
 * The bus, as the driver gives it: one-byte reads and writes of a register, 0 on success. The driver holds the bus's
 * lock (the charger's and the switch's: starlte_muic_bus_take()) around a call of max77705_haptic_set_bits().
 */
struct max77705_haptic_bus {
	void *ctx;
	int (*read)(void *ctx, uint8_t addr, uint8_t reg, uint8_t *value);
	int (*write)(void *ctx, uint8_t addr, uint8_t reg, uint8_t value);
};

enum {
	MAX77705_HAPTIC_OK = 0,
	MAX77705_HAPTIC_REFUSED,        /* not on the list: the bus was not touched */
	MAX77705_HAPTIC_BUS,            /* a read or the write failed */
	MAX77705_HAPTIC_READBACK,       /* written, but read back as something else */
};

/*
 * The bits of `mask` in `reg` at `addr` set to those of `value`, the other bits as read; read back. *was and *now (either
 * may be NULL) get what was read before and after. Refused, with no bus access at all, unless max77705_haptic_may_write().
 * A register that already reads as wanted is not written.
 */
static inline int
max77705_haptic_set_bits(const struct max77705_haptic_bus *bus, uint8_t addr, uint8_t reg, uint8_t mask, uint8_t value,
    uint8_t *was, uint8_t *now)
{
	uint8_t before = 0, want, back = 0;

	if (!max77705_haptic_may_write(addr, reg, mask)) {
		return MAX77705_HAPTIC_REFUSED;
	}
	if (bus->read(bus->ctx, addr, reg, &before) != 0) {
		return MAX77705_HAPTIC_BUS;
	}
	if (was != NULL) {
		*was = before;
	}
	want = (uint8_t)((before & (uint8_t)~mask) | (value & mask));
	if (want != before && bus->write(bus->ctx, addr, reg, want) != 0) {
		return MAX77705_HAPTIC_BUS;
	}
	if (bus->read(bus->ctx, addr, reg, &back) != 0) {
		return MAX77705_HAPTIC_BUS;
	}
	if (now != NULL) {
		*now = back;
	}
	return back == want ? MAX77705_HAPTIC_OK : MAX77705_HAPTIC_READBACK;
}

/* ---- strength, the PWM ------------------------------------------------------------------------------------------ */

#define MAX77705_HAPTIC_FULL            HAPTIC_FULL  /* 70 % duty: Samsung's maximum; never more */
#define MAX77705_HAPTIC_CAP_DEFAULT     6000u   /* 62 % duty, below the 16.5 driver's (which went to FULL) */
#define MAX77705_HAPTIC_FLOOR           3000u   /* the 16.5 driver's: the least a tap is felt at (never above the cap) */
#define MAX77705_HAPTIC_PERIOD_NS       48828u  /* 20.48 kHz */
#define MAX77705_HAPTIC_MAX_DUTY_NS     36621u  /* 75 % of the period: the S10's device tree */
#define MAX77705_HAPTIC_MIN_COUNT       16u     /* a period of fewer PWM ticks is too coarse: no motor */

/*
 * The PWM's two counters for a strength, with a period of `count` ticks (the timer counts down from TCNTB and the output
 * changes at TCMPB; the channel is inverted): 0 is 50 % duty, FULL 70 %, anything above FULL taken as FULL. False when the
 * period is too coarse to use (the counters are then left alone).
 */
static inline bool
max77705_haptic_pwm(uint32_t strength, uint32_t count, uint32_t *tcntb, uint32_t *tcmpb)
{
	uint32_t duty_ns, duty;

	if (count < MAX77705_HAPTIC_MIN_COUNT) {
		return false;
	}
	strength = strength > MAX77705_HAPTIC_FULL ? MAX77705_HAPTIC_FULL : strength;
	duty_ns = MAX77705_HAPTIC_PERIOD_NS / 2 +
	    (MAX77705_HAPTIC_MAX_DUTY_NS - MAX77705_HAPTIC_PERIOD_NS / 2) * strength / MAX77705_HAPTIC_FULL;
	duty = (uint32_t)(((uint64_t)duty_ns * count + MAX77705_HAPTIC_PERIOD_NS / 2) / MAX77705_HAPTIC_PERIOD_NS);
	*tcntb = count - 1;
	*tcmpb = count - duty - 1;
	return true;
}

/* The same for a strength that may be under zero (round 171): as far on the other side of 50 %, the push the other way. */
static inline bool
max77705_haptic_pwm_both(int32_t strength, uint32_t count, uint32_t *tcntb, uint32_t *tcmpb)
{
	if (!max77705_haptic_pwm((uint32_t)(strength < 0 ? -strength : strength), count, tcntb, tcmpb)) {
		return false;
	}
	if (strength < 0) {
		*tcmpb = count - 2 - *tcmpb;    /* high for count - duty ticks where it was duty */
	}
	return true;
}

/* the PWM's period in ticks of a timer running at `tick_hz` (0 when it cannot be worked out) */
static inline uint32_t
max77705_haptic_count(uint32_t tick_hz)
{
	return (uint32_t)(((uint64_t)MAX77705_HAPTIC_PERIOD_NS * tick_hz + 500000000ull) / 1000000000ull);
}

/* ---- when the motor runs ---------------------------------------------------------------------------------------- */

#define MAX77705_HAPTIC_ACTIVE_US       30000u  /* a write that is not silence keeps the motor going this long */
#define MAX77705_HAPTIC_SILENT_BELOW    256u    /* a waveform whose loudest sample is no louder is silence */
#define MAX77705_HAPTIC_RUN_MS_DEFAULT  2000u   /* a run is cut here (the 16.5 driver's was 1000) */
#define MAX77705_HAPTIC_RUN_MS_HARD     5000u   /* ... and never later, whatever haptics_ms= says */
#define MAX77705_HAPTIC_RUN_MS_LEAST    20u

static const struct haptic_limits max77705_haptic_limits = {
	.floor = MAX77705_HAPTIC_FLOOR, .cap_default = MAX77705_HAPTIC_CAP_DEFAULT, .active_us = MAX77705_HAPTIC_ACTIVE_US,
	.silent_below = MAX77705_HAPTIC_SILENT_BELOW, .run_ms_default = MAX77705_HAPTIC_RUN_MS_DEFAULT,
	.run_ms_hard = MAX77705_HAPTIC_RUN_MS_HARD, .run_ms_least = MAX77705_HAPTIC_RUN_MS_LEAST,
};

/* the shared rules (hakios.haptic_request.h) by the names of the fork's driver, with this chip's limits */
#define max77705_haptic_state   haptic_run
#define MAX77705_HAPTIC_STILL   HAPTIC_STILL
#define MAX77705_HAPTIC_GO      HAPTIC_GO

/* haptics_max=N as the driver keeps it: 0 (not given) the default, else at most FULL */
static inline uint32_t
max77705_haptic_cap(uint32_t asked)
{
	return haptic_cap(&max77705_haptic_limits, asked);
}

/* haptics_ms=N as the driver keeps it */
static inline uint32_t
max77705_haptic_run_ms(uint32_t asked)
{
	return haptic_run_ms(&max77705_haptic_limits, asked);
}

static inline uint32_t
max77705_haptic_strength(uint32_t peak, uint32_t cap)
{
	return haptic_strength(&max77705_haptic_limits, peak, cap);
}

static inline uint32_t
max77705_haptic_peak(const int16_t *samples, uint32_t n)
{
	return haptic_peak(samples, n);
}

static inline int
max77705_haptic_step(struct max77705_haptic_state *s, uint64_t now_us, uint64_t heard_us, uint32_t peak, uint32_t *strength)
{
	return haptic_step(&max77705_haptic_limits, s, now_us, heard_us, peak, strength);
}

#endif /* HAKIOS_MAX77705_HAPTIC_H */
