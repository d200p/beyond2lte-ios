/* SPDX-License-Identifier: BSD-2-Clause
 * The blocks of the chip that nothing here uses, switched off (round 148). Boot 156 drew 383 mA with the display off and the
 * processors 3 % busy, and all sixteen blocks of b2l_domains.h had power: the boot chain leaves them on, and stock switches
 * off the ones without a user as its drivers come up. These ten are the neural processor's, the signal processor's, the part
 * of the image processor that makes finished pictures (iOS makes them itself from the sensor's), the vision one and the 2D
 * one: no file here has an address of theirs. Not among them: audio, display, g3d, fsys0a (USB), isppre (the cameras'
 * receiver) and mfc (video). Round 171: vts, the microphones' wake word, is the tenth. Stock has it on only while it listens
 * for that word: an ordinary recording goes codec, UAIF0, WDMA, and only a phone whose tree says "share vts sram" lets
 * the sound's block borrow its memory; this one's does not.
 *
 * As stock does it, and as b2l_camera.c does with its own: the secure monitor is told first, which keeps what it has set in
 * there; then the setting's bit 0; then the state in the next word. A child goes before its parent (npu1 before npu0, dsps
 * before dspm, vra2 before isplp: the phone's device tree). One that does not go off comes on again and nothing more is
 * tried: half off is the one state that must not be left.
 *
 * Nobody ever switches them on again: only a start of the phone does.
 */
#ifndef B2L_BLOCKS_OFF_H
#define B2L_BLOCKS_OFF_H
#include <stdbool.h>
#include <stdint.h>
#include "b2l_domains.h"

#define B2L_BLOCKS_OFF_COUNT    10u
#define B2L_BLOCKS_OFF_WAIT_US  20000u

struct b2l_block {
	uint16_t at;            /* in the PMU, as b2l_domains has it */
	uint32_t monitor;       /* what the monitor knows it by: the phone's device tree, need_smc */
};
static const struct b2l_block b2l_blocks_off[B2L_BLOCKS_OFF_COUNT] = {
	{ 0x1d80, 0x17a20204 },         /* npu1 */
	{ 0x1d00, 0x17920204 },         /* npu0 */
	{ 0x1f00, 0x17f20204 },         /* dsps */
	{ 0x1e80, 0x17ca0204 },         /* dspm */
	{ 0x2b00, 0x17610204 },         /* vra2 */
	{ 0x2480, 0x17410204 },         /* isplp */
	{ 0x2400, 0x17710204 },         /* isphq */
	{ 0x2580, 0x18070204 },         /* iva */
	{ 0x2300, 0x18a10204 },         /* g2d */
	{ 0x2a80, 0x15410204 },         /* vts */
};

struct b2l_blocks_io {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t offset);
	void (*write)(void *ctx, uint32_t offset, uint32_t value);
	uint32_t (*monitor)(void *ctx, bool on, const struct b2l_block *block);         /* 0: it agrees */
	void (*delay_us)(void *ctx, uint32_t us);
};

enum b2l_block_end {
	B2L_BLOCK_OFF,          /* it has no power any more */
	B2L_BLOCK_WAS_OFF,
	B2L_BLOCK_REFUSED,      /* the monitor says no: nothing was touched */
	B2L_BLOCK_ON_AGAIN,     /* it did not go off, and has its power back */
	B2L_BLOCK_STUCK,        /* neither */
};

static inline bool
b2l_block_wait(const struct b2l_blocks_io *io, uint32_t at, uint32_t state)
{
	for (uint32_t waited = 0;; waited += 10) {
		if ((io->read(io->ctx, at + 4) & 1u) == state) {
			return true;
		}
		if (waited >= B2L_BLOCKS_OFF_WAIT_US) {
			return false;
		}
		io->delay_us(io->ctx, 10);
	}
}

static inline enum b2l_block_end
b2l_block_off(const struct b2l_blocks_io *io, const struct b2l_block *block)
{
	if ((io->read(io->ctx, block->at + 4u) & 1u) == 0) {
		return B2L_BLOCK_WAS_OFF;
	}
	if (io->monitor(io->ctx, false, block) != 0) {
		return B2L_BLOCK_REFUSED;
	}
	io->write(io->ctx, block->at, io->read(io->ctx, block->at) & ~1u);
	if (b2l_block_wait(io, block->at, 0)) {
		return B2L_BLOCK_OFF;
	}
	io->write(io->ctx, block->at, io->read(io->ctx, block->at) | 1u);
	const bool on = b2l_block_wait(io, block->at, 1);
	return on && io->monitor(io->ctx, true, block) == 0 ? B2L_BLOCK_ON_AGAIN : B2L_BLOCK_STUCK;
}

/* All of them, in order. A bit for each that is off now (b2l_domains' order); `last' says how the last one looked at ended
 * and `left' how many were not looked at. After one that did not go off, or whose monitor said no, its parent is next: end. */
static inline uint32_t
b2l_blocks_off_all(const struct b2l_blocks_io *io, enum b2l_block_end *last, unsigned *left)
{
	uint32_t off = 0;

	*last = B2L_BLOCK_WAS_OFF;
	*left = B2L_BLOCKS_OFF_COUNT;
	for (unsigned i = 0; i < B2L_BLOCKS_OFF_COUNT; i++) {
		*last = b2l_block_off(io, &b2l_blocks_off[i]);
		--*left;
		if (*last != B2L_BLOCK_OFF && *last != B2L_BLOCK_WAS_OFF) {
			break;
		}
		for (unsigned d = 0; d < B2L_DOMAINS_COUNT; d++) {
			off |= b2l_domains[d].at == b2l_blocks_off[i].at ? 1u << d : 0;
		}
	}
	return off;
}
#endif
