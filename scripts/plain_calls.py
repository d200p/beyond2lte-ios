#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Pointer-authenticated calls of our own iOS libraries made plain, before they are signed.

The linker writes every call that leaves an arm64e library as a stub that ends in
`braa x16, x17`, whatever -fno-ptrauth-calls says: that option is for the calls the
compiler makes. The Exynos has no pointer authentication, so each one trapped into the
kernel, which did it by hand. Boot 123: 270,000 to 390,000 a second, about a microsecond
each, nearly all from the Metal plug-in and from Mesa calling malloc, memcpy, the locks
and objc_msgSend.

The same table as common/cache/b2l_cache_core.c (b2l_nc_native), which did this for the
shared cache (docs/arm64e-precompile.md); tests/test_plain_calls.py compares the two.
Pointers are never signed on this phone, so the target is in the register as it is.

Usage: plain_calls.py LIBRARY      (macOS: rewritten in place and signed ad hoc)
"""
import pathlib
import struct
import subprocess
import sys

MH_MAGIC_64 = 0xFEEDFACF
CPU_ARM64, SUBTYPE_ARM64E = 0x0100000C, 2
LC_SEGMENT_64 = 0x19
S_ATTR_PURE_INSTRUCTIONS = 0x80000000
VM_PROT_EXECUTE = 4
NOP = 0xD503201F


def native(word):
    """What the Exynos runs in place of one instruction it does not have; None: nothing to
    change. The hint forms (pacibsp) are no-ops there as they are; LDRAA and PACGA are not made
    by the compiler for these libraries and stay the kernel's."""
    rn = word >> 5 & 31
    if word in (0xD65F0BFF, 0xD65F0FFF):                                # retaa, retab
        return 0xD65F03C0
    for signed, plain in ((0xD71F0800, 0xD61F0000), (0xD73F0800, 0xD63F0000)):
        if word & 0xFFFFF800 == signed:                                 # braa, brab; blraa, blrab
            return plain | rn << 5 if rn != 31 else None
        if word & 0xFFFFF81F == (signed & ~0x01000000 | 0x1F):          # with a zero modifier
            return plain | rn << 5 if rn != 31 else None
    if word & 0xFFFFE000 == 0xDAC10000 or word & 0xFFFFE3E0 == 0xDAC123E0:  # pacia ... autdb, paciza ... autdzb
        return NOP
    if word & 0xFFFFFBE0 == 0xDAC143E0:                                 # xpaci, xpacd
        return NOP
    if word & 0x3FFFFC00 == 0x38BFC000:                                 # ldapr, by its size
        return word & 0xC0000000 | 0x08DFFC00 | word & 0x3FF
    return None


def code_sections(data):
    """(offset, bytes) of every section of instructions in a thin arm64e Mach-O."""
    magic, cpu, sub, _, count, size = struct.unpack_from('<6I', data, 0)
    if magic != MH_MAGIC_64 or cpu != CPU_ARM64 or sub & 0xFFFFFF != SUBTYPE_ARM64E:
        raise SystemExit('not a thin arm64e Mach-O')
    at, end, found = 32, 32 + size, []
    for _ in range(count):
        command, length = struct.unpack_from('<II', data, at)
        if length < 8 or at + length > end:
            raise SystemExit('a load command ends outside the header')
        if command == LC_SEGMENT_64:
            protection, sections = struct.unpack_from('<II', data, at + 60)
            for i in range(sections if protection & VM_PROT_EXECUTE else 0):
                s = at + 72 + 80 * i
                length_s, offset = struct.unpack_from('<QI', data, s + 40)
                if struct.unpack_from('<I', data, s + 64)[0] & S_ATTR_PURE_INSTRUCTIONS:
                    if offset % 4 or length_s % 4 or offset + length_s > len(data):
                        raise SystemExit('a section of instructions is outside the file')
                    found.append((offset, length_s))
        at += length
    return found


def convert(data):
    """The library with its calls plain, and how many instructions changed."""
    out, changed = bytearray(data), 0
    for offset, length in code_sections(data):
        for i, word in enumerate(struct.unpack_from('<%dI' % (length // 4), data, offset)):
            plain = native(word)
            if plain is not None:
                struct.pack_into('<I', out, offset + 4 * i, plain)
                changed += 1
    return bytes(out), changed


def convert_and_sign(path):
    path = pathlib.Path(path)
    data, changed = convert(path.read_bytes())
    path.write_bytes(data)
    subprocess.run(['/usr/bin/codesign', '--force', '--sign', '-', str(path)], check=True)
    if convert(path.read_bytes())[1] != 0:
        raise SystemExit(f'{path}: authenticated calls are left')
    print(f'{path.name}: {changed} authenticated calls made plain')
    return changed


if __name__ == '__main__':
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    convert_and_sign(sys.argv[1])
