#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""b2l_xts.h, AES-256-XTS with the processor's instructions (docs/vault.md): the vector of IEEE 1619, then a slow XTS written
here from the standard over b2l_code_crypto.h's AES, unit by unit, in place and not; each of BROKEN must be found out. On a Mac the
instructions are an ARM's as on the phone, elsewhere an x86's. `test_xts.py speed` says what this computer makes of it."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DEV = ROOT / 'xnu-overlay/bsd/dev'

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_xts.h"

/* IEEE 1619-2007, annex B, vector 10: a unit of 512 bytes, its number 0xff, the bytes 0 to 255 twice */
static const char key_text[] = "27182818284590452353602874713526624977572470936999595749669676273141592653589793238462643383279502884197169399375105820974944592";
static const char sealed_text[] =
    "1c3b3a102f770386e4836c99e370cf9bea00803f5e482357a4ae12d414a3e63b5d31e276f8fe4a8d66b317f9ac683f44680a86ac35adfc3345befecb4bb188fd"
    "5776926c49a3095eb108fd1098baec70aaa66999a72a82f27d848b21d4a741b0c5cd4d5fff9dac89aeba122961d03a757123e9870f8acf1000020887891429ca";

static uint8_t from[4 * B2L_XTS_UNIT] __attribute__((aligned(16))), to[sizeof(from)], back[sizeof(from)], slow[sizeof(from)];

static void
hex(const char *s, uint8_t *out, size_t n)
{
	for (size_t i = 0; i < 2 * n; i++) {
		const uint8_t v = (uint8_t)(s[i] <= '9' ? s[i] - '0' : s[i] - 'a' + 10);

		out[i / 2] = (uint8_t)(i % 2 ? out[i / 2] | v : v << 4);
	}
}

static void
xts_slowly(const uint8_t key[64], bool seal, uint64_t unit, uint8_t *out, const uint8_t *in, size_t size)
{
	struct b2l_aes data, number;
	uint8_t t[16] = { 0 }, b[16];

	b2l_aes_key(&data, key);
	b2l_aes_key(&number, key + 32);
	for (unsigned i = 0; i < 8; i++) {
		t[i] = (uint8_t)(unit >> (8 * i));
	}
	b2l_aes_encrypt(&number, t, t);
	for (size_t at = 0; at < size; at += 16) {
		unsigned over = 0;

		for (unsigned i = 0; i < 16; i++) {
			b[i] = in[at + i] ^ t[i];
		}
		if (seal) {
			b2l_aes_encrypt(&data, b, b);
		} else {
			b2l_aes_decrypt(&data, b, b);
		}
		for (unsigned i = 0; i < 16; i++) {
			const unsigned v = t[i] * 2u + over;

			out[at + i] = b[i] ^ t[i];
			t[i] = (uint8_t)v;
			over = v >> 8;
		}
		t[0] ^= over ? 0x87 : 0;
	}
}

/* (a unit of the standard's length, not ours) */
#if defined(__x86_64__)
__attribute__((target("aes,sse4.1")))
#endif
static void
unit_of_512(const struct b2l_xts *x, uint64_t unit, uint8_t *out, const uint8_t *in)
{
	b2l_xts_unit(x, true, unit, out, in, 512);
}

int
main(int argc, char **argv)
{
	static struct b2l_xts x;
	uint8_t key[64], want[128];

	(void)argv;
	hex(key_text, key, 64);
	hex(sealed_text, want, 128);
	for (size_t i = 0; i < sizeof(from); i++) {
		from[i] = (uint8_t)i;
	}
	b2l_xts_key(&x, key);
	if (argc > 1) {                         /* (the time is the caller's to take) */
		for (unsigned i = 0; i < 262144 / 4; i++) {
			b2l_xts_seal(&x, i, to, from, sizeof(from));
		}
		return to[5] == 1;
	}
	xts_slowly(key, true, 0xff, slow, from, 512);
	if (memcmp(slow, want, 128) != 0) {
		printf("the slow one is not IEEE's\n");
		return 1;
	}
	unit_of_512(&x, 0xff, to, from);
	if (memcmp(to, want, 128) != 0 || memcmp(to, slow, 512) != 0) {
		printf("not IEEE's vector\n");
		return 1;
	}
	srand(7);
	for (unsigned round = 0; round < 6; round++) {
		/* (the unit's number in all of its bits; the last ones past 32) */
		const uint64_t unit = round == 0 ? 0 : (uint64_t)rand() << (round * 6);
		const size_t n = (1 + round % 4) * B2L_XTS_UNIT;

		for (unsigned i = 0; i < 64; i++) {
			key[i] = (uint8_t)rand();
		}
		for (size_t i = 0; i < n; i++) {
			from[i] = (uint8_t)rand();
		}
		b2l_xts_key(&x, key);
		for (size_t at = 0; at < n; at += B2L_XTS_UNIT) {
			xts_slowly(key, true, unit + at / B2L_XTS_UNIT, slow + at, from + at, B2L_XTS_UNIT);
		}
		memset(to, 0, sizeof(to));
		b2l_xts_seal(&x, unit, to, from, n);
		if (memcmp(to, slow, n) != 0 || (n < sizeof(to) && to[n] != 0)) {
			printf("sealed otherwise than the slow one, round %u\n", round);
			return 1;
		}
		b2l_xts_open(&x, unit, back, to, n);
		xts_slowly(key, false, unit, slow, to, B2L_XTS_UNIT);
		if (memcmp(back, from, n) != 0 || memcmp(slow, from, B2L_XTS_UNIT) != 0) {
			printf("not opened, round %u\n", round);
			return 1;
		}
		b2l_xts_open(&x, unit, to, to, n);                      /* in place */
		b2l_xts_open(&x, unit + 1, back, to, B2L_XTS_UNIT);
		if (memcmp(to, from, n) != 0 || memcmp(back, from, 64) == 0) {
			printf("not in place, or the number does not count, round %u\n", round);
			return 1;
		}
	}
	printf("as IEEE 1619 has it, and as the slow one: 6 keys, 20 units\n");
	return 0;
}
'''

BROKEN = (
    ('the carry of a number is lost', '{ 0x87, 1 }', '{ 0x87, 0 }'),
    ('a round less', 'r + 1 < B2L_AES_ROUNDS; r++) {\n\t\t\tconst', 'r + 2 < B2L_AES_ROUNDS; r++) {\n\t\t\tconst'),
    ('every unit has the first one\'s number', 'b2l_xts_unit(x, false, unit++', 'b2l_xts_unit(x, false, unit'),
    ('the number is not added again', '^ k[B2L_AES_ROUNDS] ^ t##n);\n#define B2L_XTS_UNLAST', '^ k[B2L_AES_ROUNDS]);\n#define B2L_XTS_UNLAST'),
)


def build(folder, broken=None, more=()):
    text = (DEV / 'b2l_xts.h').read_text(encoding='utf-8')
    if broken:
        assert text.count(broken[1]) == 1, broken[0]
        text = text.replace(broken[1], broken[2])
    text = re.sub(r'#include "\.\./\.\./(\S+)"', lambda m: '#include "%s"' % (ROOT / 'xnu-overlay' / m[1]).as_posix(), text)
    Path(folder, 'b2l_xts.h').write_text(text, encoding='utf-8')
    Path(folder, 'xts.c').write_text(DRIVER, encoding='utf-8')
    program = str(Path(folder, 'xts'))
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Wno-unused-function', *(more or ('-O1', '-g', '-fsanitize=address,undefined')),
                    '-I', str(folder), str(Path(folder, 'xts.c')), '-o', program], check=True)
    return program


def main():
    with tempfile.TemporaryDirectory() as folder:
        if sys.argv[1:] == ['speed']:
            import time
            program = build(folder, more=('-O2',))
            begin = time.time()
            subprocess.run([program, 'speed'], check=False)
            print('1 GiB sealed in %.2f s here' % (time.time() - begin))
            return
        print(subprocess.run([build(folder)], check=True, capture_output=True, text=True).stdout.strip())
        for broken in BROKEN:
            r = subprocess.run([build(folder, broken)], capture_output=True, text=True)
            assert r.returncode == 1 and r.stdout, 'not found out: ' + broken[0]
            print('broken, %s: found (%s)' % (broken[0], r.stdout.strip()))


if __name__ == '__main__':
    main()
