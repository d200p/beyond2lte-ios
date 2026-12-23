/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 144: what the cameras may write to the S2MPB02.
 *
 * That chip makes the flash LED's current (B2LTorch.cpp, which has its bus) and the supplies of three of the four cameras.
 * It has other rails too, which nobody here may touch: BUCK1, the buck-boost and LDO17 are always on and are not the
 * cameras' (the phone's device tree). So the camera driver asks through this list: a register that is not in it is not
 * written, and one that is takes one voltage only, the device tree's, or "off".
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

/* the one value an LDO may be switched on with, or 0: not a camera's */
static inline uint8_t
b2l_pb02_ldo_value(uint8_t reg)
{
	switch (reg) {
	case 0x20: case 0x21: case 0x22:        /* LDO3, 4, 5: 1.05 V */
		return 0xA4;
	case 0x23: case 0x24: case 0x25:        /* LDO6, 7, 8: 1.8 V */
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

/*
 * May `value` go to `reg`? `ctrl` and `volts` are what BUCK2's two registers hold now: its voltage is changed only while
 * it is off, and it is switched on only at 1.3 V, with nothing else of its control register changed.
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
	return false;
}

static inline bool
b2l_pb02_camera_reads(uint8_t reg)
{
	return reg == B2L_PB02_BUCK2_CTRL || reg == B2L_PB02_BUCK2_VOLTS || b2l_pb02_ldo_value(reg) != 0;
}
#endif
