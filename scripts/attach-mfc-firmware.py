#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the video codec block's firmware into the kernel's slot of a private BOOT image.

The kernel carries an empty slot (xnu-overlay/bsd/dev/mfc/b2l_mfc_slot.h): 16
bytes of magic, a length, a reserved word, a SHA-256 and 704 KiB. This fills it
with the phone vendor's mfc_fw.bin (in the vendor partition's /firmware), so that
bsd/dev/b2l_mfc.c can start the block. Nothing else in the image changes, and the
image is the same size. Without it video is decoded in software, as before.

The result holds vendor firmware: write it outside the repository, never
upload it. No phone I/O is done here.

  python3 scripts/attach-mfc-firmware.py --boot boot-wifi-bt.img \
      --firmware /private/mfc_fw.bin --output /private/boot-wifi-bt-mfc.img
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys

MAGIC = b"B2L-MFC-FW-SLOT1"
CAP = 704 * 1024
HEADER = 16 + 4 + 4 + 32
LEAST = 64 * 1024               # mfc_fw_check()'s own limit (bsd/dev/mfc/hakios.mfc_fw.h)


def fault(blob):
    """What the kernel would say against the file (mfc_fw_check()), or None."""
    if len(blob) < LEAST:
        return "too short to be the firmware"
    if len(blob) > CAP:
        return "larger than the slot"
    if len(set(blob[:4096])) == 1 or len(set(blob[-4096:])) == 1:
        return "one byte repeated: not a program"
    return None


def find_slot(image):
    """The offset of the one empty slot; a filled one or none is an error."""
    found, at = [], image.find(MAGIC)
    while at >= 0:
        found.append(at)
        at = image.find(MAGIC, at + 1)
    empty = [a for a in found if a + HEADER + CAP <= len(image) and not any(image[a + 16:a + HEADER + CAP])]
    if len(empty) != 1:
        if found and not empty:
            raise ValueError("the image's video firmware slot is already filled")
        raise ValueError("the image has no video firmware slot (a kernel older than round 136?)" if not found
                         else "more than one empty video firmware slot")
    return empty[0]


def attach(image, blob):
    wrong = fault(blob)
    if wrong:
        raise ValueError(f"not the video firmware: {wrong}")
    at = find_slot(image)
    out = bytearray(image)
    struct.pack_into("<II", out, at + 16, len(blob), 0)
    out[at + 24:at + 56] = hashlib.sha256(blob).digest()
    out[at + HEADER:at + HEADER + len(blob)] = blob
    return bytes(out), at


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--boot", type=Path, required=True, help="BOOT image (with or without the Wi-Fi and Bluetooth attachments)")
    p.add_argument("--firmware", type=Path, required=True, help="private mfc_fw.bin")
    p.add_argument("--output", type=Path, required=True, help="private output image (must not exist)")
    a = p.parse_args()
    if a.output.exists():
        raise SystemExit("the output exists")
    try:
        image, at = attach(a.boot.read_bytes(), a.firmware.read_bytes())
    except ValueError as error:
        raise SystemExit(f"attach-mfc-firmware: {error}")
    a.output.write_bytes(image)
    print(f"video firmware slot at file offset {at}: filled, {a.firmware.stat().st_size} bytes; image size unchanged "
          f"({len(image)} bytes), sha256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
