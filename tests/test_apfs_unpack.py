#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 153: the driver's unpacking of compressed files (xnu-overlay/bsd/miscfs/apfs/apfs_unpack.c), on this computer.

LZFSE is packed here, by a packer of the test's own that the Python unpacker (scripts/data-volume/unpack.py, held to Apple's
on a Mac) must be able to read too; LZVN step by step; on a Mac, Apple's own packing of every kind besides.
B2L_APFS_PROGRAMS names a folder with the program built already (unpacktest.exe), where there is no compiler as cc.
B2L_APFS_PIECES: a file of pieces of one's own to add, as the program reads them.
"""
import ctypes
import importlib.util
import os
from pathlib import Path
import random
import shlex
import struct
import subprocess
import sys
import tempfile
import zlib

ROOT = Path(__file__).resolve().parent.parent
DRIVER = ROOT / 'xnu-overlay/bsd/miscfs/apfs'


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, ROOT / path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


u = module('unpack', 'scripts/data-volume/unpack.py')
rng = random.Random(153)


# ---------------------------------------------------------------- LZFSE, packed

class Coder:
    """The symbols of one table, last first, into the bits a decoder takes from the end back."""
    def __init__(self, count, symbols, extra=None, base=None):
        seen = [0] * (len(base) if base else 256)
        for s in symbols:
            seen[s] += 1
        if not symbols:
            seen[0] = 1
        total = sum(seen)
        self.often = [max(1, n * count // total) if n else 0 for n in seen]
        while sum(self.often) != count:         # (every state is somebody's)
            most = max(range(len(seen)), key=lambda s: self.often[s])
            self.often[most] += 1 if sum(self.often) < count else -1
        self.where, self.state = {}, 0
        for at, (bits, one, step, *_b) in enumerate(u.states(count, self.often, extra, base)):
            own = one if extra else 0
            symbol = base.index(_b[0]) if base else one
            self.where.setdefault(symbol, []).append((step, bits - own, at))

    def put(self, symbol, extra, own):
        """What the decoder must read to find SYMBOL and go on to the state there is now: (bits, how many)."""
        for step, bits, at in self.where[symbol]:
            if step <= self.state < step + (1 << bits):
                x = (self.state - step) << own | extra
                self.state = at
                return x, bits + own
        raise AssertionError('no state leads there')


class Bits:
    def __init__(self):
        self.held, self.n = 0, 0

    def add(self, x, n):
        self.held |= x << self.n
        self.n += n

    def out(self):
        length = (self.n + 7) // 8
        return self.held.to_bytes(length, 'little'), self.n - length * 8


def symbol_of(value, base):
    s = max(i for i, b in enumerate(base) if b <= value)
    return s, value - base[s]


def steps_of(d):
    """D as (bytes as they are, how many again, from how far)."""
    seen, at, start, out, far = {}, 0, 0, [], 0
    while at < len(d):
        key, n = d[at:at + 4], 0
        back = seen.get(key)
        seen[key] = at
        if back is not None and len(key) == 4 and at - back <= u.D_BASE[-1]:
            while n < 2000 and at + n < len(d) and d[back + n] == d[at + n]:
                n += 1
        if n < 4:
            at += 1
            if at - start == 300:
                out.append((d[start:at], 0, 0))
                start = at
            continue
        out.append((d[start:at], n, at - back))
        at = start = at + n
    out.append((d[start:], 0, 0))
    return out


def lzfse_block(d, old):
    steps = steps_of(d)
    plain = b''.join(s[0] for s in steps)
    plain += bytes(-len(plain) % 4)
    assert len(plain) <= 40000 and len(steps) <= 10000
    how, far = [], 0
    for take, again, back in steps:
        code = 0 if again == 0 or back == far else back         # (0: as far as the last time)
        far = back or far
        how.append([symbol_of(len(take), u.L_BASE), symbol_of(again, u.M_BASE), symbol_of(code, u.D_BASE)])
    coders = [Coder(64, [h[0][0] for h in how], u.L_EXTRA, u.L_BASE), Coder(64, [h[1][0] for h in how], u.M_EXTRA, u.M_BASE),
              Coder(256, [h[2][0] for h in how], u.D_EXTRA, u.D_BASE)]
    literal = Coder(1024, plain)
    four, bits = [0] * 4, Bits()
    for i in range(len(plain) - 1, -1, -1):
        literal.state = four[i & 3]
        bits.add(*literal.put(plain[i], 0, 0))
        four[i & 3] = literal.state
    literal_bytes, literal_spare = bits.out()
    bits = Bits()
    for h in reversed(how):
        for c, (s, x), extra in reversed(list(zip(coders, h, (u.L_EXTRA, u.M_EXTRA, u.D_EXTRA)))):
            bits.add(*c.put(s, x, extra[s]))
    step_bytes, step_spare = bits.out()
    often = [f for c in coders for f in c.often] + literal.often
    ls, ms, ds = [c.state for c in coders]
    if old:
        return b'bvx1' + struct.pack('<IIIIIIi4HiHHH', len(d), len(literal_bytes) + len(step_bytes), len(plain), len(how), len(literal_bytes),
                                     len(step_bytes), literal_spare, *four, step_spare, ls, ms, ds) + struct.pack('<360H', *often) + \
            bytes(2) + literal_bytes + step_bytes
    bits = Bits()
    for f in often:
        if f < 8:
            i = u.VALUE.index(f)
            bits.add(i & ((1 << u.WIDTH[i]) - 1), u.WIDTH[i])
        else:
            bits.add(*((7 | (f - 8) << 4, 8) if f < 24 else (15 | (f - 24) << 4, 14)))
    table, _spare = bits.out()
    a = len(plain) | len(literal_bytes) << 20 | len(how) << 40 | (literal_spare + 7) << 60
    b = sum(x << 10 * i for i, x in enumerate(four)) | len(step_bytes) << 40 | (step_spare + 7) << 60
    c = 32 + len(table) | ls << 32 | ms << 42 | ds << 52
    return b'bvx2' + struct.pack('<IQQQ', len(d), a, b, c) + table + literal_bytes + step_bytes


def lzfse(d, old=False):
    """In blocks of their own (nothing again from before a block, which is allowed, and one after another of each sort)."""
    out = b''
    for i in range(0, len(d), 30000):
        out += lzfse_block(d[i:i + 30000], old)
    return out + b'bvx$'


# ---------------------------------------------------------------- the pieces

def pieces():
    t = module('test_unpack', 'tests/test_unpack.py')           # (LZVN's steps by hand)
    text = b''.join(p.read_bytes() for p in sorted((ROOT / 'docs').glob('*.md')))[:200000]
    some = [text[i:i + 65536] for i in range(0, len(text), 65536)] + [b'again and again ' * 4096, bytes(65536), b'a', b'ab' * 40,
            rng.randbytes(3000) + text[:9000], bytes(rng.choices(range(40), [1 / (i + 1) for i in range(40)], k=65536)), text[:700]]
    for d in some:
        for old in (False, True):
            packed = lzfse(d, old)
            assert u.lzfse(packed) == d
            yield 12 - old, packed, d
        yield 3, zlib.compress(d), d
        yield 4, zlib.compress(d, 1), d
        for kind, mark in ((3, 0xff), (4, 0xff), (7, 6), (8, 6), (9, 0xcc), (10, 0xff), (11, 0xff), (12, 0xff), (13, 0xff), (14, 0xff)):
            yield kind, bytes([mark]) + d, d
        yield 1, d, d
        yield 9, d, d
        yield 13, b'ZBM\x09' + (len(d) % 65536 + 6).to_bytes(3, 'little') + (len(d) % 65536).to_bytes(3, 'little') + d[:len(d) % 65536] + \
            b'\x06\0\0\0\0\0', d[:len(d) % 65536]
    for size in (1, 7, 300, 5000, 65536):
        for _ in range(12):
            packed, plain = t.steps(size)
            yield 7, packed, plain
            yield 11, b'bvx-\x06\0\0\0little' + b'bvxn' + struct.pack('<II', len(plain), len(packed)) + packed + b'bvx$', b'little' + plain


def apple():
    """Apple's own packing, on a Mac."""
    try:
        encode = ctypes.CDLL('/usr/lib/libcompression.dylib').compression_encode_buffer
    except OSError as e:
        print('APPLE: no libcompression here: %s' % e)
        return
    encode.restype, encode.argtypes = ctypes.c_size_t, [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_size_t, ctypes.c_void_p, ctypes.c_int]
    d = b''.join(p.read_bytes() for p in sorted((ROOT / 'docs').glob('*.md')))[:400000] + Path(sys.executable).resolve().read_bytes()[:400000]
    for kind, number in ((8, 0x900), (12, 0x801), (14, 0x702)):
        for i in range(0, len(d), 65536):
            p = d[i:i + 65536]
            out = ctypes.create_string_buffer(len(p) + 4096)
            n = encode(out, len(out), p, len(p), None, number)
            if n:
                yield kind, out.raw[:n], p


def build(folder):
    if os.environ.get('B2L_APFS_PROGRAMS'):
        return os.path.join(os.environ['B2L_APFS_PROGRAMS'], 'unpacktest.exe')
    cc = shlex.split(os.environ.get('CC', 'cc'))
    shim = Path(folder, 'shim')
    (shim / 'x86').mkdir(parents=True)
    for name in ('adler32_impl.h', 'decompress_impl.h', 'cpu_features.h'):
        (shim / 'x86' / name).write_text('/* none here */\n')
    flags = ['-std=gnu11', '-O2', '-g', '-w', '-I', str(shim), '-I', str(DRIVER)]
    sanitize = ['-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-fno-omit-frame-pointer']
    objects = []
    for name in ('unpack', 'zbitmap', 'deflate'):
        objects.append(os.path.join(folder, name + '.o'))
        subprocess.run(cc + flags + (sanitize if name != 'deflate' else []) + ['-c', str(DRIVER / ('apfs_%s.c' % name)), '-o', objects[-1]], check=True)
    program = os.path.join(folder, 'unpacktest')
    subprocess.run(cc + flags + sanitize + [str(ROOT / 'tests/apfs_unpack_test.c')] + objects + ['-o', program], check=True)
    return program


def main():
    with tempfile.TemporaryDirectory() as folder:
        listed = os.path.join(folder, 'pieces')
        with open(listed, 'wb') as f:
            def put(kind, packed, plain, good=1):
                f.write(struct.pack('<IIII', kind, len(plain), len(packed), good) + packed + plain)

            for kind, packed, plain in pieces():
                put(kind, packed, plain)
                if len(plain) > 1 and kind != 9:        # (of kind 9 the byte in front may not be there)
                    put(kind, packed, plain + b'!', 0)          # (a byte more asked for than it gives)
            for kind, packed, plain in apple() if sys.platform == 'darwin' else ():
                put(kind, packed, plain)
            for kind, bad in ((5, b'xx'), (2, b'xx'), (15, b'xx'), (6, b'xx'), (3, b''), (12, b'bvx'), (12, b'nothing at all'), (7, b'\x70' + bytes(9)),
                              (7, b'\x08\x09abcd'), (7, b'\xe5ab'), (13, b'ZBM\x09'), (13, b'xxx\x09' + bytes(20))):
                put(kind, bad, b'?????', 0)
            if os.environ.get('B2L_APFS_PIECES'):
                f.write(Path(os.environ['B2L_APFS_PIECES']).read_bytes())
        r = subprocess.run([build(folder), listed, '200'], capture_output=True, text=True)
        assert r.returncode == 0, (r.returncode, r.stdout, r.stderr[-3000:])
        print('unpacking in the driver: %s: passed' % r.stdout.strip())


if __name__ == '__main__':
    main()
