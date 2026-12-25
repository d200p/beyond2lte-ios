/* SPDX-License-Identifier: BSD-2-Clause
 * WebKit's JIT on these cores: what needs no kernel (tests/test_webkit_jit.py). The kernel's side is b2l_jit.c.
 *
 * iOS makes code it has just written ready with sys_icache_invalidate, which only does "ic ivau": the cores of an iPhone
 * see their own data cache from the instruction side. These do not, and lack the instructions of ARMv8.3 which arm64e
 * code is full of. So the kernel takes the cache instructions of EL0 on itself, and finishes the job there.
 */
#ifndef B2L_JIT_CODE_H
#define B2L_JIT_CODE_H

#include <stdbool.h>
#include <stdint.h>
#include "b2l_fjcvtzs.h"

#define B2L_JIT_LINE  64u               /* what iOS's loop steps by, and no more than a line of any of these cores */
#define B2L_JIT_NOP   0xd503201fu

/* common/cache/b2l_cache_core.c: the ordinary instruction which does the same with pointers that carry no signature */
extern int b2l_nc_native(uint32_t, uint32_t *);

enum b2l_cache_op { B2L_CACHE_NONE, B2L_CACHE_IC_IVAU, B2L_CACHE_DC_CVAU, B2L_CACHE_DC_CVAC, B2L_CACHE_DC_CIVAC };

/* Which cache instruction the syndrome of a trapped system instruction (class 0x18) is about, and its register. */
static inline enum b2l_cache_op
b2l_cache_op(uint32_t iss, unsigned *rt)
{
	*rt = iss >> 5 & 31;
	if ((iss & 1) || (iss >> 20 & 3) != 1 || (iss >> 14 & 7) != 3 || (iss >> 10 & 15) != 7 || (iss >> 17 & 7) != 1) {
		return B2L_CACHE_NONE;
	}
	switch (iss >> 1 & 15) {
	case 5:
		return B2L_CACHE_IC_IVAU;
	case 11:
		return B2L_CACHE_DC_CVAU;
	case 10:                /* cvac */
	case 12:                /* cvap and cvadp: no memory of this phone outlives its power */
	case 13:
		return B2L_CACHE_DC_CVAC;
	case 14:
		return B2L_CACHE_DC_CIVAC;
	default:
		return B2L_CACHE_NONE;
	}
}

/*
 * iOS's loop, from the eight instructions after its "ic ivau, xA": the next line, a countdown xC to a barrier now and
 * then, and a counter xN which goes up to zero. Returns how many lines are left, this one included, and which register
 * counts them; 0 if this is another piece of code.
 */
#define B2L_JIT_LOOP_WORDS 8

static inline uint64_t
b2l_jit_loop(const uint32_t after[B2L_JIT_LOOP_WORDS], unsigned a, const uint64_t x[31], unsigned *counter)
{
	const unsigned c = after[1] & 31, n = after[6] & 31;

	if (a > 30 || c > 30 || n > 30 || a == c || a == n || c == n ||
	    after[0] != (0x91000000u | B2L_JIT_LINE << 10 | a << 5 | a) ||      /* add xA, xA, #64 */
	    after[1] != (0xf1000000u | 1u << 10 | c << 5 | c) ||                /* subs xC, xC, #1 */
	    after[2] != (0x54000001u | 4u << 5) ||                              /* b.ne to the count */
	    (after[3] & 0xff000000u) != 0xb4000000u ||                          /* cbz: a core that needs no barrier */
	    after[4] != 0xd5033b9fu ||                                          /* dsb ish */
	    (after[5] & 0xffe0001fu) != (0xd2800000u | c) ||                    /* mov xC, #... */
	    after[6] != (0xb1000000u | 1u << 10 | n << 5 | n) ||                /* adds xN, xN, #1 */
	    after[7] != (0x54000001u | (0x7ffffu & (uint32_t)-8) << 5)) {       /* b.ne back to the ic */
		return 0;
	}
	*counter = n;
	return 0 - x[n];
}

/* The one-word equivalent of an instruction of ARMv8.3, if it has one and if these cores do not already pass over it
 * (the signatures of the hint space, "pacibsp" and the like, are no-operations here). */
static inline bool
b2l_jit_plain(uint32_t word, uint32_t *plain)
{
	if ((word & 0xfffff01fu) == B2L_JIT_NOP) {
		return false;
	}
	return b2l_nc_native(word, plain) && *plain != word;
}

static inline bool
b2l_jit_branch(uint64_t at, uint64_t to, uint32_t *word)
{
	const int64_t far = (int64_t)(to - at);

	if ((far & 3) || far < -(INT64_C(1) << 27) || far >= INT64_C(1) << 27) {
		return false;
	}
	*word = 0x14000000u | ((uint32_t)(far >> 2) & 0x3ffffffu);
	return true;
}

/*
 * JavaScript's conversion of a double to 32 bits (FJCVTZS) has no one-word equivalent: it becomes a branch to these
 * words, the same as scripts/fix-jcvt.py's, which come back after it. They keep everything but the result and the
 * flags, which are what the instruction leaves; from 2^63 on the kernel makes it, as before.
 */
#define B2L_JIT_CONVERSION_WORDS 23

static inline bool
b2l_jit_conversion(uint32_t word, uint64_t at, uint64_t back, uint32_t out[B2L_JIT_CONVERSION_WORDS])
{
	const uint32_t d = word & 31, n = word >> 5 & 31, t = n == 31 ? 30 : 31;
	unsigned i = 0;

	if ((word & B2L_FJCVTZS_MASK) != B2L_FJCVTZS_VALUE || d == 31) {
		return false;
	}
	out[i++] = 0xd10243ffu;                         /* sub   sp, sp, #144: under the 128 bytes of the function */
	out[i++] = 0x3d8003e0u | t;                     /* str   qT, [sp] */
	out[i++] = 0x9e780000u | n << 5 | d;            /* fcvtzs xD, dN: right modulo 2^32 under 2^63 */
	out[i++] = 0xf100041fu | d << 5;                /* cmp   xD, #1: V if it was the smallest there is */
	out[i++] = 0xba417801u | d << 5;                /* ccmn  xD, #1, #V, vc: or the largest */
	out[i++] = 0x54000006u | 14u << 5;              /* b.vs  slow */
	out[i++] = 0x2a0003e0u | d << 16 | d;           /* mov   wD, wD */
	out[i++] = 0x1e620000u | d << 5 | t;            /* scvtf dT, wD */
	out[i++] = 0x1e602000u | n << 16 | t << 5;      /* fcmp  dT, dN: equal if nothing was lost */
	out[i++] = 0x3a5f03e0u;                         /* ccmn  wzr, wzr, #0, eq: Z alone, or nothing */
	out[i++] = 0x3dc003e0u | t;                     /* ldr   qT, [sp] */
	out[i++] = 0x910243ffu;                         /* add   sp, sp, #144 */
	out[i++] = 0x34000040u | d;                     /* cbz   wD, zero */
	if (!b2l_jit_branch(at + 4 * i, back, &out[i])) {
		return false;
	}
	i++;
	out[i++] = 0x9e660000u | n << 5 | d;            /* zero: fmov xD, dN: only +0.0 is exact */
	out[i++] = 0xf100001fu | d << 5;                /* cmp   xD, #0 */
	out[i++] = 0x52800000u | d;                     /* mov   wD, #0 */
	out[i++] = 0x3a5f03e0u;
	if (!b2l_jit_branch(at + 4 * i, back, &out[i])) {
		return false;
	}
	i++;
	out[i++] = 0x3dc003e0u | t;                     /* slow: */
	out[i++] = 0x910243ffu;
	out[i++] = word;
	return b2l_jit_branch(at + 4 * i, back, &out[i]);
}

#endif /* B2L_JIT_CODE_H */
