#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""b2l_code_crypto.h against the vectors of the standards, and against Python's own where it has one."""
from pathlib import Path
import hashlib
import hmac
import random
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'

DRIVER = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_code_crypto.h"

static uint8_t arg[8][4096];
static size_t len[8];

/* a number in tens or sixteens, or two digits of it */
static uint32_t
number(const char *s, uint32_t base, unsigned most)
{
	uint32_t v = 0;

	for (; *s && most; s++, most--) {
		v = v * base + (uint32_t)(*s <= '9' ? *s - '0' : *s - 'a' + 10);
	}
	return v;
}

static void
show(const uint8_t *p, size_t n)
{
	static char line[2 * 4200 + 1];

	for (size_t i = 0; i < n; i++) {
		line[2 * i] = "0123456789abcdef"[p[i] >> 4];
		line[2 * i + 1] = "0123456789abcdef"[p[i] & 15];
	}
	line[2 * n] = 0;
	printf("%s\n", line);
}

static int asked;
static bool
three_times(void *ctx)
{
	(void)ctx;
	return ++asked <= 3;
}

int
main(int argc, char **argv)
{
	uint8_t out[4200];
	struct b2l_aes k;

	for (int i = 2; i < argc && i < 10; i++) {
		len[i - 2] = strlen(argv[i]) / 2;
		for (size_t j = 0; j < len[i - 2]; j++) {
			arg[i - 2][j] = (uint8_t)number(argv[i] + 2 * j, 16, 2);
		}
	}
	switch (argv[1][0]) {
	case 's': {
		struct b2l_sha256 c;

		b2l_sha256_begin(&c);
		b2l_sha256_add(&c, arg[0], len[0]);
		b2l_sha256_add(&c, arg[1], len[1]);
		b2l_sha256_end(&c, out);
		show(out, 32);
		break;
	}
	case 'h':
		b2l_hmac(arg[0], len[0], arg[1], len[1], arg[2], len[2], out);
		show(out, 32);
		break;
	case 'k': {
		char what[64] = { 0 };

		memcpy(what, arg[2], len[2]);
		b2l_hkdf(arg[0], len[0], arg[1], len[1], what, out);
		show(out, 32);
		break;
	}
	case 'b': {
		struct b2l_blake2b c;

		b2l_blake2b_begin(&c, number(argv[3], 16, 8));
		b2l_blake2b_add(&c, arg[0], len[0]);
		const uint32_t n = c.out;
		b2l_blake2b_end(&c, out);
		show(out, n);
		break;
	}
	case 'e':
	case 'd':
		b2l_aes_key(&k, arg[0]);
		(argv[1][0] == 'e' ? b2l_aes_encrypt : b2l_aes_decrypt)(&k, arg[1], out);
		show(out, 16);
		break;
	case 'w':
		b2l_aes_key(&k, arg[0]);
		b2l_aes_wrap(&k, arg[1], arg[2], len[2], out);
		show(out, len[2] + 8);
		/* in place too */
		memcpy(out, arg[2], len[2]);
		b2l_aes_wrap(&k, arg[1], out, len[2], out);
		show(out, len[2] + 8);
		break;
	case 'u': {
		b2l_aes_key(&k, arg[0]);
		const bool good = b2l_aes_unwrap(&k, arg[1], arg[2], len[2] - 8, out);
		printf("%d\n", good);
		show(out, len[2] - 8);
		break;
	}
	case 'g':
	case 'o': {
		uint8_t tag[16];

		b2l_gcm(arg[0], arg[1], arg[2], len[2], argv[1][0] == 'o', tag);
		show(arg[2], len[2]);
		show(tag, 16);
		break;
	}
	case 'a': {
		/* password salt secret extra, then kib passes lanes out stop */
		const uint32_t kib = number(argv[6], 10, 9);
		const struct b2l_argon p = { arg[0], arg[1], arg[2], arg[3], (uint32_t)len[0], (uint32_t)len[1], (uint32_t)len[2], (uint32_t)len[3],
			kib, number(argv[7], 10, 9), number(argv[8], 10, 9), number(argv[9], 10, 9) };
		uint64_t *memory = malloc((size_t)(kib + B2L_ARGON_WORK) * B2L_ARGON_BLOCK), left = 0;
		const bool stop = argv[10][0] == '1';

		if (memory == 0) {
			return 1;
		}
		memset(memory, 0x5a, (size_t)(kib + B2L_ARGON_WORK) * B2L_ARGON_BLOCK);
		const bool made = b2l_argon2id(&p, memory, out, stop ? three_times : 0, 0);
		if (made || stop) {
			for (size_t i = 0; i < (size_t)(kib + B2L_ARGON_WORK) * 128; i++) {
				left |= memory[i];
			}
		}
		free(memory);
		printf("%d %d\n", made, left != 0);
		show(out, made ? p.out : 0);
		break;
	}
	}
	return 0;
}
'''


def build(work, change=None):
    header = (ARM / 'b2l_code_crypto.h').read_text()
    if change:
        assert header.count(change[0]) >= 1, change[0]
        header = header.replace(change[0], change[1], 1)
    (work / 'b2l_code_crypto.h').write_text(header)
    (work / 'driver.c').write_text(DRIVER)
    subprocess.run(['clang', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                    '-I' + str(work), str(work / 'driver.c'), '-o', str(work / 'driver')], check=True)

    def run(what, *args):
        done = subprocess.run([str(work / 'driver'), what] + [a.hex() if isinstance(a, bytes) else str(a) for a in args],
                              check=True, capture_output=True, text=True).stdout
        return done.splitlines()
    return run


# ---- a second AES-256-GCM, slow and plain, for the nonce of 16 bytes no published vector has ----

def gf(a, b):
    r = 0
    while b:
        if b & 1:
            r ^= a
        a = a << 1 ^ (0x11b if a & 0x80 else 0)
        b >>= 1
    return r


def make_sbox():
    box = []
    for x in range(256):
        i = next((y for y in range(256) if gf(x, y) == 1), 0)
        s = 0x63
        for n in range(5):
            s ^= (i << n | i >> 8 - n) & 0xff
        box.append(s)
    return box


SBOX = make_sbox()


def aes(key, block):
    w = [list(key[4 * i:4 * i + 4]) for i in range(8)]
    power = 1
    for i in range(8, 60):
        t = list(w[i - 1])
        if i % 8 == 0:
            t = [SBOX[x] for x in t[1:] + t[:1]]
            t[0] ^= power
            power = gf(power, 2)
        elif i % 8 == 4:
            t = [SBOX[x] for x in t]
        w.append([a ^ b for a, b in zip(w[i - 8], t)])
    s = [a ^ b for a, b in zip(block, sum(w[:4], []))]
    for r in range(1, 15):
        s = [SBOX[x] for x in s]
        s = [s[(i + 4 * (i % 4)) % 16] for i in range(16)]
        if r != 14:
            s = [gf(s[4 * c + j], 2) ^ gf(s[4 * c + (j + 1) % 4], 3) ^ s[4 * c + (j + 2) % 4] ^ s[4 * c + (j + 3) % 4]
                 for c in range(4) for j in range(4)]
        s = [a ^ b for a, b in zip(s, sum(w[4 * r:4 * r + 4], []))]
    return bytes(s)


def ghash(h, data):
    y = 0
    h = int.from_bytes(h, 'big')
    for i in range(0, len(data), 16):
        y ^= int.from_bytes(data[i:i + 16].ljust(16, b'\0'), 'big')
        z, v = 0, h
        for bit in range(127, -1, -1):
            if y >> bit & 1:
                z ^= v
            v = v >> 1 ^ (0xe1 << 120 if v & 1 else 0)
        y = z
    return y.to_bytes(16, 'big')


def gcm(key, nonce, text):
    h = aes(key, bytes(16))
    start = nonce + b'\0\0\0\1' if len(nonce) == 12 else ghash(h, nonce.ljust(-(-len(nonce) // 16) * 16, b'\0') + bytes(8) + (8 * len(nonce)).to_bytes(8, 'big'))
    out = b''
    for i in range(0, len(text), 16):
        count = start[:12] + ((int.from_bytes(start[12:], 'big') + i // 16 + 1) & 0xffffffff).to_bytes(4, 'big')
        out += bytes(a ^ b for a, b in zip(text[i:i + 16], aes(key, count)))
    tag = ghash(h, out.ljust(-(-len(out) // 16) * 16, b'\0') + bytes(8) + (8 * len(out)).to_bytes(8, 'big'))
    return out, bytes(a ^ b for a, b in zip(tag, aes(key, start)))


def check(run):
    rnd = random.Random(176)
    some = lambda n: bytes(rnd.randrange(256) for _ in range(n))
    count = bytes(range(32))
    for n in (0, 1, 3, 55, 56, 63, 64, 65, 119, 128, 1000):
        text = some(n)
        assert run('s', text[:n // 3], text[n // 3:])[0] == hashlib.sha256(text).hexdigest(), ('sha256', n)
        key = some(n % 65)
        assert run('h', key, text[:n // 2], text[n // 2:])[0] == hmac.new(key, text, hashlib.sha256).hexdigest(), ('hmac', n)
    for n in (0, 1, 127, 128, 129, 256, 1000):
        text = some(n)
        for size in (64, 32, 5):
            assert run('b', text, '%x' % size)[0] == hashlib.blake2b(text, digest_size=size).hexdigest(), ('blake2b', n, size)
    # RFC 5869, A.1
    assert run('k', bytes(range(13)), b'\x0b' * 22, bytes(range(0xf0, 0xfa)))[0] == \
        '3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf'
    # FIPS 197, C.3
    plain, cipher = bytes.fromhex('00112233445566778899aabbccddeeff'), bytes.fromhex('8ea2b7ca516745bfeafc49904b496089')
    assert aes(count, plain) == cipher
    assert run('e', count, plain)[0] == cipher.hex() and run('d', count, cipher)[0] == plain.hex()
    for _ in range(20):
        key, block = some(32), some(16)
        assert run('e', key, block)[0] == aes(key, block).hex() and run('d', key, aes(key, block))[0] == block.hex()
    # RFC 3394, 4.6
    secret = plain + bytes(range(16))
    wrapped = bytes.fromhex('28c9f404c4b810f4cbccb35cfb87f8263f5786e2d80ed326cbc7f0e71a99f43bfb988b9b7a02dd21')
    assert run('w', count, b'\xa6' * 8, secret) == [wrapped.hex()] * 2
    assert run('u', count, b'\xa6' * 8, wrapped) == ['1', secret.hex()]
    for n in (16, 24, 40, 64):
        key, head, secret = some(32), some(8), some(n)
        done = bytes.fromhex(run('w', key, head, secret)[0])
        assert run('u', key, head, done) == ['1', secret.hex()]
        for spoil in (0, len(done) // 2, len(done) - 1):
            bad = bytearray(done)
            bad[spoil] ^= 1
            assert run('u', key, head, bytes(bad)) == ['0', '00' * n], 'a damaged key opened, or something of it is left'
        assert run('u', some(32), head, done)[0] == '0'
    # the plain one above against the GCM specification's test case 14 (AES-256, 96 bits of nonce), then ours against it
    assert gcm(bytes(32), bytes(12), bytes(16)) == (bytes.fromhex('cea7403d4d606b6e074ec5d3baf39d18'), bytes.fromhex('d0d1c8a799996bf0265b98b5d48ab919'))
    for n in (1, 4, 6, 16, 17, 64, 100):
        key, nonce, text = some(32), some(16), some(n)
        out, tag = gcm(key, nonce, text)
        assert run('g', key, nonce, text) == [out.hex(), tag.hex()], ('gcm', n)
        assert run('o', key, nonce, out) == [text.hex(), tag.hex()], ('gcm back', n)
    # RFC 9106, 5.3; then the reference program's own tests
    rfc = [b'\x01' * 32, b'\x02' * 16, b'\x03' * 8, b'\x04' * 12]
    assert run('a', *rfc, 32, 3, 4, 32, 0) == ['1 0', '0d640df58d78766c08c037a34a8b53c9d01ef0452d75b65eb52520e96b01e659']
    assert run('a', b'password', b'somesalt', b'', b'', 256, 2, 1, 32, 0) == ['1 0', '9dfeb910e80bad0311fee20f9c0e2b12c17987b4cac90c2ef54d5b3021c68bfe']
    assert run('a', b'password', b'somesalt', b'', b'', 65536, 2, 1, 32, 0) == \
        ['1 0', '09316115d5cf24ed5a15a31a3ba326e5cf32edc24702987c02b6566f61913cf7']
    assert run('a', *rfc, 32, 3, 4, 32, 1) == ['0 0', ''], 'stopped: nothing made, and nothing left in the memory'
    for bad in ((31, 3, 4), (16, 3, 4), (32, 0, 4), (32, 3, 0), (4, 1, 1)):
        assert run('a', *rfc, *bad, 32, 0)[0].startswith('0 '), bad


with tempfile.TemporaryDirectory() as temporary:
    work = Path(temporary)
    check(build(work))
    broken = [
        ('the round without its last turn', ('b2l_ror64(*b ^ *e, 63)', 'b2l_ror64(*b ^ *e, 62)')),
        ('the second half as blind as the first', ('pass == 0 && slice < 2;', 'pass == 0;')),
        ('a wrapped key whose head is not looked at', ('same = b2l_same(b, head, 8);', 'same = b2l_same(b, head, 0);')),
        ('the memory left as it was', ('((volatile uint64_t *)memory)[i] = 0;', '((volatile uint64_t *)memory)[i] |= 0;')),
        ('a cipher whose bytes stay in their rows', ('t[i] = s[(i + 4 * (i % 4)) % 16];', 't[i] = s[i];')),
    ]
    for what, change in broken:
        try:
            check(build(work, change))
        except AssertionError:
            continue
        sys.exit('NOT CAUGHT: ' + what)
print('the code\'s cryptography: SHA-256, HMAC, HKDF, BLAKE2b, AES-256, key wrap, GCM, Argon2id; %d broken ones caught: PASS' % len(broken))
