#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""CoreImage draws with the processor when a program asks for "a context" and says no more (docs/what-remains.md, the empty icons).

-[CIContext initWithOptions:] looks for a GPU. A program that is not shown the Metal device gets no context at all, nil, and says nothing;
one that is shown it gets a context that cannot draw: CoreImage makes its programs out of a graph of functions
(newLibraryWithDescriptor: with an MTLStitchedLibraryDescriptor), which the translator does not do. Every iPhone has the third way too,
the processor, with every built-in filter written for it: widgets always take it, and so does whoever asks for it (the option
"software_renderer" at 2, as CoreUI does for its own context). The jump to it, "is this a widget?", is made to be always taken.

Seen first in Settings: CoreUI draws a symbol that is less than 32 pixels wide or high twice as large and makes it smaller with
CIAppleSmithGossettScale in such a context. Battery and SOS are low, the lock and Bluetooth are narrow: the four empty icons.

A context asked for with a device or a queue of its own (contextWithMTLDevice:) is not touched.

  fix-coreimage.py CACHE       says what would change in the cache of iOS in that folder (reads only)

`plan()` gives the pages, as fix-jcvt.py's; writing them on the phone is the owner's own tool's work.
"""
import importlib.util
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
IMAGE = '/System/Library/Frameworks/CoreImage.framework/CoreImage'
PAGE = 4096
IS_WIDGET, IS_TWO, SAID_TWO = 0x37000009, 0x7100091F, 0x54000000        # tbnz w9, #0, X; cmp w8, #2; b.eq X


def places(code):
    """[(byte offset, the jump as it is, the jump always taken)]: the two jumps to the same place, with the comparison between them."""
    out, words = [], struct.unpack(f'<{len(code) // 4}I', code[:len(code) // 4 * 4])
    at = -1
    while (at := code.find(struct.pack('<I', IS_TWO), at + 1)) >= 0:
        i = at // 4
        if at % 4 or not 0 < i < len(words) - 1:
            continue
        first, second = words[i - 1], words[i + 1]
        if first & 0xFFF8001F != IS_WIDGET or second & 0xFF00001F != SAID_TWO:
            continue
        far, near = first >> 5 & 0x3FFF, second >> 5 & 0x7FFFF
        if far == near + 2 and far < 0x2000:                            # both ahead, to one and the same instruction
            out.append((at - 4, first, 0x14000000 | far))
    return out


def plan(folder):
    spec = importlib.util.spec_from_file_location('fix_jcvt', os.path.join(HERE, 'fix-jcvt.py'))
    jcvt = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(jcvt)
    cache, found = jcvt.Cache(folder), []
    for segment, section, address, size in cache.sections(cache.images[IMAGE]):
        if (segment, section) == ('__TEXT', '__text'):
            found += [(address + at, old, new) for at, old, new in places(cache.read(address, size))]
    if len(found) != 1:
        raise SystemExit(f'CoreImage: {len(found)} places instead of one: nothing to be changed')
    address, old, new = found[0]
    path, off, prot = cache.where(address)
    if not prot & 4:
        raise SystemExit('CoreImage: that is not code')
    return [(os.path.basename(path), off // PAGE * PAGE, [(off % PAGE, old, new)])], {'CoreImage': hex(address)}


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    pages, said = plan(sys.argv[1])
    print(said, f'{len(pages)} pages,', sum(len(w) for _, _, w in pages), 'words')
