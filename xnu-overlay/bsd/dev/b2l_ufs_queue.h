/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 140: the disk's commands side by side.
 *
 * Until here the disk did one thing at a time. A command carried 64 KB at most, the thread that had asked for it spun
 * on a processor until its end, every other reader stood behind it, and each write was followed by a SYNCHRONIZE CACHE
 * that the readers stood behind as well: an app that writes its preferences while it opens stopped the reading of its
 * own code. Measured from the recovery on this phone's disk, one reader at a time: 64 KB in 0.8 ms, 512 KB in 2.9 ms,
 * and four readers of 16 KB at once are each served as fast as one alone.
 *
 * So: B2L_UFS_SLOTS commands at once, each with its own descriptors and its own piece of the DMA memory; a request
 * longer than a slot is cut and its pieces go together; the thread sleeps and the controller's interrupt wakes it (a
 * sleep is short anyway, and the doorbell is what says that a command has ended: with the interrupt lost, or never
 * attached, the waits are only a little longer).
 *
 * Writes and the flash. The device has a cache of its own which a sudden loss of power empties, and SYNCHRONIZE CACHE
 * is what makes the writes that ended before it safe. The file system asks for it where the order matters (the HFS
 * journal around its header, F_FULLFSYNC), as on any disk: b2l_ufs_transport_sync. What nobody asks about is flushed
 * B2L_UFS_FLUSH_MS after the first write that needs it, so that a forced restart can lose about half a second of file
 * contents, and no metadata the journal answers for. A flush that has nothing new to cover is not sent.
 *
 * At every start the queue first reads what the old path has just read (queue_check). Anything else than the same
 * bytes, and the old path stays in use.
 *
 * Round 171, from reading Samsung's kernel whole. A command the device sends back ("busy", "my list is full", "something has
 * changed", "aborted") is given again, B2L_UFS_AGAIN times at most: until here it was an error of the disk's for whoever had
 * asked. A command has ten seconds, a flush twenty. A read is marked as urgent for the device, a flush goes to the head of
 * its list. The errors of the link's own layers, which cure themselves, are counted and said.
 *
 * b2l_ufs_queue=0 on the boot line: none of this, the old path in b2l_ufs_transport.c, one command and one flush at a
 * time. The start of the driver and a panic use that path in any case: polled, before the queue or with it shut.
 *
 * Included by b2l_ufs_transport.c after its register accessors; tests/test_ufs_queue.py runs the two of them against a
 * controller with its own view of memory (what was not cleaned it does not see, what was not invalidated the
 * processor does not see), its own order of execution and a cache that forgets.
 */
#ifndef B2L_UFS_QUEUE_H
#define B2L_UFS_QUEUE_H

#define B2L_UFS_INTID           281u    /* SPI 249: the phone's device tree, as Linux uses it */
#define B2L_UFS_NAP_US          2000u   /* a sleep that the interrupt should end */
#define B2L_UFS_NAP_ALONE_US    100u    /* and without the interrupt */
#define B2L_UFS_MISSES          8u      /* ends in a row that no interrupt announced: it is not trusted any more */
#define B2L_UFS_FLUSH_MS        500u
#define B2L_UFS_AGAIN           5u
#define B2L_UFS_AGAIN_SAID      20u     /* lines a start may write about them */
#define B2L_UFS_LINK_ERRORS     0x38u   /* five registers, one per layer; reading empties them */
#define B2L_UFS_CHECKS          4u
#define B2L_UFS_IRQ_BITS        (1u | B2L_UFS_FATAL)    /* a transfer request completed; what stops the controller */

static struct {
	uint32_t on;                    /* commands go through here: set once, by queue_start */
	uint32_t count;                 /* slots in use */
	uint32_t busy, writing;         /* a bit per slot; under the mutex, as the next five */
	uint32_t waiting;               /* threads that wait for a slot */
	uint32_t flushing, armed;       /* a flush is on its way; the later one is asked for */
	uint64_t wrote, kept;           /* requests that wrote; how many of them the last good flush covers */
	uint32_t given;                 /* a bit per slot: its doorbell was rung and it was not taken back */
	uint32_t fatal;                 /* bits the interrupt found, and took away from the register */
	uint32_t irq, missed;
	uint64_t nap, nap_alone;        /* in ticks */
	thread_call_t later;
	struct { uint64_t at; uint32_t bytes; uint8_t op; } slot[B2L_UFS_SLOTS];
	uint32_t again;                 /* commands given again */
	uint32_t link[5], link_seen;    /* the last error of each layer, and how often one was found */
	uint64_t perf[B2L_UFS_PERF_COUNT];
} queue;

#include "b2l_ufs_link.h"

/*
 * Round 151: the link asleep (b2l_ufs_link.h) when nothing was asked of the disk for B2L_UFS_REST_AFTER_MS, in force once
 * b2l_ufs_transport_rest() has tried it. Everything here is under the mutex: a thread that takes a slot finds the link
 * awake, or wakes it, and it is put to sleep only with no slot taken.
 * Round 161: after 25 ms, where it was 200 (Samsung's kernel waits 16), and with the later flush still to come too. Awake
 * the link costs some 420 mW, and it is back in a few tenths of a millisecond: to wait half a second for a flush cost more
 * than a thousand times the second waking it saved, and with a write every second the link would hardly ever have slept.
 */
#define B2L_UFS_REST_AFTER_MS   25u
#define B2L_UFS_REST_TRIES      8u
enum { B2L_REST_AWAKE, B2L_REST_ASLEEP, B2L_REST_BETWEEN };

static struct {
	uint32_t may;                   /* in force */
	uint32_t state;
	uint32_t set;                   /* the look at it is on its way */
	uint64_t last;                  /* the end of the last command */
	uint64_t since;                 /* asleep since */
	uint64_t after;                 /* in ticks */
	thread_call_t look;
	uint64_t count[B2L_UFS_REST_COUNT];
} rest;

static uint32_t rest_hci_read(void *c, uint32_t at) { (void)c; return native_read(NULL, at); }
static void rest_hci_write(void *c, uint32_t at, uint32_t v) { (void)c; native_write(NULL, at, v); }
static uint32_t rest_vendor_read(void *c, uint32_t at) { (void)c; return vs_read(at); }
static void rest_vendor_write(void *c, uint32_t at, uint32_t v) { (void)c; vs_write(at, v); }
static uint32_t rest_analogue_read(void *c, uint32_t at) { (void)c; return phy_read(at); }
static void rest_analogue_write(void *c, uint32_t at, uint32_t v) { (void)c; phy_write(at, v); }
static void rest_wait(void *c, uint32_t us) { (void)c; delay((int)us); }
static const struct b2l_link_io rest_io = { NULL, rest_hci_read, rest_hci_write, rest_vendor_read, rest_vendor_write,
	rest_analogue_read, rest_analogue_write, rest_wait };

static void
rest_state(uint32_t state)
{
	__atomic_store_n(&rest.state, state, __ATOMIC_SEQ_CST);
}

/* Awake again, under the mutex. Without the disk there is no iOS: a link that does not come back is a panic, and the
 * bootloader starts it from nothing. */
static void
rest_wake(void)
{
	const uint64_t began = mach_absolute_time();
	uint64_t took;
	enum b2l_link_end e;

	if (rest.state == B2L_REST_AWAKE) {
		return;
	}
	rest_state(B2L_REST_BETWEEN);
	e = b2l_link_wake(&rest_io);
	if (e != B2L_LINK_OK) {
		panic("B2L UFS: the disk's link does not wake (%d), HCS 0x%x", (int)e, native_read(NULL, B2L_LINK_HCS));
	}
	rest_state(B2L_REST_AWAKE);
	took = mach_absolute_time() - began;
	rest.count[B2L_UFS_REST_TICKS] += began - rest.since;
	rest.count[B2L_UFS_REST_WAKE_TICKS] += took;
	if (took > rest.count[B2L_UFS_REST_WAKE_MOST]) {
		rest.count[B2L_UFS_REST_WAKE_MOST] = took;
	}
}

/* Asleep, under the mutex and with no command on its way. 0, or it is awake. */
static int
rest_sleep(void)
{
	bool due;
	enum b2l_link_end e;

	rest_state(B2L_REST_BETWEEN);
	rest.since = mach_absolute_time();
	e = b2l_link_sleep(&rest_io, &due);
	if (e == B2L_LINK_OK) {
		rest_state(B2L_REST_ASLEEP);
		rest.count[B2L_UFS_REST_TIMES]++;
		return 0;
	}
	if (due) {
		rest_wake();
	} else {
		rest_state(B2L_REST_AWAKE);
	}
	rest.may = 0;
	printf("B2L UFS REST: the link did not go to sleep (%d), HCS 0x%x: it stays awake from now on\n", (int)e,
	    native_read(NULL, B2L_LINK_HCS));
	return EIO;
}

static void
rest_look_at(uint64_t when)
{
	if (rest.may && !rest.set) {
		rest.set = 1;
		thread_call_enter_delayed(rest.look, when);
	}
}

/* The last command under way has ended: under the mutex. */
static void
rest_quiet(void)
{
	if (rest.may) {
		rest.last = mach_absolute_time();
		rest_look_at(rest.last + rest.after);
	}
}

static void
rest_look(thread_call_param_t a, thread_call_param_t b)
{
	uint64_t now;

	(void)a; (void)b;
	lck_mtx_lock(&b2l_ufs_mutex);
	now = mach_absolute_time();
	rest.set = 0;
	if (rest.may && rest.state == B2L_REST_AWAKE && !queue.busy && !host.poisoned) {
		if (now - rest.last < rest.after) {
			rest_look_at(rest.last + rest.after);
		} else {
			(void)rest_sleep();
		}
	}
	lck_mtx_unlock(&b2l_ufs_mutex);
}

/* From a panic, without the mutex: whoever was putting the link to sleep, or waking it, has a tenth of a second. */
static void
rest_panic(void)
{
	for (unsigned ms = 0; ms < 100 && __atomic_load_n(&rest.state, __ATOMIC_SEQ_CST) == B2L_REST_BETWEEN; ms++) {
		delay(1000);
	}
	if (__atomic_load_n(&rest.state, __ATOMIC_SEQ_CST) != B2L_REST_AWAKE) {
		(void)b2l_link_wake(&rest_io);
		rest_state(B2L_REST_AWAKE);
	}
}

static void
queue_count(unsigned what, uint64_t n)
{
	__atomic_fetch_add(&queue.perf[what], n, __ATOMIC_RELAXED);
}

static void
queue_most(unsigned what, uint64_t n)
{
	uint64_t was = __atomic_load_n(&queue.perf[what], __ATOMIC_RELAXED);
	while (n > was && !__atomic_compare_exchange_n(&queue.perf[what], &was, n, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
	}
}

/* The descriptor of slot i is every fourth of the controller's list: two of them in one cache line would undo each
 * other, the controller writes in them. The tag of a command is its place in the list. */
static struct b2l_ufs_utrd *
queue_utrd(unsigned i)
{
	return (struct b2l_ufs_utrd *)(void *)(host.dma + B2L_UFS_UTRL_OFFSET) + i * B2L_UFS_SLOT_STRIDE;
}

static struct b2l_ufs_ucd *
queue_ucd(unsigned i)
{
	return (struct b2l_ufs_ucd *)(void *)(host.dma + B2L_UFS_UCD_OFFSET + i * B2L_UFS_UCD_STRIDE);
}

static uint8_t *
queue_data(unsigned i)
{
	return (uint8_t *)(host.dma + B2L_UFS_DATA_OFFSET + (vm_offset_t)i * B2L_UFS_SLOT_BYTES);
}

static unsigned
queue_ones(uint32_t bits)
{
	unsigned n = 0;
	for (; bits; bits &= bits - 1) {
		n++;
	}
	return n;
}

static uint32_t
queue_bit(unsigned i)
{
	return 1U << (i * B2L_UFS_SLOT_STRIDE);
}

/* Interrupt context. Quiets the controller and wakes whoever may be waiting for a slot that has ended; the waiter
 * looks for itself, so one woken for nothing sleeps again. Nonzero: it was the controller's. */
static int
queue_interrupt(void *context, unsigned intid)
{
	const uint32_t status = native_read(NULL, 0x20) & B2L_UFS_IRQ_BITS;
	uint32_t ringing;

	(void)context; (void)intid;
	if (!status) {
		return 0;
	}
	if (status & B2L_UFS_FATAL) {
		__atomic_fetch_or(&queue.fatal, status & B2L_UFS_FATAL, __ATOMIC_SEQ_CST);
	}
	native_write(NULL, 0x20, status);       /* before the doorbell is read: a later end raises the line again */
	ringing = native_read(NULL, 0x58);
	queue_count(B2L_UFS_PERF_IRQS, 1);
	for (unsigned i = 0; i < B2L_UFS_SLOTS; i++) {
		if ((__atomic_load_n(&queue.given, __ATOMIC_SEQ_CST) & (1U << i)) &&
		    (!(ringing & queue_bit(i)) || (status & B2L_UFS_FATAL))) {
			thread_wakeup((event_t)&queue.slot[i]);
		}
	}
	return 1;
}

static uint32_t
queue_fatal(void)
{
	return __atomic_load_n(&queue.fatal, __ATOMIC_SEQ_CST) | (native_read(NULL, 0x20) & B2L_UFS_FATAL);
}

/* A slot, or -1: none is free and the caller has commands of its own to take back first (wait 0: a thread that holds
 * a slot never sleeps for another, or all of them could end up held by sleepers), or -2: the controller is lost.
 * Writes leave half of the slots to the readers. */
static int
queue_take(int write, int wait)
{
	const uint32_t all = (1U << queue.count) - 1, most = queue.count > 1 ? queue.count / 2 : 1;
	uint64_t asked = 0;
	int got;

	lck_mtx_lock(&b2l_ufs_mutex);
	for (;;) {
		const uint32_t free = ~queue.busy & all;
		if (host.poisoned) {
			got = -2;
			break;
		}
		if (free && (!write || queue_ones(queue.writing) < most)) {
			got = __builtin_ctz(free);
			queue.busy |= 1U << got;
			if (write) {
				queue.writing |= 1U << got;
			}
			queue_most(B2L_UFS_PERF_DEPTH_MAX, queue_ones(queue.busy));
			rest_wake();
			break;
		}
		if (!wait) {
			got = -1;
			break;
		}
		if (!asked) {
			asked = mach_absolute_time();
			queue_count(B2L_UFS_PERF_SLOT_WAITS, 1);
		}
		queue.waiting++;
		lck_mtx_sleep(&b2l_ufs_mutex, LCK_SLEEP_DEFAULT, (event_t)&queue.busy, THREAD_UNINT);
		queue.waiting--;
	}
	lck_mtx_unlock(&b2l_ufs_mutex);
	if (asked) {
		queue_count(B2L_UFS_PERF_SLOT_WAIT_TICKS, mach_absolute_time() - asked);
	}
	return got;
}

/* A command that did not end keeps its slot for good: the controller may still write in its memory. */
static void
queue_give_back(int i, int ended)
{
	__atomic_fetch_and(&queue.given, ~(1U << i), __ATOMIC_SEQ_CST);
	lck_mtx_lock(&b2l_ufs_mutex);
	if (ended) {
		queue.busy &= ~(1U << i);
		queue.writing &= ~(1U << i);
		if (!queue.busy) {
			rest_quiet();
		}
	} else {
		host.poisoned = 1;
	}
	if (queue.waiting) {
		thread_wakeup((event_t)&queue.busy);
	}
	lck_mtx_unlock(&b2l_ufs_mutex);
}

/* The descriptors of one command; the controller sees them after queue_ring. */
static int
queue_prepare(int i, const uint8_t cdb[16], uint32_t bytes, int write)
{
	struct b2l_ufs_utrd *tr = queue_utrd((unsigned)i);
	struct b2l_ufs_ucd *ucd = queue_ucd((unsigned)i);
	const uint64_t offset = (uint64_t)i * B2L_UFS_SLOT_BYTES;
	const int error = b2l_ufs_build_command(tr, ucd, host.dma_pa + B2L_UFS_UCD_OFFSET + (uint64_t)i * B2L_UFS_UCD_STRIDE,
	    host.dma_pa + B2L_UFS_DATA_OFFSET + offset, (uint8_t)host.geometry.lun, (uint8_t)(i * B2L_UFS_SLOT_STRIDE),
	    cdb, bytes, write);

	if (error) {
		return error;
	}
	CleanPoC_DcacheRegion((vm_offset_t)ucd, sizeof(*ucd));
	CleanPoC_DcacheRegion((vm_offset_t)tr, sizeof(*tr));
	__builtin_arm_dsb(0xf);
	return B2L_UFS_OK;
}

static void
queue_ring(int i, uint8_t op, uint32_t bytes)
{
	queue.slot[i].bytes = bytes;
	queue.slot[i].op = op;
	/* A panic shuts the doorbell to everyone else and then waits for this count (b2l_ufs_transport_panic_write). */
	__atomic_fetch_add(&host_in_use, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&host_panicked, __ATOMIC_SEQ_CST)) {
		__atomic_fetch_sub(&host_in_use, 1, __ATOMIC_SEQ_CST);
		for (;;) {
			delay(1000);
		}
	}
	vs_write(0x40, 0xffffffffU);            /* SCSI nexus, as the old path writes it before each command */
	queue.slot[i].at = mach_absolute_time();
	__atomic_fetch_or(&queue.given, 1U << i, __ATOMIC_SEQ_CST);
	native_write(NULL, 0x58, queue_bit((unsigned)i));       /* zeroes leave the other bells alone */
	__atomic_fetch_sub(&host_in_use, 1, __ATOMIC_SEQ_CST);
}

static int
queue_submit(int i, const uint8_t cdb[16], uint32_t bytes, const void *in)
{
	const int error = queue_prepare(i, cdb, bytes, in != NULL);

	if (error) {
		return error;
	}
	if (in) {
		/* (a slot's data is only ever written here, and cleaned: a read has nothing to clean) */
		memcpy(queue_data((unsigned)i), in, bytes);
		CleanPoC_DcacheRegion((vm_offset_t)queue_data((unsigned)i), bytes);
		__builtin_arm_dsb(0xf);
	}
	queue_ring(i, cdb[0], bytes);
	return B2L_UFS_OK;
}

/* The errors of the link's layers since the last look (interrupt status, bit 2; no interrupt of its own: see
 * B2L_UFS_FATAL). A frame lost is sent again by the hardware; many of them are a link that is going. */
static void
queue_link_errors(void)
{
	uint32_t found[5], any = 0;

	if (!(native_read(NULL, 0x20) & 4u)) {
		return;
	}
	native_write(NULL, 0x20, 4u);
	for (unsigned k = 0; k < 5; k++) {
		found[k] = native_read(NULL, B2L_UFS_LINK_ERRORS + 4 * k);
		if (found[k] >> 31) {           /* the layer has something to say */
			queue.link[k] = found[k];
			any = 1;
		}
	}
	if (any) {
		const uint32_t n = __atomic_add_fetch(&queue.link_seen, 1, __ATOMIC_RELAXED);
		if (!(n & (n - 1))) {
			printf("B2L UFS: the link sent something again, %u times by now: PHY 0x%x data link 0x%x network 0x%x transport 0x%x DME 0x%x\n",
			    n, queue.link[0], queue.link[1], queue.link[2], queue.link[3], queue.link[4]);
		}
	}
}

/* Sleeps until slot i has ended. *ended 0: it has not, and its memory is the controller's for good. B2L_UFS_BUSY, only
 * where the caller can give it again: the device did not do it. */
static int
queue_wait_end(int i, int *ended, int again)
{
	const uint32_t bit = queue_bit((unsigned)i);
	struct b2l_ufs_utrd *tr = queue_utrd((unsigned)i);
	struct b2l_ufs_ucd *ucd = queue_ucd((unsigned)i);
	const uint8_t op = queue.slot[i].op;
	const uint32_t bytes = queue.slot[i].bytes;
	wait_result_t woke = THREAD_NOT_WAITING;
	int error = B2L_UFS_OK;
	uint64_t took;

	*ended = 1;
	while (native_read(NULL, 0x58) & bit) {
		const uint64_t now = mach_absolute_time();
		const uint32_t trusted = __atomic_load_n(&queue.irq, __ATOMIC_RELAXED);
		if (queue_fatal()) {
			error = B2L_UFS_IO_ERROR;
			*ended = 0;
			break;
		}
		if (now - queue.slot[i].at >= host.io.timeout_ticks << (op == 0x35)) {
			error = B2L_UFS_TIMEOUT;
			*ended = 0;
			break;
		}
		assert_wait_deadline_with_leeway((event_t)&queue.slot[i], THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL,
		    now + (trusted ? queue.nap : queue.nap_alone), 0);
		if (!(native_read(NULL, 0x58) & bit)) {
			clear_wait(current_thread(), THREAD_AWAKENED);
			woke = THREAD_NOT_WAITING;
			break;
		}
		woke = thread_block(THREAD_CONTINUE_NULL);
	}
	if (woke == THREAD_AWAKENED) {
		__atomic_store_n(&queue.missed, 0, __ATOMIC_RELAXED);
	} else if (woke == THREAD_TIMED_OUT && *ended && __atomic_load_n(&queue.irq, __ATOMIC_RELAXED)) {
		queue_count(B2L_UFS_PERF_MISSED, 1);
		if (__atomic_add_fetch(&queue.missed, 1, __ATOMIC_RELAXED) == B2L_UFS_MISSES) {
			__atomic_store_n(&queue.irq, 0, __ATOMIC_RELAXED);
			native_write(NULL, 0x24, 0);
			printf("B2L UFS: %u commands in a row ended and no interrupt came: looked for every %u us from now on\n",
			    B2L_UFS_MISSES, B2L_UFS_NAP_ALONE_US);
		}
	}
	took = mach_absolute_time() - queue.slot[i].at;
	if (*ended) {
		__builtin_arm_dsb(0xf);
		FlushPoC_DcacheRegion((vm_offset_t)tr, sizeof(*tr));
		FlushPoC_DcacheRegion((vm_offset_t)ucd->response, sizeof(ucd->response));
		if (bytes && !b2l_ufs_write_opcode(ucd->command + 16)) {
			FlushPoC_DcacheRegion((vm_offset_t)queue_data((unsigned)i), bytes);
		}
		__builtin_arm_dsb(0xf);
		error = b2l_ufs_result(tr, ucd, (uint8_t)host.geometry.lun, (uint8_t)(i * B2L_UFS_SLOT_STRIDE));
	}
	queue_link_errors();
	if (error == B2L_UFS_SCSI_ERROR && again && b2l_ufs_again(ucd)) {
		return B2L_UFS_BUSY;
	}
	if (error) {
		queue_count(B2L_UFS_PERF_ERRORS, 1);
		printf("B2L UFS: command 0x%x in slot %d failed error=%d OCS=0x%x response=0x%x status=0x%x after %llu ticks%s\n",
		    op, i, error, tr->dword[2], ucd->response[7], native_read(NULL, 0x20) | queue.fatal, took,
		    *ended ? "" : ": the disk is given up");
		return error;
	}
	if (op == 0x35) {
		queue_count(B2L_UFS_PERF_FLUSHES, 1);
		queue_count(B2L_UFS_PERF_FLUSH_TICKS, took);
		queue_most(B2L_UFS_PERF_FLUSH_MAX, took);
	} else if (op == 0x2a || op == 0x8a) {
		queue_count(B2L_UFS_PERF_WRITES, 1);
		queue_count(B2L_UFS_PERF_WRITE_BYTES, bytes);
		queue_count(B2L_UFS_PERF_WRITE_TICKS, took);
		queue_most(B2L_UFS_PERF_WRITE_MAX, took);
	} else {
		queue_count(B2L_UFS_PERF_READS, 1);
		queue_count(B2L_UFS_PERF_READ_BYTES, bytes);
		queue_count(B2L_UFS_PERF_READ_TICKS, took);
		queue_most(B2L_UFS_PERF_READ_MAX, took);
	}
	return B2L_UFS_OK;
}

/* The same command, in the same slot, with the data it had: a write's is still there and clean. */
static int
queue_finish(int i, int *ended)
{
	for (unsigned tries = 0;; tries++) {
		struct b2l_ufs_ucd *ucd = queue_ucd((unsigned)i);
		const int error = queue_wait_end(i, ended, tries < B2L_UFS_AGAIN);
		uint8_t cdb[16];
		uint64_t pause;

		if (error != B2L_UFS_BUSY) {
			return error;
		}
		if (__atomic_add_fetch(&queue.again, 1, __ATOMIC_RELAXED) <= B2L_UFS_AGAIN_SAID) {
			printf("B2L UFS: command 0x%x in slot %d came back undone (response 0x%x, sense 0x%x 0x%x 0x%x): given again, %u of %u\n",
			    queue.slot[i].op, i, ucd->response[7], ucd->response[34], ucd->response[35], ucd->response[36], tries + 1,
			    B2L_UFS_AGAIN);
		}
		if (b2l_ufs_again(ucd) == 2) {          /* 1, 2, 4, 8, 16 ms */
			clock_interval_to_deadline(1u << tries, NSEC_PER_MSEC, &pause);
			assert_wait_deadline_with_leeway((event_t)&queue.again, THREAD_UNINT, TIMEOUT_URGENCY_SYS_CRITICAL, pause, 0);
			(void)thread_block(THREAD_CONTINUE_NULL);
		}
		__atomic_fetch_and(&queue.given, ~(1U << i), __ATOMIC_SEQ_CST);
		memcpy(cdb, ucd->command + 16, sizeof(cdb));
		if (queue_prepare(i, cdb, queue.slot[i].bytes, b2l_ufs_write_opcode(cdb))) {
			return B2L_UFS_BAD_ARGUMENT;
		}
		queue_ring(i, cdb[0], queue.slot[i].bytes);
	}
}

/* Every write that had ended when this was called is on the flash when it returns 0. One flush at a time: who comes
 * while one is on its way waits for it, and sends another only if that one had left too early to cover its writes. */
static int
queue_flush(void)
{
	const uint8_t cdb[16] = { 0x35 };       /* no IMMED bit; LBA 0, count 0: the whole unit */
	uint64_t want, covers;
	int error = 0, slot, ended;

	lck_mtx_lock(&b2l_ufs_mutex);
	want = queue.wrote;
	if (queue.kept >= want) {
		queue_count(B2L_UFS_PERF_FLUSHES_SPARED, 1);
	}
	while (!error && queue.kept < want) {
		if (queue.flushing) {
			lck_mtx_sleep(&b2l_ufs_mutex, LCK_SLEEP_DEFAULT, (event_t)&queue.flushing, THREAD_UNINT);
			continue;
		}
		queue.flushing = 1;
		covers = queue.wrote;
		lck_mtx_unlock(&b2l_ufs_mutex);
		slot = queue_take(0, 1);
		if (slot < 0) {
			error = ENXIO;
		} else {
			ended = 1;
			error = queue_submit(slot, cdb, 0, NULL);
			if (!error) {
				error = queue_finish(slot, &ended);
			}
			error = to_errno(error);
			queue_give_back(slot, ended);
		}
		lck_mtx_lock(&b2l_ufs_mutex);
		queue.flushing = 0;
		if (!error && covers > queue.kept) {
			queue.kept = covers;
		}
		thread_wakeup((event_t)&queue.flushing);
	}
	lck_mtx_unlock(&b2l_ufs_mutex);
	return error;
}

static void
queue_flush_later(thread_call_param_t a, thread_call_param_t b)
{
	(void)a; (void)b;
	lck_mtx_lock(&b2l_ufs_mutex);
	queue.armed = 0;
	lck_mtx_unlock(&b2l_ufs_mutex);
	(void)queue_flush();            /* a failure is printed, and the next one that asks is told */
}

static void
queue_wrote(void)
{
	uint64_t deadline;

	lck_mtx_lock(&b2l_ufs_mutex);
	queue.wrote++;
	if (!queue.armed) {
		queue.armed = 1;
		clock_interval_to_deadline(B2L_UFS_FLUSH_MS, NSEC_PER_MSEC, &deadline);
		thread_call_enter_delayed(queue.later, deadline);
	}
	lck_mtx_unlock(&b2l_ufs_mutex);
}

/* The caller has checked the bounds. out or in, not both. */
static int
queue_transfer(uint64_t lba, uint32_t blocks, uint8_t *out, const uint8_t *in)
{
	const uint32_t size = host.geometry.block_size, whole = B2L_UFS_SLOT_BYTES / size;
	struct { int slot; uint8_t *out; uint32_t bytes; } mine[B2L_UFS_SLOTS];
	unsigned first = 0, held = 0, wrote = 0;
	int error = 0;

	while (held || (blocks && !error)) {
		if (blocks && !error && held < B2L_UFS_SLOTS) {
			const int slot = queue_take(in != NULL, held == 0);
			if (slot >= 0) {
				const uint32_t n = blocks < whole ? blocks : whole;
				uint8_t cdb[16];
				error = b2l_ufs_rw_cdb(cdb, lba, n, in != NULL);
				if (!error) {
					error = queue_submit(slot, cdb, n * size, in);
				}
				if (error) {
					error = to_errno(error);
					queue_give_back(slot, 1);
					continue;
				}
				const unsigned last = (first + held++) % B2L_UFS_SLOTS;
				mine[last].slot = slot;
				mine[last].out = out;
				mine[last].bytes = n * size;
				lba += n;
				blocks -= n;
				if (out) {
					out += n * size;
				} else {
					in += n * size;
				}
				continue;
			}
			if (slot == -2) {
				error = ENXIO;
				continue;
			}
		}
		/* The oldest of this request's commands; its data goes to its own place. */
		int ended;
		const int one = queue_finish(mine[first].slot, &ended);
		if (!one) {
			if (mine[first].out) {
				memcpy(mine[first].out, queue_data((unsigned)mine[first].slot), mine[first].bytes);
			} else {
				wrote = 1;
			}
		} else if (!error) {
			error = to_errno(one);
		}
		queue_give_back(mine[first].slot, ended);
		first = (first + 1) % B2L_UFS_SLOTS;
		held--;
	}
	if (wrote) {
		queue_wrote();
	}
	return error;
}

static uint64_t
queue_sum(const uint8_t *data, uint32_t bytes)
{
	uint64_t sum = 0xcbf29ce484222325ULL;
	for (uint32_t i = 0; i < bytes; i += 8) {
		uint64_t word;
		memcpy(&word, data + i, sizeof(word));
		sum = (sum ^ word) * 0x100000001b3ULL;
	}
	return sum;
}

/* Before anything is trusted to it, and above all before it writes: a slot's worth from as many places of the disk as
 * there are slots, read one after the other by the old path and then B2L_UFS_CHECKS times all together. 0: the same. */
static int
queue_check(void)
{
	const uint32_t size = host.geometry.block_size, n = B2L_UFS_SLOT_BYTES / size;
	const uint64_t apart = host.geometry.block_count / queue.count;
	uint64_t sums[B2L_UFS_SLOTS], alone, together = 0, began = mach_absolute_time();
	uint8_t cdb[16];
	int error = 0;

	if (apart < n) {
		return ENXIO;
	}
	for (unsigned i = 0; i < queue.count; i++) {
		error = b2l_ufs_rw_cdb(cdb, i * apart, n, 0);
		if (!error) {
			error = command(cdb, n * size, NULL);
		}
		if (error) {
			return to_errno(error);
		}
		sums[i] = queue_sum(queue_data(0), n * size);
	}
	alone = mach_absolute_time() - began;
	for (unsigned round = 0; round < B2L_UFS_CHECKS && !error; round++) {
		unsigned sent = 0;
		began = mach_absolute_time();
		/* (each place in another slot every time, and what the slot had before is not what it should get) */
		for (; sent < queue.count && !error; sent++) {
			error = b2l_ufs_rw_cdb(cdb, (sent + round) % queue.count * apart, n, 0);
			if (!error) {
				error = queue_submit((int)sent, cdb, n * size, NULL);
			}
		}
		if (error) {
			sent--;
		}
		for (unsigned i = 0; i < sent; i++) {
			int ended;
			const int one = queue_finish((int)i, &ended);
			__atomic_fetch_and(&queue.given, ~(1U << i), __ATOMIC_SEQ_CST);
			if (!ended) {
				host.poisoned = 1;
			}
			if (!one && queue_sum(queue_data(i), n * size) != sums[(i + round) % queue.count]) {
				printf("B2L UFS: %u commands at once: slot %u does not have what the old path read\n", queue.count, i);
				error = B2L_UFS_IO_ERROR;
			} else if (one && !error) {
				error = one;
			}
		}
		together += mach_absolute_time() - began;
	}
	if (!error) {
		uint64_t one = 0, all = 0;
		absolutetime_to_nanoseconds(alone, &one);
		absolutetime_to_nanoseconds(together / B2L_UFS_CHECKS, &all);
		printf("B2L UFS: %u KB read one command at a time in %llu us, all together in %llu us, the same\n",
		    queue.count * n * size / 1024, one / 1000, all / 1000);
	}
	bzero(queue.perf, sizeof(queue.perf));
	return to_errno(error);
}

/* From b2l_ufs_transport_init, with the mutex held, the old path working and nobody else here yet. */
static void
queue_start(void)
{
	const uint32_t slots = (native_read(NULL, 0) & 31U) + 1;        /* the controller's, 32 on this phone */
	int wanted = 1;
	kern_return_t attached;

	PE_parse_boot_argn("b2l_ufs_queue", &wanted, sizeof(wanted));
	if (wanted) {
		queue.later = thread_call_allocate_with_options(queue_flush_later, NULL, THREAD_CALL_PRIORITY_KERNEL,
		    THREAD_CALL_OPTIONS_ONCE);
	}
	if (!wanted || !queue.later) {
		printf("B2L UFS: one command at a time, a flush after every write (b2l_ufs_queue=%d)\n", wanted);
		return;
	}
	queue.count = (slots - 1) / B2L_UFS_SLOT_STRIDE + 1;
	if (queue.count > B2L_UFS_SLOTS) {
		queue.count = B2L_UFS_SLOTS;
	}
	nanoseconds_to_absolutetime((uint64_t)B2L_UFS_NAP_US * NSEC_PER_USEC, &queue.nap);
	nanoseconds_to_absolutetime((uint64_t)B2L_UFS_NAP_ALONE_US * NSEC_PER_USEC, &queue.nap_alone);
	queue.wrote = 1;                /* whatever ran before this kernel may have left something in the cache */
	native_write(NULL, 0x20, native_read(NULL, 0x20));
	native_write(NULL, 0x4c, 0);    /* no gathering of several ends into one interrupt */
	attached = b2l_spi_attach(B2L_UFS_INTID, queue_interrupt, NULL);
	queue.irq = attached == KERN_SUCCESS;
	if (queue.irq) {
		native_write(NULL, 0x24, B2L_UFS_IRQ_BITS);
	}
	const int check = queue_check();
	if (check) {
		native_write(NULL, 0x24, 0);
		printf("B2L UFS: the check of several commands at once failed (%d): one at a time, a flush after every write\n", check);
		return;
	}
	__atomic_store_n(&queue.on, 1, __ATOMIC_SEQ_CST);
	printf("B2L UFS: %u commands at once, %u KB each; interrupt %u %s (%d); written data flushed when asked, or after %u ms\n",
	    queue.count, B2L_UFS_SLOT_BYTES / 1024, B2L_UFS_INTID, queue.irq ? "attached" : "NOT attached, looked for", attached,
	    B2L_UFS_FLUSH_MS);
}

/* The first bytes of the disk by the old path, with the queue empty and the mutex held. */
static int
rest_look_at_data(uint64_t *sum)
{
	const uint32_t size = host.geometry.block_size, n = B2L_UFS_SLOT_BYTES / size;
	uint8_t cdb[16];
	int error = b2l_ufs_rw_cdb(cdb, 0, n, 0);

	if (!error) {
		error = command(cdb, n * size, NULL);
	}
	*sum = error ? 0 : queue_sum(queue_data(0), n * size);
	return to_errno(error);
}

/* The dark's measure (B2LBattery.cpp), from a thread of its own with a mark on the disk around it. The link asleep and awake
 * B2L_UFS_REST_TRIES times, a little longer each, and the same data read after each: then it is in force. */
int
b2l_ufs_transport_rest(void)
{
	uint64_t want, got, us = 0, most = 0;
	uint32_t lanes = 0, mode = 0, times = 0;
	int error = 0;
	enum b2l_link_end known;

	if (!b2l_ufs_transport_queued() || !host.phy) {
		return ENOTSUP;
	}
	if (!rest.look) {
		rest.look = thread_call_allocate_with_options(rest_look, NULL, THREAD_CALL_PRIORITY_KERNEL, THREAD_CALL_OPTIONS_ONCE);
	}
	nanoseconds_to_absolutetime((uint64_t)B2L_UFS_REST_AFTER_MS * NSEC_PER_MSEC, &rest.after);
	lck_mtx_lock(&b2l_ufs_mutex);
	for (unsigned looks = 0; queue.busy && looks < 5000; looks++) {
		lck_mtx_unlock(&b2l_ufs_mutex);
		delay(1000);
		lck_mtx_lock(&b2l_ufs_mutex);
	}
	if (!rest.look || rest.may || queue.busy || host.poisoned) {
		error = rest.may ? 0 : EBUSY;
		goto done;
	}
	known = b2l_link_known(&rest_io, &lanes, &mode);
	if (known != B2L_LINK_OK) {
		printf("B2L UFS REST: not a link this is known for (%d): %u lanes, power mode 0x%x\n", (int)known, lanes, mode);
		error = ENOTSUP;
		goto done;
	}
	error = rest_look_at_data(&want);
	for (; !error && times < B2L_UFS_REST_TRIES; times++) {
		error = rest_sleep();
		if (error) {
			break;
		}
		delay(100 << times);
		rest_wake();
		error = rest_look_at_data(&got);
		if (!error && got != want) {
			error = EIO;
		}
	}
	absolutetime_to_nanoseconds(rest.count[B2L_UFS_REST_WAKE_TICKS] / (times ? times : 1), &us);
	absolutetime_to_nanoseconds(rest.count[B2L_UFS_REST_WAKE_MOST], &most);
	printf("B2L UFS REST: the link (%u lanes, power mode 0x%x) slept and woke %u times of %u%s: awake again in %llu us, %llu at most\n",
	    lanes, mode, times, B2L_UFS_REST_TRIES, error ? ", THEN NOT THE SAME DATA OR NONE" : ", the same data after each", us / 1000,
	    most / 1000);
	bzero(rest.count, sizeof(rest.count));
	if (!error) {
		rest.may = 1;
		rest_quiet();
	}
done:
	lck_mtx_unlock(&b2l_ufs_mutex);
	return error;
}

/* Round 177: from any processor, with interrupts off (the whole chip's rest, b2l_chip_rest.h). */
bool
b2l_ufs_transport_asleep(void)
{
	return __atomic_load_n(&rest.state, __ATOMIC_SEQ_CST) == B2L_REST_ASLEEP;
}

/* Since the last time they were read; a sleep under way counts up to now. */
void
b2l_ufs_transport_rested(uint64_t out[B2L_UFS_REST_COUNT])
{
	const uint64_t now = mach_absolute_time();

	lck_mtx_lock(&b2l_ufs_mutex);
	if (rest.state == B2L_REST_ASLEEP) {
		rest.count[B2L_UFS_REST_TICKS] += now - rest.since;
		rest.since = now;
	}
	memcpy(out, rest.count, sizeof(rest.count));
	bzero(rest.count, sizeof(rest.count));
	lck_mtx_unlock(&b2l_ufs_mutex);
}

/* Counts since the start; the four longest and the depth since the last time they were read. */
void
b2l_ufs_transport_perf(uint64_t out[B2L_UFS_PERF_COUNT])
{
	for (unsigned i = 0; i < B2L_UFS_PERF_COUNT; i++) {
		out[i] = i >= B2L_UFS_PERF_READ_MAX ? __atomic_exchange_n(&queue.perf[i], 0, __ATOMIC_RELAXED) :
		    __atomic_load_n(&queue.perf[i], __ATOMIC_RELAXED);
	}
}
#endif
