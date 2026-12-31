/* SPDX-License-Identifier: BSD-2-Clause
 * What the unlock code needs of cryptography (docs/passcode.md): SHA-256 with HMAC and HKDF, BLAKE2b, Argon2id (RFC 9106),
 * AES-256 with RFC 5649's key wrap and GCM. Written here from the standards; tests/test_code_crypto.py has their vectors.
 *
 * No table is indexed by a secret and nothing branches on one, except where Argon2id's second half does by design. No
 * floating point or NEON: the file that includes this is built without them. Nothing here allocates: Argon2id's memory is
 * the caller's, and so are its working blocks, which would be too much for a kernel stack.
 */
#ifndef B2L_CODE_CRYPTO_H
#define B2L_CODE_CRYPTO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline void
b2l_wipe(void *p, size_t n)
{
	volatile uint8_t *v = (volatile uint8_t *)p;

	while (n-- != 0) {
		*v++ = 0;
	}
}

static inline void
b2l_copy(void *to, const void *from, size_t n)
{
	uint8_t *t = (uint8_t *)to;
	const uint8_t *f = (const uint8_t *)from;

	while (n-- != 0) {
		*t++ = *f++;
	}
}

/* How long it takes does not say where they differ. */
static inline bool
b2l_same(const void *a, const void *b, size_t n)
{
	const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
	unsigned other = 0;

	for (size_t i = 0; i < n; i++) {
		other |= (unsigned)(x[i] ^ y[i]);
	}
	return other == 0;
}

static inline uint32_t
b2l_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline void
b2l_put_be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static inline uint32_t
b2l_le32(const uint8_t *p)
{
	return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static inline void
b2l_put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static inline uint64_t
b2l_le64(const uint8_t *p)
{
	return b2l_le32(p) | (uint64_t)b2l_le32(p + 4) << 32;
}

static inline void
b2l_put_le64(uint8_t *p, uint64_t v)
{
	b2l_put_le32(p, (uint32_t)v);
	b2l_put_le32(p + 4, (uint32_t)(v >> 32));
}

/* ---- SHA-256 (FIPS 180-4) ---- */

struct b2l_sha256 {
	uint32_t h[8];
	uint64_t bytes;
	uint8_t  block[64];
};

static void
b2l_sha256_block(uint32_t h[8], const uint8_t *p)
{
	static const uint32_t k[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
		0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
		0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
		0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
		0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
		0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
		0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
		0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
	};
	uint32_t w[64], s[8];

#define B2L_ROR(x, n) ((x) >> (n) | (x) << (32 - (n)))
	for (unsigned i = 0; i < 16; i++) {
		w[i] = b2l_be32(p + 4 * i);
	}
	for (unsigned i = 16; i < 64; i++) {
		const uint32_t a = w[i - 15], b = w[i - 2];

		w[i] = w[i - 16] + (B2L_ROR(a, 7) ^ B2L_ROR(a, 18) ^ a >> 3) + w[i - 7] + (B2L_ROR(b, 17) ^ B2L_ROR(b, 19) ^ b >> 10);
	}
	for (unsigned i = 0; i < 8; i++) {
		s[i] = h[i];
	}
	for (unsigned i = 0; i < 64; i++) {
		const uint32_t t1 = s[7] + (B2L_ROR(s[4], 6) ^ B2L_ROR(s[4], 11) ^ B2L_ROR(s[4], 25)) + ((s[4] & s[5]) ^ (~s[4] & s[6])) + k[i] + w[i];
		const uint32_t t2 = (B2L_ROR(s[0], 2) ^ B2L_ROR(s[0], 13) ^ B2L_ROR(s[0], 22)) + ((s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]));

		for (unsigned j = 7; j > 0; j--) {
			s[j] = s[j - 1];
		}
		s[4] += t1;
		s[0] = t1 + t2;
	}
	for (unsigned i = 0; i < 8; i++) {
		h[i] += s[i];
	}
#undef B2L_ROR
	b2l_wipe(w, sizeof(w));
	b2l_wipe(s, sizeof(s));
}

static void
b2l_sha256_begin(struct b2l_sha256 *c)
{
	static const uint32_t start[8] = {
		0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
	};

	for (unsigned i = 0; i < 8; i++) {
		c->h[i] = start[i];
	}
	c->bytes = 0;
}

static void
b2l_sha256_add(struct b2l_sha256 *c, const void *data, size_t n)
{
	const uint8_t *p = (const uint8_t *)data;

	for (; n != 0; n--) {
		c->block[c->bytes++ % 64] = *p++;
		if (c->bytes % 64 == 0) {
			b2l_sha256_block(c->h, c->block);
		}
	}
}

static void
b2l_sha256_end(struct b2l_sha256 *c, uint8_t out[32])
{
	const uint64_t bits = c->bytes * 8;
	uint8_t one = 0x80, none = 0, length[8];

	b2l_sha256_add(c, &one, 1);
	while (c->bytes % 64 != 56) {
		b2l_sha256_add(c, &none, 1);
	}
	b2l_put_be32(length, (uint32_t)(bits >> 32));
	b2l_put_be32(length + 4, (uint32_t)bits);
	b2l_sha256_add(c, length, 8);
	for (unsigned i = 0; i < 8; i++) {
		b2l_put_be32(out + 4 * i, c->h[i]);
	}
	b2l_wipe(c, sizeof(*c));
}

/* RFC 2104, of two pieces; a key longer than a block is not one of ours. */
static void
b2l_hmac(const uint8_t *key, size_t key_bytes, const void *a, size_t a_bytes, const void *b, size_t b_bytes, uint8_t out[32])
{
	struct b2l_sha256 c;
	uint8_t pad[64], inner[32];

	for (unsigned i = 0; i < 64; i++) {
		pad[i] = 0x36 ^ (i < key_bytes ? key[i] : 0);
	}
	b2l_sha256_begin(&c);
	b2l_sha256_add(&c, pad, 64);
	b2l_sha256_add(&c, a, a_bytes);
	b2l_sha256_add(&c, b, b_bytes);
	b2l_sha256_end(&c, inner);
	for (unsigned i = 0; i < 64; i++) {
		pad[i] ^= 0x36 ^ 0x5c;
	}
	b2l_sha256_begin(&c);
	b2l_sha256_add(&c, pad, 64);
	b2l_sha256_add(&c, inner, 32);
	b2l_sha256_end(&c, out);
	b2l_wipe(pad, sizeof(pad));
	b2l_wipe(inner, sizeof(inner));
}

/* RFC 5869, the one block of 32 bytes that is enough here. */
static void
b2l_hkdf(const uint8_t *salt, size_t salt_bytes, const uint8_t *secret, size_t secret_bytes, const char *what, uint8_t out[32])
{
	static const uint8_t one = 1;
	uint8_t middle[32];
	size_t n = 0;

	while (what[n] != 0) {
		n++;
	}
	b2l_hmac(salt, salt_bytes, secret, secret_bytes, &one, 0, middle);
	b2l_hmac(middle, 32, what, n, &one, 1, out);
	b2l_wipe(middle, sizeof(middle));
}

/* ---- BLAKE2b (RFC 7693), without a key ---- */

struct b2l_blake2b {
	uint64_t h[8], bytes;
	uint32_t fill, out;
	uint8_t  block[128];
};

static const uint64_t b2l_blake2b_iv[8] = {
	0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
	0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
};

static inline uint64_t
b2l_ror64(uint64_t x, unsigned n)
{
	return x >> n | x << (64 - n);
}

static void
b2l_blake2b_block(struct b2l_blake2b *c, bool last)
{
	static const uint8_t order[12][16] = {
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
		{ 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 }, { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
		{ 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 }, { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
		{ 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 }, { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
		{ 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 }, { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
		{ 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 }, { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
	};
	static const uint8_t mix[8][4] = {
		{ 0, 4, 8, 12 }, { 1, 5, 9, 13 }, { 2, 6, 10, 14 }, { 3, 7, 11, 15 },
		{ 0, 5, 10, 15 }, { 1, 6, 11, 12 }, { 2, 7, 8, 13 }, { 3, 4, 9, 14 },
	};
	uint64_t v[16], m[16];

	for (unsigned i = 0; i < 16; i++) {
		m[i] = b2l_le64(c->block + 8 * i);
		v[i] = i < 8 ? c->h[i] : b2l_blake2b_iv[i - 8];
	}
	v[12] ^= c->bytes;
	v[14] ^= last ? ~0ull : 0;
	for (unsigned r = 0; r < 12; r++) {
		for (unsigned i = 0; i < 8; i++) {
			uint64_t *a = &v[mix[i][0]], *b = &v[mix[i][1]], *e = &v[mix[i][2]], *d = &v[mix[i][3]];

			*a += *b + m[order[r][2 * i]];
			*d = b2l_ror64(*d ^ *a, 32);
			*e += *d;
			*b = b2l_ror64(*b ^ *e, 24);
			*a += *b + m[order[r][2 * i + 1]];
			*d = b2l_ror64(*d ^ *a, 16);
			*e += *d;
			*b = b2l_ror64(*b ^ *e, 63);
		}
	}
	for (unsigned i = 0; i < 8; i++) {
		c->h[i] ^= v[i] ^ v[i + 8];
	}
	b2l_wipe(v, sizeof(v));
	b2l_wipe(m, sizeof(m));
}

static void
b2l_blake2b_begin(struct b2l_blake2b *c, uint32_t out)
{
	for (unsigned i = 0; i < 8; i++) {
		c->h[i] = b2l_blake2b_iv[i];
	}
	c->h[0] ^= 0x01010000 ^ out;
	c->bytes = 0;
	c->fill = 0;
	c->out = out;
}

static void
b2l_blake2b_add(struct b2l_blake2b *c, const void *data, size_t n)
{
	const uint8_t *p = (const uint8_t *)data;

	for (; n != 0; n--) {
		if (c->fill == 128) {
			c->bytes += 128;
			b2l_blake2b_block(c, false);
			c->fill = 0;
		}
		c->block[c->fill++] = *p++;
	}
}

static void
b2l_blake2b_add32(struct b2l_blake2b *c, uint32_t v)
{
	uint8_t b[4];

	b2l_put_le32(b, v);
	b2l_blake2b_add(c, b, 4);
}

static void
b2l_blake2b_end(struct b2l_blake2b *c, uint8_t *out)
{
	c->bytes += c->fill;
	for (unsigned i = c->fill; i < 128; i++) {
		c->block[i] = 0;
	}
	b2l_blake2b_block(c, true);
	for (unsigned i = 0; i < c->out; i++) {
		out[i] = (uint8_t)(c->h[i / 8] >> (8 * (i % 8)));
	}
	b2l_wipe(c, sizeof(*c));
}

/* ---- Argon2id (RFC 9106, version 0x13) ---- */

#define B2L_ARGON_BLOCK         1024u           /* bytes; 128 words */
#define B2L_ARGON_WORK          5u              /* blocks of the caller's memory besides KIB of them */

struct b2l_argon {
	const uint8_t *password, *salt, *secret, *extra;
	uint32_t       password_bytes, salt_bytes, secret_bytes, extra_bytes;
	uint32_t       kib, passes, lanes, out;         /* kib a multiple of 4 * lanes, and at least 8 * lanes */
};

static inline uint64_t
b2l_blamka(uint64_t x, uint64_t y)
{
	return x + y + 2 * (uint64_t)(uint32_t)x * (uint32_t)y;
}

#define B2L_ARGON_G(a, b, c, d) do {                                    \
	(a) = b2l_blamka((a), (b)); (d) = b2l_ror64((d) ^ (a), 32);     \
	(c) = b2l_blamka((c), (d)); (b) = b2l_ror64((b) ^ (c), 24);     \
	(a) = b2l_blamka((a), (b)); (d) = b2l_ror64((d) ^ (a), 16);     \
	(c) = b2l_blamka((c), (d)); (b) = b2l_ror64((b) ^ (c), 63);     \
} while (0)
#define B2L_ARGON_P(v0, v1, v2, v3, v4, v5, v6, v7, v8, v9, va, vb, vc, vd, ve, vf) do { \
	B2L_ARGON_G(v0, v4, v8, vc); B2L_ARGON_G(v1, v5, v9, vd);       \
	B2L_ARGON_G(v2, v6, va, ve); B2L_ARGON_G(v3, v7, vb, vf);       \
	B2L_ARGON_G(v0, v5, va, vf); B2L_ARGON_G(v1, v6, vb, vc);       \
	B2L_ARGON_G(v2, v7, v8, vd); B2L_ARGON_G(v3, v4, v9, ve);       \
} while (0)

/* TO = G(A, B), and what was in TO besides when AGAIN. WORK: two blocks. */
static void
b2l_argon_mix(uint64_t *to, const uint64_t *a, const uint64_t *b, bool again, uint64_t *work)
{
	uint64_t *r = work, *z = work + 128;

	for (unsigned i = 0; i < 128; i++) {
		r[i] = a[i] ^ b[i];
		z[i] = again ? r[i] ^ to[i] : r[i];
	}
	for (unsigned i = 0; i < 8; i++) {
		uint64_t *q = r + 16 * i;

		B2L_ARGON_P(q[0], q[1], q[2], q[3], q[4], q[5], q[6], q[7], q[8], q[9], q[10], q[11], q[12], q[13], q[14], q[15]);
	}
	for (unsigned i = 0; i < 8; i++) {
		uint64_t *q = r + 2 * i;

		B2L_ARGON_P(q[0], q[1], q[16], q[17], q[32], q[33], q[48], q[49], q[64], q[65], q[80], q[81], q[96], q[97], q[112], q[113]);
	}
	for (unsigned i = 0; i < 128; i++) {
		to[i] = z[i] ^ r[i];
	}
}

/* H' of the RFC: any length out of BLAKE2b, of two pieces of input. */
static void
b2l_argon_long(uint8_t *out, uint32_t out_bytes, const uint8_t *in, size_t in_bytes, const uint8_t *more, size_t more_bytes)
{
	struct b2l_blake2b c;
	uint8_t v[64];
	uint32_t left = out_bytes;

	b2l_blake2b_begin(&c, left < 64 ? left : 64);
	b2l_blake2b_add32(&c, out_bytes);
	b2l_blake2b_add(&c, in, in_bytes);
	b2l_blake2b_add(&c, more, more_bytes);
	if (left <= 64) {
		b2l_blake2b_end(&c, out);
		return;
	}
	b2l_blake2b_end(&c, v);
	while (left > 64) {
		b2l_copy(out, v, 32);
		out += 32;
		left -= 32;
		b2l_blake2b_begin(&c, left < 64 ? left : 64);
		b2l_blake2b_add(&c, v, 64);
		b2l_blake2b_end(&c, v);
	}
	b2l_copy(out, v, left);
	b2l_wipe(v, sizeof(v));
}

/*
 * MEMORY: kib + B2L_ARGON_WORK blocks, 8-byte aligned, wiped before this returns. GO_ON, if there is one, is asked four times
 * a lane and pass; false ends it (somebody is waiting to shut down). Whether OUT was made.
 */
static bool
b2l_argon2id(const struct b2l_argon *p, uint64_t *memory, uint8_t *out, bool (*go_on)(void *), void *ctx)
{
	const uint32_t lanes = p->lanes, quarter = lanes ? p->kib / (4 * lanes) : 0, lane = 4 * quarter;
	uint64_t *const work = memory + 128ull * p->kib, *const input = work + 256, *const places = work + 384, *const zero = work + 512;
	struct b2l_blake2b c;
	uint8_t first[64], which[8];
	bool made = false;

	if (lanes == 0 || p->passes == 0 || p->out < 4 || quarter < 2 || p->kib != lane * lanes) {
		return false;
	}
#define B2L_ARGON_AT(l, i) (memory + 128ull * ((uint64_t)(l) * lane + (i)))
	b2l_blake2b_begin(&c, 64);
	b2l_blake2b_add32(&c, lanes);
	b2l_blake2b_add32(&c, p->out);
	b2l_blake2b_add32(&c, p->kib);
	b2l_blake2b_add32(&c, p->passes);
	b2l_blake2b_add32(&c, 0x13);
	b2l_blake2b_add32(&c, 2);
	b2l_blake2b_add32(&c, p->password_bytes);
	b2l_blake2b_add(&c, p->password, p->password_bytes);
	b2l_blake2b_add32(&c, p->salt_bytes);
	b2l_blake2b_add(&c, p->salt, p->salt_bytes);
	b2l_blake2b_add32(&c, p->secret_bytes);
	b2l_blake2b_add(&c, p->secret, p->secret_bytes);
	b2l_blake2b_add32(&c, p->extra_bytes);
	b2l_blake2b_add(&c, p->extra, p->extra_bytes);
	b2l_blake2b_end(&c, first);
	for (uint32_t l = 0; l < lanes; l++) {
		for (uint32_t i = 0; i < 2; i++) {
			b2l_put_le32(which, i);
			b2l_put_le32(which + 4, l);
			b2l_argon_long((uint8_t *)B2L_ARGON_AT(l, i), B2L_ARGON_BLOCK, first, 64, which, 8);
		}
	}
	for (unsigned i = 0; i < 128; i++) {
		zero[i] = 0;
	}
	for (uint32_t pass = 0; pass < p->passes; pass++) {
		for (uint32_t slice = 0; slice < 4; slice++) {
			const bool blind = pass == 0 && slice < 2;      /* the "i" half: what is read does not depend on the password */

			for (uint32_t l = 0; l < lanes; l++) {
				if (go_on != 0 && !go_on(ctx)) {
					goto out;
				}
				if (blind) {
					for (unsigned i = 0; i < 128; i++) {
						input[i] = 0;
					}
					input[0] = pass;
					input[1] = l;
					input[2] = slice;
					input[3] = p->kib;
					input[4] = p->passes;
					input[5] = 2;
				}
				for (uint32_t i = 0; i < quarter; i++) {
					const uint32_t at = slice * quarter + i, before = at == 0 ? lane - 1 : at - 1;
					uint64_t *to = B2L_ARGON_AT(l, at), pick;

					if (blind && i % 128 == 0) {
						input[6]++;
						b2l_argon_mix(places, zero, input, false, work);
						b2l_argon_mix(places, zero, places, false, work);
					}
					if (pass == 0 && at < 2) {
						continue;
					}
					pick = blind ? places[i % 128] : *B2L_ARGON_AT(l, before);

					const uint32_t from = pass == 0 && slice == 0 ? l : (uint32_t)((pick >> 32) % lanes);
					/* how many blocks may be looked at: all that are made, not the one before, in another lane not this quarter */
					uint32_t many = pass == 0 ? slice * quarter : 3 * quarter;

					many += from == l ? i - 1 : i == 0 ? (uint32_t)-1 : 0;

					const uint64_t x = (pick & 0xffffffff) * (pick & 0xffffffff) >> 32;
					const uint32_t back = many - 1 - (uint32_t)((uint64_t)many * x >> 32);
					const uint32_t start = pass == 0 || slice == 3 ? 0 : (slice + 1) * quarter;

					b2l_argon_mix(to, B2L_ARGON_AT(l, before), B2L_ARGON_AT(from, (start + back) % lane), pass != 0, work);
				}
			}
		}
	}
	for (unsigned i = 0; i < 128; i++) {
		work[i] = 0;
		for (uint32_t l = 0; l < lanes; l++) {
			work[i] ^= B2L_ARGON_AT(l, lane - 1)[i];
		}
	}
	/* (the machine is little-endian, as the RFC's words are; places is free now) */
	b2l_argon_long(out, p->out, (const uint8_t *)work, B2L_ARGON_BLOCK, first, 0);
	made = true;
out:
#undef B2L_ARGON_AT
	for (uint64_t i = 0; i < 128ull * (p->kib + B2L_ARGON_WORK); i++) {
		((volatile uint64_t *)memory)[i] = 0;
	}
	b2l_wipe(first, sizeof(first));
	return made;
}

/* ---- AES-256 (FIPS 197): eight bytes at a time, no table ---- */

#define B2L_AES_ROUNDS 14u
#define B2L_ONES 0x0101010101010101ull

struct b2l_aes { uint8_t round[B2L_AES_ROUNDS + 1][16]; };

static inline uint64_t
b2l_gf_double(uint64_t a)
{
	return (a & 0x7f * B2L_ONES) << 1 ^ (a >> 7 & B2L_ONES) * 0x1b;
}

static inline uint64_t
b2l_gf_times(uint64_t a, uint64_t b)
{
	uint64_t r = 0;

	for (unsigned i = 0; i < 8; i++) {
		r ^= a & (b >> i & B2L_ONES) * 0xff;
		a = b2l_gf_double(a);
	}
	return r;
}

static inline uint64_t
b2l_gf_square(uint64_t a)
{
	return b2l_gf_times(a, a);
}

/* The inverse of each byte, 0 of 0: its 254th power. */
static uint64_t
b2l_gf_inverse(uint64_t x)
{
	const uint64_t x2 = b2l_gf_square(x), x3 = b2l_gf_times(x2, x), x12 = b2l_gf_square(b2l_gf_square(x3));
	const uint64_t x15 = b2l_gf_times(x12, x3);
	const uint64_t x240 = b2l_gf_square(b2l_gf_square(b2l_gf_square(b2l_gf_square(x15))));

	return b2l_gf_times(b2l_gf_times(x240, x12), x2);
}

static inline uint64_t
b2l_bytes_rol(uint64_t x, unsigned n)
{
	return (x & (0xffu >> n) * B2L_ONES) << n | (x >> (8 - n) & (0xffu >> (8 - n)) * B2L_ONES);
}

static uint64_t
b2l_aes_sub(uint64_t x)
{
	x = b2l_gf_inverse(x);
	return x ^ b2l_bytes_rol(x, 1) ^ b2l_bytes_rol(x, 2) ^ b2l_bytes_rol(x, 3) ^ b2l_bytes_rol(x, 4) ^ 0x63 * B2L_ONES;
}

static uint64_t
b2l_aes_unsub(uint64_t x)
{
	return b2l_gf_inverse(b2l_bytes_rol(x, 1) ^ b2l_bytes_rol(x, 3) ^ b2l_bytes_rol(x, 6) ^ 0x05 * B2L_ONES);
}

static void
b2l_aes_key(struct b2l_aes *k, const uint8_t key[32])
{
	uint8_t *w = &k->round[0][0], power = 1;

	b2l_copy(w, key, 32);
	for (unsigned i = 32; i < 16 * (B2L_AES_ROUNDS + 1); i += 4) {
		uint8_t t[8] = { w[i - 4], w[i - 3], w[i - 2], w[i - 1], 0, 0, 0, 0 };

		if (i % 16 == 0) {
			b2l_put_le64(t, b2l_aes_sub(b2l_le64(t)));
			if (i % 32 == 0) {
				const uint8_t turned = t[0];

				t[0] = t[1] ^ power;
				t[1] = t[2];
				t[2] = t[3];
				t[3] = turned;
				power = (uint8_t)(power << 1);
			}
		}
		for (unsigned j = 0; j < 4; j++) {
			w[i + j] = w[i + j - 32] ^ t[j];
		}
		b2l_wipe(t, sizeof(t));
	}
}

static void
b2l_aes_encrypt(const struct b2l_aes *k, const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16], t[16];

	for (unsigned i = 0; i < 16; i++) {
		s[i] = in[i] ^ k->round[0][i];
	}
	for (unsigned r = 1; r <= B2L_AES_ROUNDS; r++) {
		b2l_put_le64(s, b2l_aes_sub(b2l_le64(s)));
		b2l_put_le64(s + 8, b2l_aes_sub(b2l_le64(s + 8)));
		for (unsigned i = 0; i < 16; i++) {
			t[i] = s[(i + 4 * (i % 4)) % 16];
		}
		for (unsigned half = 0; r != B2L_AES_ROUNDS && half < 16; half += 8) {
			const uint64_t a = b2l_le64(t + half), twice = b2l_gf_double(a);
			/* each column turned by one, two and three bytes */
			const uint64_t a1 = (a >> 8 & 0x00ffffff00ffffffull) | (a << 24 & 0xff000000ff000000ull);
			const uint64_t a2 = (a >> 16 & 0x0000ffff0000ffffull) | (a << 16 & 0xffff0000ffff0000ull);
			const uint64_t a3 = (a >> 24 & 0x000000ff000000ffull) | (a << 8 & 0xffffff00ffffff00ull);

			b2l_put_le64(t + half, twice ^ b2l_gf_double(a1) ^ a1 ^ a2 ^ a3);
		}
		for (unsigned i = 0; i < 16; i++) {
			s[i] = t[i] ^ k->round[r][i];
		}
	}
	b2l_copy(out, s, 16);
	b2l_wipe(s, sizeof(s));
	b2l_wipe(t, sizeof(t));
}

static void
b2l_aes_decrypt(const struct b2l_aes *k, const uint8_t in[16], uint8_t out[16])
{
	uint8_t s[16], t[16];

	b2l_copy(s, in, 16);
	for (unsigned r = B2L_AES_ROUNDS; r >= 1; r--) {
		for (unsigned i = 0; i < 16; i++) {
			s[i] ^= k->round[r][i];
		}
		for (unsigned half = 0; r != B2L_AES_ROUNDS && half < 16; half += 8) {
			const uint64_t a = b2l_le64(s + half), a2x = b2l_gf_double(a), a4x = b2l_gf_double(a2x), a8x = b2l_gf_double(a4x);
			const uint64_t by14 = a8x ^ a4x ^ a2x, by11 = a8x ^ a2x ^ a, by13 = a8x ^ a4x ^ a, by9 = a8x ^ a;

			b2l_put_le64(s + half, by14 ^ ((by11 >> 8 & 0x00ffffff00ffffffull) | (by11 << 24 & 0xff000000ff000000ull)) ^
			    ((by13 >> 16 & 0x0000ffff0000ffffull) | (by13 << 16 & 0xffff0000ffff0000ull)) ^
			    ((by9 >> 24 & 0x000000ff000000ffull) | (by9 << 8 & 0xffffff00ffffff00ull)));
		}
		for (unsigned i = 0; i < 16; i++) {
			t[(i + 4 * (i % 4)) % 16] = s[i];
		}
		b2l_put_le64(s, b2l_aes_unsub(b2l_le64(t)));
		b2l_put_le64(s + 8, b2l_aes_unsub(b2l_le64(t + 8)));
	}
	for (unsigned i = 0; i < 16; i++) {
		out[i] = s[i] ^ k->round[0][i];
	}
	b2l_wipe(s, sizeof(s));
	b2l_wipe(t, sizeof(t));
}

/* ---- AES key wrap (RFC 3394), its first eight bytes the caller's (RFC 5649 puts the length there) ---- */

#define B2L_WRAP_MOST 64u       /* bytes of a key */

/* N bytes at IN, a multiple of 8 from 16 to B2L_WRAP_MOST, to N + 8 at OUT. */
static void
b2l_aes_wrap(const struct b2l_aes *k, const uint8_t head[8], const uint8_t *in, size_t n, uint8_t *out)
{
	const size_t many = n / 8;
	uint8_t b[16];

	b2l_copy(b, head, 8);
	for (size_t i = n; i != 0; i--) {       /* (IN may be OUT) */
		out[7 + i] = in[i - 1];
	}
	for (unsigned j = 0; j < 6; j++) {
		for (size_t i = 1; i <= many; i++) {
			b2l_copy(b + 8, out + 8 * i, 8);
			b2l_aes_encrypt(k, b, b);
			b2l_copy(out + 8 * i, b + 8, 8);
			b[7] ^= (uint8_t)(many * j + i);        /* never past 48 */
		}
	}
	b2l_copy(out, b, 8);
	b2l_wipe(b, sizeof(b));
}

/* The other way: N + 8 bytes at IN to N at OUT; whether the head came out as it was. Nothing is left in OUT if not. */
static bool
b2l_aes_unwrap(const struct b2l_aes *k, const uint8_t head[8], const uint8_t *in, size_t n, uint8_t *out)
{
	const size_t many = n / 8;
	uint8_t b[16];
	bool same;

	b2l_copy(b, in, 8);
	b2l_copy(out, in + 8, n);
	for (unsigned j = 6; j-- != 0;) {
		for (size_t i = many; i >= 1; i--) {
			b[7] ^= (uint8_t)(many * j + i);
			b2l_copy(b + 8, out + 8 * (i - 1), 8);
			b2l_aes_decrypt(k, b, b);
			b2l_copy(out + 8 * (i - 1), b + 8, 8);
		}
	}
	same = b2l_same(b, head, 8);
	if (!same) {
		b2l_wipe(out, n);
	}
	b2l_wipe(b, sizeof(b));
	return same;
}

/* ---- AES-256-GCM (SP 800-38D) with a nonce of 16 bytes and nothing beside the text ---- */

static void
b2l_ghash_add(uint8_t y[16], const uint8_t h[16], const uint8_t *data, size_t n)
{
	for (; n != 0; data += n < 16 ? n : 16, n -= n < 16 ? n : 16) {
		uint64_t z0 = 0, z1 = 0, v0, v1;

		for (size_t i = 0; i < 16 && i < n; i++) {
			y[i] ^= data[i];
		}
		v0 = (uint64_t)b2l_be32(h) << 32 | b2l_be32(h + 4);
		v1 = (uint64_t)b2l_be32(h + 8) << 32 | b2l_be32(h + 12);
		for (unsigned i = 0; i < 128; i++) {
			const uint64_t take = 0 - (uint64_t)(y[i / 8] >> (7 - i % 8) & 1), odd = 0 - (v1 & 1);

			z0 ^= v0 & take;
			z1 ^= v1 & take;
			v1 = v1 >> 1 | v0 << 63;
			v0 = v0 >> 1 ^ (odd & 0xe100000000000000ull);
		}
		b2l_put_be32(y, (uint32_t)(z0 >> 32));
		b2l_put_be32(y + 4, (uint32_t)z0);
		b2l_put_be32(y + 8, (uint32_t)(z1 >> 32));
		b2l_put_be32(y + 12, (uint32_t)z1);
	}
}

/* TEXT is made in place, either way (it is the cipher's text that is summed: CIPHERED says which of the two is there). */
static void
b2l_gcm(const uint8_t key[32], const uint8_t nonce[16], uint8_t *text, size_t n, bool ciphered, uint8_t tag[16])
{
	struct b2l_aes k;
	uint8_t h[16] = { 0 }, start[16] = { 0 }, count[16], pad[16], length[16] = { 0 };

	b2l_aes_key(&k, key);
	b2l_aes_encrypt(&k, h, h);
	b2l_ghash_add(start, h, nonce, 16);
	length[15] = 128;
	b2l_ghash_add(start, h, length, 16);
	b2l_put_be32(length + 12, (uint32_t)n * 8);
	for (unsigned i = 0; i < 16; i++) {
		tag[i] = 0;
	}
	if (ciphered) {
		b2l_ghash_add(tag, h, text, n);
	}
	b2l_copy(count, start, 16);
	for (size_t i = 0; i < n; i++) {
		if (i % 16 == 0) {
			b2l_put_be32(count + 12, b2l_be32(count + 12) + 1);
			b2l_aes_encrypt(&k, count, pad);
		}
		text[i] ^= pad[i % 16];
	}
	if (!ciphered) {
		b2l_ghash_add(tag, h, text, n);
	}
	b2l_ghash_add(tag, h, length, 16);
	b2l_aes_encrypt(&k, start, pad);
	for (unsigned i = 0; i < 16; i++) {
		tag[i] ^= pad[i];
	}
	b2l_wipe(&k, sizeof(k));
	b2l_wipe(h, sizeof(h));
	b2l_wipe(pad, sizeof(pad));
	b2l_wipe(count, sizeof(count));
	b2l_wipe(start, sizeof(start));
}
#endif /* B2L_CODE_CRYPTO_H */
