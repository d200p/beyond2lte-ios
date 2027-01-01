#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""objc_msgSend never jumps to a method's address of zero (round 180, docs/arm64e-runtime.md).

A class keeps the methods it was asked for lately as pairs, {address, name}, in a table that is read without a lock. The Objective-C runtime writes
a pair with one STP and reads it with one LDP, and counts on nobody seeing half of it: so it is with Apple's processors, and with any that has
FEAT_LSE2 (ARMv8.4). These cores are ARMv8.2, and promise it for eight bytes, not for sixteen: another processor may find the name there and the
address still zero, and jumps to zero. Two of 161 crash reports were that, in programs with nothing else in common.

A pair goes from {0, 0} to what it will be and never changes again, so half a pair is {address, 0}, which is "not here" and right already, or
{0, name}. For the second, the first of the two instructions which made the key of the address's signature (there are no signatures here) becomes
"if the address is zero, go the way of a name that is not in the table": that one takes the runtime's lock and finds the method.

  fix-objc-cache.py CACHE       says what would change in the cache of iOS in that folder (reads only)

`plan()` gives the pages, as fix-jcvt.py's; writing them on the phone is the owner's own tool's work.
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
IMAGES = '/usr/lib/objc/libobjcMsgSend'         # ... .dylib, 1.dylib, 2.dylib: a copy near each part of the cache
PAGE = 4096
PAIR = [0xA8FF25B1, 0xEB01013F]                 # ldp x17, x9, [x13], #-16; cmp x9, x1
ELSE, MISS = 0x54000001, 0xB4000009             # b.ne Y (past the hit); Y: cbz x9, the slow way
KEY = [0xCA01014A, 0xCA10014A]                  # the hit: eor x10, x10, x1; eor x10, x10, x16
ZERO = 0xB4000011                               # cbz x17, the slow way


def signed(n, bits):
    return n - (1 << bits) if n >> (bits - 1) else n


def places(words):
    """[(index, the word as it is, the word that asks)] of the hits that go on to the address; the one that gives it back (the runtime's own
    question, cache_getImp) asks already, and begins otherwise."""
    out = []
    for i in range(len(words) - 5):
        if list(words[i:i + 2]) != PAIR or words[i + 2] & 0xFF00001F != ELSE or list(words[i + 3:i + 5]) != KEY:
            continue
        past = i + 2 + signed(words[i + 2] >> 5 & 0x7FFFF, 19)
        if not i + 5 < past < len(words) or words[past] & 0xFF00001F != MISS:
            continue
        slow = past + signed(words[past] >> 5 & 0x7FFFF, 19)
        out.append((i + 3, words[i + 3], ZERO | (slow - (i + 3) & 0x7FFFF) << 5))
    return out


def plan(folder):
    spec = importlib.util.spec_from_file_location('fix_jcvt', os.path.join(HERE, 'fix-jcvt.py'))
    jcvt = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(jcvt)
    cache, pages, copies = jcvt.Cache(folder), {}, 0
    for image in sorted(i for i in cache.images if i.startswith(IMAGES)):
        found = []
        for segment, section, address, size in cache.sections(cache.images[image]):
            if (segment, section) == ('__TEXT', '__text'):
                code = cache.read(address, size)
                found += [(address + 4 * i, o, n) for i, o, n in places(struct.unpack(f'<{size // 4}I', code[:size // 4 * 4]))]
        if len(found) != 4:                     # objc_msgSend, objc_msgLookup and the two for a class's parent
            raise SystemExit(f'{image}: {len(found)} places instead of four: nothing to be changed')
        copies += 1
        for address, o, n in found:
            path, off, prot = cache.where(address)
            if not prot & 4:
                raise SystemExit(f'{image}: that is not code')
            pages.setdefault((os.path.basename(path), off // PAGE * PAGE), []).append((off % PAGE, o, n))
    if not copies:
        raise SystemExit('no objc_msgSend: nothing to be changed')
    return [(name, off, words) for (name, off), words in sorted(pages.items())], {'copies of objc_msgSend': copies}


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    pages, said = plan(sys.argv[1])
    print(said, f'{len(pages)} pages,', sum(len(w) for _, _, w in pages), 'words')
