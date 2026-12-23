#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the satellite receiver's baseband software into the kernel's slot of a private BOOT image.

The kernel carries an empty slot (xnu-overlay/bsd/dev/ssp/b2l_gnss_slot.h): 16
bytes of magic, a count, a length, four pieces, a SHA-256 and 64 KiB. This fills
it with the pieces the vendor's own satellite program loads into the baseband of
the BCM47752 at every start. They are in that program and nowhere else: on the
phone it is /vendor/bin/hw/gpsd. The table that names them (baseband address,
pointer, size) is found by its two addresses, 0x5fdf0 and 0x78000, the pointers
through the program's relocations. Nothing else in the image changes, and the
image is the same size. Without it, and without the boot argument b2l_gnss=1,
there is no satellite positioning, as before.

The result holds vendor firmware: write it outside the repository, never upload
it. No phone I/O is done here.

  python3 scripts/attach-gnss-esw.py --gpsd /private/gpsd --check
  python3 scripts/attach-gnss-esw.py --boot boot-private.img --gpsd /private/gpsd --output /private/boot-private-gnss.img
"""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import sys

MAGIC = b"B2L-GNSS-ESW-SL1"
CAP = 64 * 1024
PIECES = 4
HEADER = 16 + 4 + 4 + PIECES * 12 + 32
VECTORS, VECTORS_BYTES, CODE, FLAGS = 0x5FDF0, 528, 0x78000, 0x5FFF0
CODE_LEAST, CODE_MOST = 4096, 48 * 1024
# The twelve bytes at 0x5fff0 as the vectors have them, and as the loader writes them last (keep the overlay, start it).
FLAGS_IN_VECTORS = bytes(8) + bytes((0, 0, 0, 1))
FLAGS_LAST = bytes((0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 1))
RELATIVE = 1027                 # R_AARCH64_RELATIVE


class Elf:
    """The vendor's program: what is where, and the pointers its loader would write."""

    def __init__(self, data):
        self.data = data
        if data[:6] != b"\x7fELF\x02\x01" or struct.unpack_from("<H", data, 18)[0] != 183:
            raise ValueError("not a 64-bit ARM program (/vendor/bin/hw/gpsd is wanted)")
        phoff, = struct.unpack_from("<Q", data, 32)
        phentsize, phnum = struct.unpack_from("<HH", data, 54)
        self.loads, dynamic = [], None
        for i in range(phnum):
            kind, _, offset, vaddr, _, filesz, _, _ = struct.unpack_from("<IIQQQQQQ", data, phoff + i * phentsize)
            if kind == 1:
                self.loads.append((vaddr, offset, filesz))
            elif kind == 2:
                dynamic = (offset, filesz)
        self.pointers = {}
        if dynamic:
            tags = {}
            for at in range(dynamic[0], dynamic[0] + dynamic[1] - 15, 16):
                tag, value = struct.unpack_from("<QQ", data, at)
                if tag == 0:
                    break
                tags[tag] = value
            self._relocations(tags)

    def offset(self, vaddr, size):
        for start, offset, filesz in self.loads:
            if start <= vaddr and vaddr + size <= start + filesz:
                return offset + vaddr - start
        return None

    def _part(self, address, size):
        at = self.offset(address, size)
        if at is None:
            raise ValueError("relocations outside the file")
        return self.data[at:at + size]

    def _relocations(self, tags):
        if 7 in tags and 8 in tags:                             # DT_RELA, DT_RELASZ
            part = self._part(tags[7], tags[8])
            for at in range(0, len(part) - 23, 24):
                where, info, addend = struct.unpack_from("<QQQ", part, at)
                if info & 0xFFFFFFFF == RELATIVE:
                    self.pointers[where] = addend
        for table, size in ((36, 35), (0x6FFFE000, 0x6FFFE001)):        # DT_RELR and Android's first numbers for it
            if table in tags and size in tags:
                self._relr(self._part(tags[table], tags[size]))
        if 0x60000011 in tags and 0x60000012 in tags:           # DT_ANDROID_RELA
            self._packed(self._part(tags[0x60000011], tags[0x60000012]))

    def _relr(self, part):
        where = 0
        for (entry,) in struct.iter_unpack("<Q", part[:len(part) // 8 * 8]):
            if entry & 1 == 0:
                self._in_place(entry)
                where = entry + 8
            else:
                for bit in range(63):
                    if entry >> (bit + 1) & 1:
                        self._in_place(where + 8 * bit)
                where += 63 * 8

    def _in_place(self, vaddr):
        at = self.offset(vaddr, 8)
        if at is not None:
            self.pointers[vaddr] = struct.unpack_from("<Q", self.data, at)[0]

    def _packed(self, part):
        if part[:4] != b"APS2":
            raise ValueError("packed relocations of an unknown kind")
        at = 4

        def number():
            nonlocal at
            value = shift = 0
            while True:
                byte = part[at]
                at += 1
                value |= (byte & 0x7F) << shift
                shift += 7
                if not byte & 0x80:
                    return value - (1 << shift) if byte & 0x40 else value

        left, where, addend, info, step = number(), number(), 0, 0, 0
        while left > 0:
            count, flags = number(), number()
            if count <= 0:
                raise ValueError("packed relocations are damaged")
            if flags & 2:
                step = number()
            if flags & 1:
                info = number()
            if flags & 8 and flags & 4:
                addend += number()
            elif not flags & 8:
                addend = 0
            for _ in range(count):
                where += step if flags & 2 else number()
                if not flags & 1:
                    info = number()
                if flags & 8 and not flags & 4:
                    addend += number()
                if info & 0xFFFFFFFF == RELATIVE:
                    self.pointers[where] = addend
            left -= count

    def pointer(self, offset):
        """The pointer at a file offset, as it is once the program is loaded."""
        for start, base, filesz in self.loads:
            if base <= offset < base + filesz:
                vaddr = start + offset - base
                if vaddr in self.pointers:
                    return self.pointers[vaddr]
        return struct.unpack_from("<Q", self.data, offset)[0]


def pieces(program):
    """[(baseband address, bytes)] out of the vendor's satellite program."""
    elf, found = Elf(program), set()
    if b"4775_B0" not in program:
        raise ValueError("not a satellite program for the BCM4775/47752 (no 4775_B0 in it)")
    for hit in re.finditer(re.escape(struct.pack("<II", VECTORS, 0)), program):
        at = hit.start()
        if at % 8 or at + 48 > len(program):
            continue
        size, second, _, code_size = (struct.unpack_from("<I", program, at + o)[0] for o in (16, 24, 28, 40))
        if size != VECTORS_BYTES or second != CODE or not CODE_LEAST <= code_size <= CODE_MOST or code_size % 4:
            continue
        a, b = elf.offset(elf.pointer(at + 8), size), elf.offset(elf.pointer(at + 32), code_size)
        if a is None or b is None:
            continue
        found.add((program[a:a + size], program[b:b + code_size]))
    if len(found) != 1:
        raise ValueError("the table of the baseband's software is not in it" if not found
                         else "more than one version of the baseband's software in it")
    vectors, code = found.pop()
    if vectors[FLAGS - VECTORS:FLAGS - VECTORS + 12] != FLAGS_IN_VECTORS or not any(vectors[:64]) or not any(code[:64]):
        raise ValueError("what the table points at is not the baseband's software")
    if FLAGS_LAST not in program:
        raise ValueError("the loader's last word is not in it: another loader than the one this follows")
    return [(VECTORS, vectors), (CODE, code), (FLAGS, FLAGS_LAST)]


def find_slot(image):
    """The offset of the one empty slot; a filled one or none is an error."""
    found, at = [], image.find(MAGIC)
    while at >= 0:
        found.append(at)
        at = image.find(MAGIC, at + 1)
    empty = [a for a in found if a + HEADER + CAP <= len(image) and not any(image[a + 16:a + HEADER + CAP])]
    if len(empty) != 1:
        if found and not empty:
            raise ValueError("the image's satellite slot is already filled")
        raise ValueError("the image has no satellite slot (an older kernel?)" if not found else "more than one empty satellite slot")
    return empty[0]


def attach(image, parts):
    data, table = b"", b""
    for address, part in parts:
        table += struct.pack("<III", address, len(data), len(part))
        data += part
    if len(parts) > PIECES or len(data) > CAP:
        raise ValueError("larger than the slot")
    at = find_slot(image)
    out = bytearray(image)
    head = struct.pack("<II", len(parts), len(data)) + table.ljust(PIECES * 12, b"\0") + hashlib.sha256(data).digest()
    out[at + 16:at + HEADER] = head
    out[at + HEADER:at + HEADER + len(data)] = data
    return bytes(out), at


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--gpsd", type=Path, required=True, help="the owner's own copy of the phone's /vendor/bin/hw/gpsd")
    p.add_argument("--check", action="store_true", help="only look whether the pieces are in it")
    p.add_argument("--boot", type=Path, help="BOOT image (with or without the other attachments)")
    p.add_argument("--output", type=Path, help="private output image (must not exist)")
    a = p.parse_args()
    if not a.check and (a.boot is None or a.output is None):
        p.error("--boot and --output, or --check")
    if a.output is not None and a.output.exists():
        raise SystemExit("the output exists")
    try:
        parts = pieces(a.gpsd.read_bytes())
        print("the baseband's software: " + ", ".join(f"{len(d)} bytes for {address:05x}" for address, d in parts))
        if a.check:
            return 0
        image, at = attach(a.boot.read_bytes(), parts)
    except (ValueError, struct.error, IndexError) as error:
        raise SystemExit(f"attach-gnss-esw: {error}")
    a.output.write_bytes(image)
    print(f"satellite slot at file offset {at}: filled; image size unchanged ({len(image)} bytes), "
          f"sha256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
