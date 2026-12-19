#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the Bluetooth patch RAM file into the kernel's slot of a private BOOT image.

The kernel carries an empty slot (xnu-overlay/iokit/Kernel/arm/b2l_bt_slot.h):
16 bytes of magic, a length, a reserved word, a SHA-256 and 192 KiB. This fills
it with the phone vendor's bcm4375B1_semco.hcd, so that B2LBluetooth.cpp can
give the BCM4375 its patch RAM. Nothing else in the image changes, and the
image is the same size.

The result holds vendor firmware: write it outside the repository, never
upload it. No phone I/O is done here.

  python3 scripts/attach-bt-firmware.py --boot boot-wifi.img \
      --hcd /private/bcm4375B1_semco.hcd --output /private/boot-wifi-bt.img
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys

MAGIC = b"B2L-BT-HCD-SLOT1"
CAP = 192 * 1024
HEADER = 16 + 4 + 4 + 32


def records(blob):
    """The same reading as b2l_bt_slot_records()."""
    offset = count = opcode = 0
    while offset + 3 <= len(blob):
        opcode = blob[offset] | blob[offset + 1] << 8
        if opcode >> 8 != 0xfc:
            return False
        offset += 3 + blob[offset + 2]
        count += 1
        if opcode == 0xfc4e:
            break
    return count >= 2 and offset == len(blob) and opcode == 0xfc4e


def find_slot(image):
    """The offset of the one empty slot; a filled one or none is an error."""
    found, at = [], image.find(MAGIC)
    while at >= 0:
        found.append(at)
        at = image.find(MAGIC, at + 1)
    empty = [a for a in found if a + HEADER + CAP <= len(image) and not any(image[a + 16:a + HEADER + CAP])]
    if len(empty) != 1:
        if found and not empty:
            raise ValueError("the image's Bluetooth slot is already filled")
        raise ValueError("the image has no Bluetooth slot (a kernel older than round 126?)" if not found
                         else "more than one empty Bluetooth slot")
    return empty[0]


def attach(image, blob):
    if not 1024 <= len(blob) <= CAP:
        raise ValueError("not a patch RAM file: size out of range")
    if not records(blob):
        raise ValueError("not a patch RAM file: its records do not end at Launch_RAM")
    at = find_slot(image)
    out = bytearray(image)
    struct.pack_into("<II", out, at + 16, len(blob), 0)
    out[at + 24:at + 56] = hashlib.sha256(blob).digest()
    out[at + HEADER:at + HEADER + len(blob)] = blob
    return bytes(out), at


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--boot", type=Path, required=True, help="BOOT image (with or without the Wi-Fi attachment)")
    p.add_argument("--hcd", type=Path, required=True, help="private bcm4375B1_semco.hcd")
    p.add_argument("--output", type=Path, required=True, help="private output image (must not exist)")
    a = p.parse_args()
    if a.output.exists():
        raise SystemExit("the output exists")
    try:
        image, at = attach(a.boot.read_bytes(), a.hcd.read_bytes())
    except ValueError as error:
        raise SystemExit(f"attach-bt-firmware: {error}")
    a.output.write_bytes(image)
    print(f"bluetooth slot at file offset {at}: filled, {a.hcd.stat().st_size} bytes; image size unchanged "
          f"({len(image)} bytes), sha256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
