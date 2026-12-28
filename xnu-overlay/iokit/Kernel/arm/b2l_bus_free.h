/* SPDX-License-Identifier: BSD-2-Clause
 * An I2C bus whose data wire a chip holds low (round 171).
 *
 * A transfer cut off in the middle of a byte leaves the chip at the other end waiting for the clock with its bit on the wire, and the
 * controller, reset or not, sees a bus that is busy for ever: no touch, or no charger, until the phone restarts. The way out is as
 * old as the bus: the clock is moved by hand until the chip has had its byte and lets go. Samsung's driver does it after every
 * transfer that timed out; here only the amplifiers' bus had it.
 *
 * Both wires are pulled up: "high" is a pin that lets go. Nothing here knows the kernel: tests/test_bus_free.py.
 */
#ifndef B2L_BUS_FREE_H
#define B2L_BUS_FREE_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_BUS_CLOCKS  100u
#define B2L_BUS_WAIT_US 10000u  /* a chip may hold the clock itself while it thinks */

struct b2l_bus_pin {
	volatile uint32_t *con, *dat;   /* four bits a pin: 0 lets go, 1 drives it, 2 the controller's; and one bit each */
	uint8_t at;
};

struct b2l_bus {
	struct b2l_bus_pin clock, data;
	void (*wait_us)(unsigned us);
	void (*look)(void);             /* the test's: after every change of a pin. NULL on the phone */
};

enum { B2L_BUS_WAS_FREE = 0, B2L_BUS_CLOCK_HELD = -1, B2L_BUS_DATA_HELD = -2 };

static inline void
b2l_bus_pin_set(const struct b2l_bus *b, const struct b2l_bus_pin *p, uint32_t function)
{
	*p->con = (*p->con & ~(0xfu << (p->at * 4u))) | function << (p->at * 4u);
	__asm__ volatile("" ::: "memory");
	if (b->look != 0) {
		b->look();
	}
}

static inline bool
b2l_bus_pin_high(const struct b2l_bus_pin *p)
{
	return *p->dat >> p->at & 1u;
}

/* The controller is off. 0: nobody held anything; more: freed after so many clocks; less: still held. The pins are the controller's
 * again in every case. */
static inline int
b2l_bus_free(const struct b2l_bus *b)
{
	int result = B2L_BUS_WAS_FREE;

	*b->clock.dat &= ~(1u << b->clock.at);          /* what a pin drives is always low */
	*b->data.dat &= ~(1u << b->data.at);
	b2l_bus_pin_set(b, &b->data, 0);
	b2l_bus_pin_set(b, &b->clock, 0);
	for (unsigned us = 0; us < B2L_BUS_WAIT_US && !b2l_bus_pin_high(&b->clock); us += 5) {
		b->wait_us(5);
	}
	if (!b2l_bus_pin_high(&b->clock)) {
		result = B2L_BUS_CLOCK_HELD;
	} else if (!b2l_bus_pin_high(&b->data)) {
		unsigned clocks = 0;

		while (clocks < B2L_BUS_CLOCKS && !b2l_bus_pin_high(&b->data)) {
			b2l_bus_pin_set(b, &b->clock, 1);
			b->wait_us(5);
			b2l_bus_pin_set(b, &b->clock, 0);
			b->wait_us(5);
			clocks++;
		}
		result = b2l_bus_pin_high(&b->data) ? (int)clocks : B2L_BUS_DATA_HELD;
		if (result > 0) {
			/* a stop: the data wire goes up while the clock is */
			b2l_bus_pin_set(b, &b->clock, 1);
			b->wait_us(5);
			b2l_bus_pin_set(b, &b->data, 1);
			b->wait_us(5);
			b2l_bus_pin_set(b, &b->clock, 0);
			b->wait_us(5);
			b2l_bus_pin_set(b, &b->data, 0);
			b->wait_us(5);
		}
	}
	b2l_bus_pin_set(b, &b->clock, 2);
	b2l_bus_pin_set(b, &b->data, 2);
	return result;
}

static inline const char *
b2l_bus_words(int result)
{
	return result == B2L_BUS_WAS_FREE ? "nobody held it" : result == B2L_BUS_CLOCK_HELD ? "ITS CLOCK IS HELD LOW" :
	       result == B2L_BUS_DATA_HELD ? "ITS DATA WIRE STAYS LOW" : "freed";
}
#endif
