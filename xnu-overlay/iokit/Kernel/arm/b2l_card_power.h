/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: the memory card's two supplies, both of the main power chip (S2MPS19): LDO15M ("vmmc", the card itself) and LDO2M
 * ("vqmmc", its six wires). The phone's device tree gives the card 2.8 V and nothing else, and the wires 2.8 V until a card is asked for its
 * 1.8 V modes, which this port does not do: so each is at 2.8 V, on or off, and b2l_pmic_rw (B2LMali.cpp) writes nothing else there.
 * Register: [5:0] = 1.8 V + 25 mV a step, bits 7 and 6 on. No kernel types: tests/test_sd.py compiles this file as it is.
 */
#ifndef B2L_CARD_POWER_H
#define B2L_CARD_POWER_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_CARD_WIRES_REG      0x47u           /* LDO2M */
#define B2L_CARD_REG            0x54u           /* LDO15M */
#define B2L_CARD_2V8            0x28u
#define B2L_CARD_ON             0xC0u
#define B2L_CARD_MV(v)          (1800u + 25u * ((v) & 0x3fu))

static inline bool
b2l_card_may_write(uint32_t reg, uint8_t value)
{
	return (reg == B2L_CARD_WIRES_REG || reg == B2L_CARD_REG) && (value == B2L_CARD_2V8 || value == (B2L_CARD_2V8 | B2L_CARD_ON));
}
#endif
