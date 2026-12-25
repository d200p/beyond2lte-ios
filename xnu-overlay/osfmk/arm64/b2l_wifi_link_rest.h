/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 151: the radio's PCIe link asleep between two looks at the chip, in the dark (b2l_wifi_diag.c).
 *
 * The link was brought up without any of PCIe's ways to rest: its reference clock, PLL, transmitters and receivers were on
 * all night for a look every 50 ms, and a chip whose link never rests keeps its own fast clock too. With L1.2 both ends
 * switch the pair off by themselves after some microseconds without traffic, the clock as well, and are back in about 0.1 ms
 * for whoever has something to say: a register of the chip's read or written here, or the chip with a frame (CLKREQ).
 *
 * What is written, and in which order, are facts from Samsung's published driver for this chip (pcie-exynos-host-v0.c and .h,
 * GPL: nothing copied): the times both ends are told, the bits that allow it, and the small sequencer beside the controller
 * (SQ below) that sets the receiver's clock recovery straight after each L1.2, which software would be too late for. Both
 * ends are asked first whether they are what these are for: the capabilities at the places they are written to.
 *
 * Nothing but C's own types: tests/test_wifi_link_rest.py compiles this file as it is.
 */
#ifndef B2L_WIFI_LINK_REST_H
#define B2L_WIFI_LINK_REST_H

#include <stdint.h>

enum b2l_rest_window {
	B2L_REST_ELBI,                  /* 0x13ed0000: the controller's own registers */
	B2L_REST_SQ,                    /* 0x13ec0000: the sequencer */
	B2L_REST_ROOT,                  /* 0x13f00000: this end's configuration */
	B2L_REST_CHIP                   /* the chip's configuration */
};

struct b2l_rest_io {
	void *ctx;
	uint32_t (*read)(void *ctx, enum b2l_rest_window w, uint32_t at);
	void (*write)(void *ctx, enum b2l_rest_window w, uint32_t at, uint32_t value);
};

#define B2L_REST_ROOT_LINK      0x80u   /* link control; the half above it is status, taken away by writing ones */
#define B2L_REST_CHIP_LINK      0xbcu
#define B2L_REST_MAY            3u      /* its bits for L0s and L1 */
#define B2L_REST_L1             2u
#define B2L_REST_ONE_CLOCK      0x40u
#define B2L_REST_CLOCK_REQUEST  0x100u
#define B2L_REST_L1SS           0x40a0000fu     /* L1.1 and L1.2, both ways into them; L1.2 when 160 us are to be had */

struct b2l_rest_pair {
	uint16_t at;
	uint32_t value;
};

/* Where the four blocks are, ten turns at most, and the program: on L1.2's end, until the receiver has its frequency (PCS
 * 0x1ec bit 5), its clock recovery reset by three writes to 0xd0; then the event is taken away and the count cleared. */
static const struct b2l_rest_pair b2l_rest_sequence[] = {
	{ 0x030, 0x13ed0000 }, { 0x034, 0x13ef0000 }, { 0x038, 0x13ee0000 }, { 0x03c, 0x13ec0000 }, { 0x010, 0x0000000b },
	{ 0x040, 0x0002ffff }, { 0x100, 0x50000004 }, { 0x104, 0x0000ffff }, { 0x108, 0x20930014 }, { 0x10c, 0x0000000a },
	{ 0x110, 0x40030044 }, { 0x114, 0x00000001 }, { 0x118, 0x50000004 }, { 0x11c, 0x00000020 }, { 0x120, 0x209101ec },
	{ 0x124, 0x00000020 }, { 0x128, 0x400200d0 }, { 0x12c, 0x000000c0 }, { 0x130, 0x400200d0 }, { 0x134, 0x00000080 },
	{ 0x138, 0x400200d0 }, { 0x13c, 0x00000000 }, { 0x140, 0x100101ec }, { 0x144, 0x00000020 }, { 0x148, 0x70000004 },
	{ 0x14c, 0x00000010 }, { 0x150, 0x40030010 }, { 0x154, 0x0001000b }, { 0x158, 0x80000000 }, { 0x15c, 0x00000000 },
	{ 0x000, 0x00000001 } };

static inline uint32_t
b2l_rest_bits(const struct b2l_rest_io *io, enum b2l_rest_window w, uint32_t at, uint32_t clear, uint32_t set)
{
	io->write(io->ctx, w, at, (io->read(io->ctx, w, at) & ~clear) | set);
	return io->read(io->ctx, w, at);
}

/* The link may rest, or not. This end first when it may, the chip first when not: never the chip alone. */
static inline int
b2l_rest_allow(const struct b2l_rest_io *io, int may)
{
	uint32_t root, chip;

	if (!may) {
		chip = b2l_rest_bits(io, B2L_REST_CHIP, B2L_REST_CHIP_LINK, 0xffff0000u | B2L_REST_MAY, 0);
		root = b2l_rest_bits(io, B2L_REST_ROOT, B2L_REST_ROOT_LINK, 0xffff0000u | B2L_REST_MAY, 0);
	} else {
		root = b2l_rest_bits(io, B2L_REST_ROOT, B2L_REST_ROOT_LINK, 0xffff0000u | B2L_REST_MAY, B2L_REST_ONE_CLOCK | B2L_REST_L1);
		chip = b2l_rest_bits(io, B2L_REST_CHIP, B2L_REST_CHIP_LINK, 0xffff0000u | B2L_REST_MAY,
		    B2L_REST_CLOCK_REQUEST | B2L_REST_ONE_CLOCK | B2L_REST_L1);
	}
	return root != UINT32_MAX && chip != UINT32_MAX && (root & B2L_REST_MAY) == (may ? B2L_REST_L1 : 0) &&
	    (chip & B2L_REST_MAY) == (may ? B2L_REST_L1 : 0);
}

/* Once for each time the chip was started: everything but the leave to rest. 0: not the two ends this is for (nothing was
 * written), or one of them did not take it (they may not rest). */
static inline int
b2l_rest_prepare(const struct b2l_rest_io *io)
{
	const unsigned n = sizeof(b2l_rest_sequence) / sizeof(b2l_rest_sequence[0]);
	int good = 1;

	if (io->read(io->ctx, B2L_REST_CHIP, 0) != 0x447514e4u || (io->read(io->ctx, B2L_REST_CHIP, 0xac) & 0xffu) != 0x10u ||
	    (io->read(io->ctx, B2L_REST_CHIP, 0x240) & 0xffffu) != 0x1eu || (io->read(io->ctx, B2L_REST_ROOT, 0x70) & 0xffu) != 0x10u ||
	    (io->read(io->ctx, B2L_REST_ROOT, 0x150) & 0xffffu) != 0x1eu) {
		return 0;
	}
	if (!b2l_rest_allow(io, 0)) {
		return 0;
	}
	io->write(io->ctx, B2L_REST_ELBI, 0x34, 0x10);                  /* L1.2's end is an event for the sequencer */
	for (unsigned i = 0; i < n; i++) {
		io->write(io->ctx, B2L_REST_SQ, b2l_rest_sequence[i].at, b2l_rest_sequence[i].value);
	}
	for (unsigned i = 0; i + 1 < n; i++) {
		good &= io->read(io->ctx, B2L_REST_SQ, b2l_rest_sequence[i].at) == b2l_rest_sequence[i].value;
	}
	io->write(io->ctx, B2L_REST_ELBI, 0x2f0, 0);                    /* the clock is not kept from an access in L1.2 */
	good &= b2l_rest_bits(io, B2L_REST_CHIP, 0x24c, UINT32_MAX, 0x69) == 0x69;      /* the power is there after 130 us */
	(void)b2l_rest_bits(io, B2L_REST_CHIP, 0x1b4, UINT32_MAX, 0x10031003);          /* how long the chip can wait: 3 ms */
	good &= (b2l_rest_bits(io, B2L_REST_CHIP, 0xd4, 0xffff0000u, 0x400) & 0x400u) != 0;
	good &= (b2l_rest_bits(io, B2L_REST_ROOT, 0x158, 0, B2L_REST_L1SS | 0x2000u) & B2L_REST_L1SS) == B2L_REST_L1SS;
	good &= b2l_rest_bits(io, B2L_REST_ROOT, 0x15c, UINT32_MAX, 0x69) == 0x69;
	good &= b2l_rest_bits(io, B2L_REST_ROOT, 0xb44, UINT32_MAX, 0xea) == 0xea;
	good &= (b2l_rest_bits(io, B2L_REST_ROOT, 0x98, UINT32_MAX, 0x400) & 0x400u) != 0;
	good &= (b2l_rest_bits(io, B2L_REST_CHIP, 0x248, 0, B2L_REST_L1SS | 0xa00u) & B2L_REST_L1SS) == B2L_REST_L1SS;
	return good;
}

/* Where the link is: 0 awake (or on its way), 1 in L1, 2 in L1.2. Looking does not wake it. */
static inline int
b2l_rest_where(const struct b2l_rest_io *io)
{
	if ((io->read(io->ctx, B2L_REST_ELBI, 0x74) & 0x1fu) != 0x14u) {
		return 0;
	}
	return (io->read(io->ctx, B2L_REST_ELBI, 0x20) & (1u << 23)) != 0 ? 2 : 1;
}

/*
 * The first looks after it was allowed say whether it is worth anything. B2LBattery.cpp asks for it as the last of the dark's
 * measures, with a mark on the disk around the trial.
 */
#define B2L_REST_LOOKS          40u

enum b2l_rest_answer { B2L_REST_NOT_YET, B2L_REST_IN_FORCE, B2L_REST_REFUSED, B2L_REST_LOST };

struct b2l_rest {
	uint8_t ready, on, answer;
	unsigned looks, l1, l12;
	unsigned times;                 /* how often it was allowed */
};

/* Before a look at the chip: 1 when the trial has just come to its end (r->answer). */
static inline int
b2l_rest_saw(struct b2l_rest *r, int where)
{
	if (!r->on || r->answer != B2L_REST_NOT_YET) {
		return 0;
	}
	r->l1 += where == 1;
	r->l12 += where == 2;
	if (++r->looks < B2L_REST_LOOKS) {
		return 0;
	}
	r->answer = r->l1 + r->l12 >= B2L_REST_LOOKS / 2 ? B2L_REST_IN_FORCE : B2L_REST_REFUSED;
	return 1;
}
#endif
