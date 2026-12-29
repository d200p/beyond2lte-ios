#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""What a pipeline says of its functions' arguments (userspace/b2l_reflection.h, round 152).

VFX, which draws Weather, asks each pipeline for its reflection at every draw and got none. The table is in the library already.
Here: libraries made by hand, whole, cut at every length and with bytes changed at random, each in memory of just its size; the
arguments that a pipeline's constants leave out; and, where there is one, a library of iOS's own (B2L_METALLIB=file, never in
this repository).
"""
import os
from pathlib import Path
import random
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "b2l_reflection.h"
static uint32_t rd(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
/* the ids in the function's list of arguments, as Metal walks to it; -1: damaged */
static int arguments(const uint8_t *b, size_t n, uint32_t *ids, unsigned most) {
	bool good = n >= 8; const size_t root = good ? rd(b) : 0;
	const size_t nodes = b2l_reflection_to(b, n, b2l_reflection_at(b, n, root, 1, &good), &good);
	const size_t f = b2l_reflection_to(b, n, good && nodes <= n - 8 ? nodes + 4 : 0, &good);
	const size_t e = b2l_reflection_to(b, n, b2l_reflection_at(b, n, f, 1, &good), &good);
	const size_t a = b2l_reflection_to(b, n, b2l_reflection_at(b, n, e, 2, &good), &good);
	if (!good || rd(b + a) > most || rd(b + a) > (n - a - 4) / 4) return -1;
	for (uint32_t i = 0; i < rd(b + a); i++) ids[i] = rd(b + a + 4 + 4 * i);
	return (int)rd(b + a);
}
static uint8_t *load(const char *path, size_t *n) {
	FILE *f = fopen(path, "rb"); assert(f); uint8_t *b = malloc(80u << 20); *n = fread(b, 1, 80u << 20, f); fclose(f); return b;
}
static uint8_t *just(const uint8_t *b, size_t n) { uint8_t *c = malloc(n ? n : 1); memcpy(c, b, n); return c; }
static unsigned seed = 7; static unsigned rnd(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

int main(int argc, char **argv) {
	size_t n; uint8_t *lib = load(argv[1], &n); uint32_t ids[1024], less[1024];
	const bool made_up = argc > 2 && !strcmp(argv[2], "made");
	const uint32_t count = rd(lib + (size_t)b2l_reflection_number(lib + 0x18, 8)); const uint8_t *at = lib + (size_t)b2l_reflection_number(lib + 0x18, 8) + 4;
	unsigned found = 0, listed = 0;
	for (uint32_t i = 0; i < count; at += rd(at), i++) {
		size_t l; const char *name = (const char *)b2l_reflection_field(at + 4, at + rd(at), "NAME", &l); assert(name && name[l - 1] == 0);
		const struct b2l_reflection r = b2l_reflection_find(lib, n, name);
		if (made_up && !strcmp(name, "bare")) { assert(r.bytes == NULL); continue; }
		assert(r.bytes != NULL && ((r.bytes - lib) & 15) == 0 && r.bytes + r.length <= lib + n && !memcmp(r.bytes + 4, "AIRR", 4)); found++;
		uint8_t *t = just(r.bytes, r.length); const int all = arguments(t, r.length, ids, 1024);
		if (all < 0) { free(t); continue; }     /* a visible function: another kind of entry */
		listed++;
		/* nothing off; another number than it has; every third off; all off */
		uint32_t off[8] = { 0 }; if (all <= 256) {
			assert(b2l_reflection_without(t, r.length, off, (uint32_t)all) && !memcmp(t, r.bytes, r.length));
			assert(!b2l_reflection_without(t, r.length, off, (uint32_t)all + 1) && !memcmp(t, r.bytes, r.length));
			for (int k = 0; k < all; k += 3) off[k / 32] |= 1u << (k % 32);
			assert(b2l_reflection_without(t, r.length, off, (uint32_t)all)); int kept = arguments(t, r.length, less, 1024), want = 0;
			for (int k = 0; k < all; k++) if (k % 3) { assert(less[want] == ids[k]); want++; }
			assert(kept == want); memset(off, 255, sizeof off);
			assert(b2l_reflection_without(t, r.length, off, (uint32_t)kept) && arguments(t, r.length, less, 1024) == 0);
		}
		free(t);
	}
	assert(b2l_reflection_find(lib, n, "no such function").bytes == NULL && b2l_reflection_find(lib, n, "").bytes == NULL && b2l_reflection_find(NULL, 0, "x").bytes == NULL);
	uint8_t head[B2L_REFLECTION_HEAD]; b2l_reflection_head(head, 0x12345);
	assert(b2l_reflection_number(head, 8) == 0x8ef13c710ull && b2l_reflection_number(head + 0x20, 8) == 80 && b2l_reflection_number(head + 0x28, 8) == 0x12345 &&
	    b2l_reflection_number(head + 0x30, 8) == 80 && b2l_reflection_number(head + 0x38, 8) == 0x12345 && b2l_reflection_number(head + 0x18, 8) == 0 && b2l_reflection_number(head + 0x48, 8) == 0);
	if (made_up) {
		/* cut anywhere, and with bytes that are not what they were: never outside */
		for (size_t cut = 0; cut < n; cut++) { uint8_t *c = just(lib, cut); const struct b2l_reflection r = b2l_reflection_find(c, cut, "second"); assert(r.bytes == NULL || r.bytes + r.length <= c + cut); free(c); }
		const struct b2l_reflection whole = b2l_reflection_find(lib, n, "second"); unsigned refused = 0; const int all = arguments(whole.bytes, whole.length, ids, 1024);
		for (unsigned k = 0; k < 200000; k++) {
			uint8_t *c = just(lib, n); for (unsigned j = 0; j <= k % 3; j++) c[rnd() % n] = (uint8_t)(rnd() & 1 ? 255 : rnd());
			const struct b2l_reflection r = b2l_reflection_find(c, n, "second"); assert(r.bytes == NULL || (r.bytes >= c && r.bytes + r.length <= c + n)); free(c);
			const size_t m = k % 5 ? whole.length : rnd() % (whole.length + 1); uint8_t *t = just(whole.bytes, m);
			for (unsigned j = 0; j <= k % 3 && m; j++) t[rnd() % m] = (uint8_t)(rnd() & 1 ? 255 : rnd());
			uint32_t off[8] = { 0x55555555 }; refused += !b2l_reflection_without(t, m, off, (uint32_t)all); free(t);
		}
		assert(refused > 20000);
		/* the functions' hashes: as written, one each; with constants another; without one something of its own */
		uint64_t none[4] = { 0 }, given[4] = { 0 }, other[4] = { 0 }; uint8_t h[32], k[32], want[32];
		b2l_function_hash(lib, n, "second", none, h); for (int i = 0; i < 32; i++) want[i] = (uint8_t)(i * 7 + 1); assert(!memcmp(h, want, 32));
		b2l_function_hash(lib, n, "sec", none, k); assert(memcmp(h, k, 32));
		b2l_function_hash_mix(given, "\1\0\0", 3); b2l_function_hash_mix(other, "\1\0\1", 3); assert(memcmp(given, other, 32) && memcmp(given, none, 32));
		b2l_function_hash(lib, n, "second", given, k); assert(memcmp(h, k, 32)); b2l_function_hash(lib, n, "second", other, h); assert(memcmp(h, k, 32));
		b2l_function_hash(lib, n, "last", none, h); uint64_t own[4] = { 0 }; b2l_function_hash_mix(own, "last", 4); b2l_function_hash_mix(own, &n, sizeof n); assert(!memcmp(h, own, 32));     /* its field is too short */
		b2l_function_hash(lib, n, "bare", none, h); b2l_function_hash(lib, n, "none such", none, k); assert(memcmp(h, k, 32) && memcmp(h, none, 32) && memcmp(k, none, 32));
		for (size_t cut = 0; cut < n; cut += 3) { uint8_t *c = just(lib, cut); b2l_function_hash(c, cut, "second", none, h); free(c); }
	}
	printf("%u functions, %u with their table, %u with a list of arguments\n", count, found, listed);
	return 0;
}
'''


def table(name, arguments, rng):
    """a FlatBuffer as the compiler's: the root's field 1 the nodes, node 0 the function, its field 1 {0: name, 1: returns, 2: arguments}"""
    b = bytearray(struct.pack('<I4s', 0, b'AIRR'))
    def put(data, align=4):
        while len(b) % align:
            b.append(0)
        at = len(b)
        b.extend(data)
        return at
    def tab(fields, most):
        vt = put(struct.pack('<HH', 4 + 2 * most, 4 + 4 * len(fields)) + bytes(2 * most), 2)
        at = put(bytes(4 + 4 * len(fields)))
        struct.pack_into('<i', b, at, at - vt)
        where = {}
        for k, f in enumerate(fields):
            struct.pack_into('<H', b, vt + 4 + 2 * f, 4 + 4 * k)
            where[f] = at + 4 + 4 * k
        return at, where
    def point(slot, to):
        struct.pack_into('<I', b, slot, to - slot)
    root, fields = tab([1, 5], 6)
    struct.pack_into('<I', b, 0, root)
    count = 1 + 2 + arguments
    nodes = put(struct.pack('<I', count) + bytes(4 * count))
    point(fields[1], nodes)
    for i in range(count):
        node, f = tab([0, 1], 2)
        b[f[0]] = 3 if i == 0 else rng.randrange(1, 16)
        point(nodes + 4 + 4 * i, node)
        inner, g = tab([0, 1, 2] if i == 0 else [3], 3 if i == 0 else 5)
        point(f[1], inner)
        if i == 0:
            text = name.encode() + b'\0'
            point(g[0], put(struct.pack('<I', len(text) - 1) + text))
            point(g[1], put(struct.pack('<III', 2, 1, 2)))
            point(g[2], put(struct.pack('<I', arguments) + b''.join(struct.pack('<I', 3 + k) for k in range(arguments))))
    return bytes(b)


def library(functions):
    rng = random.Random(3)
    field = lambda tag, value: tag + struct.pack('<H', len(value)) + value
    entries, sizes = [], []
    head = 0x58
    # the section's places first: each table begins at 16 bytes of the file
    def build(section, offsets):
        listed = b''
        for (name, arguments), at in zip(functions, offsets):
            e = field(b'NAME', name.encode() + b'\0') + field(b'TYPE', b'\0') + field(b'OFFT', bytes(24)) + field(b'MDSZ', struct.pack('<Q', 1))
            if name != 'bare':
                e += field(b'HASH', bytes((i * 7 + functions.index((name, arguments))) % 256 for i in range(8 if name == 'last' else 32)))
            if arguments is not None:
                e += field(b'RFLT', struct.pack('<Q', at))
            e += b'ENDT'
            listed += struct.pack('<I', 4 + len(e)) + e
        return struct.pack('<I', len(functions)) + listed + field(b'HDYN', bytes(16)) + field(b'RLST', struct.pack('<QQ', section, 0)) + b'ENDT'
    section = head + len(build(0, [0] * len(functions))) + 5
    body, offsets = struct.pack('<I', len(functions)), []
    for name, arguments in functions:
        offsets.append(len(body))
        if arguments is None:
            continue
        t = table(name, arguments, rng)
        pad = -(section + len(body) + 12) % 16
        body += struct.pack('<I', 12 + pad + len(t)) + b'RBUF' + struct.pack('<I', pad + len(t)) + bytes(pad) + t
    lists = build(section, offsets)
    at = lists.index(b'RLST') + 6
    lists = lists[:at] + struct.pack('<QQ', section, len(body)) + lists[at + 16:]
    whole = bytes(head) + lists + bytes(5) + body
    whole = b'MTLB' + bytes(12) + struct.pack('<QQQ', len(whole), head, len(lists)) + whole[0x28:]
    return whole


with tempfile.TemporaryDirectory() as directory:
    d = Path(directory)
    (d / 't.c').write_text(PROGRAM, encoding='utf-8', newline='\n')
    header = (ROOT / 'userspace/b2l_reflection.h').read_text(encoding='utf-8')
    made = d / 'made.metallib'
    made.write_bytes(library([('first', 0), ('second', 21), ('sec', 3), ('bare', None), ('last', 256), ('many', 300)]))

    def run(text, files):
        (d / 'b2l_reflection.h').write_text(text, encoding='utf-8', newline='\n')
        subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return [subprocess.run([str(d / 't'), *f], capture_output=True, text=True) for f in files]

    r = run(header, [[str(made), 'made']] + ([[os.environ['B2L_METALLIB']]] if os.environ.get('B2L_METALLIB') else []))
    for x in r:
        assert x.returncode == 0, x.stdout + x.stderr
        print(x.stdout.strip())
    broken = [
        ('value[named] == 0', 'true'),                                          # "sec" found where "second" is
        ('const uint64_t skip = -(section + mine + 12) & 15;', 'const uint64_t skip = 0;'),
        ('b + arguments + 4 + 4 * (size_t)kept++', 'b + arguments + 4 + 4 * (size_t)i + 0 * kept++'),
        ('b2l_reflection_number(b + arguments, 4) != count || ', ''),           # another list than the metadata's
        ('b2l_reflection_at(b, n, entry, 2, &good)', 'b2l_reflection_at(b, n, entry, 1, &good)'),
        ('if (vtable < 0 || vtable > (int64_t)n - 4) {', 'if (0) {'),
        ('for (unsigned at = 0x20; at <= 0x30;', 'for (unsigned at = 0x20; at <= 0x20;'),
        ('lanes[lane] ^= given[lane];', '(void)given;'),                       # one hash for every set of constants
        ('memcpy(lanes, hash, sizeof(lanes));', 'memcpy(lanes, hash, 8);'),
        ('b2l_function_hash_mix(lanes, name, strlen(name)); ', ''),
        ('held = held != NULL && length == want ? held : NULL;', 'held = held != NULL && want != 0 ? held : NULL;'),
    ]
    for old, new in broken:
        assert header.count(old) == 1, old
        assert run(header.replace(old, new), [[str(made), 'made']])[0].returncode != 0, 'not noticed: ' + old
    print('%d readers broken on purpose noticed' % len(broken))

metal = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')
for need in ('S("reflection"), (IMP)pipeline_reflection', 'S("reflection"), (IMP)compute_reflection', 'b2l_reflection_head(block, r.length);',
             'reflected_free(&s->reflected);', 'S("bitCodeHash"), (IMP)function_bitcode_hash, "r^{?=[32C]}@:"'):
    assert need in metal, need
print('PASS: reflection')
