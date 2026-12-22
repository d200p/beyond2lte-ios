#!/usr/bin/env python3
"""The video firmware's slot: the kernel's reading and the script's writing agree.

A made-up firmware file (no vendor byte) is written by scripts/attach-mfc-firmware.py into an image that holds the C
structure, and the C side reads it back the way b2l_mfc.c does: length, SHA-256 field, mfc_fw_check().
"""
from pathlib import Path
import hashlib, importlib.util, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
MFC = ROOT / "xnu-overlay/bsd/dev/mfc"
spec = importlib.util.spec_from_file_location("attach_mfc", ROOT / "scripts/attach-mfc-firmware.py")
attach_mfc = importlib.util.module_from_spec(spec)
spec.loader.exec_module(attach_mfc)
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_mfc_slot.h"
#include "hakios.mfc_fw.h"
/* what a public build holds: the magic and nothing else */
__attribute__((used)) volatile struct b2l_mfc_slot image = { B2L_MFC_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };
#include "filled.h"
int main(void) {
 static struct b2l_mfc_slot in;
 for (size_t i = 16; i < sizeof(image); i++) assert(((volatile unsigned char *)&image)[i] == 0);
 for (int i = 0; i < 16; i++) assert(image.magic[i] == head[i]);
 memcpy(&in, head, sizeof(head)); memcpy(in.data, first, sizeof(first)); memcpy(in.data + LENGTH - sizeof(last), last, sizeof(last));
 assert(in.length == LENGTH && in.reserved == 0 && in.length <= B2L_MFC_SLOT_CAP && sizeof(struct b2l_mfc_slot) == 56 + CAP);
 assert(mfc_fw_check(in.data, in.length) == MFC_FW_OK);
 assert(mfc_fw_check(in.data, LEAST - 1) == MFC_FW_SHORT && mfc_fw_check(in.data, LEAST) != MFC_FW_SHORT);
 for (int i = 0; i < 32; i++) printf("%02x", in.sha256[i]);
 printf("\n");
 return 0;
}
'''
blob = bytes((i * 73 + (i >> 9)) & 255 for i in range(687912))
empty = b"leading bytes of the image" + attach_mfc.MAGIC + bytes(attach_mfc.HEADER - 16 + attach_mfc.CAP) + b"and what follows"
filled, at = attach_mfc.attach(empty, blob)
slot = filled[at:at + attach_mfc.HEADER + attach_mfc.CAP]
assert at == 26 and len(filled) == len(empty) and filled[:at + 16] == empty[:at + 16] and filled[-16:] == b"and what follows"
assert slot[attach_mfc.HEADER:attach_mfc.HEADER + len(blob)] == blob and not any(slot[attach_mfc.HEADER + len(blob):])
def row(name, data):
    return f"static const unsigned char {name}[] = {{" + ",".join(map(str, data)) + "};\n"
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "filled.h").write_text(row("head", slot[:56]) + row("first", blob[:4096]) + row("last", blob[-4096:]) +
                                  f"#define LENGTH {len(blob)}u\n#define CAP {attach_mfc.CAP}u\n#define LEAST {attach_mfc.LEAST}u\n")
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(MFC), "-I", str(tmp), str(tmp / "t.c"), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
    assert out == hashlib.sha256(blob).hexdigest()
def refused(image, data, why):
    try:
        attach_mfc.attach(image, data)
    except ValueError as error:
        assert why in str(error), error
        return
    raise AssertionError(f"not refused: {why}")
refused(filled, blob, "already filled")
refused(b"no slot here", blob, "no video firmware slot")
refused(empty + empty, blob, "more than one")
refused(empty, blob[:1000], "too short")
refused(empty, bytes(700000), "one byte repeated")
refused(empty, blob + bytes(range(256)) * 200, "larger than the slot")
# and in the kernel: the slot by its section, empty, never compared by its magic
driver = (ROOT / "xnu-overlay/bsd/dev/b2l_mfc.c").read_text(encoding="utf-8")
assert "volatile struct b2l_mfc_slot b2l_mfc_slot_image = { B2L_MFC_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };" in driver
assert "B2L-MFC-FW-SLOT1" not in driver and ".magic" not in driver
print("video firmware slot: written by the script, read by the kernel's code: PASS")
