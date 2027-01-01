/* SPDX-License-Identifier: BSD-2-Clause
 * Files of the data volume sealed under the owner's unlock code (round 179, docs/vault.md): what is kept of the key, and how.
 * Plain C: apfs_rw.c has the volume, b2l_ufs_seal.h the key itself; tests/test_vault.py and test_apfs_rw.py look at it here.
 *
 * One random number of 32 bytes is the vault's. Of it are made, by HKDF, the two keys of AES-256-XTS for the files (b2l_xts.h).
 * It is kept wrapped, twice: by the key store's key for what opens with the first unlock after a start (b2l_code.h, class 7; the
 * code, slowly, opens that one, and it stays the same when the code is changed), and by a number that the owner has on paper.
 *
 * Both are in the head, which is in the volume twice: behind the fields of the volume's superblock, and as an attribute of a
 * folder nobody reaches. They are written in one transaction with the bit that says to other kernels: not for you.
 */
#ifndef B2L_VAULT_H
#define B2L_VAULT_H
#include "../../iokit/Kernel/arm/b2l_code_crypto.h"

/* The disk's two keys: of the files, and of the kernel's memory put on the disk, a new one each start (b2l_ufs_disk.c) */
#define B2L_SEAL_FILES  1u
#define B2L_SEAL_SWAP   2u
#define B2L_SEAL_KEYS   2u
/* ...and how a request says which: a buf's attribute that nothing else here sets, 0 in a new one (XNU's for the offset in a file) */
#define B2L_SEAL_MARK   0x42324c5365616c00ull

#define B2L_VAULT_ITEM  52u             /* a key of 32 bytes as the key store wraps one: b2l_item_room(32) */
#define B2L_VAULT_PAPER 20u             /* bytes of the number on paper */
#define B2L_VAULT_TEXT  45u             /* and its text: nine groups of four, a stroke between two, 0 */

enum {
	B2L_VAULT_NONE,                 /* (never in a head) */
	B2L_VAULT_SEALING,              /* new files are sealed; those from before one after the other */
	B2L_VAULT_WIPING,               /* all are; where they were in the clear is written over */
	B2L_VAULT_ON,
	B2L_VAULT_OPENING,              /* the way out: new files are not; the others one after the other */
};

struct b2l_vault_head {
	uint8_t  magic[8];
	uint32_t version, state;
	uint64_t number;                        /* the higher of two is the newer */
	uint64_t zero;
	uint8_t  salt[16];
	uint8_t  paper[40];                     /* the vault's number, wrapped by the one on paper */
	uint8_t  code[B2L_VAULT_ITEM];          /* and by the key store */
	uint8_t  rest[84];
	uint8_t  sum[32];                       /* SHA-256 of what is before it */
};

_Static_assert(sizeof(struct b2l_vault_head) == 256, "no hole in it");

static const uint8_t b2l_vault_magic[8] = { 'B', '2', 'L', 'V', 'A', 'U', 'L', 'T' };
static const uint8_t b2l_vault_wrap_head[8] = { 'B', '2', 'v', 'a', 'u', 'l', 't', 32 };

static void
b2l_vault_sum(const struct b2l_vault_head *h, uint8_t out[32])
{
	struct b2l_sha256 c;

	b2l_sha256_begin(&c);
	b2l_sha256_add(&c, h, offsetof(struct b2l_vault_head, sum));
	b2l_sha256_end(&c, out);
}

static bool
b2l_vault_whole(const struct b2l_vault_head *h)
{
	uint8_t sum[32];

	b2l_vault_sum(h, sum);
	return b2l_same(sum, h->sum, 32) && b2l_same(h->magic, b2l_vault_magic, 8) && h->version == 1 && h->state > B2L_VAULT_NONE &&
	       h->state <= B2L_VAULT_OPENING;
}

/* H changed: its next number, and its sum */
static void
b2l_vault_close(struct b2l_vault_head *h)
{
	h->number++;
	b2l_vault_sum(h, h->sum);
}

/* The key that the number on paper makes, for this vault */
static void
b2l_vault_paper_key(const struct b2l_vault_head *h, const uint8_t paper[B2L_VAULT_PAPER], struct b2l_aes *k)
{
	uint8_t key[32];

	b2l_hkdf(h->salt, sizeof(h->salt), paper, B2L_VAULT_PAPER, "B2L vault, on paper", key);
	b2l_aes_key(k, key);
	b2l_wipe(key, sizeof(key));
}

/* MASTER wrapped for a new number on paper */
static void
b2l_vault_to_paper(struct b2l_vault_head *h, const uint8_t paper[B2L_VAULT_PAPER], const uint8_t master[32])
{
	struct b2l_aes k;

	b2l_vault_paper_key(h, paper, &k);
	b2l_aes_wrap(&k, b2l_vault_wrap_head, master, 32, h->paper);
	b2l_wipe(&k, sizeof(k));
}

static bool
b2l_vault_from_paper(const struct b2l_vault_head *h, const uint8_t paper[B2L_VAULT_PAPER], uint8_t master[32])
{
	struct b2l_aes k;
	bool good;

	b2l_vault_paper_key(h, paper, &k);
	good = b2l_aes_unwrap(&k, b2l_vault_wrap_head, h->paper, 32, master);
	b2l_wipe(&k, sizeof(k));
	return good;
}

/* The files' two keys (b2l_xts_key) */
static void
b2l_vault_file_keys(const uint8_t master[32], uint8_t keys[64])
{
	b2l_hkdf(b2l_vault_magic, 8, master, 32, "files: blocks", keys);
	b2l_hkdf(b2l_vault_magic, 8, master, 32, "files: numbers", keys + 32);
}

/* ---- the number on paper, as text: 32 characters of 5 bits and 4 that say whether it was copied right ---- */

static const char b2l_vault_letters[] = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";    /* (without I, L, O and U) */

static uint32_t
b2l_vault_check(const uint8_t paper[B2L_VAULT_PAPER])
{
	struct b2l_sha256 c;
	uint8_t sum[32];

	b2l_sha256_begin(&c);
	b2l_sha256_add(&c, paper, B2L_VAULT_PAPER);
	b2l_sha256_end(&c, sum);
	return (uint32_t)sum[0] << 12 | (uint32_t)sum[1] << 4 | sum[2] >> 4;
}

static void
b2l_vault_text(const uint8_t paper[B2L_VAULT_PAPER], char text[B2L_VAULT_TEXT])
{
	const uint32_t check = b2l_vault_check(paper);

	for (unsigned i = 0, at = 0; i < 36; i++) {
		unsigned v;

		if (i >= 32) {
			v = check >> (5 * (35 - i)) & 31;
		} else {
			const unsigned bit = 5 * i, byte = bit / 8;
			const unsigned two = (unsigned)paper[byte] << 8 | (byte + 1 < B2L_VAULT_PAPER ? paper[byte + 1] : 0);

			v = two >> (11 - bit % 8) & 31;
		}
		if (i != 0 && i % 4 == 0) {
			text[at++] = '-';
		}
		text[at++] = b2l_vault_letters[v];
		text[at] = 0;
	}
}

/* What somebody typed: small letters, O for 0, I and L for 1, strokes and blanks wherever. false: not copied right. */
static bool
b2l_vault_untext(const char *text, uint8_t paper[B2L_VAULT_PAPER])
{
	uint32_t check = 0;
	unsigned n = 0;

	b2l_wipe(paper, B2L_VAULT_PAPER);
	for (; *text != 0; text++) {
		char c = *text >= 'a' && *text <= 'z' ? (char)(*text - 32) : *text;
		unsigned v = 0;

		if (c == '-' || c == ' ') {
			continue;
		}
		c = c == 'O' ? '0' : c == 'I' || c == 'L' ? '1' : c;
		while (v < 32 && b2l_vault_letters[v] != c) {
			v++;
		}
		if (v == 32 || n == 36) {
			n = 37;
			break;
		}
		if (n < 32) {
			const unsigned bit = 5 * n, byte = bit / 8, two = v << (11 - bit % 8);

			paper[byte] |= (uint8_t)(two >> 8);
			if (byte + 1 < B2L_VAULT_PAPER) {
				paper[byte + 1] |= (uint8_t)two;
			}
		} else {
			check = check << 5 | v;
		}
		n++;
	}
	if (n != 36 || check != b2l_vault_check(paper)) {
		b2l_wipe(paper, B2L_VAULT_PAPER);
		return false;
	}
	return true;
}

/* ---- what of the kernel it needs ---- */

#ifndef B2L_VAULT_HOST
/* b2l_ufs_disk.c: key WHICH of B2L_SEAL_..., 64 bytes; NULL takes it away. false: this processor has no AES */
bool b2l_ufs_seal_key(unsigned which, const uint8_t *keys);
/* one MiB sealed in memory, for how long it takes: microseconds (0: it cannot) */
uint32_t b2l_ufs_seal_speed(void);
/* iokit/Kernel/arm/B2LKeyStore.cpp: a key of 32 bytes wrapped by the key store for after the first unlock, or opened. 0; EPERM: not
 * before the code is entered; ESTALE: wrapped with a key that is gone; ENOTSUP: there is no key store */
int b2l_code_vault(bool wrap, uint8_t key[32], uint8_t item[B2L_VAULT_ITEM]);
/* there is a code; and it is asked for now */
bool b2l_code_there(void);
bool b2l_code_asked_for(void);
/* apfs_rw.c, for the key store: the first unlock after a start (before anybody else hears of it), or a start without a code */
void apfs_rw_vault_unlock(void);
/* a code is asked for since the start and has not been entered yet: who opens what of a protected class is noted (apfs_rw.c) */
extern bool apfs_rw_early;
/* the cable's console: VERB on, off, key, paper or nothing; ARG its word; the answer in OUT, and what must not be in any log in ASIDE */
void apfs_rw_vault(const char *path, const char *verb, const char *arg, char *out, size_t room, char aside[B2L_VAULT_TEXT]);
#endif
#endif /* B2L_VAULT_H */
