#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Write the speakers' protection program into the kernel's slot of a private BOOT image.

The kernel carries an empty slot (xnu-overlay/iokit/Kernel/arm/b2l_amp_plan.h).
This reads the phone vendor's four files for the two CS35L40 amplifiers --
cs35l40-bot/rcv-dsp1-spk-prot.wmfw, the program, and ....bin, each speaker's
tuning -- and works out what has to be written where: the kernel is given
pieces of (register, bytes) and reads no firmware format. Nothing else in the
image changes, and the image is the same size.

The formats and the registers are facts from Samsung's kernel for this phone
(sound/soc/codecs/wm_adsp.c, wmfw.h, cs35l41's register list); no code of it is
used here.

The result holds vendor firmware: write it outside the repository, never
upload it. No phone I/O is done here.

  python3 scripts/attach-amp-firmware.py --boot boot-wifi.img \
      --firmware /private/audio-vendor --output /private/boot-wifi-amp.img
"""
import argparse
import hashlib
from pathlib import Path
import struct
import sys

MAGIC = b"B2L-AMP-DSP-SLT1"
CAP = 40 * 1024
HEADER = 16 + 4 + 4 + 32

X_WORDS, Y_WORDS, P, X_PACKED, Y_PACKED = 0x05, 0x06, 0x10, 0x11, 0x12
# a memory's first register, its last (after), registers' bytes for a step of the file's offset, bytes of a whole group
MEMORY = {
    X_WORDS: (0x02800000, 0x02804000, 4, 4), Y_WORDS: (0x03400000, 0x03402000, 4, 4),         # 4096 and 2048 words of 24 bits
    P: (0x03800000, 0x03805000, 5, 20),                                                       # 4096 instructions of 40
    X_PACKED: (0x02000000, 0x02003000, 3, 12), Y_PACKED: (0x02c00000, 0x02c01800, 3, 12),
}


def register(kind, words, extra=0):
    base, end, step, _ = MEMORY[kind]
    reg = base + (words * step & ~3) + extra
    if reg >= end:
        raise ValueError(f"a piece outside its memory ({kind:#x} at {words:#x})")
    return reg


def piece(kind, reg, data):
    _, end, _, group = MEMORY[kind]
    if not data or len(data) % 4 or reg % 4 or reg + len(data) > end:
        raise ValueError(f"a piece that does not fit ({kind:#x}, {len(data)} bytes at {reg:#x})")
    if len(data) % group:
        raise ValueError(f"a piece that ends inside a word ({kind:#x}, {len(data)} bytes)")
    return reg, bytes(data)


def program(blob):
    """The pieces of a .wmfw (version 3, the CS35L40's processor), and the words of X it begins with."""
    if len(blob) < 48 or blob[:4] != b"WMFW":
        raise ValueError("not a .wmfw file")
    length, _, core, version = struct.unpack_from("<IHBB", blob, 4)
    if (length, core, version) != (40, 4, 3):
        raise ValueError(f"not a program for this processor (header {length}, core {core}, version {version})")
    out, words, at = [], {}, length
    while at < len(blob):
        if len(blob) - at < 8:
            raise ValueError("the program is cut short")
        head, size = struct.unpack_from("<II", blob, at)
        kind, offset, data = head >> 24, head & 0xffffff, blob[at + 8:at + 8 + size]
        if len(data) != size:
            raise ValueError("the program is cut short")
        at += 8 + size
        if kind in (0xf2, 0xfe, 0xff):      # names and descriptions
            continue
        if kind not in MEMORY:
            raise ValueError(f"a kind of piece that is not known: {kind:#x}")
        out.append(piece(kind, register(kind, offset), data))
        if kind == X_PACKED:
            if offset % 4:
                raise ValueError("a packed piece that begins inside a group")
            for i in range(0, size, 12):    # four words of 24 bits in three registers, the lowest first
                a, b, c = struct.unpack_from(">3I", data, i)
                group = a | b << 32 | c << 64
                for k in range(4):
                    words[offset + i // 3 + k] = group >> 24 * k & 0xffffff
    return out, words


def algorithms(words):
    """Where each algorithm has its memories, from the list the program carries at the start of X."""
    head = [words.get(i) for i in range(10)]
    if None in head or head[1] >> 16 != 3 or not 1 <= head[9] <= 32:
        raise ValueError("the program's own list is not where it should be")
    where = {head[3]: (head[5], head[7])}
    for a in range(head[9]):
        entry = [words.get(10 + 6 * a + k) for k in range(6)]
        if None in entry:
            raise ValueError("the program's own list is cut short")
        where[entry[0]] = (entry[2], entry[4])
    return where


def tuning(blob, where):
    """The pieces of a .bin for the algorithms of the program."""
    if len(blob) < 16 or blob[:4] != b"WMDR":
        raise ValueError("not a tuning file")
    at = struct.unpack_from("<I", blob, 4)[0]
    if blob[11] != 1 or at < 16:
        raise ValueError("a tuning file of another version")
    out = []
    while at < len(blob):
        if len(blob) - at < 20:
            raise ValueError("the tuning is cut short")
        offset, kind, algorithm, _, _, size = struct.unpack_from("<HHIIII", blob, at)
        data = blob[at + 20:at + 20 + size]
        if len(data) != size:
            raise ValueError("the tuning is cut short")
        at += 20 + size + 3 & ~3
        if kind in (0xfe00, 0xff00):        # names
            continue
        if kind not in MEMORY or algorithm not in where:
            raise ValueError(f"a tuning for something the program has not ({kind:#x}, {algorithm:#x})")
        base = where[algorithm][0 if kind in (X_WORDS, X_PACKED) else 1]
        out.append(piece(kind, register(kind, base, offset), data))
    return out


def plan(programs, tunings):
    """The slot's bytes: programs and tunings are (bottom, top)."""
    parts = []
    if programs[0] == programs[1]:
        parts.append((3, program(programs[0])[0]))
    else:
        parts += [(1 << a, program(programs[a])[0]) for a in range(2)]
    parts += [(1 << a, tuning(tunings[a], algorithms(program(programs[a])[1]))) for a in range(2)]
    return b"".join(struct.pack("<II", reg, who << 30 | len(data)) + data for who, pieces in parts for reg, data in pieces)


def find_slot(image):
    """The offset of the one empty slot; a filled one or none is an error."""
    found, at = [], image.find(MAGIC)
    while at >= 0:
        found.append(at)
        at = image.find(MAGIC, at + 1)
    empty = [a for a in found if a + HEADER + CAP <= len(image) and not any(image[a + 16:a + HEADER + CAP])]
    if len(empty) != 1:
        if found and not empty:
            raise ValueError("the image's slot for the speakers' protection is already filled")
        raise ValueError("the image has no slot for the speakers' protection (a kernel older than round 151?)" if not found
                         else "more than one empty slot for the speakers' protection")
    return empty[0]


def attach(image, blob):
    if not 1024 <= len(blob) <= CAP:
        raise ValueError(f"the plan does not fit: {len(blob)} bytes")
    at = find_slot(image)
    out = bytearray(image)
    struct.pack_into("<II", out, at + 16, len(blob), 0)
    out[at + 24:at + 56] = hashlib.sha256(blob).digest()
    out[at + HEADER:at + HEADER + len(blob)] = blob
    return bytes(out), at


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--boot", type=Path, required=True, help="BOOT image (with or without the other attachments)")
    p.add_argument("--firmware", type=Path, required=True, help="private folder with the four cs35l40-*-dsp1-spk-prot files")
    p.add_argument("--output", type=Path, required=True, help="private output image (must not exist)")
    a = p.parse_args()
    if a.output.exists():
        raise SystemExit("the output exists")
    try:
        files = [[(a.firmware / f"cs35l40-{who}-dsp1-spk-prot.{end}").read_bytes() for who in ("bot", "rcv")] for end in ("wmfw", "bin")]
        blob = plan(*files)
        image, at = attach(a.boot.read_bytes(), blob)
    except (OSError, ValueError) as error:
        raise SystemExit(f"attach-amp-firmware: {error}")
    a.output.write_bytes(image)
    print(f"speakers' protection at file offset {at}: {len(blob)} bytes; image size unchanged ({len(image)} bytes), "
          f"sha256 {hashlib.sha256(image).hexdigest()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
