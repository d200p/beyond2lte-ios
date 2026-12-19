#!/usr/bin/env python3
"""The Bluetooth patch RAM slot: the kernel's reading and the script's writing agree.

A made-up patch RAM file (no vendor byte) is written by scripts/attach-bt-firmware.py
into an image that holds the C structure, and the C side then reads it back the way
B2LBluetooth.cpp does: length, SHA-256 field, records up to Launch_RAM.
"""
from pathlib import Path
import hashlib, importlib.util, struct, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "xnu-overlay/iokit/Kernel/arm"
spec = importlib.util.spec_from_file_location("attach_bt", ROOT / "scripts/attach-bt-firmware.py")
attach_bt = importlib.util.module_from_spec(spec)
spec.loader.exec_module(attach_bt)
DUMP = r'''
#include <stdio.h>
#include "b2l_bt_slot.h"
/* what a public build holds: the magic and nothing else */
__attribute__((used)) volatile struct b2l_bt_slot image = { B2L_BT_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };
int main(void) {
 for (size_t i = 0; i < sizeof(image); i++) printf("%02x", ((volatile unsigned char *)&image)[i]);
 printf("\n");
 return image.length != 0;
}
'''
READ = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_bt_slot.h"
#include "filled.h"
int main(void) {
 /* read a filled slot back, as B2LBluetooth.cpp does */
 static struct b2l_bt_slot in;
 assert(sizeof(filled) == sizeof(in));
 memcpy(&in, filled, sizeof(in));
 assert(in.length > 0 && in.length <= B2L_BT_SLOT_CAP && in.reserved == 0);
 assert(b2l_bt_slot_records(in.data, in.length));
 printf("%u", in.length);
 for (int i = 0; i < 32; i++) printf(" %02x", in.sha256[i]);
 printf("\n");
 /* the record reader refuses what the chip could not be given */
 unsigned char good[] = { 0x4c, 0xfc, 2, 1, 2, 0x4e, 0xfc, 4, 0xff, 0xff, 0xff, 0xff };
 assert(b2l_bt_slot_records(good, sizeof(good)));
 assert(!b2l_bt_slot_records(good, sizeof(good) - 1));      /* cut short */
 assert(!b2l_bt_slot_records(good, 5));                      /* no Launch_RAM */
 unsigned char tail[] = { 0x4c, 0xfc, 0, 0x4e, 0xfc, 0, 0 };  /* a byte after the launch */
 assert(!b2l_bt_slot_records(tail, sizeof(tail)));
 unsigned char reset[] = { 0x03, 0x0c, 0, 0x4e, 0xfc, 0 };    /* not a vendor command */
 assert(!b2l_bt_slot_records(reset, sizeof(reset)));
 assert(!b2l_bt_slot_records(good, 0));
 return 0;
}
'''
def made_up(records=700):
    out = bytearray()
    for i in range(records):
        payload = bytes((i * 7 + j) & 255 for j in range(4 + (i * 37) % 240))
        out += struct.pack("<HB", 0xfc4c, len(payload)) + payload
    return bytes(out + struct.pack("<HB", 0xfc4e, 4) + b"\xff\xff\xff\xff")
def build(tmp, name, text):
    (tmp / (name + ".c")).write_text(text)
    exe = tmp / name
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(CORE), "-I", str(tmp),
                    str(tmp / (name + ".c")), "-o", str(exe)], check=True)
    return exe
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    slot = bytes.fromhex(subprocess.run([str(build(tmp, "dump", DUMP))], check=True, capture_output=True, text=True).stdout.strip())
    assert len(slot) == attach_bt.HEADER + attach_bt.CAP and slot[:16] == attach_bt.MAGIC and not any(slot[16:])
    empty = b"leading bytes of the image" + slot + b"and what follows"
    blob = made_up()
    assert 1024 <= len(blob) <= attach_bt.CAP and attach_bt.records(blob)
    filled, at = attach_bt.attach(empty, blob)
    assert at == 26 and len(filled) == len(empty)
    # only the slot's header and data changed
    assert filled[:at + 16] == empty[:at + 16] and filled[-16:] == b"and what follows"
    assert filled[at + attach_bt.HEADER + len(blob):] == empty[at + attach_bt.HEADER + len(blob):]
    (tmp / "filled.h").write_text("static const unsigned char filled[] = {" + ",".join(map(str, filled[at:at + len(slot)])) + "};\n")
    out = subprocess.run([str(build(tmp, "read", READ))], check=True, capture_output=True, text=True).stdout.split()
    assert int(out[0]) == len(blob) and "".join(out[1:]) == hashlib.sha256(blob).hexdigest()
    # a second attach is refused, and so are an image without a slot and a file that is not patch RAM
    for image, data, word in ((filled, blob, "already filled"), (b"x" * 4096, blob, "no Bluetooth slot"),
                              (empty, blob[:-1], "records"), (empty, b"\0" * 10, "size")):
        try:
            attach_bt.attach(image, data)
        except ValueError as error:
            assert word in str(error), error
        else:
            raise AssertionError(word)
print("bluetooth slot tests passed")
