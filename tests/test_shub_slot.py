#!/usr/bin/env python3
"""The sensor hub's slot: the kernel's reading and the script's writing agree.

A made-up program file in the vendor's form (no vendor byte) is written by scripts/attach-shub-firmware.py into an image
that holds the C structure, and the C side reads it back the way b2l_shub.c does: length, start, SHA-256 field, every
write of the program (shub_patch_next(), shub_patch_check()).
"""
from pathlib import Path
import hashlib, importlib.util, struct, subprocess, tempfile, zlib
ROOT = Path(__file__).resolve().parents[1]
SSP = ROOT / "xnu-overlay/bsd/dev/ssp"
spec = importlib.util.spec_from_file_location("attach_shub", ROOT / "scripts/attach-shub-firmware.py")
attach_shub = importlib.util.module_from_spec(spec)
spec.loader.exec_module(attach_shub)
TEST = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "b2l_shub_slot.h"
#include "hakios.bcm_shub.h"
/* what a public build holds: the magic and nothing else */
__attribute__((used)) volatile struct b2l_shub_slot image = { B2L_SHUB_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };
#include "filled.h"
int main(void) {
 static struct b2l_shub_slot in;
 struct shub_patch_info info;
 size_t at = 0; uint32_t addr, sum = 0; const uint8_t *data; uint16_t n;
 for (size_t i = 16; i < sizeof(image); i++) assert(((volatile unsigned char *)&image)[i] == 0);
 for (int i = 0; i < 16; i++) assert(image.magic[i] == slot[i]);
 memcpy(&in, slot, sizeof(slot));
 assert(in.length == LENGTH && in.length <= B2L_SHUB_SLOT_CAP && in.entry == 0x00800161u && sizeof(struct b2l_shub_slot) == 56 + CAP);
 assert(shub_patch_check(in.data, in.length, &info) && info.records == RECORDS && info.lo == 0x00800000u && info.hi == HIGH);
 while (shub_patch_next(in.data, in.length, &at, &addr, &data, &n) == 1) for (unsigned i = 0; i < n; i++) sum = sum * 31 + data[i] + addr;
 assert(at == in.length && sum == SUM);
 for (int i = 0; i < 32; i++) printf("%02x", in.sha256[i]);
 printf("\n");
 return 0;
}
'''


def record(address, data):
    return struct.pack("<BHI", 0xF1, len(data) + 4, address) + data


def vendor(blob, chip="0x004775B0", entry="0x00800161", length=None, more=""):
    digits = blob.hex().upper()
    rows = "\r\n".join(digits[i:i + 46] for i in range(0, len(digits), 46))
    return (f"<FormatVersion=0x00010003>\n<Crc=1>\n<BlobLength={len(blob) if length is None else length}>\n<AsicVersion={chip}>\n<Name=made_up>\n"
            f"<PatchAddress={entry}>\n<Blob={rows}>\n{more}").encode()


records, address, total = [], 0x00800000, 0
for i in range(60):
    data = bytes(zlib.crc32(bytes([i, j & 255, j >> 8])) & 255 for j in range(996 if i == 9 else 1 + i * 13))
    records.append((address, data))
    address += len(data)
blob = b"".join(record(a, d) for a, d in records)
for a, d in records:
    for b in d:
        total = (total * 31 + b + a) & 0xFFFFFFFF
empty = b"leading bytes of the image" + attach_shub.MAGIC + bytes(attach_shub.HEADER - 16 + attach_shub.CAP) + b"and what follows"
filled, at, size, count = attach_shub.attach(empty, vendor(blob))
assert at == 26 and size == len(blob) and count == 60 and len(filled) == len(empty) and filled[:at + 16] == empty[:at + 16] and filled[-16:] == b"and what follows"
slot = filled[at:at + attach_shub.HEADER + attach_shub.CAP]
assert slot[attach_shub.HEADER:attach_shub.HEADER + len(blob)] == blob and not any(slot[attach_shub.HEADER + len(blob):])
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "filled.h").write_text("static const unsigned char slot[] = {" + ",".join(map(str, slot[:attach_shub.HEADER + len(blob)])) + "};\n" +
                                  f"#define LENGTH {len(blob)}u\n#define CAP {attach_shub.CAP}u\n#define RECORDS 60u\n#define HIGH {address}u\n#define SUM {total}u\n")
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(SSP), "-I", str(tmp), str(tmp / "t.c"), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
    assert out == hashlib.sha256(blob).hexdigest()


def refused(image, text, why):
    try:
        attach_shub.attach(image, text)
    except ValueError as error:
        assert why in str(error), error
        return
    raise AssertionError(f"not refused: {why}")


refused(filled, vendor(blob), "already filled")
refused(b"no slot here", vendor(blob), "no sensor hub slot")
refused(empty + empty, vendor(blob), "more than one")
refused(empty, vendor(blob, chip="0x00047752"), "another chip")
refused(empty, vendor(blob, length=len(blob) - 1), "announced")
refused(empty, vendor(blob, entry="0x00900001"), "outside what it writes")
refused(empty, vendor(blob, more="<Blob=00>"), "twice")
refused(empty, vendor(blob[:-1]), "wrong length")
refused(empty, vendor(blob + b"\xf0\x05\x00" + bytes(5)), "not a write")
refused(empty, vendor(blob + record(address, bytes(997))), "wrong length")
refused(empty, vendor(b"".join(record(0x00800000 + i * 996, bytes(996)) for i in range(480))), "larger than the slot")
refused(empty, vendor(blob).replace(b"<Blob=F1", b"<Blob=G1"), "not hexadecimal")
refused(empty, b"\x7fELF" + bytes(200), "not the vendor's file")
# and in the kernel: empty in the source, never compared by its magic
driver = (ROOT / "xnu-overlay/bsd/dev/b2l_shub.c").read_text(encoding="utf-8")
assert "volatile struct b2l_shub_slot b2l_shub_slot_image = { B2L_SHUB_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };" in driver
assert "B2L-SHUB-FW-SLT1" not in driver and ".magic" not in driver
header = (SSP / "hakios.bcm_shub.h").read_text(encoding="utf-8")
assert f"#define SHUB_PATCH_MAX_RECORD   {attach_shub.LONGEST}\n" in header
print("sensor hub slot: written by the script, read by the kernel's code: PASS")
