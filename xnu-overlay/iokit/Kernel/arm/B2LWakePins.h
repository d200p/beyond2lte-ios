/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 171: asleep until a chip raises its pin. Part of B2LPower.cpp, which has the pins mapped.
 *
 * The radio's chip and the Bluetooth one each have a wire that says "I have something for you" (WLAN_HOST_WAKE, gpa0-7; BT_HOST_WAKE,
 * gpa2-3). Resting in the dark, they were asked instead: the first one's wire looked at every 50 ms, the second one's port every 30, a
 * processor woken 53 times a second all night to hear "no". Each of those wires is an interrupt of its own (SPI 5 for gpa0-0 and one
 * more for each pin after it), taken here while its level is high: masked by whoever hears it, open again at the next wait. So
 * one that is high already ends the wait at once, and none can come for ever.
 *
 * Who has something of ours for the chip (a frame, a command, the display on) calls b2l_wake_pin_kick(): the wait ends as well.
 * A wait also ends by the clock; the wire found high then, with no interrupt, three times over, and it is looked at as before.
 *
 * Registers: the pin's function (0xf: interrupt; its level is read all the same), 0x700 the kind (1: while high), 0x900 the masks,
 * 0xa00 what is pending. Facts from Samsung's published kernel (GPL: nothing copied).
 */
#ifndef B2L_WAKE_PINS_H
#define B2L_WAKE_PINS_H

#define B2L_WAKE_PINS           32u             /* gpa0-0 to gpa3-7 */
#define B2L_WAKE_LOOK_MS        30u             /* a wait without its interrupt is no longer than this */
#define B2L_WAKE_KIND           0x700u
#define B2L_WAKE_MASK           0x900u
#define B2L_WAKE_PENDING        0xa00u

static struct b2l_wake_pin {
	uint32_t ready;                 /* 0: not asked for yet, 1: by interrupt, 2: looked at */
	uint32_t waiting, kicked, came, missed;
} b2l_wake_pins[B2L_WAKE_PINS];

static inline volatile uint32_t *
wakePinWord(uint32_t what, unsigned pin)
{
	return (volatile uint32_t *)(b2l_power_gpio + what + pin / 8 * 4);
}

static inline bool
wakePinHigh(unsigned pin)
{
	return (*(volatile uint32_t *)(b2l_power_gpio + pin / 8 * 0x20 + 4) >> (pin % 8) & 1u) != 0;
}

/* (No lock: that word's bit is the handler's and the one thread's, which never both change it.) */
static inline void
wakePinMask(unsigned pin, bool masked)
{
	volatile uint32_t *const word = wakePinWord(B2L_WAKE_MASK, pin);

	*word = masked ? *word | 1u << pin % 8 : *word & ~(1u << pin % 8);
	__builtin_arm_dsb(15);
}

static int
wakePinCame(void *context, unsigned intid __unused)
{
	struct b2l_wake_pin *p = (struct b2l_wake_pin *)context;
	const unsigned pin = (unsigned)(p - b2l_wake_pins);

	wakePinMask(pin, true);
	*wakePinWord(B2L_WAKE_PENDING, pin) = 1u << pin % 8;
	__builtin_arm_dsb(15);
	const uint32_t asked = __atomic_load_n(&p->waiting, __ATOMIC_ACQUIRE);
	__atomic_add_fetch(&p->came, 1, __ATOMIC_ACQ_REL);
	thread_wakeup((event_t)&p->waiting);
	return asked != 0;
}

/* Sleep until the pin is high, somebody calls, or `ms' are over. True: it is high. One thread a pin. */
extern "C" bool
b2l_wake_pin_wait(unsigned pin, uint32_t ms)
{
	struct b2l_wake_pin *const p = pin < B2L_WAKE_PINS ? &b2l_wake_pins[pin] : NULL;
	const uint32_t bit = 1u << pin % 8;

	if (p == NULL || b2l_power_gpio == NULL) {
		IOSleep(ms < B2L_WAKE_LOOK_MS ? ms : B2L_WAKE_LOOK_MS);
		return false;
	}
	if (p->ready == 0) {
		uint32_t on = 1;
		PE_parse_boot_argn("b2l_wake_pins", &on, sizeof(on));
		if (on) {
			wakePinMask(pin, true);
			b2l_pins_rmw(wakePinWord(B2L_WAKE_KIND, pin), 0xfu << pin % 8 * 4, 1u << pin % 8 * 4);
			b2l_pins_rmw((volatile uint32_t *)(b2l_power_gpio + pin / 8 * 0x20), 0xfu << pin % 8 * 4, 0xfu << pin % 8 * 4);
			*wakePinWord(B2L_WAKE_PENDING, pin) = bit;
			__builtin_arm_dsb(15);
			on = b2l_spi_attach(32 + 5 + pin, wakePinCame, p) == KERN_SUCCESS;
		}
		p->ready = on ? 1 : 2;
		b2l_diag_record("B2L POWER: wake pin gpa%u-%u: %s\n", pin / 8, pin % 8, on ? "it tells by its interrupt" : "looked at");
	}
	if (p->ready != 1) {
		IOSleep(ms < B2L_WAKE_LOOK_MS ? ms : B2L_WAKE_LOOK_MS);
		return wakePinHigh(pin);
	}

	const uint32_t came = __atomic_load_n(&p->came, __ATOMIC_ACQUIRE);
	uint64_t deadline;
	clock_interval_to_deadline(ms, NSEC_PER_MSEC, &deadline);
	assert_wait_deadline((event_t)&p->waiting, THREAD_UNINT, deadline);
	__atomic_store_n(&p->waiting, 1, __ATOMIC_SEQ_CST);
	if (__atomic_exchange_n(&p->kicked, 0, __ATOMIC_SEQ_CST)) {
		clear_wait(current_thread(), THREAD_AWAKENED);
	} else {
		*wakePinWord(B2L_WAKE_PENDING, pin) = bit;      /* (of a level that is over; one that is there comes again) */
		__builtin_arm_dsb(15);
		wakePinMask(pin, false);
	}
	const wait_result_t how = thread_block(THREAD_CONTINUE_NULL);
	wakePinMask(pin, true);
	__atomic_store_n(&p->waiting, 0, __ATOMIC_SEQ_CST);
	__atomic_store_n(&p->kicked, 0, __ATOMIC_SEQ_CST);      /* (what was called about is there to be seen by who waited) */
	const bool high = wakePinHigh(pin);
	if (how == THREAD_TIMED_OUT && high && came == __atomic_load_n(&p->came, __ATOMIC_ACQUIRE) && ++p->missed >= 3) {
		p->ready = 2;
		b2l_diag_record("B2L POWER: wake pin gpa%u-%u: high three times without its interrupt: looked at from now on\n", pin / 8, pin % 8);
	}
	return high;
}

/* There is something for the chip behind that pin. From any thread, interrupts on or off; next to nothing when nobody waits. */
extern "C" void
b2l_wake_pin_kick(unsigned pin)
{
	struct b2l_wake_pin *const p = &b2l_wake_pins[pin % B2L_WAKE_PINS];

	if (!__atomic_load_n(&p->kicked, __ATOMIC_RELAXED)) {
		__atomic_store_n(&p->kicked, 1, __ATOMIC_SEQ_CST);
	}
	if (__atomic_load_n(&p->waiting, __ATOMIC_SEQ_CST)) {
		thread_wakeup((event_t)&p->waiting);
	}
}

#endif
