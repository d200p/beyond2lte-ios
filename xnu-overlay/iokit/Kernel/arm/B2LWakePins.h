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
 *
 * Round 177: and pins that are only watched, for a driver that goes on by itself, at the end of this file.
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

/* Eight pins have one word, and since round 177 two threads and their interrupts have pins in the same one: a lock of its own, held
 * for a read and a write with the interrupts off, so never long and never by whoever is interrupted here. */
static inline void
wakePinsMask(uint32_t pins, bool masked)
{
	static volatile uint32_t held;
	const boolean_t on = ml_set_interrupts_enabled(FALSE);

	while (__atomic_exchange_n(&held, 1, __ATOMIC_ACQUIRE)) {
	}
	for (unsigned bank = 0; bank < B2L_WAKE_PINS / 8; bank++) {
		const uint32_t bits = pins >> 8 * bank & 0xffu;
		if (bits != 0) {
			volatile uint32_t *const word = wakePinWord(B2L_WAKE_MASK, 8 * bank);
			*word = masked ? *word | bits : *word & ~bits;
		}
	}
	__builtin_arm_dsb(15);
	__atomic_store_n(&held, 0, __ATOMIC_RELEASE);
	(void)ml_set_interrupts_enabled(on);
}

static inline void
wakePinMask(unsigned pin, bool masked)
{
	wakePinsMask(1u << pin, masked);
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
	if (came != __atomic_load_n(&p->came, __ATOMIC_ACQUIRE)) {
		p->missed = 0;          /* (round 177: a pin that rises in the very moment a wait ends is no dead one; of a million waits some are such) */
	} else if (how == THREAD_TIMED_OUT && high && ++p->missed >= 3) {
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

/* Whether that pin's interrupt has been seen to come: whoever waits for it may sleep for as long as it likes. */
extern "C" bool
b2l_wake_pin_tells(unsigned pin)
{
	const struct b2l_wake_pin *const p = &b2l_wake_pins[pin % B2L_WAKE_PINS];

	return p->ready == 1 && __atomic_load_n(&p->came, __ATOMIC_ACQUIRE) != 0;
}

/* Those whose interrupt would come now: what may end the whole chip's rest (b2l_chip_rest.h). */
extern "C" uint32_t
b2l_wake_pins_open(void)
{
	uint32_t open = 0;

	for (unsigned bank = 0; b2l_power_gpio != NULL && bank < B2L_WAKE_PINS / 8; bank++) {
		open |= (~*wakePinWord(B2L_WAKE_MASK, 8 * bank) & 0xffu) << 8 * bank;
	}
	return open;
}

/* It is only looked at, every B2L_WAKE_LOOK_MS at most: whoever can wait in a better way of its own does. */
extern "C" bool
b2l_wake_pin_dead(unsigned pin)
{
	return b2l_wake_pins[pin % B2L_WAKE_PINS].ready == 2;
}

/*
 * Round 177: pins that are only watched. B2LInput.cpp has one look at the keys, the codec's line and the touch chip's after the other;
 * in the dark, with nothing going on, it opens them (b2l_pins_open), sleeps, and is told when one moves, either way. Each comes once:
 * its interrupt shuts it, and it stays shut until the driver opens it again, so a wire that trembles costs one interrupt a look. What
 * came is told by b2l_pins_shut(), with what the block has marked and nobody has taken yet. One driver, and one thread of it.
 */
#define B2L_WAKE_EITHER         4u              /* of the kinds: whichever way it moves */

static struct {
	void (*tell)(void *);
	void *who;
	volatile uint32_t open, came;
	uint32_t pins;
} b2l_pins_watched;

static int
watchedPinMoved(void *context, unsigned intid __unused)
{
	const unsigned pin = (unsigned)(uintptr_t)context;
	const uint32_t bit = 1u << pin;

	wakePinsMask(bit, true);
	*wakePinWord(B2L_WAKE_PENDING, pin) = 1u << pin % 8;
	__builtin_arm_dsb(15);
	if ((__atomic_fetch_and(&b2l_pins_watched.open, ~bit, __ATOMIC_ACQ_REL) & bit) == 0) {
		return 0;               /* nobody had asked: counted, and too many of them turn the line off (b2l_gic_spi.h) */
	}
	__atomic_fetch_or(&b2l_pins_watched.came, bit, __ATOMIC_ACQ_REL);
	b2l_pins_watched.tell(b2l_pins_watched.who);
	return 1;
}

/* Once, from a thread: `tell' is called in the interrupt. Returns the pins that can be watched; they are shut. */
extern "C" uint32_t
b2l_pins_watch(uint32_t pins, void (*tell)(void *), void *who)
{
	if (b2l_power_gpio == NULL || tell == NULL || b2l_pins_watched.tell != NULL) {
		return 0;
	}
	b2l_pins_watched.who = who;
	b2l_pins_watched.tell = tell;
	for (unsigned pin = 0; pin < B2L_WAKE_PINS; pin++) {
		if ((pins >> pin & 1u) == 0) {
			continue;
		}
		wakePinMask(pin, true);
		b2l_pins_rmw(wakePinWord(B2L_WAKE_KIND, pin), 0xfu << pin % 8 * 4, B2L_WAKE_EITHER << pin % 8 * 4);
		b2l_pins_rmw((volatile uint32_t *)(b2l_power_gpio + pin / 8 * 0x20), 0xfu << pin % 8 * 4, 0xfu << pin % 8 * 4);
		*wakePinWord(B2L_WAKE_PENDING, pin) = 1u << pin % 8;
		__builtin_arm_dsb(15);
		if (b2l_spi_attach(32 + 5 + pin, watchedPinMoved, (void *)(uintptr_t)pin) == KERN_SUCCESS) {
			b2l_pins_watched.pins |= 1u << pin;
		}
	}
	return b2l_pins_watched.pins;
}

/* The levels of all 32, as the wires are. */
extern "C" uint32_t
b2l_pins_levels(void)
{
	uint32_t levels = 0;

	for (unsigned bank = 0; b2l_power_gpio != NULL && bank < B2L_WAKE_PINS / 8; bank++) {
		levels |= (*(volatile uint32_t *)(b2l_power_gpio + bank * 0x20 + 4) & 0xffu) << 8 * bank;
	}
	return levels;
}

/* From here on what moves is told. What moved before is forgotten: the levels are to be looked at after this. */
extern "C" void
b2l_pins_open(uint32_t pins)
{
	pins &= b2l_pins_watched.pins;
	for (unsigned bank = 0; bank < B2L_WAKE_PINS / 8; bank++) {
		if ((pins >> 8 * bank & 0xffu) != 0) {
			*wakePinWord(B2L_WAKE_PENDING, 8 * bank) = pins >> 8 * bank & 0xffu;
		}
	}
	__builtin_arm_dsb(15);
	if (pins != 0) {
		__atomic_fetch_or(&b2l_pins_watched.open, pins, __ATOMIC_ACQ_REL);
		wakePinsMask(pins, false);
	}
}

/* No more of it; the pins that have moved since they were opened. */
extern "C" uint32_t
b2l_pins_shut(void)
{
	const uint32_t open = __atomic_exchange_n(&b2l_pins_watched.open, 0, __ATOMIC_ACQ_REL);
	uint32_t moved = 0;

	if (open != 0) {
		wakePinsMask(open, true);
		for (unsigned bank = 0; bank < B2L_WAKE_PINS / 8; bank++) {
			if ((open >> 8 * bank & 0xffu) != 0) {
				moved |= (*wakePinWord(B2L_WAKE_PENDING, 8 * bank) & open >> 8 * bank & 0xffu) << 8 * bank;
			}
		}
	}
	return moved | __atomic_exchange_n(&b2l_pins_watched.came, 0, __ATOMIC_ACQ_REL);
}

#endif
