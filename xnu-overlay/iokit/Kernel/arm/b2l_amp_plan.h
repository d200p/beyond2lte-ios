/* SPDX-License-Identifier: BSD-2-Clause
 * Round 151: the speakers' protection, what is given to the amplifiers and
 * how it lies in the kernel image.
 *
 * Each CS35L40 has a processor of its own. On Android the sound goes through
 * it: the program there knows how far the membrane moves and how warm the coil
 * is, from the voltage and the current it measures, and turns the sound down
 * by that; it also corrects what each of this phone's two speakers does to it.
 * The program (cs35l40-...-dsp1-spk-prot.wmfw) and the two speakers' tunings
 * (.bin) are the phone vendor's: they are in no public build and never in the
 * repository. The kernel carries this slot, empty (length 0), and
 * scripts/attach-amp-firmware.py fills it in a BOOT image on the owner's
 * computer, as attach-bt-firmware.py does for Bluetooth.
 *
 * What the script writes is not the files but what is to be done with them,
 * worked out on the computer: pieces, one after the other, each of them
 *   uint32 the first register, uint32 who << 30 | bytes, the bytes
 * (little endian, 4-byte aligned, the bytes in the order they go on the wire;
 * who: bit 0 the bottom speaker's amplifier, 0x40, bit 1 the top one's, 0x41).
 * So the kernel reads no firmware format, and the only registers a piece may
 * name are the processor's three memories. Shared with the host tests
 * (tests/test_amp_plan.py, tests/test_audio_two_speakers.py).
 */
#ifndef B2L_AMP_PLAN_H
#define B2L_AMP_PLAN_H
#include <stdint.h>
#include <stddef.h>

#define B2L_AMP_SLOT_CAP        (40u * 1024u)
#define B2L_AMP_SLOT_MAGIC_INIT { 'B', '2', 'L', '-', 'A', 'M', 'P', '-', 'D', 'S', 'P', '-', 'S', 'L', 'T', '1' }

struct b2l_amp_slot {
	uint8_t  magic[16];
	uint32_t length;      /* bytes of data in use; 0: empty */
	uint32_t reserved;    /* 0 */
	uint8_t  sha256[32];  /* of data[0 .. length) */
	uint8_t  data[B2L_AMP_SLOT_CAP];
};
_Static_assert(sizeof(struct b2l_amp_slot) == 56 + B2L_AMP_SLOT_CAP, "the slot's layout is the script's too");

struct b2l_amp_piece {
	uint32_t reg, bytes;
	unsigned who;
	const uint8_t *data;
};

/* The processor's memories, as the amplifier's registers show them (cs35l41's register list): 1 the sound's
 * working memory (X), 2 the coefficients' (Y), 3 the program's (P); 0 is none of them. X and Y are there twice,
 * packed (4 words of 24 bits in 3 registers) and a word a register; 4096 words of X, 2048 of Y, 4096 instructions
 * of 40 bits. */
static inline unsigned
b2l_amp_memory(uint32_t reg, uint32_t bytes)
{
	static const struct { uint32_t from, to; unsigned what; } memory[5] = {
		{ 0x02000000u, 0x02003000u, 1 }, { 0x02800000u, 0x02804000u, 1 },
		{ 0x02c00000u, 0x02c01800u, 2 }, { 0x03400000u, 0x03402000u, 2 },
		{ 0x03800000u, 0x03805000u, 3 },
	};

	for (unsigned i = 0; i < 5; i++) {
		if (reg >= memory[i].from && reg < memory[i].to) {
			return bytes <= memory[i].to - reg ? memory[i].what : 0;
		}
	}
	return 0;
}

/* The piece at `*at`, which moves past it. 1: a piece; 0: there are no more; -1: this is no plan. */
static inline int
b2l_amp_plan_next(const uint8_t *plan, uint32_t length, uint32_t *at, struct b2l_amp_piece *piece)
{
	const uint8_t *p = plan + *at;
	uint32_t head[2];

	if (*at == length) {
		return 0;
	}
	if (*at > length || length - *at < 8) {
		return -1;
	}
	for (unsigned i = 0; i < 2; i++, p += 4) {
		head[i] = (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
	}
	piece->reg = head[0];
	piece->bytes = head[1] & 0x3fffffffu;
	piece->who = head[1] >> 30;
	piece->data = p;
	if (piece->who == 0 || piece->bytes == 0 || (piece->bytes & 3) != 0 || (piece->reg & 3) != 0 ||
	    piece->bytes > length - *at - 8 || b2l_amp_memory(piece->reg, piece->bytes) == 0) {
		return -1;
	}
	*at += 8 + piece->bytes;
	return 1;
}

/* A plan is whole pieces to the end, and gives each amplifier something in each of the three memories. */
static inline int
b2l_amp_plan_good(const uint8_t *plan, uint32_t length)
{
	unsigned has[2] = { 0, 0 };
	struct b2l_amp_piece piece;
	uint32_t at = 0;
	int r;

	while ((r = b2l_amp_plan_next(plan, length, &at, &piece)) == 1) {
		for (unsigned a = 0; a < 2; a++) {
			if (piece.who >> a & 1) {
				has[a] |= 1u << b2l_amp_memory(piece.reg, piece.bytes);
			}
		}
	}
	return r == 0 && has[0] == 0xe && has[1] == 0xe;
}
#endif
