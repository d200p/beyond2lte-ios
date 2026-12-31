/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 177: the wires to the S10's wireless charging receiver (IDT P9320 at 0x3b), for the battery driver (iokit's b2l_pad.h has what is
 * said to it and when). It hangs alone on the second I2C of CMGP's USI03, beside the bus of the charger and the gauge.
 *
 * Only while a pad is there: the receiver lives on what the pad gives. The bus is opened for a talk and its clocks are left as they were
 * found after it. 100 kHz, as the phone's device tree wants, reckoned for the 200 MHz the stock kernel runs it at: at a slower clock
 * it is slower, never faster. One byte a message, sixteen bits of address, a stop after each half, as there.
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <kern/clock.h>
#include <libkern/libkern.h>
#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <stdbool.h>
#include <stdint.h>

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);
extern void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);        /* b2l_shub.c */
bool b2l_pad_rx(uint16_t reg, uint8_t *v, bool write);
void b2l_pad_rx_rest(void);

#define RECEIVER                0x3bu
/* CMU_CMGP: the block's bus clock, its own clock, its reset's; its request */
#define CMU_PA                  0x15C00000ull
#define GATE_ON                 ((1u << 20) | (1u << 21))
#define QCH_ON                  3u
static const uint32_t gates[][2] = { { 0x2030, GATE_ON }, { 0x202C, GATE_ON }, { 0x2048, GATE_ON }, { 0x3028, QCH_ON } };
#define GATES                   (sizeof(gates) / sizeof(gates[0]))
/* the pins: gpm14-0 and gpm15-0, function 3, no pull */
#define PINS_PA                 0x15C30000ull
#define CLOCK_CON               0x1C0
#define DATA_CON                0x1E0
#define PIN_I2C                 3u
#define USI_PA                  0x15C22000ull
#define USI_WORD                0x034
#define USI_I2C                 4u
#define BUS_PA                  0x15D70000ull

#define CTL                     0x00
#define  CTL_MASTER             (1u << 3)
#define  CTL_IN                 (1u << 6)
#define  CTL_OUT                (1u << 7)
#define  CTL_RESET              (1u << 31)
#define FIFO_CTL                0x04
#define TRAILING                0x08
#define INT_EN                  0x20
#define INT_STATUS              0x24
#define  INT_DONE               (1u << 7)
#define  INT_WRONG              (0xfu << 8)
#define FIFO_STATUS             0x30
#define  FIFO_IN_EMPTY          (1u << 24)
#define  FIFO_OUT_EMPTY         (1u << 8)
#define TX                      0x34
#define RX                      0x38
#define CONF                    0x40
#define AUTO                    0x44
#define TIMEOUT                 0x48
#define FS1                     0x60
#define FS2                     0x64
#define FS3                     0x68
#define ADDRESS                 0x70
#define USI_CON                 0xC4
/* 200 MHz / ((125 + 1) x 16), and the two marks inside a period that go with it */
#define FS_DIV                  125u
#define FS_HIGH                 0xF8u
#define FS_START                0xFCu
#define LOOK_US                 50
#define LOOKS                   400u            /* 20 ms: a message takes 0.4 */

static vm_offset_t cmu, pins, usi, bus;
static uint32_t was[GATES];
static bool open_now;

static inline uint32_t
rd(vm_offset_t base, uint32_t off)
{
	const uint32_t v = *(volatile uint32_t *)(base + off);

	__asm__ volatile("dmb oshld" ::: "memory");
	return v;
}

static inline void
wr(vm_offset_t base, uint32_t off, uint32_t v)
{
	*(volatile uint32_t *)(base + off) = v;
	__asm__ volatile("dsb oshst" ::: "memory");
}

static void
bus_begin(void)
{
	wr(bus, USI_CON, 0);
	wr(bus, CTL, rd(bus, CTL) | CTL_RESET);
	wr(bus, CTL, rd(bus, CTL) & ~CTL_RESET);
	wr(bus, FS3, (rd(bus, FS3) & ~(0xffu << 16)) | FS_DIV << 16);
	wr(bus, FS2, (rd(bus, FS2) & ~0xffu) | FS_HIGH);
	wr(bus, FS1, (rd(bus, FS1) & ~(0xffu << 16)) | FS_START << 16);
	wr(bus, CTL, CTL_MASTER);
	wr(bus, TRAILING, 0xffffff);
	wr(bus, CONF, rd(bus, CONF) | 1u << 31);
	wr(bus, TIMEOUT, rd(bus, TIMEOUT) & ~(1u << 31));
	wr(bus, FIFO_CTL, 3u | 8u << 4 | 8u << 16);
	wr(bus, INT_EN, INT_DONE | INT_WRONG);          /* (nobody takes the line: they show in the status) */
}

static bool
bus_open(void)
{
	if (bus == 0) {
		cmu = ml_io_map(CMU_PA, 0x4000);
		pins = ml_io_map(PINS_PA, 0x1000);
		usi = ml_io_map(USI_PA, 0x1000);
		if (cmu == 0 || pins == 0 || usi == 0 || (bus = ml_io_map(BUS_PA, 0x1000)) == 0) {
			return false;
		}
	}
	for (unsigned i = 0; i < GATES; i++) {
		was[i] = rd(cmu, gates[i][0]);
		wr(cmu, gates[i][0], was[i] | gates[i][1]);
	}
	open_now = true;
	delay(50);
	if ((rd(usi, USI_WORD) & 7) != USI_I2C) {
		wr(usi, USI_WORD, USI_I2C);
	}
	b2l_pins_rmw((volatile uint32_t *)(pins + CLOCK_CON), 0xfu, PIN_I2C);
	b2l_pins_rmw((volatile uint32_t *)(pins + DATA_CON), 0xfu, PIN_I2C);
	b2l_pins_rmw((volatile uint32_t *)(pins + CLOCK_CON + 8), 0xfu, 0);
	b2l_pins_rmw((volatile uint32_t *)(pins + DATA_CON + 8), 0xfu, 0);
	bus_begin();
	return true;
}

static bool
message(uint8_t *b, unsigned n, bool in)
{
	const uint32_t what = n | (in ? 1u << 16 : 0) | 1u << 17;
	unsigned at = 0;

	wr(bus, INT_STATUS, rd(bus, INT_STATUS));
	wr(bus, ADDRESS, RECEIVER << 10);
	wr(bus, CTL, CTL_MASTER | (in ? CTL_IN : CTL_OUT));
	wr(bus, AUTO, what);
	wr(bus, AUTO, what | 1u << 31);
	while (!in && at < n) {
		wr(bus, TX, b[at++]);           /* (three at most: the FIFO always has room for them) */
	}
	for (unsigned looks = 0; looks < LOOKS; looks++) {
		const uint32_t status = rd(bus, INT_STATUS);

		while (in && at < n && (rd(bus, FIFO_STATUS) & FIFO_IN_EMPTY) == 0) {
			b[at++] = (uint8_t)rd(bus, RX);
		}
		if ((status & INT_WRONG) != 0) {
			break;
		}
		if (at == n && (status & INT_DONE) != 0 && (in || (rd(bus, FIFO_STATUS) & FIFO_OUT_EMPTY) != 0)) {
			return true;
		}
		delay(LOOK_US);
	}
	bus_begin();                            /* nobody answered: from its reset, for the next one */
	return false;
}

/* One register of the receiver's. From the battery driver's work loop alone. */
bool
b2l_pad_rx(uint16_t reg, uint8_t *v, bool write)
{
	uint8_t b[3] = { (uint8_t)(reg >> 8), (uint8_t)reg, write ? *v : 0 };

	if (!open_now && !bus_open()) {
		return false;
	}
	if (write) {
		return message(b, 3, false);
	}
	return message(b, 2, false) && message(v, 1, true);
}

void
b2l_pad_rx_rest(void)
{
	for (unsigned i = GATES; open_now && i > 0; i--) {
		wr(cmu, gates[i - 1][0], was[i - 1]);
	}
	open_now = false;
}
#endif
