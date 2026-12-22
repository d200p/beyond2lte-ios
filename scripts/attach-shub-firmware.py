#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the sensor hub's program into the kernel's slot of a private BOOT image.

The kernel carries an empty slot (xnu-overlay/bsd/dev/ssp/b2l_shub_slot.h): 16
bytes of magic, a length, the address the program starts at, a SHA-256 and 448
KiB. This fills it with the phone vendor's program for the BCM47752 sensor hub,
so that bsd/dev/b2l_shub.c can start it. The vendor's file is text: a head of
<Name=value> tags and the program in hexadecimal in <Blob=>; it is made of
records, each a write into the hub's memory, and goes into the slot as bytes.
Nothing else in the image changes, and the image is the same size. Without it
the phone has no sensors, as before.

The result holds vendor firmware: write it outside the repository, never
upload it. No phone I/O is done here.

  python3 scripts/attach-shub-firmware.py --boot boot-wifi-bt-mfc.img \
      --firmware /private/bcm47752_shub.patch --output /private/boot-wifi-bt-mfc-shub.img
"""
import argparse
import hashlib
from pathlib import Path
import re
import struct
import sys

MAGIC = b"B2L-SHUB-FW-SLT1"
CAP = 448 * 1024
HEADER = 16 + 4 + 4 + 32
CHIP = 0x004775B0
WRITE = 0xF1                    # a record: [F1][u16 length][u32 address][bytes]
LONGEST = 1000                  # SHUB_PATCH_MAX_RECORD (bsd/dev/ssp/hakios.bcm_shub.h)


def program(text):
    """The program's bytes and its start address, out of the vendor's text."""
    if len(text) > 4 << 20:
        raise ValueError("too large to be the vendor's file")
    tags = {}
    for name, value in re.findall(rb"<([A-Za-z]+)=([^>]*)>", text):
        if name in tags:
            raise ValueError(f"<{name.decode()}=> twice: more than one program")
        tags[name] = value.strip()
    missing = [n.decode() for n in (b"AsicVersion", b"BlobLength", b"PatchAddress", b"Blob") if n not in tags]
    if missing:
        raise ValueError(f"not the vendor's file: no <{missing[0]}=>")
    if int(tags[b"AsicVersion"], 0) != CHIP:
        raise ValueError(f"for another chip ({int(tags[b'AsicVersion'], 0):08x}, not {CHIP:08x})")
    try:
        blob = bytes.fromhex(tags[b"Blob"].decode("ascii"))
    except (UnicodeDecodeError, ValueError):
        raise ValueError("the program is not hexadecimal") from None
    if len(blob) != int(tags[b"BlobLength"], 0):
        raise ValueError(f"{len(blob)} bytes of program, {int(tags[b'BlobLength'], 0)} announced")
    entry = int(tags[b"PatchAddress"], 0)
    at, records, low, high = 0, 0, 1 << 32, 0
    while at < len(blob):
        if at + 7 > len(blob) or blob[at] != WRITE:
            raise ValueError(f"record {records + 1} is not a write")
        length, address = struct.unpack_from("<HI", blob, at + 1)
        if length < 5 or length > LONGEST or at + 3 + length > len(blob):
            raise ValueError(f"record {records + 1} has a wrong length")
        low, high = min(low, address), max(high, address + length - 4)
        at += 3 + length
        records += 1
    if not low <= entry & ~1 < high:
        raise ValueError(f"starts at {entry:08x}, outside what it writes ({low:08x}-{high:08x})")
    return blob, entry, records


def find_slot(image):
    """The offset of the one empty slot; a filled one or none is an error."""
    found, at = [], image.find(MAGIC)
    while at >= 0:
        found.append(at)
        at = image.find(MAGIC, at + 1)
    empty = [a for a in found if a + HEADER + CAP <= len(image) and not any(image[a + 16:a + HEADER + CAP])]
    if len(empty) != 1:
        if found and not empty:
            raise ValueError("the image's sensor hub slot is already filled")
        raise ValueError("the image has no sensor hub slot (a kernel older than round 136?)" if not found
                         else "more than one empty sensor hub slot")
    return empty[0]


def attach(image, text):
    blob, entry, records = program(text)
    if len(blob) > CAP:
        raise ValueError("larger than the slot")
    at = find_slot(image)
    out = bytearray(image)
    struct.pack_into("<II", out, at + 16, len(blob), entry)
    out[at + 24:at + 56] = hashlib.sha256(blob).digest()
    out[at + HEADER:at + HEADER + len(blob)] = blob
    return bytes(out), at, len(blob), records


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--boot", type=Path, required=True, help="BOOT image (with or without the other attachments)")
    p.add_argument("--firmware", type=Path, required=True, help="private bcm47752_shub.patch")
    p.add_argument("--output", type=Path, required=True, help="private output image (must not exist)")
    a = p.parse_args()
    if a.output.exists():
        raise SystemExit("the output exists")
    try:
        image, at, size, records = attach(a.boot.read_bytes(), a.firmware.read_bytes())
    except ValueError as error:
        raise SystemExit(f"attach-shub-firmware: {error}")
    a.output.write_bytes(image)
    print(f"sensor hub slot at file offset {at}: filled, {size} bytes in {records} writes; image size unchanged "
          f"({len(image)} bytes), sha256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
