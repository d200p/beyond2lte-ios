#!/usr/bin/env python3
"""The satellite receiver's slot: scripts/attach-gnss-esw.py finds the baseband's software in a program of the vendor's
shape (made up here, no vendor byte), whichever way its pointers are kept: in place, plain relocations, RELR, Android's
packed ones. What it writes into an image is read back through the kernel's own structure."""
from pathlib import Path
import importlib.util, struct, subprocess, tempfile, zlib
ROOT = Path(__file__).resolve().parents[1]
SSP = ROOT / "xnu-overlay/bsd/dev/ssp"
spec = importlib.util.spec_from_file_location("attach_gnss", ROOT / "scripts/attach-gnss-esw.py")
tool = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tool)


def noise(n, seed):
    return bytes(zlib.crc32(bytes([seed, i & 255, i >> 8])) & 255 for i in range(n))


vectors = bytearray(noise(528, 1))
vectors[512:524] = bytes(8) + b"\0\0\0\1"
vectors, code = bytes(vectors), noise(25844, 2)
TEXT, DATA, SHIFT = 0x400, 0x8000, 0x10000                      # the data's addresses are SHIFT above its place in the file


def sleb(v):
    out = bytearray()
    while True:
        b, v = v & 0x7F, v >> 7
        done = (v == 0 and not b & 0x40) or (v == -1 and b & 0x40)
        out.append(b if done else b | 0x80)
        if done:
            return bytes(out)


def program(kind, vec=vectors, seg=code, last=tool.FLAGS_LAST, twice=False, chip=b"4775_B0", machine=183):
    text = last + bytes(36) + vec + seg + b"\0make::esw3_dev:" + chip + b"\0"
    at_vec, at_seg = TEXT + 48, TEXT + 48 + len(vec)
    table_at = DATA + 0x40
    pointers = {table_at + 8: at_vec, table_at + 32: at_seg}
    keep = kind in ("plain", "packed", "packed-grouped")
    table = struct.pack("<IIQIIIIQII", 0x5FDF0, 0, 0 if keep else at_vec, len(vec), 0, 0x78000, 0, 0 if keep else at_seg, len(seg), 0)
    where = [SHIFT + p for p in pointers]
    tags, reloc = [], b""
    reloc_at = DATA + 0x400
    if kind == "plain":
        reloc = struct.pack("<QQQ", 0x9000, 1025, 5) + b"".join(struct.pack("<QQQ", SHIFT + p, 1027, v) for p, v in pointers.items())
        tags = [(7, SHIFT + reloc_at), (8, len(reloc)), (9, 24)]
    elif kind == "relr":
        reloc = struct.pack("<QQ", where[0], 1 | 1 << 3)        # the second pointer three words after the first
        tags = [(36, SHIFT + reloc_at), (35, len(reloc)), (37, 8)]
    elif kind == "packed":
        reloc = b"APS2" + b"".join(map(sleb, (2, 0, 2, 8 | 1, 1027, where[0], at_vec, where[1] - where[0], at_seg - at_vec)))
        tags = [(0x60000011, SHIFT + reloc_at), (0x60000012, len(reloc))]
    elif kind == "packed-grouped":
        reloc = b"APS2" + b"".join(map(sleb, (3, where[0] - 24, 1, 8, 24, 1027, at_vec, 1, 8 | 2, 24, 1027, at_seg - at_vec, 1, 0, 8, 1025)))
        tags = [(0x60000011, SHIFT + reloc_at), (0x60000012, len(reloc))]
    dynamic = b"".join(struct.pack("<QQ", *t) for t in tags) + bytes(16)
    head = b"\x7fELF\x02\x01\x01".ljust(16, b"\0") + struct.pack("<HHIQQQIHHHHHH", 3, machine, 1, 0, 64, 0, 0, 64, 56, 3, 64, 0, 0)
    size = DATA + 0x1000
    phdrs = struct.pack("<IIQQQQQQ", 1, 5, 0, 0, 0, DATA, DATA, 0x1000)
    phdrs += struct.pack("<IIQQQQQQ", 1, 6, DATA, SHIFT + DATA, 0, 0x1000, 0x1000, 0x1000)
    phdrs += struct.pack("<IIQQQQQQ", 2, 6, DATA + 0x200, SHIFT + DATA + 0x200, 0, len(dynamic), len(dynamic), 8)
    out = bytearray(size)
    for at, part in ((0, head + phdrs), (TEXT, text), (table_at, table), (DATA + 0x200, dynamic), (reloc_at, reloc)):
        out[at:at + len(part)] = part
    if twice:
        out[DATA + 0x800:DATA + 0x800 + len(table)] = struct.pack("<IIQIIIIQII", 0x5FDF0, 0, at_vec, len(vec), 0, 0x78000, 0, at_seg + 4, len(seg) - 8, 0)
    # a stray pair of numbers that is no table
    out[DATA + 0x900:DATA + 0x908] = struct.pack("<II", 0x5FDF0, 0)
    return bytes(out)


def refused(what, *a):
    try:
        what(*a)
    except ValueError as error:
        return str(error)
    raise AssertionError("taken")


want = [(0x5FDF0, vectors), (0x78000, code), (0x5FFF0, tool.FLAGS_LAST)]
for kind in ("in place", "plain", "relr", "packed", "packed-grouped"):
    assert tool.pieces(program(kind)) == want, kind
assert "not a 64-bit ARM" in refused(tool.pieces, b"#!/bin/sh\n" + bytes(100))
assert "not a 64-bit ARM" in refused(tool.pieces, program("plain", machine=62))
assert "4775_B0" in refused(tool.pieces, program("plain", chip=b"4773_A0"))
assert "is not in it" in refused(tool.pieces, program("plain", seg=code[:4000]))
assert "more than one" in refused(tool.pieces, program("in place", twice=True))
assert "not the baseband's" in refused(tool.pieces, program("plain", vec=noise(528, 3)))
assert "last word" in refused(tool.pieces, program("plain", last=bytes(12)))

empty = b"leading bytes of the image" + tool.MAGIC + bytes(tool.HEADER - 16 + tool.CAP) + b"and what follows"
filled, at = tool.attach(empty, want)
assert at == 26 and len(filled) == len(empty) and filled[:at + 16] == empty[:at + 16] and filled[-16:] == b"and what follows"
assert "already filled" in refused(tool.attach, filled, want)
assert "no satellite slot" in refused(tool.attach, b"nothing", want)
assert "larger" in refused(tool.attach, empty, [(1, bytes(70000))])
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_gnss_slot.h"
__attribute__((used)) volatile struct b2l_gnss_slot image = { B2L_GNSS_SLOT_MAGIC_INIT, 0, 0, { { 0, 0, 0 } }, { 0 }, { 0 } };
#include "filled.h"
int main(void) {
 static struct b2l_gnss_slot in;
 for (size_t i = 16; i < sizeof(image); i++) assert(((volatile unsigned char *)&image)[i] == 0);
 for (int i = 0; i < 16; i++) assert(image.magic[i] == slot[i]);
 memcpy(&in, slot, sizeof(slot));
 assert(in.count == 3 && in.length == 528 + 25844 + 12 && sizeof(struct b2l_gnss_slot) == HEADER + CAP);
 assert(in.piece[0].address == 0x5fdf0 && in.piece[0].offset == 0 && in.piece[0].length == 528);
 assert(in.piece[1].address == 0x78000 && in.piece[1].offset == 528 && in.piece[1].length == 25844);
 assert(in.piece[2].address == 0x5fff0 && in.piece[2].offset == 26372 && in.piece[2].length == 12 && in.piece[3].length == 0);
 assert(in.data[26372 + 7] == 3 && in.data[26372 + 11] == 1 && in.data[523] == 1);
 puts("the slot as the kernel reads it: ok");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    used = filled[at:at + tool.HEADER + 26384]
    (tmp / "filled.h").write_text(f"#define HEADER {tool.HEADER}\n#define CAP {tool.CAP}\nstatic const unsigned char slot[] = {{" + ",".join(map(str, used)) + "};\n", encoding="utf-8")
    (tmp / "slot.c").write_text(TEST, encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-I", str(SSP), "-I", str(tmp), str(tmp / "slot.c"), "-o", str(tmp / "slot")], check=True)
    subprocess.run([str(tmp / "slot")], check=True)
print("the satellite receiver's software: found in five shapes of the vendor's program, refused in nine, written and read back: PASS")
