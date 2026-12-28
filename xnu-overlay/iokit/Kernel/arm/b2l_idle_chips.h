/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 171: the phone's chips that iOS has no use for, without their supplies.
 *
 * Samsung's kernel has a driver for each and puts it to rest at its start; here nobody told them anything, and each stayed as the boot
 * loader left it. What each is, and what its supply or switch is, by the phone's own device tree:
 *   the coil that spoke to old card readers (MST): three wires, its supply's switch gpg3-5, gpp4-5, gpp4-4: low, pulled down;
 *   the fingerprint reader under the glass (QBT2000): its supply's switch gph1-0: low;
 *   the heart rate sensor's light (MAX86915): its converter's switch gpg0-7: let go, pulled down (the chip itself: bsd/dev/b2l_nfc.c);
 *   the grip sensor (SX9330), which measures ten times a second for the telephone's transmitter: LDO17 of the small power chip, that
 *   Samsung keeps on also at rest because its modem asks for it; here no modem ever starts;
 *   the secure element of Samsung's cards (P3): LDO28M of the main power chip. Apple Pay could not use it.
 * The fingerprint reader's bank has the loudspeakers' resets, the coil's the flash light's: a pin is changed by itself.
 *
 * No kernel types: tests/test_idle_chips.py compiles this file as it is.
 */
#ifndef B2L_IDLE_CHIPS_H
#define B2L_IDLE_CHIPS_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_IDLE_GRIP_REG       0x2Eu           /* S2MPB02's LDO17: bit 7 on */
#define B2L_IDLE_GRIP_ON        0x80u
#define B2L_IDLE_CARD_REG       0x61u           /* S2MPS19's LDO28M: bits 7 and 6 on */
#define B2L_IDLE_CARD_ON        0xC0u

struct b2l_idle_pin {
	uint8_t block;                  /* 0: PERIC0's pins, 1: PERIC1's */
	uint8_t pin;
	uint16_t bank;
	bool out;                       /* an output, low; else an input */
	const char *what;
};
static const struct b2l_idle_pin b2l_idle_pins[] = {
	{ 1, 5, 0x0C0, true, "the card coil's supply" },
	{ 1, 5, 0x000, true, "the card coil" },
	{ 1, 4, 0x000, true, "the card coil's data" },
	{ 1, 0, 0x100, true, "the fingerprint reader's supply" },
	{ 0, 7, 0x080, false, "the heart sensor's light" },
};
#define B2L_IDLE_PINS (sizeof(b2l_idle_pins) / sizeof(b2l_idle_pins[0]))

/* As it is wanted? con, level and pull: its bank's three words. */
static inline bool
b2l_idle_pin_rests(const struct b2l_idle_pin *p, uint32_t con, uint32_t level, uint32_t pull)
{
	return (con >> (4 * p->pin) & 0xfu) == (p->out ? 1u : 0u) && (!p->out || (level >> p->pin & 1u) == 0) && (pull >> (4 * p->pin) & 0xfu) == 1u;
}

/* The grip sensor's supply and no other bit of its register; the other one likewise. */
static inline bool
b2l_idle_grip_may(uint8_t reg, uint8_t value)
{
	return reg == B2L_IDLE_GRIP_REG && (value & B2L_IDLE_GRIP_ON) == 0;
}
static inline bool
b2l_idle_card_may(uint32_t reg, uint8_t value)
{
	return reg == B2L_IDLE_CARD_REG && (value & B2L_IDLE_CARD_ON) == 0;
}

#endif
