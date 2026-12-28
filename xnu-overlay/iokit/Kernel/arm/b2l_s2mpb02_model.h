/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 144: what the cameras may write to the S2MPB02.
 *
 * That chip makes the flash LED's current (B2LTorch.cpp, which has its bus) and the supplies of three of the four cameras.
 * So the camera driver asks through this list: a register that is not in it is not written, and one that is takes one
 * voltage only, the device tree's, or "off".
 *
 * BUCK1 and the buck-boost are nobody's by name, and Samsung's kernel has both on from its start to its end ("always on"
 * in the device tree, BUCK1 at 1.3 V). Nobody did that under iOS: after a start from nothing the chip has its own first
 * setting (seen on BUCK2: half on, at 0.8 V), and the wide camera, whose cores hang on the other small chip's 1.0 to 1.1 V
 * outputs, did not answer, while it did when the recovery's Linux had run before (boots 152 and 151). So those two may be
 * switched on as Samsung has them, never off. LDO17, always on there as well, is the
 * grip sensor's: no camera's, and off since round 171 (b2l_idle_chips.h).
 *
 * Plain C: tests/test_camera_model.py checks it against the camera driver's own table.
 */
#ifndef B2L_S2MPB02_MODEL_H
#define B2L_S2MPB02_MODEL_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_PB02_BUCK2_CTRL     0x0Du           /* bits 7 and 6: on */
#define B2L_PB02_BUCK2_VOLTS    0x0Eu           /* 400 mV + 6.25 mV a step */
#define B2L_PB02_BUCK2_ON       0xC0u
#define B2L_PB02_BUCK2_1V3      0x90u
#define B2L_PB02_LDO_ON         0x80u
#define B2L_PB02_BUCK1_CTRL     0x0Bu           /* as BUCK2 */
#define B2L_PB02_BUCK1_VOLTS    0x0Cu
#define B2L_PB02_BB_CTRL        0x0Fu           /* the buck-boost: the same two bits */
#define B2L_PB02_BB_VOLTS       0x10u           /* 2.6 V + 12.5 mV a step; read only */
#define B2L_PB02_BB_MOST        0x70u           /* 4.0 V, the most the device tree lets it be */

/* the one value an LDO may be switched on with, or 0: not a camera's */
static inline uint8_t
b2l_pb02_ldo_value(uint8_t reg)
{
	switch (reg) {
	case 0x20: case 0x21: case 0x22:        /* LDO3, 4, 5: 1.05 V */
		return 0xA4;
	case 0x23: case 0x24: case 0x25: case 0x27: /* LDO6, 7, 8, 10: 1.8 V */
		return 0xB0;
	case 0x28: case 0x29: case 0x2C: case 0x2D: /* LDO11, 12, 15, 16: 2.8 V */
		return 0xD8;
	case 0x2A:                              /* LDO13: 2.95 V */
		return 0xDE;
	case 0x2B:                              /* LDO14: 3.3 V */
		return 0xEC;
	default:
		return 0;
	}
}

/* the two registers of the converter `reg` belongs to; false: it is none of a converter's */
static inline bool
b2l_pb02_buck_of(uint8_t reg, uint8_t *ctrl, uint8_t *volts)
{
	if (reg < B2L_PB02_BUCK1_CTRL || reg > B2L_PB02_BB_VOLTS) {
		return false;
	}
	*ctrl = (uint8_t)(B2L_PB02_BUCK1_CTRL + ((reg - B2L_PB02_BUCK1_CTRL) & ~1u));
	*volts = (uint8_t)(*ctrl + 1);
	return true;
}

/*
 * May `value` go to `reg`? `ctrl` and `volts` are what its converter's two registers hold now. BUCK2: its voltage is changed
 * only while it is off, and it is switched on only at 1.3 V. BUCK1: 1.3 V, whatever it had, and then on. The buck-boost: on,
 * at the voltage it has. Nothing else of a control register is changed.
 */
static inline bool
b2l_pb02_camera_may(uint8_t reg, uint8_t value, uint8_t ctrl, uint8_t volts)
{
	const uint8_t on = b2l_pb02_ldo_value(reg);

	if (on != 0) {
		return value == on || (value & B2L_PB02_LDO_ON) == 0;
	}
	if (reg == B2L_PB02_BUCK2_VOLTS) {
		return (ctrl & B2L_PB02_BUCK2_ON) == 0;
	}
	if (reg == B2L_PB02_BUCK2_CTRL) {
		return ((value ^ ctrl) & (uint8_t)~B2L_PB02_BUCK2_ON) == 0 &&
		       ((value & B2L_PB02_BUCK2_ON) == 0 || ((value & B2L_PB02_BUCK2_ON) == B2L_PB02_BUCK2_ON && volts == B2L_PB02_BUCK2_1V3));
	}
	if (reg == B2L_PB02_BUCK1_VOLTS) {
		return value == B2L_PB02_BUCK2_1V3;
	}
	if (reg == B2L_PB02_BUCK1_CTRL || reg == B2L_PB02_BB_CTRL) {
		return value == (uint8_t)(ctrl | B2L_PB02_BUCK2_ON) && (reg == B2L_PB02_BB_CTRL ? volts <= B2L_PB02_BB_MOST : volts == B2L_PB02_BUCK2_1V3);
	}
	return false;
}

static inline bool
b2l_pb02_camera_reads(uint8_t reg)
{
	return (reg >= B2L_PB02_BUCK1_CTRL && reg <= B2L_PB02_BB_VOLTS) || b2l_pb02_ldo_value(reg) != 0;
}
#endif
