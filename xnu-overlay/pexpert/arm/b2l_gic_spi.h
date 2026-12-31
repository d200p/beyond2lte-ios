/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: interrupts of the chip's devices.
 *
 * Until here the only interrupts this kernel enabled were the timer and the
 * signal between processors; every driver polled. This gives a driver one of
 * the GIC's shared interrupts (SPI: INTID 32 to 1019). Included by
 * pexpert/arm/pe_fiq.c after its GIC accessors; plain C over them, so that
 * tests/test_gic_spi.py runs it against a model of the distributor.
 *
 * As Linux's GICv2 driver leaves a shared interrupt on this phone: level
 * triggered, sent to the boot processor (round 151: a processor's own timer
 * outside of it, to that one). It has the timer's priority. The
 * handler runs in interrupt context, between the acknowledge and the end of
 * the interrupt: it quiets its device (a level stays up until then) and wakes
 * a thread, no more. The idea of serving a few of them from a small table is
 * Scion's (iOS 27 fork, pexpert/arm/pe_fiq.c); the code is this port's.
 *
 * What a wrong number or a line stuck high would do is the processor taking
 * the same interrupt for ever, a phone that hangs at boot. So the handler says
 * whether anybody had asked for the interrupt, and after B2L_SPI_STRAYS
 * unasked ones in a row the line is turned off at the distributor; a line
 * nobody attached is turned off the first time it comes.
 */
#ifndef B2L_GIC_SPI_H
#define B2L_GIC_SPI_H

#define B2L_SPI_FIRST   32u
#define B2L_SPI_LIMIT   1020u
#define B2L_SPI_SLOTS   40u             /* round 151: with the seven processors' own timers (iokit/Kernel/arm/b2l_idle_down.h); 177: and nine pins */
#define B2L_SPI_STRAYS  1000u

/* Nonzero: the device was waiting for it. 0: nobody had asked. */
typedef int (*b2l_spi_handler_t)(void *context, unsigned intid);

static struct b2l_spi_slot {
	unsigned intid;                 /* 0: free. Written last by attach, never cleared */
	unsigned claimed;
	b2l_spi_handler_t handler;
	void *context;
	unsigned strays;                /* unasked ones in a row */
	unsigned off;                   /* turned off for them */
	uint64_t count;
} b2l_spi[B2L_SPI_SLOTS];
static unsigned b2l_spi_unknown;        /* lines nobody attached, each turned off when it came */

static void
b2l_spi_disable(unsigned intid)
{
	b2l_gic_write(b2l_gicd, 0x180 + 4 * (intid / 32), 1U << (intid % 32));          /* GICD_ICENABLER */
	__builtin_arm_dsb(DSB_SY);
}

static struct b2l_spi_slot *
b2l_spi_find(unsigned intid)
{
	for (unsigned i = 0; i < B2L_SPI_SLOTS; i++) {
		if (__atomic_load_n(&b2l_spi[i].intid, __ATOMIC_ACQUIRE) == intid) {
			return &b2l_spi[i];
		}
	}
	return NULL;
}

/*
 * Thread context, once per interrupt, for good. KERN_SUCCESS (0);
 * KERN_FAILURE when the enable bit does not read back (the secure world's line).
 */
kern_return_t
b2l_spi_attach_to(unsigned intid, b2l_spi_handler_t handler, void *context, unsigned cpu)
{
	const unsigned target = cpu < MAX_CPUS ? __atomic_load_n(&b2l_gic_targets[cpu], __ATOMIC_ACQUIRE) : 0;
	const unsigned bit = 1U << (intid % 32), word = 4 * (intid / 32), shift = (intid % 16) * 2;
	struct b2l_spi_slot *slot = NULL;

	if (b2l_gicd == 0 || target == 0 || handler == NULL || intid < B2L_SPI_FIRST || intid >= B2L_SPI_LIMIT ||
	    intid / 32 > (b2l_gic_read(b2l_gicd, 0x004) & 31U)) {
		return KERN_INVALID_ARGUMENT;
	}
	if (b2l_spi_find(intid) != NULL) {
		return KERN_NAME_EXISTS;
	}
	for (unsigned i = 0; i < B2L_SPI_SLOTS && slot == NULL; i++) {
		if (!__atomic_exchange_n(&b2l_spi[i].claimed, 1, __ATOMIC_ACQ_REL)) {
			slot = &b2l_spi[i];
		}
	}
	if (slot == NULL) {
		return KERN_RESOURCE_SHORTAGE;
	}
	slot->handler = handler;
	slot->context = context;
	slot->strays = slot->off = 0;
	slot->count = 0;
	b2l_spi_disable(intid);
	b2l_gic_write(b2l_gicd, 0x280 + word, bit);                                     /* GICD_ICPENDR */
	b2l_gic_write(b2l_gicd, 0xc00 + 4 * (intid / 16),
	    b2l_gic_read(b2l_gicd, 0xc00 + 4 * (intid / 16)) & ~(3U << shift));         /* GICD_ICFGR: level */
	*(volatile uint8_t *)(b2l_gicd + 0x400 + intid) = 0xa0;                         /* GICD_IPRIORITYR: the timer's */
	*(volatile uint8_t *)(b2l_gicd + 0x800 + intid) = (uint8_t)target;              /* GICD_ITARGETSR */
	__builtin_arm_dsb(DSB_SY);
	__atomic_store_n(&slot->intid, intid, __ATOMIC_RELEASE);
	b2l_gic_write(b2l_gicd, 0x100 + word, bit);                                     /* GICD_ISENABLER */
	__builtin_arm_dsb(DSB_SY);
	/* (the slot stays taken: nothing comes on a line that could not be enabled) */
	return (b2l_gic_read(b2l_gicd, 0x100 + word) & bit) ? KERN_SUCCESS : KERN_FAILURE;
}

kern_return_t
b2l_spi_attach(unsigned intid, b2l_spi_handler_t handler, void *context)
{
	return b2l_spi_attach_to(intid, handler, context, 0);
}

/*
 * From sleh_irq(), interrupts off, between the acknowledge and the end. True:
 * dealt with. False: not a shared interrupt, the caller's to panic about.
 */
bool
b2l_spi_handle(unsigned intid)
{
	struct b2l_spi_slot *slot;

	if (intid < B2L_SPI_FIRST || intid >= B2L_SPI_LIMIT) {
		return false;
	}
	slot = b2l_spi_find(intid);
	if (slot == NULL) {
		b2l_spi_unknown++;
		b2l_spi_disable(intid);
		return true;
	}
	slot->count++;
	if (slot->handler(slot->context, intid)) {
		slot->strays = 0;
	} else if (++slot->strays >= B2L_SPI_STRAYS) {
		slot->off = 1;
		b2l_spi_disable(intid);
	}
	return true;
}

/*
 * Thread context, the device quiet: a line that was turned off for coming
 * unasked is on again, with a clean count. True: it was off. A line that still
 * comes unasked is turned off once more.
 */
bool
b2l_spi_again(unsigned intid)
{
	struct b2l_spi_slot *slot = b2l_spi_find(intid);

	if (slot == NULL || !slot->off) {
		return false;
	}
	slot->strays = slot->off = 0;
	b2l_gic_write(b2l_gicd, 0x280 + 4 * (intid / 32), 1U << (intid % 32));          /* GICD_ICPENDR */
	__builtin_arm_dsb(DSB_SY);
	b2l_gic_write(b2l_gicd, 0x100 + 4 * (intid / 32), 1U << (intid % 32));          /* GICD_ISENABLER */
	__builtin_arm_dsb(DSB_SY);
	return true;
}

/* For a log line: how many came, and whether the line was turned off for coming unasked. */
uint64_t
b2l_spi_count(unsigned intid, bool *off)
{
	const struct b2l_spi_slot *slot = b2l_spi_find(intid);

	if (off != NULL) {
		*off = slot != NULL && slot->off != 0;
	}
	return slot != NULL ? slot->count : 0;
}
#endif /* B2L_GIC_SPI_H */
