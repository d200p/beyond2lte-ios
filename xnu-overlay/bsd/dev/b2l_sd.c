/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 177: the memory card in the phone's tray (b2l_sd.h has what is said to it): its supplies, clocks and pins, the tray's own
 * switch, and a disk: /dev/b2lsd0, the whole card, and /dev/b2lsd0s1, the volume on it (both with a raw one beside, rb2lsd0).
 *
 * The phone's tray holds the SIM and the card together, and its switch (gpa1-5, low while the tray is in) says no more than that the
 * tray is in: so whenever it goes in, and once a minute after the start, the card is given its supply, asked who it is, and left
 * without supply again. Nobody there: the same, and nothing more is done until the tray moves. A program that opens the disk gives it
 * its supply back at the first sector it asks for; five seconds after the last one it is without again. The switch is an interrupt:
 * an empty tray costs nothing, and neither does a card nobody reads.
 *
 * The controller, its clocks and its two supplies have no other user; what is common to the block (its bus, its pins' controller) is
 * only opened, never closed. The first try of each build has a mark on the disk around it (b2l_try.h).
 *
 * b2l_sd=0: nothing of this is touched. 1 (as it comes): the card is only read. 2: it can be written.
 * No program of iOS looks at these disks yet: docs/memory-card.md says what is missing.
 */
#if defined(ARM64_BOARD_CONFIG_B2L)
#include <sys/param.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/disk.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/malloc.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <kern/clock.h>
#include <kern/locks.h>
#include <kern/sched_prim.h>
#include <kern/thread.h>
#include <libkern/libkern.h>
#include <mach/mach_time.h>
#include <mach/mach_types.h>
#include <mach/thread_act.h>
#include <miscfs/devfs/devfs.h>
#include <pexpert/pexpert.h>
#include <vm/pmap.h>
#include <vm/vm_kern_xnu.h>
#include "../../iokit/Kernel/arm/b2l_card_power.h"
#include "b2l_sd.h"
#include "b2l_try.h"

extern vm_offset_t ml_io_map(vm_offset_t phys_addr, vm_size_t size);
extern void delay(int usec);
extern ppnum_t pmap_find_phys(pmap_t pmap, addr64_t va);
extern void FlushPoC_DcacheRegion(vm_offset_t va, size_t length);
extern void CleanPoC_DcacheRegion(vm_offset_t va, size_t length);
extern void b2l_diag_record(const char *format, ...) __printflike(1, 2);
extern void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);        /* b2l_shub.c */
extern int b2l_pmic_rw(uint32_t type, uint32_t reg, uint32_t func, uint8_t *v);         /* B2LMali.cpp: func 0 reads, 1 writes; 0 is done */
extern kern_return_t b2l_spi_attach(unsigned intid, int (*handler)(void *context, unsigned intid), void *context);
void b2l_sd_init(void);

#define MARK_PATH               "/usr/local/lib/.b2l-sd"
#define AFTER_MS                60000u
#define SETTLES_MS              300u            /* the tray's switch, that slides */
#define RESTS_MS                5000u           /* without supply this long after the last sector */
#define EMPTIES_MS              50u             /* a supply that went off is gone after this */

#define PMIC_TYPE               1u              /* S2MPS19 */
/* pins: CON, DAT, PUD, DRV */
#define GPIO_FSYS1_PA           0x13C40000ull
#define GPF1                    0x000           /* 0 clock, 1 command, 2 to 5 data */
#define GPF1_PINS               0xffffffu
#define GPF1_ON                 0x222222u
#define GPF1_PULL_ON            0x333330u       /* up, but for the clock */
#define GPF1_PULL_OFF           0x222222u       /* as Samsung's leaves them for a card without supply */
#define GPF1_DRIVE              0x333334u
#define GPIO_ALIVE_PA           0x15850000ull
#define GPA1                    0x020
#define TRAY_PIN                5               /* low: the tray is in */
#define EINT_KIND               0x704
#define EINT_MASK               0x904
#define EINT_PENDING            0xa04
#define EINT_BOTH               4u              /* either way */
#define TRAY_INTID              (32u + 5u + 8u + TRAY_PIN)
/* clocks: the 800 MHz of a PLL half the phone lives on, a divider of its own, four of the controller's */
#define CMU_TOP_PA              0x1A240000ull
#define TOP_PLL_CON0            0x01A0          /* 31 on, 29 steady; [25:16] M, [13:8] P, [2:0] S */
#define TOP_PLL_WANTED          (1u << 31 | 1u << 29 | 400u << 16 | 13u << 8)
#define TOP_PLL_BITS            (1u << 31 | 1u << 29 | 0x3ffu << 16 | 0x3fu << 8 | 7u)
#define TOP_MUX                 0x106C          /* [1:0]: 1 that PLL; 16 busy */
#define TOP_GATE                0x2004
#define CMU_FSYS1_PA            0x13C00000ull
#define FSYS1_USER              0x0120          /* bit 4: the clock that comes from above, not the oscillator's; bit 7 busy */
#define FSYS1_MUX               0x1004          /* bit 0: the block's own PLL instead */
#define FSYS1_DIV               0x1804          /* [8:0]; 16 busy */
#define GATE_ON                 (1u << 20 | 1u << 21)
#define QCH_ON                  3u
#define SOURCE_HZ               800000000u
#define SD_PA                   0x13D00000ull

static const uint32_t own[][2] = { { 0x2028, GATE_ON }, { 0x202C, GATE_ON }, { 0x3030, QCH_ON } };       /* its bus, its clock, its request */
#define OWN_N                   (sizeof(own) / sizeof(own[0]))

static vm_offset_t gpio, alive, top, cmu, regs, memory;
static uint32_t top_was, own_was[OWN_N];
static bool clocked, powered;
static uint8_t card_was, wires_was;
static int nap_event, tray_event;
static uint32_t tray_moved;
static const char *why = "";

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
nap(__unused void *ctx, unsigned ms)
{
	assert_wait_timeout((event_t)&nap_event, THREAD_UNINT, ms, NSEC_PER_MSEC);
	(void)thread_block(THREAD_CONTINUE_NULL);
}

static uint32_t sd_rd(__unused void *ctx, uint32_t reg) { return rd(regs, reg); }
static void sd_wr(__unused void *ctx, uint32_t reg, uint32_t v) { wr(regs, reg, v); }
static void sd_wait(__unused void *ctx, unsigned us) { delay((int)us); }
static bool tray_in(__unused void *ctx) { return (rd(alive, GPA1 + 4) >> TRAY_PIN & 1) == 0; }

/* until those bits are clear: a mux or a divider that has changed over */
static bool
still(vm_offset_t base, uint32_t off, uint32_t busy)
{
	for (unsigned i = 0; i < 200; i++) {
		if ((rd(base, off) & busy) == 0) {
			return true;
		}
		delay(10);
	}
	return false;
}

/* What comes into the controller: 100 or 200 MHz. */
static bool
sd_clock(__unused void *ctx, unsigned hz)
{
	wr(cmu, FSYS1_DIV, (rd(cmu, FSYS1_DIV) & ~0x1ffu) | (SOURCE_HZ / hz - 1));
	return still(cmu, FSYS1_DIV, 1u << 16);
}

/*
 * The list and the data are ordinary memory, and the controller reads the memory itself: written out before, and (what the card has
 * sent) looked at afresh after. Cleaned AND thrown away before too, so that no line of the cache falls on what the controller has written.
 */
static void
sd_memory(__unused void *ctx, bool before, bool out, uint32_t bytes)
{
	if (before) {
		CleanPoC_DcacheRegion(memory, PAGE_SIZE);
		FlushPoC_DcacheRegion(memory + PAGE_SIZE, bytes);
	} else if (!out) {
		FlushPoC_DcacheRegion(memory + PAGE_SIZE, bytes);
	}
	__builtin_arm_dsb(15);
}

static struct b2l_sd_io io = {
	.rd = sd_rd, .wr = sd_wr, .wait_us = sd_wait, .wait_ms = nap, .clock = sd_clock, .there = tray_in, .memory = sd_memory
};

static bool
clocks(bool on)
{
	if (!on) {
		for (unsigned i = OWN_N; clocked && i > 0; i--) {
			wr(cmu, own[i - 1][0], own_was[i - 1]);
		}
		if (clocked) {
			wr(top, TOP_GATE, top_was);
		}
		clocked = false;
		return true;
	}
	if ((rd(top, TOP_PLL_CON0) & TOP_PLL_BITS) != TOP_PLL_WANTED) {
		why = "its clock's source is not at 800 MHz";
		return false;
	}
	top_was = rd(top, TOP_GATE);
	for (unsigned i = 0; i < OWN_N; i++) {
		own_was[i] = rd(cmu, own[i][0]);
	}
	clocked = true;
	why = "its clock does not change over";
	wr(top, TOP_MUX, (rd(top, TOP_MUX) & ~3u) | 1u);
	wr(top, TOP_GATE, top_was | GATE_ON);
	if (!still(top, TOP_MUX, 1u << 16) || !sd_clock(NULL, 100000000u)) {
		return false;
	}
	wr(cmu, FSYS1_USER, rd(cmu, FSYS1_USER) | 1u << 4);
	wr(cmu, FSYS1_MUX, rd(cmu, FSYS1_MUX) & ~1u);
	if (!still(cmu, FSYS1_USER, 1u << 7) || !still(cmu, FSYS1_MUX, 1u << 16)) {
		return false;
	}
	for (unsigned i = 0; i < OWN_N; i++) {
		wr(cmu, own[i][0], own_was[i] | own[i][1]);
	}
	return true;
}

static bool
supply(uint8_t reg, bool on)
{
	const uint8_t want = B2L_CARD_2V8 | (on ? B2L_CARD_ON : 0);
	uint8_t v = want;

	return b2l_pmic_rw(PMIC_TYPE, reg, 1, &v) == 0 && b2l_pmic_rw(PMIC_TYPE, reg, 0, &v) == 0 && v == want;
}

static void
pins(bool on)
{
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPF1 + 8), GPF1_PINS, on ? GPF1_PULL_ON : GPF1_PULL_OFF);
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPF1 + 12), GPF1_PINS, GPF1_DRIVE);
	b2l_pins_rmw((volatile uint32_t *)(gpio + GPF1), GPF1_PINS, on ? GPF1_ON : 0);
}

/* The card first and its wires after, as Samsung's; off: the wires no longer driven, then both. Its clocks last. */
static void
sd_off(void)
{
	if (powered) {
		b2l_sd_end(&io);
		pins(false);
		const bool off = supply(B2L_CARD_REG, false), too = supply(B2L_CARD_WIRES_REG, false);
		if (!off || !too) {
			b2l_diag_record("B2L SD: a supply did not go off (card %d, wires %d)\n", off, too);
		}
		powered = false;
	}
	(void)clocks(false);
}

static bool
sd_on(void)
{
	why = "its supplies do not answer";
	if (b2l_pmic_rw(PMIC_TYPE, B2L_CARD_REG, 0, &card_was) != 0 || b2l_pmic_rw(PMIC_TYPE, B2L_CARD_WIRES_REG, 0, &wires_was) != 0 || !clocks(true)) {
		sd_off();
		return false;
	}
	why = "not the controller this is for";
	if (!b2l_sd_begin(&io)) {
		b2l_diag_record("B2L SD: the controller is %x, built %x\n", rd(regs, SD_VERID), rd(regs, SD_HCON));
		(void)clocks(false);
		return false;
	}
	powered = true;
	/* one the boot loader left on is taken off first: a card is only spoken to from its beginning */
	if ((card_was & B2L_CARD_ON) != 0) {
		pins(false);
		(void)supply(B2L_CARD_REG, false);
		(void)supply(B2L_CARD_WIRES_REG, false);
		nap(NULL, EMPTIES_MS);
	}
	why = "a supply does not go on";
	if (!supply(B2L_CARD_REG, true)) {
		sd_off();
		return false;
	}
	pins(true);
	if (!supply(B2L_CARD_WIRES_REG, true)) {
		sd_off();
		return false;
	}
	nap(NULL, 10);
	why = "";
	return true;
}

/* ---- the card, one at a time: everything below holds `lock' ---- */
static LCK_GRP_DECLARE(sd_group, "b2l-sd");
static LCK_MTX_DECLARE(lock, &sd_group);
static struct b2l_sd_card card;
static struct b2l_sd_volume volume;
static bool known, writes;
static uint64_t used_at, read_n, written_n;
static uint32_t meets, tellings;
#define NODES                   2u              /* the disks: the whole card, its volume */
static bool opened[NODES][2];
static bool stale;                              /* the card that was open is gone, and somebody still has it open */

static uint64_t
now_ms(void)
{
	uint64_t ns;

	absolutetime_to_nanoseconds(mach_absolute_time(), &ns);
	return ns / NSEC_PER_MSEC;
}

static enum b2l_sd_answer
card_wake(void)
{
	struct b2l_sd_card c;
	enum b2l_sd_answer a = B2L_SD_STUCK;

	if (powered) {
		return B2L_SD_OK;
	}
	why = "";
	if (!tray_in(NULL)) {
		return B2L_SD_GONE;
	}
	if (!sd_on()) {
		return a;
	}
	for (unsigned i = 0; i < 2; i++) {
		a = b2l_sd_meet(&io, &c, known && card.wrong >= 2);
		if (a != B2L_SD_OK && !tray_in(NULL)) {
			a = B2L_SD_GONE;        /* (a card without its supply says nothing either) */
		}
		if (a == B2L_SD_OK || a == B2L_SD_GONE || a == B2L_SD_UNKNOWN) {
			break;
		}
	}
	meets++;
	if (a == B2L_SD_OK && known && memcmp(c.id, card.id, sizeof(c.id)) != 0) {
		a = B2L_SD_GONE;                /* another one: what is open is not on it */
	}
	if (a != B2L_SD_OK) {
		sd_off();
		if (a == B2L_SD_UNKNOWN) {
			why = c.locked ? "locked with a password" : "";
		}
		return a;
	}
	c.wrong = known ? card.wrong : 0;
	card = c;
	used_at = now_ms();
	__atomic_store_n(&tray_moved, 1, __ATOMIC_SEQ_CST);
	thread_wakeup((event_t)&tray_event);            /* the thread below sees to it that the supply has an end */
	return a;
}

/* one sector's worth and more, through the memory both sides see */
static enum b2l_sd_answer
card_move(uint64_t sector, uint32_t count, uint8_t *data, bool out)
{
	enum b2l_sd_answer a = known ? card_wake() : B2L_SD_GONE;

	if (a != B2L_SD_OK) {
		return a;
	}
	if (out) {
		memcpy((void *)(memory + PAGE_SIZE), data, count * B2L_SD_SECTOR);
	}
	a = b2l_sd_move(&io, &card, sector, count, out);
	used_at = now_ms();
	if (a == B2L_SD_OK) {
		if (!out) {
			memcpy(data, (void *)(memory + PAGE_SIZE), count * B2L_SD_SECTOR);
		}
		*(out ? &written_n : &read_n) += count;
	} else if (tellings < 8) {
		tellings++;
		b2l_diag_record("B2L SD: %u sectors at %llu not %s: %s (its answer %x, %u wrong so far, %u MHz)\n", count, sector, out ? "written" : "read",
		    b2l_sd_says(a), card.last, card.wrong, card.khz / 1000);
	}
	return a;
}

static void
card_meet(void)
{
	static uint8_t first[B2L_SD_SECTOR];

	known = false;
	const enum b2l_sd_answer a = card_wake();
	if (a != B2L_SD_OK) {
		b2l_diag_record("B2L SD: the tray is in, no card to use: %s%s%s (the supplies were %02x, %02x)\n", b2l_sd_says(a), why[0] ? ", " : "", why,
		    card_was, wires_was);
		return;
	}
	known = true;
	tellings = 0;
	read_n = written_n = 0;
	volume = (struct b2l_sd_volume){ 0 };
	if (card_move(0, 1, first, false) == B2L_SD_OK && b2l_sd_volume_find(first, card.sectors, &volume) && volume.kind == NULL &&
	    card_move(volume.first, 1, first, false) == B2L_SD_OK) {
		volume.kind = b2l_sd_kind(first);
	}
	b2l_diag_record("B2L SD: a card of %llu MB, %u MHz, 4 wires, %s; on it: %s, %llu MB from sector %llu (the supplies were %02x, %02x)\n",
	    card.sectors / 2048, card.khz / 1000, card.read_only || !writes ? "only read" : "read and written",
	    volume.kind != NULL ? volume.kind : volume.sectors != 0 ? "a volume this does not know" : "no volume", volume.sectors / 2048, volume.first,
	    card_was, wires_was);
}

static void
card_leave(void)
{
	const bool was = known;

	sd_off();
	known = false;
	stale = opened[0][0] || opened[0][1] || opened[1][0] || opened[1][1];
	if (was) {
		b2l_diag_record("B2L SD: the tray is out: %llu sectors read, %llu written, %u wrong, met %u times\n", read_n, written_n, card.wrong, meets);
	}
	meets = 0;
}

static int
tray_interrupt(__unused void *context, __unused unsigned intid)
{
	wr(alive, EINT_PENDING, 1u << TRAY_PIN);
	__atomic_store_n(&tray_moved, 1, __ATOMIC_SEQ_CST);
	thread_wakeup((event_t)&tray_event);
	return 1;
}

static bool
tray_listen(void)
{
	b2l_pins_rmw((volatile uint32_t *)(alive + EINT_MASK), 1u << TRAY_PIN, 1u << TRAY_PIN);
	b2l_pins_rmw((volatile uint32_t *)(alive + EINT_KIND), 0xfu << (4 * TRAY_PIN), EINT_BOTH << (4 * TRAY_PIN));
	b2l_pins_rmw((volatile uint32_t *)(alive + GPA1 + 8), 0xfu << (4 * TRAY_PIN), 0);
	b2l_pins_rmw((volatile uint32_t *)(alive + GPA1), 0xfu << (4 * TRAY_PIN), 0xfu << (4 * TRAY_PIN));
	wr(alive, EINT_PENDING, 1u << TRAY_PIN);
	if (b2l_spi_attach(TRAY_INTID, tray_interrupt, NULL) != KERN_SUCCESS) {
		return false;
	}
	b2l_pins_rmw((volatile uint32_t *)(alive + EINT_MASK), 1u << TRAY_PIN, 0);
	return true;
}

/* Until the tray moves; `ms' at the most, 0: for ever. A sector asked for calls too, for the supply to have an end. */
static void
tray_wait(uint32_t ms)
{
	if (ms != 0) {
		assert_wait_timeout((event_t)&tray_event, THREAD_UNINT, ms, NSEC_PER_MSEC);
	} else {
		assert_wait((event_t)&tray_event, THREAD_UNINT);
	}
	if (__atomic_exchange_n(&tray_moved, 0, __ATOMIC_SEQ_CST) != 0) {
		clear_wait(current_thread(), THREAD_AWAKENED);
	}
	(void)thread_block(THREAD_CONTINUE_NULL);
}

/* The same thing for a while, before it is believed. */
static bool
tray_stays(bool in)
{
	for (unsigned same = 0; same < SETTLES_MS / 50; same++) {
		nap(NULL, 50);
		if (tray_in(NULL) != in) {
			return false;
		}
	}
	return true;
}

/* One look, and how long to the next one (0: until the tray moves or a sector is asked for). in: what is believed of the tray. */
static uint32_t
tray_look(bool *in)
{
	uint32_t left = 0;

	if (tray_in(NULL) != *in) {
		/* its supplies go at once, before the contacts slide over each other; what it means is seen after */
		if (*in) {
			lck_mtx_lock(&lock);
			sd_off();
			lck_mtx_unlock(&lock);
		}
		if (!tray_stays(!*in)) {
			return 50;
		}
		*in = !*in;
		lck_mtx_lock(&lock);
		if (*in) {
			card_meet();
		} else {
			card_leave();
		}
		lck_mtx_unlock(&lock);
	}
	lck_mtx_lock(&lock);
	if (powered) {
		const uint64_t idle = now_ms() - used_at;

		if (idle >= RESTS_MS) {
			sd_off();
		} else {
			left = (uint32_t)(RESTS_MS - idle);
		}
	}
	lck_mtx_unlock(&lock);
	return left;
}

static void
sd_thread(__unused void *arg, __unused wait_result_t wait)
{
	bool in = false, marked = true;

	nap(NULL, AFTER_MS);
	if (!b2l_try_begin(MARK_PATH)) {
		b2l_diag_record("B2L SD: left alone: this build did not come back from it twice\n");
		thread_terminate(current_thread());
		/* NOTREACHED */
	}
	const bool tells = tray_listen();
	if (!tells) {
		b2l_diag_record("B2L SD: the tray's switch has no interrupt: looked at every ten seconds\n");
	}
	if (!tray_in(NULL)) {
		lck_mtx_lock(&lock);
		if (b2l_pmic_rw(PMIC_TYPE, B2L_CARD_REG, 0, &card_was) == 0 && (card_was & B2L_CARD_ON) != 0) {
			pins(false);
			(void)supply(B2L_CARD_REG, false);
			(void)supply(B2L_CARD_WIRES_REG, false);
		}
		lck_mtx_unlock(&lock);
		b2l_diag_record("B2L SD: the tray is out (the card's supply was %02x)\n", card_was);
	}
	for (;;) {
		const uint32_t left = tray_look(&in);

		if (marked) {
			b2l_try_end(MARK_PATH);
			marked = false;
		}
		tray_wait(left != 0 || tells ? left : 10000);
	}
}

/* ---- the disk ---- */
#define PIECE                   (64u * 1024u)
static int block_major = -1, char_major = -1;

/* its first sector and how many; false: there is none. `lock' is held. */
static bool
node_place(dev_t dev, uint64_t *first, uint64_t *sectors)
{
	const unsigned n = (unsigned)minor(dev);

	*first = n == 1 ? volume.first : 0;
	*sectors = n == 1 ? volume.sectors : card.sectors;
	return known && !stale && n < NODES && *sectors != 0;
}

static int
node_open(dev_t dev, int flags, int type, __unused struct proc *p)
{
	uint64_t first, sectors;
	int e = ENXIO;

	lck_mtx_lock(&lock);
	if (node_place(dev, &first, &sectors)) {
		e = (flags & FWRITE) != 0 && (!writes || card.read_only) ? EROFS : 0;
		if (e == 0) {
			opened[minor(dev)][type == S_IFCHR] = true;
		}
	}
	lck_mtx_unlock(&lock);
	return e;
}

static int
node_close(dev_t dev, __unused int flags, int type, __unused struct proc *p)
{
	lck_mtx_lock(&lock);
	if ((unsigned)minor(dev) < NODES) {
		opened[minor(dev)][type == S_IFCHR] = false;
	}
	stale = stale && (opened[0][0] || opened[0][1] || opened[1][0] || opened[1][1]);
	lck_mtx_unlock(&lock);
	return 0;
}

/* Whole sectors only, as every raw disk wants. */
static int
node_move(dev_t dev, uint64_t at, uint32_t bytes, uint8_t *data, bool out)
{
	uint64_t first, sectors;
	enum b2l_sd_answer a;

	if ((at | bytes) % B2L_SD_SECTOR != 0) {
		return EINVAL;
	}
	lck_mtx_lock(&lock);
	if (!node_place(dev, &first, &sectors)) {
		a = B2L_SD_GONE;
	} else if (at / B2L_SD_SECTOR > sectors || bytes / B2L_SD_SECTOR > sectors - at / B2L_SD_SECTOR || (out && !writes)) {
		a = B2L_SD_NO;
	} else {
		a = card_move(first + at / B2L_SD_SECTOR, bytes / B2L_SD_SECTOR, data, out);
	}
	lck_mtx_unlock(&lock);
	return a == B2L_SD_OK ? 0 : a == B2L_SD_GONE ? ENXIO : a == B2L_SD_NO ? EINVAL : EIO;
}

static void
node_strategy(struct buf *bp)
{
	const uint32_t count = buf_count(bp);
	const bool out = (buf_flags(bp) & B_READ) == 0;
	uint32_t done = 0;
	caddr_t data = NULL;
	int e = buf_blkno(bp) < 0 ? EINVAL : buf_map_range_with_prot(bp, &data, out ? VM_PROT_READ : VM_PROT_READ | VM_PROT_WRITE);

	if (e == 0) {
		while (e == 0 && done < count) {
			const uint32_t n = MIN(count - done, B2L_SD_MOST);

			e = node_move(buf_device(bp), (uint64_t)buf_blkno(bp) * B2L_SD_SECTOR + done, n, (uint8_t *)data + done, out);
			done += e == 0 ? n : 0;
		}
		(void)buf_unmap_range(bp);
	}
	buf_setresid(bp, count - done);
	if (e != 0) {
		buf_seterror(bp, e);
	}
	buf_biodone(bp);
}

/* No lock while the program's memory is touched. */
static int
node_rw(dev_t dev, struct uio *uio, __unused int flags)
{
	const bool out = uio_rw(uio) == UIO_WRITE;
	uint8_t *some = uio_offset(uio) < 0 ? NULL : kalloc_data(PIECE, Z_WAITOK);
	int e = uio_offset(uio) < 0 ? EINVAL : some == NULL ? ENOMEM : 0;

	while (e == 0 && uio_resid(uio) > 0) {
		const uint64_t at = (uint64_t)uio_offset(uio);
		const uint32_t n = (uint32_t)MIN((uint64_t)uio_resid(uio), PIECE);
		uint64_t first, sectors;

		lck_mtx_lock(&lock);
		const bool there = node_place(dev, &first, &sectors);
		lck_mtx_unlock(&lock);
		if (!there || (!out && at >= sectors * B2L_SD_SECTOR)) {
			e = there ? 0 : ENXIO;
			break;
		}
		if (out && (e = uiomove((caddr_t)some, (int)n, uio)) != 0) {
			break;
		}
		const uint32_t whole = out ? n : (uint32_t)MIN(n, sectors * B2L_SD_SECTOR - at);
		if ((e = node_move(dev, at, whole, some, out)) == 0 && !out) {
			e = uiomove((caddr_t)some, (int)whole, uio);
		}
	}
	if (some != NULL) {
		kfree_data(some, PIECE);
	}
	return e;
}

static int
node_ioctl(dev_t dev, u_long cmd, caddr_t data, __unused int flags, __unused struct proc *p)
{
	uint64_t first, sectors;
	int e = 0;

	lck_mtx_lock(&lock);
	const bool there = node_place(dev, &first, &sectors), can = writes && !card.read_only;
	lck_mtx_unlock(&lock);
	if (!there) {
		return ENXIO;
	}
	switch (cmd) {
	case DKIOCSYNCHRONIZE:
	case DKIOCSYNCHRONIZECACHE:
		break;                  /* every write has waited for the card to be done with it */
	case DKIOCGETBLOCKSIZE:
	case DKIOCGETPHYSICALBLOCKSIZE:
		*(uint32_t *)data = B2L_SD_SECTOR; break;
	case DKIOCSETBLOCKSIZE:
		e = *(uint32_t *)data == B2L_SD_SECTOR ? 0 : EINVAL; break;
	case DKIOCGETBLOCKCOUNT:
		*(uint64_t *)data = sectors; break;
	case DKIOCGETBASE:
		*(uint64_t *)data = first * B2L_SD_SECTOR; break;
	case DKIOCISFORMATTED:
	case DKIOCISSOLIDSTATE:
		*(uint32_t *)data = 1; break;
	case DKIOCISWRITABLE:
		*(uint32_t *)data = can; break;
	case DKIOCGETFEATURES:
		*(uint32_t *)data = 0; break;
	case DKIOCGETMAXBLOCKCOUNTREAD:
	case DKIOCGETMAXBLOCKCOUNTWRITE:
		*(uint64_t *)data = B2L_SD_MOST / B2L_SD_SECTOR; break;
	case DKIOCGETMAXBYTECOUNTREAD:
	case DKIOCGETMAXBYTECOUNTWRITE:
		*(uint64_t *)data = B2L_SD_MOST; break;
	case DKIOCGETMAXSEGMENTCOUNTREAD:
	case DKIOCGETMAXSEGMENTCOUNTWRITE:
		*(uint64_t *)data = B2L_SD_MOST / PAGE_SIZE; break;
	case DKIOCGETMAXSEGMENTBYTECOUNTREAD:
	case DKIOCGETMAXSEGMENTBYTECOUNTWRITE:
	case DKIOCGETMINSEGMENTALIGNMENTBYTECOUNT:
		*(uint64_t *)data = 0; break;
	case DKIOCGETCOMMANDPOOLSIZE:
		*(uint32_t *)data = 1; break;
	default:
		e = ENOTTY; break;
	}
	return e;
}

static const struct bdevsw sd_bdevsw = {
	.d_open = node_open, .d_close = node_close, .d_strategy = node_strategy, .d_ioctl = node_ioctl, .d_dump = eno_dump, .d_psize = eno_psize,
	.d_type = D_DISK,
};
static const struct cdevsw sd_cdevsw = {
	.d_open = node_open, .d_close = node_close, .d_read = node_rw, .d_write = node_rw, .d_ioctl = node_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select, .d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = D_DISK,
};

void
b2l_sd_init(void)
{
	thread_t thread;
	int how = 1;

	PE_parse_boot_argn("b2l_sd", &how, sizeof(how));
	if (how == 0) {
		return;
	}
	writes = how == 2;
	gpio = ml_io_map(GPIO_FSYS1_PA, 0x1000);
	alive = ml_io_map(GPIO_ALIVE_PA, 0x1000);
	top = ml_io_map(CMU_TOP_PA, 0x3000);
	cmu = ml_io_map(CMU_FSYS1_PA, 0x4000);
	regs = ml_io_map(SD_PA, 0x1000);
	if (gpio == 0 || alive == 0 || top == 0 || cmu == 0 || regs == 0 ||
	    kmem_alloc_contig(kernel_map, &memory, PAGE_SIZE + B2L_SD_MOST, PAGE_MASK, 0, 0, KMA_DATA | KMA_ZERO | KMA_PERMANENT,
	    VM_KERN_MEMORY_IOKIT) != KERN_SUCCESS) {
		printf("B2L SD: no memory for it\n");
		return;
	}
	const ppnum_t page = pmap_find_phys(kernel_pmap, (addr64_t)memory);
	if (page == 0) {
		return;
	}
	io.list = (volatile uint32_t *)memory;
	io.list_pa = ptoa_64(page);
	io.data_pa = io.list_pa + PAGE_SIZE;
	io.data = (const uint8_t *)(memory + PAGE_SIZE);
	block_major = bdevsw_add(-1, &sd_bdevsw);
	char_major = block_major < 0 ? -1 : cdevsw_add_with_bdev(-1, &sd_cdevsw, block_major);
	for (unsigned i = 0; char_major >= 0 && i < NODES; i++) {
		static const char *const part[NODES] = { "", "s1" };

		(void)devfs_make_node(makedev(block_major, i), DEVFS_BLOCK, UID_ROOT, GID_OPERATOR, writes ? 0600 : 0400, "b2lsd0%s", part[i]);
		(void)devfs_make_node(makedev(char_major, i), DEVFS_CHAR, UID_ROOT, GID_OPERATOR, writes ? 0600 : 0400, "rb2lsd0%s", part[i]);
	}
	if (char_major >= 0 && kernel_thread_start(sd_thread, NULL, &thread) == KERN_SUCCESS) {
		thread_deallocate(thread);
	}
}
#endif
