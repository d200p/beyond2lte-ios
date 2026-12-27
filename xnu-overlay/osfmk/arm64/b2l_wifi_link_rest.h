/*
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * S10 port, round 151: the deeper rest of the radio's PCIe link, L1.2 (b2l_wifi_diag.c).
 *
 * The link was brought up without any of PCIe's ways to rest: its reference clock, PLL, transmitters and receivers were on
 * all night for a look every 50 ms. With L1.2 both ends switch the pair off by themselves after some microseconds without traffic,
 * the clock as well, and are back in about 0.1 ms for whoever has something to say. Round 164: allowed to, the link never did
 * (boot 177: 0 looks of 40), for a chip that is awake keeps it. A chip in D3hot does not (b2l_wifi_sleep.h), and that is when it rests.
 * Round 167: not even then (boot 178: awake in 1280 looks of 1299). Both ends of a link go to rest when each hears the other fall silent, and
 * this end had been told not to notice silence: bit 3 of the PCS's 0xec, which Samsung's driver sets for the few instructions of an access
 * to the controller's own configuration, and which was set here once, when the link was made, for good. It listens now while the chip
 * sleeps; and whoever wants the chip's configuration then has the link awake first, and held awake as long as it takes.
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
	B2L_REST_CHIP,                  /* the chip's configuration */
	B2L_REST_PCS                    /* 0x13ee0000: between the controller and its transmitter */
};

struct b2l_rest_io {
	void *ctx;
	uint32_t (*read)(void *ctx, enum b2l_rest_window w, uint32_t at);
	void (*write)(void *ctx, enum b2l_rest_window w, uint32_t at, uint32_t value);
	void (*wait_us)(void *ctx, unsigned us);
};

#define B2L_REST_ROOT_LINK      0x80u   /* link control; the half above it is status, taken away by writing ones */
#define B2L_REST_CHIP_LINK      0xbcu
#define B2L_REST_BY_ITSELF     3u      /* its bits for L0s and L1 with the chip awake: never here */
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

/* With the chip awake the link is awake too; both ends have one clock, and the chip says when it needs it. */
static inline int
b2l_rest_awake(const struct b2l_rest_io *io)
{
	const uint32_t chip = b2l_rest_bits(io, B2L_REST_CHIP, B2L_REST_CHIP_LINK, 0xffff0000u | B2L_REST_BY_ITSELF,
	    B2L_REST_CLOCK_REQUEST | B2L_REST_ONE_CLOCK);
	const uint32_t root = b2l_rest_bits(io, B2L_REST_ROOT, B2L_REST_ROOT_LINK, 0xffff0000u | B2L_REST_BY_ITSELF, B2L_REST_ONE_CLOCK);

	return root != UINT32_MAX && chip != UINT32_MAX && ((root | chip) & B2L_REST_BY_ITSELF) == 0;
}

/* Neither L1.1 nor L1.2, the chip first: plain L1 is all the link does. */
static inline void
b2l_rest_undo(const struct b2l_rest_io *io)
{
	(void)b2l_rest_bits(io, B2L_REST_CHIP, 0x248, 0xfu, 0);
	(void)b2l_rest_bits(io, B2L_REST_ROOT, 0x158, 0xfu, 0);
}

/* Once for each time the chip was started: L1.2 for whenever the link is in L1. 0: not the two ends this is for (nothing
 * was written), or one of them did not take it (b2l_rest_undo). */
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
	if (!b2l_rest_awake(io)) {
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

/* Whether this end hears that the other has fallen silent: without it the link never rests. 1: it took it. */
static inline int
b2l_rest_listen(const struct b2l_rest_io *io, int on)
{
	const uint32_t is = b2l_rest_bits(io, B2L_REST_PCS, 0xec, on ? 8u : 0, on ? 0 : 8u);

	return is != UINT32_MAX && ((is & 8u) == 0) == (on != 0);
}

/* Awake, and kept so until b2l_rest_let_go(). 0: it did not wake within 3 ms, and nobody may ask the chip for anything. */
static inline int
b2l_rest_hold(const struct b2l_rest_io *io)
{
	io->write(io->ctx, B2L_REST_ELBI, 0x40, 1);
	(void)b2l_rest_bits(io, B2L_REST_ELBI, 0xf4, 1, 0);             /* as it is told here, not when an access comes by */
	for (unsigned n = 0; n < 300; n++) {
		if ((io->read(io->ctx, B2L_REST_ELBI, 0x74) & 0x1fu) == 0x11u) {
			return 1;
		}
		io->wait_us(io->ctx, 10);
	}
	return 0;
}

static inline void
b2l_rest_let_go(const struct b2l_rest_io *io)
{
	(void)b2l_rest_bits(io, B2L_REST_ELBI, 0xf4, 0, 1);
	io->write(io->ctx, B2L_REST_ELBI, 0x40, 0);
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
#endif
