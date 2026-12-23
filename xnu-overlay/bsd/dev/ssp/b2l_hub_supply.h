/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 144: the sensor hub's supply, LDO21 of the S2MPS19 PMIC. Plain C (tests/test_hub_supply.py).
 *
 * The phone's device tree gives the hub's node this rail by name (vdd_mcu_1p8: 1.8 V, never more, never less) and calls
 * it always on, which is an instruction to Linux and not a promise of the boot loader's: Samsung's hub driver asks for
 * it at every start. iOS started from TWRP found it on, left on by TWRP's kernel; after a real power-on nobody had
 * switched it on, and the hub's ROM said nothing in any of the three starts (boot 149; the orientation "unknown" for the
 * whole of boots 148 and 149).
 *
 * Facts, from Samsung's kernel for this phone (the regulator's entry in the owner's own copy says the same): the rail is
 * register 0x5a of the PMIC's own page (type 1 of ACPM's MFD channel); bits 7:6 are its mode, 3 on, 0 off; bits 5:0 the
 * level, 0.7 V + 25 mV each, so 1.8 V is 44. Only this register is written, only these two values, and only when the
 * rail is off: a rail that is on is another's decision, whatever its level.
 */
#ifndef B2L_HUB_SUPPLY_H
#define B2L_HUB_SUPPLY_H
#include <stdint.h>

#define B2L_PMIC_TYPE_MAIN      1               /* s2mps19_core.c I2C_ADDR_PMIC */
#define B2L_HUB_LDO_REG         0x5au
#define B2L_HUB_LDO_MODE        0xc0u           /* bits 7:6; all set: on */
#define B2L_HUB_LDO_LEVEL       0x3fu
#define B2L_HUB_LDO_1V8         44u             /* (1800 - 700) / 25 */

/* what b2l_hub_supply() answers */
#define B2L_HUB_SUPPLY_FAILED   (-1)            /* the PMIC does not answer, or did not take the change */
#define B2L_HUB_SUPPLY_OFF      0               /* it is off, and was only to be looked at */
#define B2L_HUB_SUPPLY_ON       1               /* it was on already: nothing written */
#define B2L_HUB_SUPPLY_SWITCHED 2               /* it was off, it is on now */

/* One register of the PMIC: read (mask 0) or update; 0: done. */
typedef int (*b2l_pmic_register)(void *ctx, uint8_t reg, uint8_t value, uint8_t mask, uint8_t *read);

/* The rail as the hub needs it. The level is set and read back while the rail is still off. */
static inline int
b2l_hub_supply_check(b2l_pmic_register call, void *ctx, int apply, uint8_t *was, uint8_t *is)
{
	uint8_t v = 0;

	*was = *is = 0;
	if (call(ctx, B2L_HUB_LDO_REG, 0, 0, &v) != 0) {
		return B2L_HUB_SUPPLY_FAILED;
	}
	*was = *is = v;
	if ((v & B2L_HUB_LDO_MODE) != 0) {
		return B2L_HUB_SUPPLY_ON;
	}
	if (!apply) {
		return B2L_HUB_SUPPLY_OFF;
	}
	if ((v & B2L_HUB_LDO_LEVEL) != B2L_HUB_LDO_1V8 &&
	    call(ctx, B2L_HUB_LDO_REG, B2L_HUB_LDO_1V8, B2L_HUB_LDO_LEVEL, NULL) != 0) {
		return B2L_HUB_SUPPLY_FAILED;
	}
	if (call(ctx, B2L_HUB_LDO_REG, 0, 0, &v) != 0 || v != B2L_HUB_LDO_1V8) {
		*is = v;
		return B2L_HUB_SUPPLY_FAILED;
	}
	if (call(ctx, B2L_HUB_LDO_REG, B2L_HUB_LDO_MODE, B2L_HUB_LDO_MODE, NULL) != 0 || call(ctx, B2L_HUB_LDO_REG, 0, 0, &v) != 0) {
		return B2L_HUB_SUPPLY_FAILED;
	}
	*is = v;
	return v == (B2L_HUB_LDO_MODE | B2L_HUB_LDO_1V8) ? B2L_HUB_SUPPLY_SWITCHED : B2L_HUB_SUPPLY_FAILED;
}
#endif
