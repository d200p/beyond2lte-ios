#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the camera sensors' register tables into the kernel's slot of a private BOOT image.

The kernel carries an empty slot (xnu-overlay/bsd/dev/camera/b2l_cam_slot.h): 16
bytes of magic, a length, a number of tables, a SHA-256 and 64 KiB. This fills
it with the tables of the Galaxy S10's four camera sensors, taken from the
phone's own original kernel (the boot.img of the owner's backup), so that
bsd/dev/b2l_camera.c can start them. Without it iOS's camera shows the test
pattern, as before.

How the tables are found. Samsung's kernel has them as arrays of 32-bit words in
threes, {register, value, bytes}, with three markers in the register's place
(burst address, burst data, a pause). First every long run of such threes in the
image is found by that shape alone. In the runs each table is looked for by the
registers it begins with and its length, checked for what it must say (a mode's
table: the picture's size, four lanes, a frame rate its own clock tree gives)
and at last by its SHA-256, so that a table cut one entry short or another
version's is never written to a sensor. Only hashes and counts are printed.

The result holds the vendor's data: write it outside the repository, never
upload it. No phone I/O is done here.

  python3 scripts/attach-camera-tables.py --check /private/backup/boot.img
  python3 scripts/attach-camera-tables.py --boot boot-wifi-bt-mfc-shub.img \\
      --kernel /private/backup/boot.img --output /private/boot-wifi-bt-mfc-shub-cam.img
"""
import argparse
from array import array
import hashlib
from pathlib import Path
import struct
import sys
import zlib

MAGIC = b"B2L-CAM-TAB-SLT1"
CAP = 64 * 1024
HEADER = 16 + 4 + 4 + 32
BURST_AT, BURST_DATA, PAUSE = 0xF0000001, 0xF0000002, 0xF0000003
PATCH, GLOBAL, MODE, WHOLE = 0, 1, 2, 3       # WHOLE: the mode with every pixel (round 153)
WIDE, FRONT, ULTRA_WIDE, TELE = 1, 2, 3, 4      # hakios.camera.h's numbers
SHORTEST_RUN = 40                               # entries; the shortest table wanted has 53

# sensor, name, kind, words, the first registers, SHA-256 (Samsung's G973FXXUHHXJ1 kernel; the same in every
# 9820 kernel whose sensor sources are the same)
TABLES = (
    (WIDE, "S5K2L4", PATCH, 6027, (0x6028, 0x602A, 0x6F12, 0x64FE),
     "f02e051046fde12d2cab30b961864eb6fac872d5645204a663d327e15611681e"),
    (WIDE, "S5K2L4", GLOBAL, 1416, (0xFCFC, 0x6000, 0x6214, 0x6218),
     "674f7129a0ae109a49a4616e72bcfee63f7951dc327857c1e656247ce3ea933e"),
    (WIDE, "S5K2L4", MODE, 642, (0xFCFC, 0x6000, 0x6214, 0x6218),
     "81ef31900a7a7f68571aa4320542e18f9afab008f20694e98f2b272091b93836"),
    (WIDE, "S5K2L4", WHOLE, 882, (0xFCFC, 0x6000, 0x6214, 0x6218),
     "145989b2b0d5f7e5e03721e0136484fbcc2fc6a25796ed4a2798c817e0eb49eb"),
    (TELE, "S5K3M3", GLOBAL, 1368, (0xFCFC, 0x6010, PAUSE, 0xFCFC),
     "99d4cd900d94ad62b4bbd21c958f5abfc266050e9dcef4985ac31f96e94ad29e"),
    (TELE, "S5K3M3", MODE, 165, (0xFCFC, 0x6214, 0x6218, 0x0136),
     "5a159476d364ff6d3c1e821dafed33808d314d5a6f4d599de321c0973921baff"),
    (TELE, "S5K3M3", WHOLE, 165, (0xFCFC, 0x6214, 0x6218, 0x0136),
     "13fe34bbb0224e672d68e9adebc2757bdb63f906185b3f098dd38168fe2474dd"),
    (ULTRA_WIDE, "S5K3P9", GLOBAL, 984, (0xFCFC, 0x6000, 0x6018, 0x7004),
     "b6dd70e68f1417cc27aa3c7794bf66b4fd88b8ca1b8967748026134a6ab91741"),
    (ULTRA_WIDE, "S5K3P9", MODE, 159, (0xFCFC, 0x6000, 0x0110, 0x0114),
     "e187cefe7e123b35d6f0fe468eb9e6e0487de6ff363b03845f801747e1dfc98c"),
    (ULTRA_WIDE, "S5K3P9", WHOLE, 159, (0xFCFC, 0x6000, 0x0110, 0x0114),
     "345d0e9be7a1c89558777ed47dd5eb7e244b9f344b075a600eba2c8468bbe31d"),
    (FRONT, "S5K3J1", GLOBAL, 684, (0x0100, 0x6010, PAUSE, 0xFCFC),
     "af2e95189ab9261cc397d83f71f051df827ed307c8b02c6a34c2b683e496fa3e"),
    (FRONT, "S5K3J1", MODE, 1068, (0x602A, 0x6F12, 0xF462, 0xF464),
     "bebbeae95b851d576403b2f7271191cd277c48abdf154f51da9707011b8b0d65"),
    (FRONT, "S5K3J1", WHOLE, 1077, (0x602A, 0x6F12, 0xF462, 0xF464),
     "304024c82162251c632f2007d879fc8c8982ba893cab1f25bd2786d06266b556"),
)
KINDS = ("patch", "global", "mode", "whole")
# what a mode's table must say: width, height, frame length, line length (b2l_cam_model.h has the same numbers)
MODES = {(WIDE, MODE): (2016, 1512, 0x62C0, 0x0590), (TELE, MODE): (2016, 1512, 0x0667, 0x2628),
         (ULTRA_WIDE, MODE): (2304, 1728, 0x0728, 0x13E0), (FRONT, MODE): (1824, 1368, 0x05A3, 0x4940),
         (WIDE, WHOLE): (4032, 3024, 0x3160, 0x0B20), (TELE, WHOLE): (4032, 3024, 0x0D48, 0x1268),
         (ULTRA_WIDE, WHOLE): (4608, 3456, 0x0E52, 0x13E0), (FRONT, WHOLE): (3648, 2736, 0x0B45, 0x24A8)}


def kernel_of(raw):
    """The ARM64 kernel in an Android BOOT image (or the bare kernel), decompressed."""
    kernel = raw
    if raw[:8] == b"ANDROID!":
        size, page = struct.unpack_from("<I", raw, 8)[0], struct.unpack_from("<I", raw, 36)[0]
        if page not in (2048, 4096, 8192, 16384) or page + size > len(raw):
            raise ValueError("the BOOT image's header makes no sense")
        kernel = raw[page:page + size]
    if kernel[:2] == b"\x1f\x8b":
        kernel = zlib.decompressobj(31).decompress(kernel, 256 << 20)
    if kernel[56:60] != b"ARMd":
        raise ValueError("no ARM64 kernel in it (or one compressed in a way this script does not know)")
    return kernel


def entry_ok(register, value, size):
    if register <= 0xFFFF:
        return (size == 2 and value <= 0xFFFF) or (size == 1 and value <= 0xFF)
    if register in (BURST_AT, BURST_DATA):
        return value <= 0xFFFF
    return register == PAUSE and value <= 100000


def runs(words):
    """[(first word, entries)]: the long runs of threes that are all entries, mostly of registers that are not 0."""
    out, count = [], len(words)
    for phase in range(3):
        at = phase
        while at + 2 < count:
            if not entry_ok(words[at], words[at + 1], words[at + 2]):
                at += 3
                continue
            start = at
            while at + 2 < count and entry_ok(words[at], words[at + 1], words[at + 2]):
                at += 3
            entries = (at - start) // 3
            if entries >= SHORTEST_RUN and sum(1 for i in range(start, at, 3) if words[i]) > entries * 6 // 10:
                out.append((start, entries))
    return sorted(out)


def shape(table):
    """What a table is made of; ValueError if a sensor could not be given it."""
    if len(table) % 3:
        raise ValueError("not in threes")
    plain = bursts = data = pauses = 0
    in_burst = False
    for i in range(0, len(table), 3):
        register, value, size = table[i:i + 3]
        if not entry_ok(register, value, size):
            raise ValueError(f"entry {i // 3} is not one")
        if register == BURST_DATA:
            if not in_burst:
                raise ValueError(f"entry {i // 3} is burst data with no address")
            data += 1
            continue
        in_burst = register == BURST_AT
        bursts += in_burst
        pauses += register == PAUSE
        plain += register <= 0xFFFF
    return {"entries": len(table) // 3, "writes": plain, "bursts": bursts, "burst words": data, "pauses": pauses}


def mode_ok(sensor, kind, table):
    """Does a mode's table say the size and timing the kernel's driver counts on?"""
    said = {table[i]: table[i + 1] for i in range(0, len(table), 3)}
    want = dict(zip((0x034C, 0x034E, 0x0340, 0x0342), MODES[sensor, kind]))
    if 0x0342 not in said:      # (the wide camera's with every pixel leaves its line's length to the sensor's own memory)
        want.pop(0x0342)
    if any(said.get(register) != value for register, value in want.items()):
        return False
    return 0x0114 not in said or said[0x0114] >> 8 == 3     # four lanes


def find_tables(kernel, tables=TABLES):
    """[(sensor, kind, bytes)] in the order of `tables`; ValueError when one is missing."""
    words = array("I")
    if words.itemsize != 4:
        raise ValueError("no 32-bit array on this computer")
    words.frombytes(kernel[:len(kernel) // 4 * 4])
    if sys.byteorder == "big":
        words.byteswap()
    found, places = [], runs(words)
    for sensor, name, kind, length, first, digest in tables:
        hits, near = [], 0
        for start, entries in places:
            for at in range(start, start + 3 * entries - length + 1, 3):
                if words[at] != first[0] or any(words[at + 3 * i] != first[i] for i in range(1, len(first))):
                    continue
                table = words[at:at + length]
                if kind >= MODE and not mode_ok(sensor, kind, table):
                    continue
                near += 1
                raw = struct.pack(f"<{length}I", *table)
                if hashlib.sha256(raw).hexdigest() == digest:
                    shape(table)
                    hits.append(raw)
        if len(set(hits)) != 1:
            raise ValueError(f"{name}: no {KINDS[kind]} table of {length // 3} entries with the known hash "
                             f"({near} that look like it): not the kernel this script knows")
        found.append((sensor, kind, hits[0]))
    return found


def pack(found):
    """The slot's data: the directory, then the tables."""
    at = 16 * len(found)
    directory, body = b"", b""
    for sensor, kind, raw in found:
        directory += struct.pack("<4I", sensor, kind, at + len(body), len(raw) // 4)
        body += raw
    data = directory + body
    if len(data) > CAP:
        raise ValueError("larger than the slot")
    return data


def find_slot(image):
    """The offset of the one empty slot; a filled one or none is an error."""
    found, at = [], image.find(MAGIC)
    while at >= 0:
        found.append(at)
        at = image.find(MAGIC, at + 1)
    empty = [a for a in found if a + HEADER + CAP <= len(image) and not any(image[a + 16:a + HEADER + CAP])]
    if len(empty) != 1:
        if found and not empty:
            raise ValueError("the image's camera slot is already filled")
        raise ValueError("the image has no camera slot (a kernel older than round 144?)" if not found
                         else "more than one empty camera slot")
    return empty[0]


def attach(image, found):
    data = pack(found)
    at = find_slot(image)
    out = bytearray(image)
    struct.pack_into("<II", out, at + 16, len(data), len(found))
    out[at + 24:at + 56] = hashlib.sha256(data).digest()
    out[at + HEADER:at + HEADER + len(data)] = data
    return bytes(out), at, len(data)


def report(found):
    names = {(s, k): n for s, n, k, *_ in TABLES}
    for sensor, kind, raw in found:
        parts = shape(struct.unpack(f"<{len(raw) // 4}I", raw))
        print(f"  sensor {sensor} {names.get((sensor, kind), '?')} {KINDS[kind]:6}: "
              + ", ".join(f"{v} {k}" for k, v in parts.items()) + f"; sha256 {hashlib.sha256(raw).hexdigest()[:16]}...")


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--check", type=Path, help="only look for the tables in this BOOT image or kernel, and say what is there")
    p.add_argument("--boot", type=Path, help="BOOT image (with or without the other attachments)")
    p.add_argument("--kernel", type=Path, help="the phone's original boot.img, or the kernel in it")
    p.add_argument("--output", type=Path, help="private output image (must not exist)")
    a = p.parse_args()
    if bool(a.check) == bool(a.boot or a.kernel or a.output) or (not a.check and not (a.boot and a.kernel and a.output)):
        p.error("either --check, or --boot, --kernel and --output")
    if a.output and a.output.exists():
        raise SystemExit("the output exists")
    try:
        found = find_tables(kernel_of((a.check or a.kernel).read_bytes()))
        report(found)
        if a.check:
            print(f"{len(found)} tables, {len(pack(found))} bytes of the slot's {CAP}")
            return 0
        image, at, size = attach(a.boot.read_bytes(), found)
    except ValueError as error:
        raise SystemExit(f"attach-camera-tables: {error}")
    a.output.write_bytes(image)
    print(f"camera slot at file offset {at}: filled, {size} bytes in {len(found)} tables; image size unchanged "
          f"({len(image)} bytes), sha256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
