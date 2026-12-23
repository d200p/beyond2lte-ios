#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The contents of a file HFS+ or APFS keeps compressed (com.apple.decmpfs), whichever way it was done.

  contents(kind, inline, fork, size): the file's bytes, from the bytes after the attribute's 16 of head, or the
  resource fork. By kind: 1 and 9 as they are, 3 and 4 zlib, 7 and 8 LZVN, 10 as they are in pieces, 11 and 12 LZFSE,
  13 and 14 LZBITMAP; the odd ones in the attribute, the even ones in the fork, in pieces of 64 KiB.

Written from what the formats are, not from anybody's code: LZFSE and LZVN from Apple's published description, LZBITMAP
from what libzbitmap (Ernesto A. Fernandez) and apple-compressions (retrowave3) found out.
"""
import struct
import zlib

PIECE = 65536


class Bad(Exception):
    pass


# ---------------------------------------------------------------- LZVN

def lzvn(d, size):
    """Each step: some bytes taken as they are, then some of those already out again, at a distance."""
    out, p, far = bytearray(), 0, 0
    while len(out) < size:
        op = d[p]
        high = op >> 4
        if op == 0x06:                          # the end
            break
        if op in (0x0e, 0x16):                  # nothing
            p += 1
            continue
        if high == 0xf:                         # again only, at the same distance
            take, p = 0, p + 1
            again = op & 15
            if not again:
                again, p = d[p] + 16, p + 1
        elif high == 0xe:                       # as they are only
            take, again, p = op & 15, 0, p + 1
            if not take:
                take, p = d[p] + 16, p + 1
        elif 0xa <= high <= 0xb:                # a distance of 14 bits
            w = d[p + 1] | d[p + 2] << 8
            take, again, far, p = op >> 3 & 3, ((op & 7) << 2 | w & 3) + 3, w >> 2, p + 3
        elif high in (7, 0xd):
            raise Bad('LZVN: step %#x' % op)
        else:
            take, again = op >> 6, (op >> 3 & 7) + 3
            if op & 7 == 7:                     # of 16 bits
                far, p = d[p + 1] | d[p + 2] << 8, p + 3
            elif op & 7 == 6:                   # the same as before
                if not take:
                    raise Bad('LZVN: step %#x' % op)
                p += 1
            else:                               # of 11 bits
                far, p = (op & 7) << 8 | d[p + 1], p + 2
        out += d[p:p + take]
        p += take
        if again:
            if not 0 < far <= len(out):
                raise Bad('LZVN: %d back, of %d' % (far, len(out)))
            copy(out, far, again)
    return bytes(out[:size])


def copy(out, far, n):
    if far >= n:
        at = len(out) - far
        out += out[at:at + n]
    else:
        out += (bytes(out[-far:]) * (n // far + 1))[:n]


# ---------------------------------------------------------------- LZFSE

L_EXTRA = [0] * 16 + [2, 3, 5, 8]
L_BASE = list(range(16)) + [16, 20, 28, 60]
M_EXTRA = [0] * 16 + [3, 5, 8, 11]
M_BASE = list(range(16)) + [16, 24, 56, 312]
D_EXTRA = [e for e in range(16) for _ in range(4)]
D_BASE = [0]
for _e in D_EXTRA[:-1]:
    D_BASE.append(D_BASE[-1] + (1 << _e))
WIDTH = [2, 3, 2, 5, 2, 3, 2, 8, 2, 3, 2, 5, 2, 3, 2, 14] * 2
VALUE = [0, 2, 1, 4, 0, 3, 1, -1, 0, 2, 1, 5, 0, 3, 1, -1, 0, 2, 1, 6, 0, 3, 1, -1, 0, 2, 1, 7, 0, 3, 1, -1]


def states(count, often, extra=None, base=None):
    """What each state of a decoder stands for: (bits to read, symbol, next) or, of a value, (bits, its own, next, base)."""
    t = []
    for symbol, f in enumerate(often):
        if not f:
            continue
        k = count.bit_length() - f.bit_length()
        first = ((2 * count) >> k) - f
        for j in range(f):
            bits, step = (k, ((f + j) << k) - count) if j < first else (k - 1, (j - first) << (k - 1))
            t.append((bits, symbol, step) if extra is None else (bits + extra[symbol], extra[symbol], step, base[symbol]))
    if len(t) > count:
        raise Bad('LZFSE: a table of %d states, of %d' % (len(t), count))
    return t


class Backwards:
    """Bits read from the end of a piece towards its beginning."""
    def __init__(self, d, start, end, spare):
        self.d, self.left = d[start:end] + bytes(8), (end - start) * 8 + spare
        if self.left < 0 or (self.d[self.left >> 3] >> (self.left & 7) if spare else 0):
            raise Bad('LZFSE: bits past the end')

    def take(self, n):                          # (23 at the most: a distance's state and its own bits)
        self.left -= n
        if self.left < 0:
            raise Bad('LZFSE: no more bits')
        at = self.left >> 3
        return int.from_bytes(self.d[at:at + 4], 'little') >> (self.left & 7) & ((1 << n) - 1)


def lzfse(d, _size=None):
    out, o = bytearray(), 0
    while True:
        magic = d[o:o + 4]
        if magic == b'bvx$':
            return bytes(out)
        n_raw = struct.unpack_from('<I', d, o + 4)[0]
        if magic == b'bvx-':
            out += d[o + 8:o + 8 + n_raw]
            o += 8 + n_raw
            continue
        if magic == b'bvxn':
            n = struct.unpack_from('<I', d, o + 8)[0]
            out += lzvn(d[o + 12:o + 12 + n], n_raw)
            o += 12 + n
            continue
        if magic == b'bvx2':
            a, b, c = struct.unpack_from('<QQQ', d, o + 8)
            literals, literal_bytes, matches, literal_spare = a & 0xfffff, a >> 20 & 0xfffff, a >> 40 & 0xfffff, (a >> 60 & 7) - 7
            four, match_bytes, match_spare = [b >> 10 * i & 0x3ff for i in range(4)], b >> 40 & 0xfffff, (b >> 60 & 7) - 7
            head, ls, ms, ds = c & 0xffffffff, c >> 32 & 0x3ff, c >> 42 & 0x3ff, c >> 52 & 0x3ff
            often, held = [], int.from_bytes(d[o + 32:o + head], 'little')
            for _ in range(360):
                n = WIDTH[held & 31]
                often.append(8 + (held >> 4 & 15) if n == 8 else 24 + (held >> 4 & 0x3ff) if n == 14 else VALUE[held & 31])
                held >>= n
        elif magic == b'bvx1':
            (_payload, literals, matches, literal_bytes, match_bytes, literal_spare, s0, s1, s2, s3, match_spare, ls, ms, ds) = \
                struct.unpack_from('<IIIIIi4HiHHH', d, o + 8)
            four, head = [s0, s1, s2, s3], 772
            often = struct.unpack_from('<360H', d, o + 50)
        else:
            raise Bad('LZFSE: a block %r' % bytes(magic))
        lt, mt = states(64, often[:20], L_EXTRA, L_BASE), states(64, often[20:40], M_EXTRA, M_BASE)
        dt, bt = states(256, often[40:104], D_EXTRA, D_BASE), states(1024, often[104:])
        p = o + head
        bits, plain = Backwards(d, p, p + literal_bytes, literal_spare), bytearray()
        for _ in range(0, literals, 4):
            for j in range(4):
                n, symbol, step = bt[four[j]]
                four[j] = step + bits.take(n)
                plain.append(symbol)
        p += literal_bytes
        bits, used, far, start = Backwards(d, p, p + match_bytes, match_spare), 0, 0, len(out)

        def value(t, state):
            n, own, step, base = t[state]
            x = bits.take(n)
            return base + (x & ((1 << own) - 1)), step + (x >> own)

        for _ in range(matches):
            take, ls = value(lt, ls)
            again, ms = value(mt, ms)
            new, ds = value(dt, ds)
            far = new or far
            out += plain[used:used + take]
            used += take
            if again:
                if not 0 < far <= len(out):
                    raise Bad('LZFSE: %d back, of %d' % (far, len(out)))
                copy(out, far, again)
        if len(out) - start != n_raw:
            raise Bad('LZFSE: %d bytes came out, of %d' % (len(out) - start, n_raw))
        o = p + match_bytes


# ---------------------------------------------------------------- LZBITMAP

def lzbitmap(src, _size=None):
    three = lambda o: src[o] | src[o + 1] << 8 | src[o + 2] << 16
    v = src[3]
    if src[:3] != b'ZBM' or not v & 8 or v > 15:
        raise Bad('not an LZBITMAP stream')
    p, out = 4, bytearray()
    while True:
        ln, dl = three(p), three(p + 3)
        if ln < 6:
            raise Bad('LZBITMAP: a block of %d bytes' % ln)
        if ln == dl + 6:                        # as it is, or the end
            if not dl:
                return bytes(out)
            out += src[p + 6:p + ln]
            p += ln
            continue
        end = p + ln
        m1, m2, m3, data = p + three(p + 6), p + three(p + 9), p + three(p + 12), p + 15
        bits = int.from_bytes(src[end - 17:end], 'little')
        table = [None] * 3 + [(bits >> 10 * i & 0xff, bits >> (10 * i + 8) & 3) for i in range(13)]
        want, groups = len(out) + dl, (dl + 7) >> 3
        half = [n for b in src[m3:end - 17] for n in (b & 15, b >> 4)]
        if v & 4:
            codes = half[:groups]
        else:
            codes, i = [], 0
            while len(codes) < groups:
                code, again, i = half[i], 1, i + 1
                if groups - len(codes) > 1 and i < len(half) and half[i] == 15:
                    again, n, i = 4, 15, i + 1
                    while n == 15:
                        n, i = half[i], i + 1
                        again += n
                codes.extend([code] * again)
            del codes[groups:]
        far = 8
        for code in codes:
            if code > 2:
                here, how = table[code]
            else:
                here, how, m2 = src[m2], code, m2 + 1
            if how == 1:
                far, m1 = src[m1], m1 + 1
            elif how == 2:
                far, m1 = src[m1] | src[m1 + 1] << 8, m1 + 2
            for i in range(min(8, want - len(out))):
                if here >> i & 1:
                    out.append(src[data])
                    data += 1
                else:
                    out.append(out[-far] if 0 < far <= len(out) else 0)
        p = end


# ---------------------------------------------------------------- a file

def inflate(d, _size=None):
    return zlib.decompress(d)


def plain(d, size):
    return d[:size]


# kind: how, and the first byte that says "as it is, from the next byte"
HOW = {3: (inflate, 0xff), 7: (lzvn, 0x06), 9: (plain, 0xcc), 11: (lzfse, 0xff), 13: (lzbitmap, 0xff)}


def piece(how, d, size):
    unpack, as_is = how
    d = bytes(d[1:1 + size]) if d[:1] == bytes([as_is]) and unpack is not plain else unpack(bytes(d), size)
    if len(d) != size:
        raise Bad('%d bytes came out, of %d' % (len(d), size))
    return d


def contents(kind, inline, fork, size):
    if not size:
        return b''
    if kind == 1 or kind == 9:
        return piece(HOW[9], inline if len(inline) == size else inline[1:], size)
    try:
        if kind in HOW:
            return piece(HOW[kind], inline, size)
        if kind - 1 not in HOW or fork is None:
            raise Bad('kind %d%s' % (kind, '' if kind - 1 in HOW else ' is not known'))
        count = (size + PIECE - 1) // PIECE
        if kind in (4, 10) and struct.unpack_from('>I', fork, 0)[0] == 256:     # a true resource fork
            base = 260
            if struct.unpack_from('<I', fork, base)[0] != count:
                raise Bad('%d pieces, of %d' % (struct.unpack_from('<I', fork, base)[0], count))
            places = [struct.unpack_from('<II', fork, base + 4 + 8 * i) for i in range(count)]
        else:                                                                   # where each piece begins, and the end
            base, at = 0, struct.unpack_from('<%dI' % (count + 1), fork, 0)
            places = [(a, b - a) for a, b in zip(at, at[1:])]
        out = []
        for i, (at, n) in enumerate(places):
            if n <= 0 or base + at + n > len(fork):
                raise Bad('piece %d is not in the fork' % i)
            out.append(piece(HOW[kind - 1], fork[base + at:base + at + n], min(PIECE, size - i * PIECE)))
        return b''.join(out)
    except (IndexError, struct.error, zlib.error) as e:
        raise Bad('damaged: %s' % e)
