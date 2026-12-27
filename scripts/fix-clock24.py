#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""iOS's mach_absolute_time counts as the kernel does: 24 000 000 a second out of a counter of 26 000 000 (docs/clock.md).

The function has three ways, and the kernel says which (a byte of the common page): the counter as every ARMv8 processor has it, the one
of ARMv8.6 that needs no barrier, and Apple's own. This processor has the first alone, so the words of the other two are free: here they
become the first way with the counter times 12 / 13, by the same sum as the kernel's (osfmk/arm64/b2l_clock24.h). A kernel that counts 26 000 000
says the first way and never comes here; one that counts 24 000 000 says the second.

Without this the phone works as well: the processor does not know the second way's instruction, and the kernel answers in its place, at an
exception each. dyld has a copy of the function, which is changed too.

  fix-clock24.py CACHE       says what would change in the cache of iOS in that folder (reads only)

`plan()` gives the pages, as fix-jcvt.py's; writing them on the phone is the owner's own tool's work.
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
IMAGES = ('/usr/lib/system/libsystem_kernel.dylib', '/usr/lib/dyld')
PAGE = 4096
SHARE = 0xEC4EC4EC4EC4EC4F                      # 2^64 * 12 / 13, rounded up
OFFSET, AGAIN = 0xF9400061, [0xF9400062, 0xEB02003F, 0x54FFFF81]        # ldr x1, [x3]; ldr x2, [x3]; cmp x1, x2; b.ne to the first
END = [0x8B010000, 0xD65F03C0]                  # add x0, x0, x1; ret
COUNTER, IN_ORDER, APPLES = 0xD53BE040, 0xD53BE0C0, 0xD53CFAC0          # mrs x0, ...


def old():
    """The two ways this processor does not have, one after the other."""
    return [w for counter in (IN_ORDER, APPLES) for w in [OFFSET, counter] + AGAIN + END]


def new():
    share = [(0xD2800000 if not i else 0xF2800000) | i << 21 | (SHARE >> 16 * i & 0xFFFF) << 5 | 2 for i in range(4)]
    words = [0xD5033FDF,                        # isb: the counter is not read before what comes before it
             OFFSET, COUNTER] + AGAIN + share + [
             0x9BC27C00] + END                  # umulh x0, x0, x2
    return words + old()[len(words):]


def plan(folder):
    spec = importlib.util.spec_from_file_location('fix_jcvt', os.path.join(HERE, 'fix-jcvt.py'))
    jcvt = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(jcvt)
    cache = jcvt.Cache(folder)
    was, now, pages, said = old(), new(), {}, {}
    for image in IMAGES:
        found = []
        for segment, section, address, size in cache.sections(cache.images[image]):
            if (segment, section) == ('__TEXT', '__text'):
                code, at = cache.read(address, size), -1
                while (at := code.find(struct.pack(f'<{len(was)}I', *was), at + 1)) >= 0:
                    if at % 4 == 0:
                        found.append(address + at)
        if len(found) != 1:
            raise SystemExit(f'{image}: {len(found)} places instead of one: nothing to be changed')
        said[os.path.basename(image)] = hex(found[0])
        for i, (o, n) in enumerate(zip(was, now)):
            if o != n:
                path, off, prot = cache.where(found[0] + 4 * i)
                if not prot & 4:
                    raise SystemExit(f'{image}: that is not code')
                pages.setdefault((os.path.basename(path), off // PAGE * PAGE), []).append((off % PAGE, o, n))
    return [(name, off, words) for (name, off), words in sorted(pages.items())], said


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    pages, said = plan(sys.argv[1])
    print(said, f'{len(pages)} pages,', sum(len(w) for _, _, w in pages), 'words')
