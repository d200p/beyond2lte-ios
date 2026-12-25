/* SPDX-License-Identifier: MIT */
/*
 * Round 151: whether pixels are the ones seen last, by a number of 128 bits.
 *
 * A texture on a buffer's memory is looked at before each command buffer that uses it (linear_sync): Metal's shares the
 * memory, ours has its own storage. Until now the pixels last seen were kept beside, and both were read: a dozen labels in
 * each of Core Animation's command buffers, 0.4 ms a picture and up to 2.2 when a large one was among them (boots 159 to
 * 161), nearly always to find the same. A number made of the pixels needs only the caller's half of that memory, and no copy.
 *
 * The number is made as xxHash's XXH3 does it (Yann Collet): eight sums of 64 bits, each taking the product of the two
 * halves of a word of the picture mixed with a key, and its neighbour's word as it is; mixed again after every row and
 * every kilobyte, so that a row moved is another picture. Two pictures that give the same one are not to be expected in the
 * lifetime of a telephone. Not for anything somebody would want to forge.
 */
#ifndef B2L_SAME_H
#define B2L_SAME_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint64_t b2l_same_two __attribute__((vector_size(16)));

struct b2l_same {
	uint64_t is[2];
};

#define B2L_SAME_STRIPE         64u
#define B2L_SAME_BLOCK          16u     /* stripes between two mixings */

/* the first digits of pi after the point, in sixteens: nothing up the sleeve */
static const uint64_t b2l_same_key[B2L_SAME_BLOCK + 8] = {
	0x243f6a8885a308d3ull, 0x13198a2e03707344ull, 0xa4093822299f31d0ull, 0x082efa98ec4e6c89ull, 0x452821e638d01377ull,
	0xbe5466cf34e90c6cull, 0xc0ac29b7c97c50ddull, 0x3f84d5b5b5470917ull, 0x9216d5d98979fb1bull, 0xd1310ba698dfb5acull,
	0x2ffd72dbd01adfb7ull, 0xb8e1afed6a267e96ull, 0xba7c9045f12c7f99ull, 0x24a19947b3916cf7ull, 0x0801f2e2858efc16ull,
	0x636920d871574e69ull, 0xa458fea3f4933d7eull, 0x0d95748f728eb658ull, 0x718bcd5882154aeeull, 0x7b54a41dc25a59b5ull,
	0x9c30d5392af26013ull, 0xc5d1b023286085f0ull, 0xca417918b8db38efull, 0x8e79dcb0603a180eull,
};

static inline void
b2l_same_stripe(b2l_same_two sum[4], const uint8_t *from, unsigned at)
{
	for (unsigned i = 0; i < 4; i++) {
		b2l_same_two d, k;

		memcpy(&d, from + 16 * i, sizeof(d));
		memcpy(&k, &b2l_same_key[at + 2 * i], sizeof(k));
		k ^= d;
		sum[i] += (k & 0xffffffffull) * (k >> 32) + __builtin_shufflevector(d, d, 1, 0);
	}
}

static inline void
b2l_same_mix(b2l_same_two sum[4])
{
	const uint64_t prime = 0x9e3779b1ull;

	for (unsigned i = 0; i < 4; i++) {
		b2l_same_two s = sum[i] ^ (sum[i] >> 47), k;

		memcpy(&k, &b2l_same_key[B2L_SAME_BLOCK + 2 * i], sizeof(k));
		s ^= k;
		sum[i] = (s & 0xffffffffull) * prime + (((s >> 32) * prime) << 32);
	}
}

static inline uint64_t
b2l_same_fold(uint64_t a, uint64_t b)
{
	const unsigned __int128 p = (unsigned __int128)a * b;

	return (uint64_t)p ^ (uint64_t)(p >> 64);
}

/* `height` rows of `row` bytes, `stride` apart */
static inline struct b2l_same
b2l_same_of(const uint8_t *from, size_t stride, size_t row, unsigned height)
{
	b2l_same_two sum[4];
	uint64_t s[8];
	struct b2l_same out;

	memcpy(sum, b2l_same_key, sizeof(sum));
	for (unsigned y = 0; y < height; y++, from += stride) {
		const uint8_t *p = from;
		size_t left = row;
		unsigned at = 0;

		for (; left >= B2L_SAME_STRIPE; left -= B2L_SAME_STRIPE, p += B2L_SAME_STRIPE) {
			b2l_same_stripe(sum, p, at);
			if (++at == B2L_SAME_BLOCK) {
				b2l_same_mix(sum);
				at = 0;
			}
		}
		if (left != 0) {
			uint8_t end[B2L_SAME_STRIPE] = { 0 };

			memcpy(end, p, left);
			b2l_same_stripe(sum, end, at);
		}
		b2l_same_mix(sum);
	}
	memcpy(s, sum, sizeof(s));
	out.is[0] = out.is[1] = (uint64_t)row * height * 0x9e3779b185ebca87ull;
	for (unsigned i = 0; i < 8; i += 2) {
		out.is[0] += b2l_same_fold(s[i] ^ b2l_same_key[i + 1], s[i + 1] ^ b2l_same_key[i + 2]);
		out.is[1] += b2l_same_fold(s[(i + 3) & 7] ^ b2l_same_key[i + 9], s[i] ^ b2l_same_key[i + 10]);
	}
	for (unsigned i = 0; i < 2; i++) {
		out.is[i] = (out.is[i] ^ out.is[i] >> 37) * 0x165667919e3779f9ull;
		out.is[i] ^= out.is[i] >> 32;
	}
	return out;
}

#endif
