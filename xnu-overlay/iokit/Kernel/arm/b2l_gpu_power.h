/* SPDX-License-Identifier: BSD-2-Clause
 * The GPU's block without power while the display is off (round 164).
 *
 * Its cores and its cache lose theirs a moment after the last job, but the block around them, with its clock tree and its PLL,
 * stayed as the boot chain left it: 47 mW on the GPU's supply in half an hour in which the GPU did nothing (boot 177). The stock
 * kernel takes the block's power 50 ms after the last job. What it writes, in which order, and what it keeps meanwhile are facts
 * from its published tables for this chip (GPL: nothing copied): fourteen registers are read; the secure monitor is told; the block
 * goes; then its clock's choice, and the PLL. Back: the PLL; the part that holds the clock tree off and on, which the block hangs on;
 * the block; the monitor; the fourteen registers.
 *
 * After it the GPU is as after a start: B2LMali.cpp resets it before the next job, as it does after a fault that needed more.
 *
 * Nothing but C's own types: tests/test_gpu_power.py compiles this file as it is.
 */
#ifndef B2L_GPU_POWER_H
#define B2L_GPU_POWER_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_GP_PMU              0x15860000u
#define B2L_GP_TREE             0x18400000u     /* the GPU's own clocks */
#define B2L_GP_TOP              0x1a240000u
#define B2L_GP_BLOCK            (B2L_GP_PMU + 0x2100u)  /* its state in the next word, bit 0, as every block's */
#define B2L_GP_HOLDER           (B2L_GP_PMU + 0x2380u)
#define B2L_GP_BLOCK_OUT        (B2L_GP_PMU + (0x2120u | 0xc000u))      /* a bit is set by writing its number there */
#define B2L_GP_PLL              (B2L_GP_TOP + 0x140u)
#define B2L_GP_PLL_LOCK         (B2L_GP_TOP + 0x148u)
#define B2L_GP_MONITOR          0x18410204u     /* what the monitor knows the block by: the phone's device tree */
#define B2L_GP_WAIT_US          20000u
#define B2L_GP_SETTLE_US        280u
#define B2L_GP_GONE_US          138u
#define B2L_GP_KEPT             14u

static const uint32_t b2l_gp_kept[B2L_GP_KEPT] = {
	B2L_GP_TREE + 0x1804u, B2L_GP_TREE + 0x1800u, B2L_GP_TREE + 0x1000u, B2L_GP_TREE + 0x0100u, B2L_GP_TREE + 0x0120u,
	B2L_GP_TREE + 0x0140u, B2L_GP_TREE + 0x0820u, B2L_GP_TREE + 0x0824u, B2L_GP_TREE + 0x303cu, B2L_GP_TREE + 0x0804u,
	B2L_GP_TREE + 0x0800u, 0x18420104u, 0x18430080u, 0x18430000u };

struct b2l_gp_io {
	void *ctx;
	uint32_t (*read)(void *ctx, uint32_t at);
	void (*write)(void *ctx, uint32_t at, uint32_t value);
	uint32_t (*monitor)(void *ctx, bool on, uint32_t block);        /* 0: it agrees */
	void (*delay_us)(void *ctx, uint32_t us);
};

struct b2l_gpu_power {
	bool off;
	uint32_t kept[B2L_GP_KEPT];
};

static inline void
b2l_gp_bits(const struct b2l_gp_io *io, uint32_t at, uint32_t mask, uint32_t value)
{
	io->write(io->ctx, at, (io->read(io->ctx, at) & ~mask) | value);
}

static inline bool
b2l_gp_wait(const struct b2l_gp_io *io, uint32_t block, uint32_t state)
{
	for (uint32_t waited = 0;; waited += 5) {
		if ((io->read(io->ctx, block + 4u) & 1u) == state) {
			return true;
		}
		if (waited >= B2L_GP_WAIT_US) {
			return false;
		}
		io->delay_us(io->ctx, 5);
	}
}

/* True: it has power, its clocks and what it kept. False: it did not come; every step may be done again. */
static inline bool
b2l_gp_on(struct b2l_gpu_power *p, const struct b2l_gp_io *io)
{
	if (!p->off) {
		return true;
	}
	io->write(io->ctx, B2L_GP_PLL_LOCK, 0x30000003u);
	b2l_gp_bits(io, B2L_GP_PLL, 0x10u, 0x10u);
	b2l_gp_bits(io, B2L_GP_HOLDER, 1u, 0);
	if (!b2l_gp_wait(io, B2L_GP_HOLDER, 0)) {
		return false;
	}
	io->write(io->ctx, B2L_GP_BLOCK_OUT, 2);
	io->delay_us(io->ctx, B2L_GP_SETTLE_US);
	b2l_gp_bits(io, B2L_GP_HOLDER, 1u, 1u);
	if (!b2l_gp_wait(io, B2L_GP_HOLDER, 1)) {
		return false;
	}
	io->delay_us(io->ctx, B2L_GP_SETTLE_US);
	b2l_gp_bits(io, B2L_GP_BLOCK, 1u, 1u);
	if (!b2l_gp_wait(io, B2L_GP_BLOCK, 1) || io->monitor(io->ctx, true, B2L_GP_MONITOR) != 0) {
		return false;
	}
	for (unsigned i = 0; i < B2L_GP_KEPT; i++) {
		io->write(io->ctx, b2l_gp_kept[i], p->kept[i]);
	}
	p->off = false;
	return true;
}

enum b2l_gp_end {
	B2L_GP_OFF,
	B2L_GP_REFUSED,         /* the monitor says no: nothing was touched */
	B2L_GP_ON_AGAIN,        /* it did not go, and is as it was */
	B2L_GP_LOST             /* neither: `off' stays, for b2l_gp_on() to be tried again */
};

/* The GPU's cores are off and nothing runs on it. */
static inline enum b2l_gp_end
b2l_gp_off(struct b2l_gpu_power *p, const struct b2l_gp_io *io)
{
	if (p->off) {
		return B2L_GP_OFF;
	}
	for (unsigned i = 0; i < B2L_GP_KEPT; i++) {
		p->kept[i] = io->read(io->ctx, b2l_gp_kept[i]);
	}
	if (io->monitor(io->ctx, false, B2L_GP_MONITOR) != 0) {
		return B2L_GP_REFUSED;
	}
	b2l_gp_bits(io, B2L_GP_TREE + 0x303cu, 4u, 0);
	b2l_gp_bits(io, B2L_GP_BLOCK, 1u, 0);
	p->off = true;
	if (!b2l_gp_wait(io, B2L_GP_BLOCK, 0)) {
		return b2l_gp_on(p, io) ? B2L_GP_ON_AGAIN : B2L_GP_LOST;
	}
	io->delay_us(io->ctx, B2L_GP_GONE_US);
	b2l_gp_bits(io, B2L_GP_TREE + 0x0100u, 0x10u, 0);
	b2l_gp_bits(io, B2L_GP_PLL, 0x10u, 0);
	io->write(io->ctx, B2L_GP_PLL_LOCK, 0x10000001u);
	return B2L_GP_OFF;
}
#endif
