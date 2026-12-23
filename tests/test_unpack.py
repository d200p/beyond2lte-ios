#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 142: files kept compressed by HFS+ come out as they were (scripts/data-volume/unpack.py).

The steps of LZVN written out here, the pieces of a fork, what is damaged; on a Mac, what Apple's own libcompression
makes of data of many sorts, for LZVN, LZFSE and LZBITMAP."""
import ctypes
import importlib.util
import os
from pathlib import Path
import random
import struct
import sys
import zlib

ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location('unpack', ROOT / 'scripts/data-volume/unpack.py')
u = importlib.util.module_from_spec(spec)
spec.loader.exec_module(u)
rng = random.Random(142)


def refused(*a):
    try:
        u.contents(*a)
    except u.Bad:
        return True
    return False


def steps(size):
    """LZVN by hand: every sort of step, and what has to come out."""
    s, out, far = bytearray(), bytearray(), 0
    while len(out) < size:
        sort = rng.randrange(8)
        if sort == 0 or len(out) < 8:
            n = rng.randrange(1, 272)
            d = rng.randbytes(n)
            s += (bytes([0xe0 | n]) if n < 16 else bytes([0xe0, n - 16])) + d
            out += d
            continue
        if sort == 1:
            s += bytes([rng.choice((0x0e, 0x16))])
            continue
        take, d = 0, b''
        if sort == 2:
            if not far:
                continue
            n = rng.randrange(1, 272)
            s += bytes([0xf0 | n]) if n < 16 else bytes([0xf0, n - 16])
        elif sort == 3:                         # 14 bits
            take, n = rng.randrange(4), rng.randrange(3, 35)
            far = rng.randrange(1, min(len(out), 1 << 14))
            d = rng.randbytes(take)
            s += bytes([0xa0 | take << 3 | (n - 3) >> 2]) + struct.pack('<H', far << 2 | (n - 3) & 3) + d
        else:
            take, n = rng.randrange(4), rng.randrange(3, 11)
            if n > (10, 8, 6, 4)[take]:         # (the codes of the other steps)
                continue
            d = rng.randbytes(take)
            if sort == 4:                       # the same as before
                if not take or not far:
                    continue
                s += bytes([take << 6 | (n - 3) << 3 | 6]) + d
            elif sort == 5:                     # 16 bits
                far = rng.randrange(1, min(len(out), 1 << 16))
                s += bytes([take << 6 | (n - 3) << 3 | 7]) + struct.pack('<H', far) + d
            else:                               # 11 bits
                far = rng.randrange(1, min(len(out), 0x600))
                s += bytes([take << 6 | (n - 3) << 3 | far >> 8, far & 0xff]) + d
        out += d
        for _ in range(n):
            out.append(out[-far])
    return bytes(s) + b'\x06' + bytes(7), bytes(out)


for size in (1, 7, 300, 5000, 70000):
    for _ in range(20):
        packed, plain = steps(size)
        assert u.lzvn(packed, len(plain)) == plain
        assert u.contents(7, packed, None, len(plain)) == plain

# in pieces: where each begins and where the last ends, as HFS+ keeps kinds 8, 12 and 14
data = b'again and again ' * 20000
parts = [b'\x06' + data[i:i + 65536] for i in range(0, len(data), 65536)]


def fork_of(parts):
    at, table = 4 * (len(parts) + 1), []
    for p in parts:
        table.append(at)
        at += len(p)
    return struct.pack('<%dI' % (len(parts) + 1), *table, at) + b''.join(parts)


assert u.contents(8, b'', fork_of(parts), len(data)) == data
packed = [zlib.compress(data[i:i + 65536]) for i in range(0, len(data), 65536)]
table, at = struct.pack('<I', len(packed)), 4 + 8 * len(packed)
for p in packed:
    table, at = table + struct.pack('<II', at, len(p)), at + len(p)
true = struct.pack('>IIII', 256, 256, 0, 0).ljust(260, b'\0') + table + b''.join(packed)
assert u.contents(4, b'', true, len(data)) == data
assert u.contents(3, zlib.compress(b'little'), None, 6) == b'little' == u.contents(3, b'\xfflittle', None, 6)
assert u.contents(9, b'\xcclittle', None, 6) == b'little' == u.contents(1, b'little', None, 6)
assert u.contents(8, b'', None, 0) == b''
stored = b'bvx-' + struct.pack('<I', 6) + b'little'
small, was = steps(200)
assert u.contents(11, stored + b'bvxn' + struct.pack('<II', len(was), len(small)) + small + b'bvx$', None, 6 + len(was)) == b'little' + was

# damaged, or not known: said, never a file made up
assert refused(8, b'', fork_of(parts)[:-1], len(data)) and refused(8, b'', fork_of(parts), len(data) + 65536)
assert refused(8, b'', None, 5) and refused(4, b'', true[:300], len(data)) and refused(3, b'xx', None, 5)
assert refused(7, b'\x70' + bytes(9), None, 5) and refused(7, b'\x08\x09abcd', None, 5) and refused(7, b'\xe5ab', None, 5)
assert refused(5, b'', b'', 5) and refused(6, b'', b'', 5) and refused(15, b'x', None, 1) and refused(11, b'nothing at all', None, 5)
assert refused(13, b'ZBM\x09', None, 5) and refused(13, b'xxx\x09' + bytes(20), None, 5)
print('unpacking: LZVN step by step, pieces, damaged ones: passed')


def apple():
    """Apple's own packing, unpacked here."""
    try:
        lib = ctypes.CDLL('/usr/lib/libcompression.dylib')
    except OSError as e:
        print('APPLE: no libcompression here: %s' % e)
        return
    encode = lib.compression_encode_buffer
    encode.restype, encode.argtypes = ctypes.c_size_t, [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
    text = b''.join(p.read_bytes() for p in sorted((ROOT / 'docs').glob('*.md')))[:400000]
    program = Path(sys.executable).resolve().read_bytes()[:400000]
    some = [text, program, b'again and again ' * 20000, bytes(70000), rng.randbytes(3000) + text[:9000], b'a', b'ab' * 40, text[:700]]
    some += [bytes(rng.choices(range(40), [1 / (i + 1) for i in range(40)], k=65536))]
    for name, number, how in (('LZVN', 0x900, u.lzvn), ('LZFSE', 0x801, u.lzfse), ('LZBITMAP', 0x702, u.lzbitmap)):
        good = none = 0
        for d in some:
            for i in range(0, len(d), 65536):
                p = d[i:i + 65536]
                out = ctypes.create_string_buffer(len(p) + 4096)
                n = encode(out, len(out), p, len(p), None, number)
                if not n:
                    none += 1
                    continue
                assert how(out.raw[:n], len(p)) == p, (name, len(p))
                good += 1
        print('APPLE: %s: %d pieces packed by libcompression came out the same, %d it did not pack' % (name, good, none))


if sys.platform == 'darwin':
    apple()
