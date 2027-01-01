/* SPDX-License-Identifier: BSD-2-Clause
 * Blocks sealed on their way to the flash, and opened on their way back (round 179, docs/vault.md). A request whose buf says so
 * (b2l_vault.h) is sealed with the key it names; without that key it is refused, and nothing is read or written. All of the
 * vault's AES is here. Included by b2l_ufs_disk.c; tests/test_vault.py and test_apfs_rw.py have it over a disk of their own.
 *
 * What is read is opened where it is. What is written is a file's pages, which others read meanwhile: it is sealed into a buffer of
 * this file's, kept from the moment there is a key, for the swap's pages come when there is no memory to ask for.
 */
#ifndef B2L_UFS_SEAL_H
#define B2L_UFS_SEAL_H
#include "b2l_xts.h"
#include "b2l_vault.h"

#define B2L_SEAL_BUFFERS 4u             /* (as many as threads that write, B2L_IO_WRITERS; who finds none waits for one) */

typedef int (*b2l_seal_io_t)(const void *view, uint64_t offset, size_t count, int write, void *data, size_t *done);

static LCK_RW_DECLARE(b2l_seal_lock, &b2l_ufs_disk_group);      /* the keys: shared while one is used */
static LCK_MTX_DECLARE(b2l_seal_wait, &b2l_ufs_disk_group);
static struct b2l_xts b2l_seal_key[B2L_SEAL_KEYS];
static bool b2l_seal_there[B2L_SEAL_KEYS];
static uint8_t *b2l_seal_buffer[B2L_SEAL_BUFFERS];
static uint32_t b2l_seal_busy;
static uint64_t b2l_seal_bytes[2];      /* opened, sealed since the start */

bool
b2l_ufs_seal_key(unsigned which, const uint8_t *keys)
{
	bool room = true;

	if (which - 1 >= B2L_SEAL_KEYS) {
		return false;
	}
	if (keys != NULL && !b2l_xts_here()) {
		return false;
	}
	lck_rw_lock_exclusive(&b2l_seal_lock);
	for (unsigned i = 0; keys != NULL && i < B2L_SEAL_BUFFERS; i++) {
		if (b2l_seal_buffer[i] == NULL) {
			b2l_seal_buffer[i] = kalloc_data(B2L_UFS_MAX_IO_BYTES, Z_WAITOK);
		}
		room = room && b2l_seal_buffer[i] != NULL;
	}
	if (keys != NULL && room) {
		b2l_xts_key(&b2l_seal_key[which - 1], keys);
		b2l_seal_there[which - 1] = true;
	} else if (keys == NULL) {
		b2l_seal_there[which - 1] = false;
		b2l_wipe(&b2l_seal_key[which - 1], sizeof(b2l_seal_key[0]));
	}
	lck_rw_unlock_exclusive(&b2l_seal_lock);
	return room;
}

static unsigned
b2l_seal_take(void)
{
	unsigned i = 0;

	lck_mtx_lock(&b2l_seal_wait);
	while (b2l_seal_busy == (1u << B2L_SEAL_BUFFERS) - 1) {
		lck_mtx_sleep(&b2l_seal_wait, LCK_SLEEP_DEFAULT, (event_t)&b2l_seal_busy, THREAD_UNINT);
	}
	while (b2l_seal_busy >> i & 1) {
		i++;
	}
	b2l_seal_busy |= 1u << i;
	lck_mtx_unlock(&b2l_seal_wait);
	return i;
}

static void
b2l_seal_give(unsigned i)
{
	lck_mtx_lock(&b2l_seal_wait);
	b2l_seal_busy &= ~(1u << i);
	lck_mtx_unlock(&b2l_seal_wait);
	thread_wakeup_one((event_t)&b2l_seal_busy);
}

/* A request of whole blocks, MARK its buf's: IO does it, the bytes sealed there. The number of a block is its place in VIEW. */
static int
b2l_seal_request(b2l_seal_io_t io, const void *view, uint64_t mark, uint64_t offset, size_t count, int write, void *data, size_t *done)
{
	const uint64_t which = (mark ^ B2L_SEAL_MARK) - 1;
	int error = 0;

	*done = 0;
	if (which >= B2L_SEAL_KEYS || offset % B2L_XTS_UNIT != 0 || count % B2L_XTS_UNIT != 0) {
		return EINVAL;
	}
	lck_rw_lock_shared(&b2l_seal_lock);
	if (!b2l_seal_there[which]) {
		error = EPERM;
	} else if (!write) {
		error = io(view, offset, count, 0, data, done);
		*done -= *done % B2L_XTS_UNIT;
		b2l_xts_open(&b2l_seal_key[which], offset / B2L_XTS_UNIT, data, data, *done);
	} else {
		const unsigned i = b2l_seal_take();

		while (*done < count && error == 0) {
			const size_t n = count - *done < B2L_UFS_MAX_IO_BYTES ? count - *done : B2L_UFS_MAX_IO_BYTES;
			size_t did = 0;

			b2l_xts_seal(&b2l_seal_key[which], (offset + *done) / B2L_XTS_UNIT, b2l_seal_buffer[i], (const uint8_t *)data + *done, n);
			error = io(view, offset + *done, n, 1, b2l_seal_buffer[i], &did);
			*done += did;
			if (error == 0 && did != n) {
				error = EIO;
			}
		}
		b2l_seal_give(i);
	}
	lck_rw_unlock_shared(&b2l_seal_lock);
	os_atomic_add(&b2l_seal_bytes[write != 0], *done, relaxed);
	return error;
}

/* (with a key of its own, of nothing but zeroes) */
uint32_t
b2l_ufs_seal_speed(void)
{
	static const uint8_t none[64] = { 1 };
	struct b2l_xts *x;
	uint8_t *some;
	uint64_t t0, ns = 0;

	if (!b2l_xts_here()) {
		return 0;
	}
	x = kalloc_data(sizeof(*x), Z_WAITOK);
	some = kalloc_data(B2L_UFS_MAX_IO_BYTES, Z_WAITOK | Z_ZERO);
	if (x != NULL && some != NULL) {
		b2l_xts_key(x, none);
		b2l_xts_seal(x, 0, some, some, B2L_UFS_MAX_IO_BYTES);   /* (the caches, and the processor's clock) */
		t0 = mach_absolute_time();
		b2l_xts_seal(x, 0, some, some, B2L_UFS_MAX_IO_BYTES);
		b2l_xts_open(x, 0, some, some, B2L_UFS_MAX_IO_BYTES);
		absolutetime_to_nanoseconds(mach_absolute_time() - t0, &ns);
	}
	if (some != NULL) {
		kfree_data(some, B2L_UFS_MAX_IO_BYTES);
	}
	if (x != NULL) {
		kfree_data(x, sizeof(*x));
	}
	return (uint32_t)(ns / 1000) + 1;
}
#endif /* B2L_UFS_SEAL_H */
