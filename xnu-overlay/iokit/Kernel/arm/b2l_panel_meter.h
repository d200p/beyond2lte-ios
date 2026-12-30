/* SPDX-License-Identifier: BSD-2-Clause
 * What the panel itself draws, by the meter in its own supply chip (round 171).
 *
 * The two large power chips measure what they supply, and between a fifth and two thirds of what the battery gives was in none of
 * their numbers: the panel's supplies come straight from the battery, through the S2DOS05. That chip has a meter as well, which the
 * stock kernel starts (facts of its driver, GPL: nothing copied) and nobody here ever asked. Eight supplies in turn, 16384 looks at
 * each, some 16 s before the first number stands: the light's plus and minus first, then the panel's own four.
 *
 * Its two registers are the only ones written. Nothing here knows the kernel: tests/test_panel_meter.py.
 */
#ifndef B2L_PANEL_METER_H
#define B2L_PANEL_METER_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_PM_CONTROL          0x0au   /* bit 7: hold the numbers for a reading; bit 6: there are some; 3:0 how many looks */
#define B2L_PM_CHOICE           0x0bu   /* bit 7: on; 5:4: 1 power; 3:0: which byte 0x0c shows */
#define B2L_PM_DATA             0x0cu
#define B2L_PM_FAULTS           0x11u   /* 0 too much current, 1 too low, 2 a short, 3 a short at the start, 4 too hot; cleared by reading */
#define B2L_PM_FAULT_BITS       0x1fu   /* 5 is no fault: the meter has done a round */
#define B2L_PM_LOOKS            0x0cu
#define B2L_PM_ON               0x90u
#define B2L_PM_ON_MASK          0xb0u
#define B2L_PM_SUPPLIES         8u
#define B2L_PM_FIRST_MS         20000u  /* after the start */

struct b2l_pm_io {
	void *ctx;
	bool (*one)(void *ctx, uint8_t reg, uint8_t *value, bool put);
	void (*wait)(void *ctx, uint32_t us);
};



static inline bool
b2l_pm_put(const struct b2l_pm_io *io, uint8_t reg, uint8_t mask, uint8_t value)
{
	uint8_t now = 0, want;

	if (!io->one(io->ctx, reg, &now, false)) {
		return false;
	}
	want = (uint8_t)((now & ~mask) | value);
	return want == now || io->one(io->ctx, reg, &want, true);
}

static inline bool
b2l_pm_start(const struct b2l_pm_io *io)
{
	return b2l_pm_put(io, B2L_PM_CONTROL, 0x0f, B2L_PM_LOOKS) && b2l_pm_put(io, B2L_PM_CHOICE, B2L_PM_ON_MASK, B2L_PM_ON);
}

static inline bool
b2l_pm_stop(const struct b2l_pm_io *io)
{
	return b2l_pm_put(io, B2L_PM_CHOICE, 0x80, 0);
}

/* Microwatts of each. 1: read; 0: nothing measured yet; -1: the chip does not answer. */
static inline int
b2l_pm_read(const struct b2l_pm_io *io, uint32_t uw[B2L_PM_SUPPLIES])
{
	/* what a count is worth, in hundredths of a microwatt */
	static const uint16_t unit[B2L_PM_SUPPLIES] = { 24500, 24500, 3060, 1525, 5000, 5000, 5000, 5000 };
	uint8_t v = 0;

	if (!io->one(io->ctx, B2L_PM_CONTROL, &v, false)) {
		return -1;
	}
	if ((v & 0x40u) == 0) {
		return 0;
	}
	if (!b2l_pm_put(io, B2L_PM_CONTROL, 0x80, 0x80)) {
		return -1;
	}
	io->wait(io->ctx, 2000);
	for (unsigned i = 0; i < B2L_PM_SUPPLIES; i++) {
		uint8_t low = 0, high = 0;

		if (!b2l_pm_put(io, B2L_PM_CHOICE, 0x0f, (uint8_t)(2 * i)) || !io->one(io->ctx, B2L_PM_DATA, &low, false) ||
		    !b2l_pm_put(io, B2L_PM_CHOICE, 0x0f, (uint8_t)(2 * i + 1)) || !io->one(io->ctx, B2L_PM_DATA, &high, false)) {
			return -1;
		}
		uw[i] = (uint32_t)(((uint32_t)high << 8 | low) * unit[i] / 100);          /* (1.6 thousand million at most) */
	}
	return 1;
}
#endif
