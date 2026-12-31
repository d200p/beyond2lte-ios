/* SPDX-License-Identifier: APSL-2.0
 * S10 port: the satellite receiver inside the sensor hub's chip, for the one program that serves iOS's locationd
 * (userspace/gnss27, in the place of Apple's gpsd). Included by bsd/dev/b2l_shub.c, whose thread and link it uses.
 *
 * After Scion-Project/scion-kernel's drivers/input/ssp/sensors/hakios.ssp_gnss.c (ref 87eb1fbed, Apple Public Source
 * License 2.0), whose /dev/hakios-gnss and records these are. MODIFIED on 23 December 2026: one program and one opener;
 * only the calls the receiver's start needs, checked to the byte (b2l_gnss_model.h), none that writes the hub's memory;
 * the baseband's software out of the image's slot; a read that waits a tenth of a second at most; and what follows.
 *
 * The sensors come first. With the boot argument b2l_gnss=0 nothing of this exists: not the device, not a call, not
 * a line. Without it (round 151; until then b2l_gnss=1 was needed), nothing is sent to the chip until the program asks, and
 * not before the hub has run for three minutes. If the hub falls, or its accelerometer stops, once the receiver was asked anything, the receiver is left
 * alone until the next boot, and that restart is not one of the sensors' three. When the program goes, however it goes,
 * the hub's thread ends the search and the stream.
 *
 * What the chip then says can hold where the phone is: from the first request on, none of the hub's own text goes to
 * the kernel's log any more, only to the program.
 */
#ifndef B2L_SHUB_GNSS_H
#define B2L_SHUB_GNSS_H
#include "b2l_gnss_model.h"
#include "b2l_gnss_slot.h"

#define GNSS_PROGRAM            "gpsd"
#define GNSS_READ_WAITS_MS      100

/* Filled by the script; volatile, because a compiler sees only zeros here. */
__attribute__((used, aligned(16)))
volatile struct b2l_gnss_slot b2l_gnss_slot_image = { B2L_GNSS_SLOT_MAGIC_INIT, 0, 0, { { 0, 0, 0 } }, { 0 }, { 0 } };

static LCK_MTX_DECLARE(gnss_lock, &shub_grp);           /* all of this: the hub's thread and the program's */
static struct b2l_gnss_queue gnss_q;
static uint8_t gnss_ask[B2L_GNSS_ASK_MOST];
static uint16_t gnss_ask_len;
static volatile bool gnss_pending;                      /* a call written, for the hub's thread */
static bool gnss_busy;                                  /* from a write's start to its outcome */
static bool gnss_is_open;
static volatile bool gnss_left;                         /* the program went: the hub's thread puts the receiver to rest */
static bool gnss_used, gnss_over;                       /* asked anything in this boot; left alone until the next */
static bool gnss_streams, gnss_searches;                /* what is on, as far as the hub acknowledged it */
static uint64_t gnss_live_at, gnss_kind_at;             /* ms: the hub running since; the last kind of log */
static uint32_t gnss_calls, gnss_says;

/* a record for the program, if there is one */
static void
gnss_give(uint8_t kind, uint8_t flags, uint16_t id, const uint8_t *a, uint16_t an, const uint8_t *b, uint16_t bn)
{
	lck_mtx_lock(&gnss_lock);
	if (gnss_is_open && b2l_gnss_record(&gnss_q, kind, flags, id, a, an, b, bn)) {
		wakeup(&gnss_q);
	}
	lck_mtx_unlock(&gnss_lock);
}

/* the hub's thread: a call from the hub that is not the sensors'. True: it is not for the kernel's log either */
static bool
gnss_heard(uint16_t id, const uint8_t *d, uint16_t len)
{
	if (!gnss_used) {
		return false;
	}
	gnss_give(B2L_GNSS_GIVE_RPC, 0, id, d, len, NULL, 0);
	return id == SHUB_RPC_LOG || id == SHUB_RPC_LOG2;
}

/* ends a wait for the hub: the program wants something, or it went */
static bool
gnss_wants(void)
{
	return gnss_pending || gnss_left;
}

/* the receiver is in use: the hub has something to say all the time, and the program wants it soon */
static bool
gnss_listens(void)
{
	return gnss_used && gnss_is_open;
}

/* the hub's thread's sleep between two looks, while the receiver is in use */
static uint32_t
gnss_look(uint32_t ms)
{
	return gnss_listens() && ms > B2L_GNSS_LOOK_MS ? B2L_GNSS_LOOK_MS : ms;
}

static bool
gnss_call(uint16_t id, const uint8_t *d, uint16_t n)
{
	static uint8_t pay[SHUB_TL_MAX];
	const bool taken = send_reliable(pay, (uint16_t)shub_rpc_put(pay, id, d, n));

	gnss_calls++;
	if (taken && id == B2L_GNSS_RPC_STREAM) {
		gnss_streams = d[0] != 0;
	} else if (taken && id == B2L_GNSS_RPC_WORD) {
		const enum b2l_gnss_word word = b2l_gnss_word(d + 2, (size_t)n - 3);

		gnss_searches = word == B2L_GNSS_WORD_START || (word != B2L_GNSS_WORD_STOP && gnss_searches);
	}
	return taken;
}

/* the hub's thread, between two looks at the hub */
static void
gnss_turn(void)
{
	if (gnss_pending) {
		const uint16_t id = shub_le16(gnss_ask + 1);
		const bool taken = gnss_call(id, gnss_ask + 3, (uint16_t)(gnss_ask_len - 3));

		gnss_give(B2L_GNSS_GIVE_OUTCOME, taken, id, NULL, 0, NULL, 0);
		lck_mtx_lock(&gnss_lock);
		gnss_pending = false;
		gnss_busy = false;
		lck_mtx_unlock(&gnss_lock);
	}
	if (gnss_left) {
		static const uint8_t stop[] = { 10, 0, 'g', 'n', 's', 's', '_', 's', 't', 'o', 'p', 0, 0 };
		static const uint8_t off = 0;
		const bool searched = gnss_searches, streamed = gnss_streams;

		if (searched) {
			(void)gnss_call(B2L_GNSS_RPC_WORD, stop, sizeof(stop));
		}
		if (streamed) {
			(void)gnss_call(B2L_GNSS_RPC_STREAM, &off, 1);
		}
		say("the satellites: the program went after %u calls; search %s, stream %s\n", gnss_calls,
		    !searched ? "was off" : gnss_searches ? "NOT ended" : "ended", !streamed ? "was off" : gnss_streams ? "NOT ended" : "ended");
		lck_mtx_lock(&gnss_lock);
		gnss_left = false;
		lck_mtx_unlock(&gnss_lock);
	}
}

/* the hub runs */
static void
gnss_hub_runs(void)
{
	const uint64_t now = now_ms();

	lck_mtx_lock(&gnss_lock);
	gnss_live_at = now;
	lck_mtx_unlock(&gnss_lock);
}

/* the hub fell. True: the receiver was in use, so the sensors are not to pay for it */
static bool
gnss_hub_fell(void)
{
	bool blamed;

	lck_mtx_lock(&gnss_lock);
	blamed = gnss_used && !gnss_over;
	gnss_over = gnss_used;
	gnss_live_at = 0;
	gnss_pending = gnss_busy = gnss_left = gnss_streams = gnss_searches = false;
	wakeup(&gnss_q);
	lck_mtx_unlock(&gnss_lock);
	if (blamed) {
		say("the satellites' receiver had been asked for (%u calls): it is left alone until the next boot, and this restart is not counted\n",
		    gnss_calls);
	}
	return blamed;
}

/* ---- /dev/hakios-gnss ------------------------------------------------------------------------------------------ */

static int
gnss_open(dev_t dev __unused, int flags __unused, int type __unused, struct proc *p)
{
	char name[32] = { 0 };
	int error = 0;

	proc_selfname(name, sizeof(name));
	if (strcmp(name, GNSS_PROGRAM) != 0) {
		return EPERM;
	}
	lck_mtx_lock(&gnss_lock);
	if (gnss_over) {
		error = ENXIO;
	} else if (gnss_is_open) {
		error = EBUSY;
	} else {
		gnss_is_open = true;
		gnss_q.in = gnss_q.out = 0;
	}
	lck_mtx_unlock(&gnss_lock);
	if (error == 0) {
		say("the satellites: opened by pid %d\n", p != NULL ? proc_pid(p) : -1);
	}
	return error;
}

/* the last one of the opens gone: also when the program ended without a word */
static int
gnss_close(dev_t dev __unused, int flags __unused, int type __unused, struct proc *p __unused)
{
	lck_mtx_lock(&gnss_lock);
	gnss_is_open = false;
	gnss_left = gnss_used && !gnss_over && gnss_live_at != 0;
	lck_mtx_unlock(&gnss_lock);
	call_thread();
	return 0;
}

static int
gnss_read(dev_t dev __unused, struct uio *uio, int ioflag)
{
	uint8_t part[512];
	int error = 0;

	lck_mtx_lock(&gnss_lock);
	if (b2l_gnss_waits(&gnss_q) == 0 && !gnss_over && (ioflag & IO_NDELAY) == 0) {
		struct timespec most = { 0, GNSS_READ_WAITS_MS * NSEC_PER_MSEC };

		error = msleep(&gnss_q, &gnss_lock, PZERO | PCATCH, "b2l_gnss", &most);
	}
	if (b2l_gnss_waits(&gnss_q) == 0) {
		error = gnss_over ? ENXIO : error != 0 && error != EWOULDBLOCK ? error : EAGAIN;
		lck_mtx_unlock(&gnss_lock);
		return error;
	}
	error = 0;
	while (error == 0 && uio_resid(uio) > 0) {
		const user_ssize_t room = uio_resid(uio);
		const size_t n = b2l_gnss_take(&gnss_q, part, room < (user_ssize_t)sizeof(part) ? (size_t)room : sizeof(part));

		if (n == 0) {
			break;
		}
		lck_mtx_unlock(&gnss_lock);
		error = uiomove((caddr_t)part, (int)n, uio);
		lck_mtx_lock(&gnss_lock);
	}
	lck_mtx_unlock(&gnss_lock);
	return error;
}

/* the slot holds what was put there; looked at once */
static bool
gnss_slot_whole(void)
{
	static int whole = -1;
	const uint8_t *data = (const uint8_t *)(uintptr_t)b2l_gnss_slot_image.data;
	const uint32_t count = b2l_gnss_slot_image.count, bytes = b2l_gnss_slot_image.length;
	uint8_t have[32];

	if (whole >= 0 || count == 0) {
		return whole > 0;
	}
	whole = count <= B2L_GNSS_SLOT_PIECES && bytes <= B2L_GNSS_SLOT_CAP;
	for (uint32_t i = 0; whole && i < count; i++) {
		const uint32_t offset = b2l_gnss_slot_image.piece[i].offset, n = b2l_gnss_slot_image.piece[i].length;

		whole = n != 0 && n % 4 == 0 && offset <= bytes && n <= bytes - offset;
	}
	if (whole) {
		b2l_sha256(data, bytes, have);
		for (unsigned i = 0; i < 32; i++) {
			whole = whole && have[i] == b2l_gnss_slot_image.sha256[i];
		}
	}
	say("the satellites: the baseband's software, %u pieces, %u bytes: %s\n", count, bytes, whole ? "whole" : "NOT what was put there");
	return whole > 0;
}

static void
gnss_piece(uint16_t i, uint32_t at)
{
	uint8_t head[8];

	if (!gnss_slot_whole() || i >= b2l_gnss_slot_image.count || at >= b2l_gnss_slot_image.piece[i].length) {
		gnss_give(B2L_GNSS_GIVE_PIECE, 0, i, NULL, 0, NULL, 0);
		return;
	}
	{
		const uint32_t left = b2l_gnss_slot_image.piece[i].length - at;

		shub_put32(head, b2l_gnss_slot_image.piece[i].address);
		shub_put32(head + 4, b2l_gnss_slot_image.piece[i].length);
		gnss_give(B2L_GNSS_GIVE_PIECE, 1, i, head, sizeof(head),
		    (const uint8_t *)(uintptr_t)b2l_gnss_slot_image.data + b2l_gnss_slot_image.piece[i].offset + at,
		    (uint16_t)(left < B2L_GNSS_PIECE_MOST ? left : B2L_GNSS_PIECE_MOST));
	}
}

/* what was written, one request; `n` its length. `given`: the buffer is the hub's thread's now, and so is gnss_busy */
static int
gnss_request(uint16_t n, bool *given)
{
	if (gnss_ask[0] == B2L_GNSS_ASK_PIECE && n == 7) {
		gnss_piece(shub_le16(gnss_ask + 1), shub_le32(gnss_ask + 3));
		return 0;
	}
	if (gnss_ask[0] == B2L_GNSS_ASK_SAY && n > 1 && n <= 1 + B2L_GNSS_SAY_MOST) {
		char text[B2L_GNSS_SAY_MOST + 1];

		for (uint16_t i = 1; i < n; i++) {
			text[i - 1] = gnss_ask[i] >= 0x20 && gnss_ask[i] < 0x7f ? (char)gnss_ask[i] : '.';
		}
		text[n - 1] = 0;
		if (gnss_says++ < B2L_GNSS_SAYS) {
			say("the satellites: %s\n", text);
		}
		return 0;
	}
	if (gnss_ask[0] == B2L_GNSS_ASK_RPC && n >= 3) {
		const uint64_t now = now_ms();
		const uint16_t id = shub_le16(gnss_ask + 1);
		int error = 0;

		switch (b2l_gnss_check(id, gnss_ask + 3, (size_t)n - 3, gnss_kind_at != 0 ? now - gnss_kind_at : UINT64_MAX)) {
		case B2L_GNSS_GOOD:
			break;
		case B2L_GNSS_SOON:
			return EAGAIN;
		default:
			say("the satellites: a call %x of %u bytes is not sent: not one the receiver's start needs, or not in its form\n", id, n - 3);
			return EINVAL;
		}
		lck_mtx_lock(&gnss_lock);
		if (gnss_over) {
			error = ENXIO;
		} else if (stopped || gnss_live_at == 0 || now < gnss_live_at + B2L_GNSS_SETTLE_MS) {
			error = EAGAIN;         /* not yet */
		} else {
			if (id == B2L_GNSS_RPC_LOG_KIND) {
				gnss_kind_at = now;
			}
			gnss_ask_len = n;
			gnss_used = true;
			gnss_pending = true;
			*given = true;
		}
		lck_mtx_unlock(&gnss_lock);
		if (*given) {
			call_thread();
		}
		return error;
	}
	return EINVAL;
}

static int
gnss_write(dev_t dev __unused, struct uio *uio, int ioflag __unused)
{
	const user_ssize_t n = uio_resid(uio);
	bool given = false;
	int error;

	if (n < 1 || n > (user_ssize_t)sizeof(gnss_ask)) {
		return EINVAL;
	}
	lck_mtx_lock(&gnss_lock);
	if (gnss_busy || gnss_left) {
		lck_mtx_unlock(&gnss_lock);
		return EBUSY;
	}
	gnss_busy = true;
	lck_mtx_unlock(&gnss_lock);
	error = uiomove((caddr_t)gnss_ask, (int)n, uio);
	if (error == 0) {
		error = gnss_request((uint16_t)n, &given);
	}
	if (error != 0) {
		/* Nothing was taken: said so, or write() turns the "not yet" (EAGAIN) into success, because the bytes were read
		 * (bsd/kern/sys_generic.c). In boot 162 the program then waited for an outcome that nobody was to give. */
		uio_setresid(uio, n);
	}
	if (!given) {
		lck_mtx_lock(&gnss_lock);
		gnss_busy = false;
		lck_mtx_unlock(&gnss_lock);
	}
	return error;
}

static const struct cdevsw gnss_cdevsw = {
	.d_open = gnss_open, .d_close = gnss_close, .d_read = gnss_read,
	.d_write = gnss_write, .d_ioctl = eno_ioctl, .d_stop = eno_stop,
	.d_reset = eno_reset, .d_ttys = NULL, .d_select = eno_select,
	.d_mmap = eno_mmap, .d_strategy = eno_strat, .d_reserved_1 = eno_getc,
	.d_reserved_2 = eno_putc, .d_type = 0,
};

/* from b2l_shub_init(), once the hub is to be started */
static void
gnss_init(void)
{
	int on = 1, major;

	PE_parse_boot_argn("b2l_gnss", &on, sizeof(on));
	if (on != 1) {
		return;
	}
	major = cdevsw_add(-1, &gnss_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0666, "hakios-gnss") == NULL) {
		say("/dev/hakios-gnss could not be made: no satellites\n");
		return;
	}
	say("the satellites: /dev/hakios-gnss made; the baseband's software is %s\n",
	    b2l_gnss_slot_image.count != 0 ? "in the image" : "NOT in the image (scripts/attach-gnss-esw.py)");
}
#endif /* B2L_SHUB_GNSS_H */
