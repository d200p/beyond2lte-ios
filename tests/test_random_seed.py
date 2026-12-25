#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The chip's random numbers stirred in before launchd: the real b2l_random_seed.h with a pretended secure world."""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
KERN = ROOT / 'xnu-overlay/bsd/kern'
PROGRAM = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
static int mode;                /* 0 well, 1 no such call, 2 busy for ever, 3 dies after three, 4 always the same, 5 busy now and then */
static unsigned begun, ended, given, rests, calls, stirred;
static uint64_t ticks = 1000;
static uint8_t kept[256];
static char logged[512];
static uint64_t call(uint64_t what, uint32_t h[2])
{
	calls++;
	if (mode == 1) return UINT64_MAX;
	if (mode == 2) return 2;
	if (mode == 5 && calls % 3 != 0) return 2;
	if (what == 0) { begun++; return 0; }
	if (what == 1) { ended++; return 0; }
	assert(what == 2 && begun == ended + 1);
	if (mode == 3 && given == 3) return 4;
	given++;
	h[0] = mode == 4 ? 7 : 0x1000 + given; h[1] = mode == 4 ? 7 : 0x2000 + given;
	return 0;
}
#define B2L_TRNG_CALL(what, halves) call(what, halves)
#define B2L_TRNG_REST(us) (rests++)
#define B2L_TRNG_COUNTER() (ticks += 13)
#define bzero(p, n) memset(p, 0, n)
static int memset_s(void *p, size_t m, int c, size_t n) { assert(m == n); memset(p, c, n); return 0; }
static int write_random(void *p, unsigned n) { assert(n <= sizeof(kept)); memcpy(kept, p, n); stirred++; return 0; }
static int say(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(logged, sizeof(logged), f, a); va_end(a); return 0; }
#define printf say
#include "b2l_random_seed.h"
#undef printf
static void go(int m, bool wanted) { mode = m; begun = ended = given = rests = calls = 0; b2l_random_seed(wanted); }
int main(void)
{
	uint64_t n[18];
	go(0, true); memcpy(n, kept, sizeof(n));
	assert(stirred == 1 && begun == 1 && ended == 1 && given == 8 && strstr(logged, "answers: 8 of 8") && !strstr(logged, "REPEATS"));
	for (unsigned i = 0; i < 8; i++) assert(n[i] == ((uint64_t)(0x2001 + i) << 32 | (0x1001 + i)));
	for (unsigned i = 9; i < 18; i++) assert(n[i] > n[i - 1]);
	go(1, true); assert(stirred == 2 && calls == 1 && strstr(logged, "DOES NOT ANSWER: 0 of 8") && strstr(logged, "0xffffffffffffffff"));
	memcpy(n, kept, sizeof(n)); assert(n[0] == 0 && n[8] != 0);         /* the counter alone, still stirred in */
	go(2, true); assert(stirred == 3 && calls == 2000 && rests == 1999 && strstr(logged, "DOES NOT ANSWER"));    /* a fifth of a second, no more */
	go(3, true); assert(given == 3 && ended == 1 && strstr(logged, "DOES NOT ANSWER: 3 of 8") && strstr(logged, "0x4"));
	go(4, true); assert(strstr(logged, "IT REPEATS ITSELF"));
	go(5, true); assert(given == 8 && ended == 1 && rests != 0 && strstr(logged, "answers: 8 of 8"));
	go(0, false); assert(calls == 0 && stirred == 7 && strstr(logged, "not asked"));
	assert(!strstr(logged, "1001"));
	puts("random seed: eight numbers and the counter stirred in, a mute, busy, dying or repeating generator PASS");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 't.c').write_text(PROGRAM)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-macro-redefined', '-fsanitize=address,undefined', '-I' + str(KERN),
                    str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
seed = (KERN / 'b2l_userspace_seed.h').read_text(encoding='utf-8')
assert seed.count('    b2l_random_seed(b2l_trng_wanted());\n') == 2     # with the libraries and without them
print('random seed tests passed')
