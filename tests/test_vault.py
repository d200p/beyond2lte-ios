#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""What is kept of the vault's key (b2l_vault.h: the head, its two copies, the number on paper) and the blocks' way through it
(b2l_ufs_seal.h), docs/vault.md: over a disk in memory. Each of BROKEN must be found out. The volume itself: test_apfs_rw.py."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DEV = ROOT / 'xnu-overlay/bsd/dev'

PROGRAM = r'''
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#undef __unused
#define __unused __attribute__((unused))
#undef EPERM
#define EPERM 1

/* ---- the kernel, as far as b2l_ufs_seal.h needs one ---- */
typedef int lock_t;
typedef void *event_t;
#define LCK_RW_DECLARE(n, g) lock_t n
#define LCK_MTX_DECLARE(n, g) lock_t n
#define LCK_SLEEP_DEFAULT 0
#define THREAD_UNINT 0
#define Z_WAITOK 0
#define Z_ZERO 1
#define B2L_UFS_MAX_IO_BYTES 65536u
static void lck_rw_lock_shared(lock_t *l) { *l += 1; }
static void lck_rw_unlock_shared(lock_t *l) { *l -= 1; }
static void lck_rw_lock_exclusive(lock_t *l) { if (*l != 0) { abort(); } *l = -1; }
static void lck_rw_unlock_exclusive(lock_t *l) { *l = 0; }
static void lck_mtx_lock(lock_t *l) { if (*l != 0) { abort(); } *l = 1; }
static void lck_mtx_unlock(lock_t *l) { *l = 0; }
static void lck_mtx_sleep(lock_t *l, int a, event_t e, int b) { (void)l; (void)a; (void)e; (void)b; abort(); }
static void thread_wakeup_one(event_t e) { (void)e; }
static unsigned allocations, refuse_from = ~0u;
static void *kalloc_data(size_t n, int how) { (void)how; return ++allocations >= refuse_from ? NULL : calloc(1, n); }
static void kfree_data(void *p, size_t n) { (void)n; free(p); }
#define os_atomic_add(p, n, order) (*(p) += (n))
static uint64_t mach_absolute_time(void) { static uint64_t t; return t += 1000000; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static bool has_aes = true;
#include "b2l_xts.h"
#define b2l_xts_here() has_aes
#include "b2l_ufs_seal.h"

static int checks;
#define CHECK(x) do { checks++; if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static uint32_t rnd_state = 1;
static uint32_t rnd(void) { rnd_state = rnd_state * 1103515245u + 12345u; return rnd_state >> 8; }
static void some(void *p, size_t n) { for (size_t i = 0; i < n; i++) { ((uint8_t *)p)[i] = (uint8_t)rnd(); } }

#define BLOCKS 64u
static uint8_t disk[BLOCKS * 4096], data[BLOCKS * 4096], was[BLOCKS * 4096];
static unsigned calls;
static size_t most_done = ~(size_t)0;
static int fault;
static int
disk_io(const void *view, uint64_t offset, size_t count, int write, void *p, size_t *done)
{
	const size_t n = count < most_done ? count : most_done;

	if (view != disk || offset + count > sizeof(disk)) { abort(); }
	calls++;
	if (fault != 0) { *done = 0; return fault; }
	memcpy(write ? disk + offset : p, write ? p : disk + offset, n);
	*done = n;
	return 0;
}

static int
ask(unsigned which, uint64_t block, size_t blocks, int write, void *p, size_t *done)
{
	return b2l_seal_request(disk_io, disk, B2L_SEAL_MARK ^ which, block * 4096, blocks * 4096, write, p, done);
}

static void
blocks(void)
{
	uint8_t keys[64], other[64], one[4096];
	size_t done = 9;

	some(keys, sizeof(keys));
	some(other, sizeof(other));
	some(was, sizeof(was));
	memcpy(data, was, sizeof(data));
	/* without the key: nothing is asked of the disk, either way */
	CHECK(ask(B2L_SEAL_FILES, 0, 4, 1, data, &done) == EPERM && done == 0 && calls == 0);
	CHECK(ask(B2L_SEAL_FILES, 0, 4, 0, data, &done) == EPERM && calls == 0 && memcmp(data, was, sizeof(data)) == 0);
	CHECK(!b2l_ufs_seal_key(0, keys) && !b2l_ufs_seal_key(3, keys));
	has_aes = false;
	CHECK(!b2l_ufs_seal_key(B2L_SEAL_FILES, keys) && b2l_ufs_seal_speed() == 0);
	has_aes = true;
	refuse_from = allocations + 3;
	CHECK(!b2l_ufs_seal_key(B2L_SEAL_FILES, keys) && ask(B2L_SEAL_FILES, 0, 1, 1, data, &done) == EPERM);
	refuse_from = ~0u;
	CHECK(b2l_ufs_seal_key(B2L_SEAL_FILES, keys) && b2l_ufs_seal_speed() != 0);
	CHECK(ask(B2L_SEAL_SWAP, 0, 1, 1, data, &done) == EPERM && ask(7, 0, 1, 1, data, &done) == EINVAL && calls == 0);
	CHECK(b2l_seal_request(disk_io, disk, B2L_SEAL_MARK ^ B2L_SEAL_FILES, 512, 4096, 1, data, &done) == EINVAL);
	CHECK(b2l_seal_request(disk_io, disk, B2L_SEAL_MARK ^ B2L_SEAL_FILES, 0, 4096 + 512, 1, data, &done) == EINVAL && calls == 0);
	/* all of the disk in one request, longer than a buffer: the pages it comes from stay as they are, others read them */
	CHECK(ask(B2L_SEAL_FILES, 0, BLOCKS, 1, data, &done) == 0 && done == sizeof(data) && calls == 4);
	CHECK(memcmp(data, was, sizeof(data)) == 0);
	for (unsigned b = 0; b < BLOCKS; b++) {
		CHECK(memcmp(disk + b * 4096, was + b * 4096, 64) != 0);
	}
	/* ...and back in others: a block's number is its place on the disk, not in the request */
	memset(data, 0, sizeof(data));
	for (unsigned at = 0, n; at < BLOCKS; at += n) {
		n = 1 + rnd() % 19;
		n = n < BLOCKS - at ? n : BLOCKS - at;
		CHECK(ask(B2L_SEAL_FILES, at, n, 0, data + at * 4096, &done) == 0 && done == n * 4096);
	}
	CHECK(memcmp(data, was, sizeof(data)) == 0);
	CHECK(ask(B2L_SEAL_FILES, 20, 20, 1, was, &done) == 0);
	for (unsigned b = 0; b < 20; b++) {
		CHECK(ask(B2L_SEAL_FILES, 20 + b, 1, 0, one, &done) == 0 && memcmp(one, was + b * 4096, 4096) == 0);
	}
	/* the same bytes twice look different; another key opens nothing */
	memset(data, 7, 8192);
	CHECK(ask(B2L_SEAL_FILES, 3, 2, 1, data, &done) == 0 && memcmp(disk + 3 * 4096, disk + 4 * 4096, 4096) != 0);
	CHECK(b2l_ufs_seal_key(B2L_SEAL_SWAP, other) && ask(B2L_SEAL_SWAP, 3, 1, 0, one, &done) == 0 && memcmp(one, data, 4096) != 0);
	/* the disk does less, or refuses */
	most_done = 4096 + 512;
	CHECK(ask(B2L_SEAL_FILES, 8, 3, 0, data, &done) == 0 && done == 4096 && memcmp(data, was + 8 * 4096, 4096) == 0);
	CHECK(ask(B2L_SEAL_FILES, 8, 3, 1, was + 8 * 4096, &done) == EIO);
	most_done = ~(size_t)0;
	fault = ENXIO;
	CHECK(ask(B2L_SEAL_FILES, 8, 3, 1, data, &done) == ENXIO && done == 0 && ask(B2L_SEAL_FILES, 8, 3, 0, data, &done) == ENXIO);
	fault = 0;
	CHECK(b2l_seal_busy == 0 && b2l_seal_lock == 0 && b2l_seal_wait == 0);
	/* the key gone: shut, and not in memory any more */
	CHECK(b2l_ufs_seal_key(B2L_SEAL_FILES, NULL) && ask(B2L_SEAL_FILES, 0, 1, 0, data, &done) == EPERM);
	for (size_t i = 0; i < sizeof(b2l_seal_key[0]); i++) {
		CHECK(((const uint8_t *)&b2l_seal_key[B2L_SEAL_FILES - 1])[i] == 0);
	}
	CHECK(ask(B2L_SEAL_SWAP, 0, 1, 1, data, &done) == 0);
}

static void
heads(void)
{
	struct b2l_vault_head h, bad;
	uint8_t master[32], paper[B2L_VAULT_PAPER], back[32], typed[B2L_VAULT_PAPER], keys[64];
	char text[B2L_VAULT_TEXT], twisted[2 * B2L_VAULT_TEXT];

	memset(&h, 0, sizeof(h));
	CHECK(!b2l_vault_whole(&h));
	memcpy(h.magic, b2l_vault_magic, 8);
	h.version = 1;
	h.state = B2L_VAULT_SEALING;
	b2l_vault_close(&h);
	CHECK(b2l_vault_whole(&h) && h.number == 1);
	/* every bit of it counts */
	for (unsigned bit = 0; bit < 8 * sizeof(h); bit++) {
		bad = h;
		((uint8_t *)&bad)[bit / 8] ^= (uint8_t)(1u << bit % 8);
		CHECK(!b2l_vault_whole(&bad));
	}
	bad = h;
	bad.state = 9;
	b2l_vault_close(&bad);
	CHECK(!b2l_vault_whole(&bad));
	for (unsigned round = 0; round < 60; round++) {
		size_t n = 0;

		some(master, sizeof(master));
		some(paper, sizeof(paper));
		some(h.salt, sizeof(h.salt));
		b2l_vault_to_paper(&h, paper, master);
		b2l_vault_text(paper, text);
		CHECK(strlen(text) == 44 && b2l_vault_untext(text, typed) && memcmp(typed, paper, sizeof(paper)) == 0);
		CHECK(b2l_vault_from_paper(&h, typed, back) && memcmp(back, master, 32) == 0);
		/* as a hand copies it */
		for (const char *c = text; *c != 0; c++) {
			const char small = *c >= 'A' && *c <= 'Z' ? (char)(*c + 32) : *c;

			if (*c == '-') {
				if (round % 3 == 0) { twisted[n++] = ' '; }
				continue;
			}
			twisted[n++] = *c == '0' ? (round % 2 ? 'o' : 'O') : *c == '1' ? (round % 2 ? 'l' : 'I') : small;
		}
		twisted[n] = 0;
		CHECK(b2l_vault_untext(twisted, typed) && memcmp(typed, paper, sizeof(paper)) == 0);
		/* one letter wrong, two exchanged, one missing, one more: said, and nothing is tried with it */
		for (unsigned i = 0; i < 44; i++) {
			char wrong[B2L_VAULT_TEXT + 1];

			if (text[i] == '-') {
				continue;
			}
			memcpy(wrong, text, sizeof(text));
			wrong[i] = text[i] == 'Z' ? 'Y' : 'Z';
			CHECK(!b2l_vault_untext(wrong, typed));
			wrong[i] = 'U';
			CHECK(!b2l_vault_untext(wrong, typed));
			memmove(wrong + i, text + i + 1, 44 - i);
			CHECK(!b2l_vault_untext(wrong, typed) && typed[0] == 0);
			if (i != 43 && text[i + 1] != '-' && text[i + 1] != text[i]) {
				memcpy(wrong, text, sizeof(text));
				wrong[i] = text[i + 1];
				wrong[i + 1] = text[i];
				CHECK(!b2l_vault_untext(wrong, typed));
			}
		}
		memcpy(twisted, text, 44);
		memcpy(twisted + 44, "0", 2);
		CHECK(!b2l_vault_untext(twisted, typed) && !b2l_vault_untext("", typed));
		/* another number, another vault's head */
		paper[round % sizeof(paper)] ^= 1;
		CHECK(!b2l_vault_from_paper(&h, paper, back));
		paper[round % sizeof(paper)] ^= 1;
		h.salt[round % sizeof(h.salt)] ^= 1;
		CHECK(!b2l_vault_from_paper(&h, paper, back));
	}
	/* two keys, neither the other nor the vault's number */
	b2l_vault_file_keys(master, keys);
	CHECK(memcmp(keys, keys + 32, 32) != 0 && memcmp(keys, master, 32) != 0 && memcmp(keys + 32, master, 32) != 0);
}

int
main(void)
{
	heads();
	blocks();
	printf("the head, the number on paper, the blocks' way: %d checks\n", checks);
	return 0;
}
'''

BROKEN = (
    ('a wrong letter is not seen', 'b2l_vault.h', 'if (n != 36 || check != b2l_vault_check(paper)) {', 'if (n != 36) {'),
    ('a head that is half written counts', 'b2l_vault.h', 'return b2l_same(sum, h->sum, 32) && ', 'return '),
    ('one key for both', 'b2l_vault.h', '"files: numbers"', '"files: blocks"'),
    ('a number of the request\'s own', 'b2l_ufs_seal.h', '(offset + *done) / B2L_XTS_UNIT, b2l_seal_buffer', '*done / B2L_XTS_UNIT, b2l_seal_buffer'),
    ('sealed where it is', 'b2l_ufs_seal.h', 'b2l_seal_buffer[i], (const uint8_t *)data + *done, n);', '(uint8_t *)data + *done, (const uint8_t *)data + *done, n);'),
    ('the clear bytes written without a key', 'b2l_ufs_seal.h', 'if (!b2l_seal_there[which]) {\n\t\terror = EPERM;', 'if (!b2l_seal_there[which]) {\n\t\terror = io(view, offset, count, write, data, done);'),
    ('the key stays in memory', 'b2l_ufs_seal.h', 'b2l_wipe(&b2l_seal_key[which - 1], sizeof(b2l_seal_key[0]));', ''),
    ('a write cut short is well done', 'b2l_ufs_seal.h', 'if (error == 0 && did != n) {', 'if (error == 0 && did == 0) {'),
)


def run(folder, broken=None):
    for name in ('b2l_xts.h', 'b2l_vault.h', 'b2l_ufs_seal.h'):
        text = (DEV / name).read_text(encoding='utf-8')
        if broken and broken[1] == name:
            assert text.count(broken[2]) == 1, broken[0]
            text = text.replace(broken[2], broken[3])
        text = re.sub(r'#include "\.\./\.\./(\S+)"', lambda m: '#include "%s"' % (ROOT / 'xnu-overlay' / m[1]).as_posix(), text)
        Path(folder, name).write_text(text, encoding='utf-8')
    Path(folder, 'vault.c').write_text(PROGRAM, encoding='utf-8')
    program = str(Path(folder, 'vault'))
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Wno-unused-function', '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(folder), str(Path(folder, 'vault.c')), '-o', program], check=True)
    return subprocess.run([program], capture_output=True, text=True)


if __name__ == '__main__':
    with tempfile.TemporaryDirectory() as work:
        r = run(work)
        assert r.returncode == 0, r.stdout + r.stderr
        print(r.stdout.strip())
        for b in BROKEN:
            r = run(work, b)
            assert r.returncode == 1 and r.stdout, 'not found out: ' + b[0]
            print('broken, %s: found (%s)' % (b[0], r.stdout.strip()))
