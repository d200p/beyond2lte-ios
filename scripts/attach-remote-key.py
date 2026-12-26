#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the owner's key into the kernel's slot of a private BOOT image, for the phone from the PC (docs/usb-bringup.md).

With it, whoever has the key and the cable sees the phone's screen and moves its finger and keys while iOS runs
(xnu-overlay/bsd/dev/b2l_usb_remote.h). A public build carries an empty slot and opens for nobody. The key is 32 random
bytes in a file of 64 digits; `--new` makes it, once. Neither the file nor the image ever goes into a repository, an
upload or a log. No phone I/O is done here.

  python3 scripts/attach-remote-key.py --new --key /private/usb-remote-key.txt
  python3 scripts/attach-remote-key.py --key /private/usb-remote-key.txt --boot boot.img --output /private/boot-remote.img
"""
import argparse
import os
from pathlib import Path
import re
import secrets
import sys

MAGIC = b"B2L-USB-OWNER-K1"
BYTES = 32


def read_key(text):
    text = text.strip()
    if not re.fullmatch(r"[0-9a-f]{64}", text):
        raise ValueError("the key is not 64 digits, 0 to 9 and a to f")
    key = bytes.fromhex(text)
    if len(set(key)) < 8:
        raise ValueError("the key is no random one")
    return key


def attach(image, key):
    if len(key) != BYTES or not any(key):
        raise ValueError("no key")
    at = image.find(MAGIC)
    if at < 0:
        raise ValueError("the image has no slot for a key (a kernel older than round 158?)")
    if image.find(MAGIC, at + 1) >= 0:
        raise ValueError("more than one slot for a key")
    if at + len(MAGIC) + BYTES > len(image) or any(image[at + len(MAGIC):at + len(MAGIC) + BYTES]):
        raise ValueError("the image's slot is already filled")
    out = bytearray(image)
    out[at + len(MAGIC):at + len(MAGIC) + BYTES] = key
    return bytes(out), at


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--key", type=Path, required=True, help="private file of the key")
    p.add_argument("--new", action="store_true", help="make the file (must not exist)")
    p.add_argument("--boot", type=Path, help="BOOT image")
    p.add_argument("--output", type=Path, help="private output image (must not exist)")
    a = p.parse_args()
    if (a.boot is None) != (a.output is None) or not (a.new or a.boot):
        p.error("--boot goes with --output")
    try:
        if a.new:
            with os.fdopen(os.open(a.key, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600), "w") as f:
                f.write(secrets.token_hex(BYTES) + "\n")
            print("a new key, in its file only")
        if a.boot:
            if a.output.exists():
                raise ValueError("the output exists")
            image, at = attach(a.boot.read_bytes(), read_key(a.key.read_text(encoding="ascii")))
            a.output.write_bytes(image)
            print(f"owner's key at file offset {at}: filled; image size unchanged ({len(image)} bytes)")
    except (ValueError, OSError) as error:
        raise SystemExit(f"attach-remote-key: {error}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
