/* SPDX-License-Identifier: BSD-2-Clause
 * AES-256-XTS (IEEE 1619, SP 800-38E) with the processor's own AES instructions, for the files of the data volume on their way
 * to the flash and back (docs/vault.md). The unit is a block of 4 KB, and its number the block's place in the container: two
 * files that share a block (a clone) share what is in it.
 *
 * Written here from the standards. One instruction to a function, in vectors the compiler knows, so that it deals the
 * registers out and nothing of <arm_neon.h> is needed; the kernel keeps the vector registers of a thread that is interrupted or
 * put aside, its own threads too (arm64/exception_asm.h SPILL_REGISTERS, cswitch.s). Eight blocks at a time, since each
 * instruction takes a few cycles and another can begin at every one. On a PC, for tests/test_xts.py, the same with that one's.
 */
#ifndef B2L_XTS_H
#define B2L_XTS_H
#include "../../iokit/Kernel/arm/b2l_code_crypto.h"     /* the key's schedule, and wiping */

#define B2L_XTS_UNIT 4096u

typedef uint8_t b2l_v16 __attribute__((vector_size(16)));
typedef int64_t b2l_v2 __attribute__((vector_size(16)));
typedef uint64_t b2l_u2 __attribute__((vector_size(16)));

/* One AES instruction for each block but the last round: AddRoundKey, SubBytes, ShiftRows, and MixColumns with the second */
#if defined(__aarch64__)
#define B2L_XTS_HERE 1
static inline __attribute__((always_inline)) b2l_v16
b2l_v_round(b2l_v16 s, b2l_v16 k)
{
	__asm__(".arch_extension aes\n\taese %0.16b, %1.16b\n\taesmc %0.16b, %0.16b" : "+w"(s) : "w"(k));
	return s;
}

static inline __attribute__((always_inline)) b2l_v16
b2l_v_last(b2l_v16 s, b2l_v16 k)
{
	__asm__(".arch_extension aes\n\taese %0.16b, %1.16b" : "+w"(s) : "w"(k));
	return s;
}

static inline __attribute__((always_inline)) b2l_v16
b2l_v_unround(b2l_v16 s, b2l_v16 k)
{
	__asm__(".arch_extension aes\n\taesd %0.16b, %1.16b\n\taesimc %0.16b, %0.16b" : "+w"(s) : "w"(k));
	return s;
}

static inline __attribute__((always_inline)) b2l_v16
b2l_v_unlast(b2l_v16 s, b2l_v16 k)
{
	__asm__(".arch_extension aes\n\taesd %0.16b, %1.16b" : "+w"(s) : "w"(k));
	return s;
}

static inline b2l_v16
b2l_v_unmix(b2l_v16 k)
{
	__asm__(".arch_extension aes\n\taesimc %0.16b, %0.16b" : "+w"(k));
	return k;
}

#ifdef KERNEL
/* Does this processor have them? (ID_AA64ISAR0_EL1, bits 4 to 7. Every core of an Exynos 9820 does.) */
static inline bool
b2l_xts_here(void)
{
	uint64_t has;

	__asm__("mrs %0, ID_AA64ISAR0_EL1" : "=r"(has));
	return (has >> 4 & 15) != 0;
}
#endif
#elif defined(__x86_64__)
#define B2L_XTS_HERE 1
#pragma clang attribute push(__attribute__((target("aes,sse4.1"))), apply_to = function)
typedef long long b2l_x2 __attribute__((vector_size(16)));
static inline b2l_v16
b2l_v_last(b2l_v16 s, b2l_v16 k)
{
	return (b2l_v16)__builtin_ia32_aesenclast128((b2l_x2)(s ^ k), (b2l_x2){ 0, 0 });
}

static inline b2l_v16
b2l_v_round(b2l_v16 s, b2l_v16 k)
{
	return (b2l_v16)__builtin_ia32_aesenc128((b2l_x2)(s ^ k), (b2l_x2){ 0, 0 });
}

static inline b2l_v16
b2l_v_unmix(b2l_v16 k)
{
	return (b2l_v16)__builtin_ia32_aesimc128((b2l_x2)k);
}

static inline b2l_v16
b2l_v_unlast(b2l_v16 s, b2l_v16 k)
{
	return (b2l_v16)__builtin_ia32_aesdeclast128((b2l_x2)(s ^ k), (b2l_x2){ 0, 0 });
}

static inline b2l_v16
b2l_v_unround(b2l_v16 s, b2l_v16 k)
{
	return (b2l_v16)__builtin_ia32_aesdec128((b2l_x2)(s ^ k), (b2l_x2){ 0, 0 });
}
#endif

#ifdef B2L_XTS_HERE

struct b2l_xts {
	b2l_v16 seal[B2L_AES_ROUNDS + 1];       /* in the order they are used, all three */
	b2l_v16 open[B2L_AES_ROUNDS + 1];
	b2l_v16 tweak[B2L_AES_ROUNDS + 1];
};

static inline b2l_v16
b2l_v_get(const uint8_t *p)
{
	b2l_v16 v;

	__builtin_memcpy(&v, p, 16);
	return v;
}

static inline void
b2l_v_put(uint8_t *p, b2l_v16 v)
{
	__builtin_memcpy(p, &v, 16);
}

/* KEY: the blocks' 32 bytes, then the numbers' (never the same: IEEE 1619) */
static void
b2l_xts_key(struct b2l_xts *x, const uint8_t key[64])
{
	struct b2l_aes k;

	b2l_aes_key(&k, key);
	for (unsigned i = 0; i <= B2L_AES_ROUNDS; i++) {
		x->seal[i] = b2l_v_get(k.round[i]);
	}
	for (unsigned i = 0; i <= B2L_AES_ROUNDS; i++) {
		const b2l_v16 r = x->seal[B2L_AES_ROUNDS - i];

		x->open[i] = i == 0 || i == B2L_AES_ROUNDS ? r : b2l_v_unmix(r);
	}
	b2l_aes_key(&k, key + 32);
	for (unsigned i = 0; i <= B2L_AES_ROUNDS; i++) {
		x->tweak[i] = b2l_v_get(k.round[i]);
	}
	b2l_wipe(&k, sizeof(k));
}

/* The next block's number: twice this one in GF(2^128), its lowest byte first */
static inline __attribute__((always_inline)) b2l_v16
b2l_xts_next(b2l_v16 t)
{
	const b2l_v2 over = (b2l_v2)t >> 63, turned = __builtin_shufflevector(over, over, 1, 0);

	return (b2l_v16)((b2l_u2)t + (b2l_u2)t) ^ (b2l_v16)(turned & (b2l_v2){ 0x87, 1 });
}

#define B2L_XTS_ALL(what) do { \
	what(0) what(1) what(2) what(3) what(4) what(5) what(6) what(7) } while (0)

/* One unit of SIZE bytes, a multiple of 128; TO may be FROM */
static inline __attribute__((always_inline)) void
b2l_xts_unit(const struct b2l_xts *x, const bool seal, uint64_t unit, uint8_t *to, const uint8_t *from, size_t size)
{
	const b2l_v16 *const k = seal ? x->seal : x->open;
	b2l_v16 t = (b2l_v16)(b2l_v2){ (int64_t)unit, 0 };

	for (unsigned r = 0; r + 1 < B2L_AES_ROUNDS; r++) {
		t = b2l_v_round(t, x->tweak[r]);
	}
	t = b2l_v_last(t, x->tweak[B2L_AES_ROUNDS - 1]) ^ x->tweak[B2L_AES_ROUNDS];
	for (size_t at = 0; at < size; at += 128) {
		b2l_v16 s0, s1, s2, s3, s4, s5, s6, s7, t0, t1, t2, t3, t4, t5, t6, t7;

#define B2L_XTS_TAKE(n) t##n = t; t = b2l_xts_next(t); s##n = b2l_v_get(from + at + 16 * n) ^ t##n;
#define B2L_XTS_ROUND(n) s##n = b2l_v_round(s##n, rk);
#define B2L_XTS_UNROUND(n) s##n = b2l_v_unround(s##n, rk);
#define B2L_XTS_LAST(n) b2l_v_put(to + at + 16 * n, b2l_v_last(s##n, k[B2L_AES_ROUNDS - 1]) ^ k[B2L_AES_ROUNDS] ^ t##n);
#define B2L_XTS_UNLAST(n) b2l_v_put(to + at + 16 * n, b2l_v_unlast(s##n, k[B2L_AES_ROUNDS - 1]) ^ k[B2L_AES_ROUNDS] ^ t##n);
		B2L_XTS_ALL(B2L_XTS_TAKE);
		for (unsigned r = 0; r + 1 < B2L_AES_ROUNDS; r++) {
			const b2l_v16 rk = k[r];

			if (seal) {
				B2L_XTS_ALL(B2L_XTS_ROUND);
			} else {
				B2L_XTS_ALL(B2L_XTS_UNROUND);
			}
		}
		if (seal) {
			B2L_XTS_ALL(B2L_XTS_LAST);
		} else {
			B2L_XTS_ALL(B2L_XTS_UNLAST);
		}
	}
}

/* BYTES (whole units) from FROM to TO, sealed or opened; the first is unit UNIT. TO may be FROM. */
static __attribute__((noinline)) void
b2l_xts_seal(const struct b2l_xts *x, uint64_t unit, void *to, const void *from, size_t bytes)
{
	for (size_t at = 0; at < bytes; at += B2L_XTS_UNIT) {
		b2l_xts_unit(x, true, unit++, (uint8_t *)to + at, (const uint8_t *)from + at, B2L_XTS_UNIT);
	}
}

static __attribute__((noinline)) void
b2l_xts_open(const struct b2l_xts *x, uint64_t unit, void *to, const void *from, size_t bytes)
{
	for (size_t at = 0; at < bytes; at += B2L_XTS_UNIT) {
		b2l_xts_unit(x, false, unit++, (uint8_t *)to + at, (const uint8_t *)from + at, B2L_XTS_UNIT);
	}
}
#if defined(__x86_64__)
#pragma clang attribute pop
#endif
#endif /* B2L_XTS_HERE */
#endif /* B2L_XTS_H */
