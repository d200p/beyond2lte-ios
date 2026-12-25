#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""FJCVTZS without a trap (round 157, docs/arm64e-runtime.md).

JavaScriptCore turns a double into an integer with FJCVTZS, an instruction of ARMv8.3 which these cores do not have; the
kernel makes it, at an exception each: 905 000 a second in one page of boot 167. The code of iOS's cache is on the disk,
so each of its places can jump to a few instructions of ARMv8.0 with the same result and the same flags instead.

  fix-jcvt.py CACHE       says what would change in the cache of iOS in that folder (reads only)

`plan()` gives the pages; writing them on the phone is the owner's own tool's work, as with fix-swift-clock.py. Nothing
of Apple's is in here: the words written are made by `stub()`.
"""
import glob
import os
import struct
import sys

MASK, FJCVTZS = 0xFFFFFC00, 0x1E7E0000
NAME = 'dyld_shared_cache_arm64e'
IMAGES = ('/JavaScriptCore', '/WebCore', '/WebKit', '/libwebrtc.dylib', '/WebGPU')
PAGE, WORDS = 4096, 23
EQ, VS, VC = 0, 6, 7


def branch(at, to):
    d = to - at
    if d % 4 or not -(1 << 27) <= d < 1 << 27:
        raise ValueError('too far for a branch')
    return 0x14000000 | (d >> 2) & 0x3FFFFFF


def stub(rd, rn, at, back):
    """What fjcvtzs w<rd>, d<rn> does, at `at`, going on at `back`. Everything else is as it was: a register for the
    comparison is kept under the 128 bytes below the stack pointer which belong to the function."""
    if not 0 <= rd < 31 or not 0 <= rn < 32:
        raise ValueError('registers')
    t = 30 if rn == 31 else 31
    w = [0xD10243FF,                                    # sub   sp, sp, #144
         0x3D8003E0 | t,                                # str   qT, [sp]
         0x9E780000 | rn << 5 | rd,                     # fcvtzs xD, dN          right modulo 2^32 under 2^63
         0xF100041F | rd << 5,                          # cmp   xD, #1           V: it was the smallest there is
         0xBA400801 | 1 << 16 | VC << 12 | rd << 5,     # ccmn  xD, #1, #V, vc   V: or the largest
         0x54000000 | (19 - 5) << 5 | VS,               # b.vs  slow
         0x2A0003E0 | rd << 16 | rd,                    # mov   wD, wD
         0x1E620000 | rd << 5 | t,                      # scvtf dT, wD
         0x1E602000 | rn << 16 | t << 5,                # fcmp  dT, dN           equal: nothing was lost
         0x3A5F03E0 | EQ << 12,                         # ccmn  wzr, wzr, #0, eq Z alone, or nothing
         0x3DC003E0 | t,                                # ldr   qT, [sp]
         0x910243FF,                                    # add   sp, sp, #144
         0x34000000 | 2 << 5 | rd,                      # cbz   wD, zero
         branch(at + 4 * 13, back),
         0x9E660000 | rn << 5 | rd,                     # zero: fmov xD, dN      only +0.0 is exact
         0xF100001F | rd << 5,                          # cmp   xD, #0
         0x52800000 | rd,                               # mov   wD, #0
         0x3A5F03E0 | EQ << 12,
         branch(at + 4 * 18, back),
         0x3DC003E0 | t,                                # slow: 2^63 and more: the kernel makes it, as before
         0x910243FF,
         FJCVTZS | rn << 5 | rd,
         branch(at + 4 * 22, back)]
    assert len(w) == WORDS
    return w


class Cache:
    def __init__(self, folder):
        self.maps, self.images = [], {}                 # (address, size, offset, path, protection), {name: address}
        for path in sorted(glob.glob(os.path.join(folder, NAME + '*'))):
            with open(path, 'rb') as f:
                head = f.read(0x8000)
                if not head.startswith(b'dyld_v1'):
                    continue
                at, count = struct.unpack_from('<II', head, 0x10)
                for i in range(count):
                    a, size, off, _, prot = struct.unpack_from('<QQQII', head, at + 32 * i)
                    self.maps.append((a, size, off, path, prot))
                if os.path.basename(path) != NAME:
                    continue
                at, count = struct.unpack_from('<II', head, 0x1C0)
                f.seek(at)
                table = f.read(32 * count)
                for i in range(count):
                    a, _, _, name, _ = struct.unpack_from('<QQQII', table, 32 * i)
                    f.seek(name)
                    self.images[f.read(256).split(b'\0')[0].decode()] = a

    def where(self, address, size=4):
        for a, s, off, path, prot in self.maps:
            if a <= address and address + size <= a + s:
                return path, off + address - a, prot
        raise ValueError(f'{address:#x}: in no mapping, or across two')

    def read(self, address, size):
        path, off, _ = self.where(address, size)
        with open(path, 'rb') as f:
            f.seek(off)
            return f.read(size)

    def sections(self, image):
        """[(segment, section, address, size)] of an image."""
        head = self.read(image, 32)
        count, size = struct.unpack_from('<II', head, 16)
        head += self.read(image + 32, size)
        at, out = 32, []
        for _ in range(count):
            cmd, size = struct.unpack_from('<II', head, at)
            if cmd == 0x19:
                for j in range(struct.unpack_from('<I', head, at + 64)[0]):
                    q = at + 72 + 80 * j
                    out.append((head[at + 8:at + 24].rstrip(b'\0').decode(), head[q:q + 16].rstrip(b'\0').decode(),
                                *struct.unpack_from('<QQ', head, q + 32)))
            at += size
        return out


def places(words):
    return [(k, w) for k, w in enumerate(words) if w & MASK == FJCVTZS]


def caves(cache, need):
    """[[address, bytes left]]: zeros at the end of executable mappings, in no section of any image."""
    taken = []
    for address in cache.images.values():
        taken += [(a, a + size) for _, _, a, size in cache.sections(address) if size]
    taken.sort()
    out = []
    for a, size, off, path, prot in cache.maps:
        if not prot & 4:
            continue
        with open(path, 'rb') as f:
            f.seek(off)
            data = f.read(size)
        inside = sorted(t for t in taken if a <= t[0] < a + size)
        end = a
        for lo, hi in inside + [(a + size, a + size)]:
            start = (end + 63) // 64 * 64 + 64          # not right after a function
            stop = lo // 64 * 64
            if stop - start >= need:
                left = data[start - a:stop - a]
                n = len(left) - len(left.lstrip(b'\0'))
                if n >= need:
                    out.append([start, n // 64 * 64])
            end = max(end, hi)
    return out


def plan(folder):
    """([(cache file, offset of a page, [(offset in it, old word, new word)])], what was done). The words only: the rest of a
    page on the phone is not Apple's any more (docs/arm64e-precompile.md)."""
    cache = Cache(folder)
    sites, skipped = [], 0
    for name, address in sorted(cache.images.items()):
        if not name.endswith(IMAGES):
            continue
        for segment, section, a, size in cache.sections(address):
            if (segment, section) != ('__TEXT', '__text'):
                continue
            for k, w in places(memoryview(cache.read(a, size)).cast('I')):
                if w & 31 == 31:
                    skipped += 1                        # only its flags are wanted: no register to work in
                else:
                    sites.append((a + 4 * k, w, os.path.basename(name)))
    room = caves(cache, 4096)
    change, used = {}, {}
    for at, w, image in sites:
        for cave in room:
            to = cave[0]
            if cave[1] >= 4 * WORDS and all(abs(x - at) < (1 << 27) - 4096 for x in (to, to + 4 * WORDS)):
                break
        else:
            raise SystemExit(f'no room near {at:#x}')
        change[at] = (w, branch(at, to))
        for i, x in enumerate(stub(w & 31, w >> 5 & 31, to, at + 4)):
            change[to + 4 * i] = (0, x)
        cave[0] += 4 * WORDS
        cave[1] -= 4 * WORDS
        used[image] = used.get(image, 0) + 1
    pages = {}
    for at, (old, new) in sorted(change.items()):
        path, off, prot = cache.where(at)
        if not prot & 4 or struct.unpack('<I', cache.read(at, 4))[0] != old:
            raise SystemExit(f'{at:#x} holds something else')
        pages.setdefault((os.path.basename(path), off // PAGE * PAGE), []).append((off % PAGE, old, new))
    out = [(name, off, words) for (name, off), words in sorted(pages.items())]
    return out, {'places': used, 'left to the kernel': skipped, 'pages': len(out), 'bytes of code': 4 * WORDS * len(sites)}


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    print(plan(sys.argv[1])[1])
