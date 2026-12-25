#!/usr/bin/env python3
"""The cameras' slot (round 144): the script's writing and the kernel's reading agree.

A made-up kernel holds made-up tables of the vendor's form (no vendor number) between other data;
scripts/attach-camera-tables.py finds them in it, in a BOOT image too, and writes them into an image that holds the C
structure; the C side reads them back the way b2l_camera.c does (b2l_cam_table(), the length, the SHA-256's place).
"""
from pathlib import Path
import gzip, hashlib, importlib.util, re, struct, subprocess, sys, tempfile, zlib
ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "xnu-overlay/bsd/dev/camera"
spec = importlib.util.spec_from_file_location("attach_camera", ROOT / "scripts/attach-camera-tables.py")
attach = importlib.util.module_from_spec(spec)
spec.loader.exec_module(attach)
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_cam_model.h"
/* what a public build holds: the magic and nothing else */
__attribute__((used)) volatile struct b2l_cam_slot image = { B2L_CAM_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };
#include "filled.h"
int main(void)
{
	static struct b2l_cam_slot in; uint32_t words = 0, wholes = 0;
	for (size_t i = 16; i < sizeof(image); i++) assert(((volatile unsigned char *)&image)[i] == 0);
	for (int i = 0; i < 16; i++) assert(image.magic[i] == slot[i]);
	memcpy(&in, slot, sizeof(slot));
	assert(in.length == LENGTH && in.tables == TABLES && sizeof(in) == HEADER + CAP);
	for (unsigned i = 0; i < TABLES; i++) {
		const volatile uint32_t *t = b2l_cam_table(in.data, in.length, in.tables, want[i][0], want[i][1], &words);
		uint32_t sum = 0;
		assert(t != NULL && words == want[i][2]);
		for (uint32_t j = 0; j < words; j++) sum = sum * 31 + t[j];
		assert(sum == want[i][3]);
		if (want[i][1] == B2L_CAM_TABLE_MODE) assert(b2l_cam_mode_ok(&b2l_cam_sensors[want[i][0]], t, words));
		if (want[i][1] == B2L_CAM_TABLE_WHOLE) {        /* the mode with every pixel, and neither for the other */
			struct b2l_cam_sensor s;
			assert(b2l_cam_whole_of(&s, want[i][0]) && b2l_cam_mode_ok(&s, t, words) && !b2l_cam_mode_ok(&b2l_cam_sensors[want[i][0]], t, words)); wholes++;
		}
	}
	assert(wholes == 4);
	assert(b2l_cam_table(in.data, in.length, in.tables, 3, 0, &words) == NULL);     /* a table that is not there */
	assert(b2l_cam_table(in.data, in.length - 4, in.tables, want[TABLES - 1][0], want[TABLES - 1][1], &words) == NULL);
	assert(b2l_cam_table(in.data, 16, in.tables, 1, 0, &words) == NULL && b2l_cam_table(in.data, B2L_CAM_SLOT_CAP + 1, in.tables, 1, 0, &words) == NULL);
	((struct b2l_cam_table *)(void *)in.data)[0].at += 2;
	assert(b2l_cam_table(in.data, in.length, in.tables, want[0][0], want[0][1], &words) == NULL);
	((struct b2l_cam_table *)(void *)in.data)[0].at += 6;           /* not from its beginning: burst data with no address, or cut */
	assert(b2l_cam_table(in.data, in.length, in.tables, want[0][0], want[0][1], &words) == NULL);
	for (int i = 0; i < 32; i++) printf("%02x", in.sha256[i]);
	printf("\n");
	return 0;
}
'''


def noise(n, seed):
    return [zlib.crc32(struct.pack("<II", seed, i)) for i in range(n)]


def made_up(sensor, kind, entries):
    """A table of `entries` threes that a sensor could be given, of numbers of nobody's."""
    draw = iter(noise(4 * entries, sensor * 16 + kind))
    out = [0x6028, 0x2000 + sensor * 16 + kind, 2, 0xFCFC, 0x4000, 2]
    if kind >= attach.MODE:
        width, height, frame, line = attach.MODES[sensor, kind]
        out += [0x034C, width, 2, 0x034E, height, 2, 0x0340, frame, 2, 0x0342, line, 2, 0x0114, 0x0301, 2]
    else:
        out += [attach.BURST_AT, 0x6F12, 0]
        for _ in range(entries // 2):
            out += [attach.BURST_DATA, next(draw) & 0xFFFF, 0]
        out += [attach.PAUSE, 3000, 0]
    while len(out) < 3 * entries:
        out += [0x7000 + (next(draw) & 0xFFE), next(draw) & 0xFFFF, 2]
    return out


tables, body, wanted = [], list(noise(64 * 1024, 99)), []
# the kernel's data: other numbers, and the tables at places of any remainder by three
for i, (sensor, name, kind, *_rest) in enumerate(attach.TABLES):
    words = made_up(sensor, kind, 60 + 7 * i)
    raw = struct.pack(f"<{len(words)}I", *words)
    tables.append((sensor, name, kind, len(words), (0x6028, 0xFCFC), hashlib.sha256(raw).hexdigest()))
    place = 3000 + 5000 * i + i
    body[place:place + len(words)] = words
    total = 0
    for w in words:
        total = (total * 31 + w) & 0xFFFFFFFF
    wanted.append((sensor, kind, len(words), total))
kernel = bytes(56) + b"ARMd" + bytes(4) + struct.pack(f"<{len(body)}I", *body)
page = 2048
packed = gzip.compress(kernel, 1)
boot = (b"ANDROID!" + struct.pack("<I", len(packed))).ljust(36, b"\0") + struct.pack("<I", page)
boot = boot.ljust(page, b"\0") + packed + bytes(4096)
plain = (b"ANDROID!" + struct.pack("<I", len(kernel))).ljust(36, b"\0") + struct.pack("<I", page)
assert attach.kernel_of(kernel) == kernel and attach.kernel_of(boot) == kernel and attach.kernel_of(plain.ljust(page, b"\0") + kernel) == kernel
found = attach.find_tables(kernel, tables)
assert [(s, k, len(r) // 4) for s, k, r in found] == [(s, k, n) for s, k, n, _ in wanted]

empty = b"the image's beginning" + attach.MAGIC + bytes(attach.HEADER - 16 + attach.CAP) + b"and what follows"
filled, at, size = attach.attach(empty, found)
assert at == 21 and len(filled) == len(empty) and filled[:at + 16] == empty[:at + 16] and filled[-16:] == b"and what follows"
slot = filled[at:at + attach.HEADER + attach.CAP]
assert not any(slot[attach.HEADER + size:]) and size == 16 * len(found) + sum(len(r) for _, _, r in found)


def refused(why, call, *args):
    try:
        call(*args)
    except ValueError as error:
        assert why in str(error), error
        return
    raise AssertionError(f"not refused: {why}")


refused("already filled", attach.attach, filled, found)
refused("no camera slot", attach.attach, b"nothing here" * 9, found)
refused("more than one", attach.attach, empty + empty, found)
refused("larger than the slot", attach.pack, found * 4 + [(1, 0, bytes(attach.CAP))])
refused("no ARM64 kernel", attach.kernel_of, bytes(4096))
refused("header makes no sense", attach.kernel_of, b"ANDROID!" + bytes(4000))
changed = bytearray(kernel)
changed[64 + 4 * (3000 + 30)] ^= 1                              # one number of the first table
refused("S5K2L4: no patch table of 60 entries with the known hash (13 that look like it)", attach.find_tables, bytes(changed), tables)
refused("no mode table", attach.find_tables, kernel, [(1, "S5K2L4", attach.MODE, 180, (0x6028, 0xFCFC), "0" * 64)])
refused("not in threes", attach.shape, [1, 2])
refused("burst data with no address", attach.shape, [0x100, 1, 1, attach.BURST_DATA, 5, 0])
refused("entry 0 is not one", attach.shape, [0x10000, 1, 2])
assert attach.mode_ok(1, attach.MODE, made_up(1, attach.MODE, 20)) and not attach.mode_ok(4, attach.MODE, made_up(1, attach.MODE, 20))
assert not attach.mode_ok(1, attach.WHOLE, made_up(1, attach.MODE, 20)) and attach.mode_ok(1, attach.WHOLE, made_up(1, attach.WHOLE, 20))

with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "filled.h").write_text("static const unsigned char slot[] = {" + ",".join(map(str, slot[:attach.HEADER + size])) + "};\n"
                                  + f"#define LENGTH {size}u\n#define TABLES {len(found)}u\n#define CAP {attach.CAP}u\n#define HEADER {attach.HEADER}u\n"
                                  + "static const uint32_t want[][4] = {" + ",".join("{%du,%du,%du,%du}" % w for w in wanted) + "};\n")
    (tmp / "t.c").write_text(TEST, encoding="utf-8", newline="\n")
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-missing-field-initializers", "-I", str(CAMERA),
                    "-I", str(tmp), str(tmp / "t.c"), "-o", str(exe)], check=True)
    out = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip()
    assert out == hashlib.sha256(attach.pack(found)).hexdigest()
    # the command itself, with the tables' hashes of this test
    names = [tmp / n for n in ("image", "boot", "out")]
    names[0].write_bytes(empty)
    names[1].write_bytes(boot)
    attach.TABLES, saved = tuple(tables), attach.TABLES
    attach.find_tables.__defaults__ = (attach.TABLES,)
    argv, sys.argv = sys.argv, ["attach-camera-tables.py", "--boot", str(names[0]), "--kernel", str(names[1]), "--output", str(names[2])]
    try:
        assert attach.main() == 0 and names[2].read_bytes() == filled
        try:
            attach.main()
        except SystemExit as error:
            assert "the output exists" in str(error)
        else:
            raise AssertionError("an image written over")
    finally:
        sys.argv = argv
        attach.TABLES = saved

# the script and the kernel say the same of each camera; the slot is empty in the source and never compared by its magic
model = (CAMERA / "b2l_cam_model.h").read_text(encoding="utf-8")
numbers = {"WIDE": 1, "FRONT": 2, "ULTRA": 3, "TELE": 4}
for name, number in numbers.items():
    part = model[model.index(f"[B2L_CAM_{name}] = {{"):]
    part = part[:part.index(".on = ")]
    width, height = map(int, re.search(r"\.width = (\d+), \.height = (\d+)", part).groups())
    twice, frame = re.search(r"\.frame_lines = (2 \* )?(0x[0-9a-f]+),", part).groups()
    frame = int(frame, 16)
    said = attach.MODES[number, attach.MODE]
    assert (width, height) == said[:2] and frame == said[2] and bool(twice) == (name == "ULTRA"), name
    whole = re.search(rf'\[B2L_CAM_{name}\] = \{{ "[^"]*every pixel", \d+, \d+, (\d+), (\d+), \d+, \d+, (0x[0-9a-f]+), (\d+)', model).groups()
    want = attach.MODES[number, attach.WHOLE]
    assert (int(whole[0]), int(whole[1]), int(whole[2], 16)) == want[:3], name
    # a line lasts as long as its clocks say: the two modes of a sensor have the same pixel clock, but for the telephoto's, whose is not
    line = int(re.search(r"\.line_ns = (\d+)", part).group(1))
    assert abs(want[3] / int(whole[3]) - said[3] / line) < 0.001 * said[3] / line, name
    assert want[:2] == (2 * width, 2 * height), name
driver = (ROOT / "xnu-overlay/bsd/dev/b2l_camera.c").read_text(encoding="utf-8")
assert "volatile struct b2l_cam_slot b2l_cam_slot_image = { B2L_CAM_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };" in driver
assert "B2L-CAM-TAB-SLT1" not in driver + model and "slot_image.magic" not in driver
assert "0xf0000001u" in model and attach.BURST_AT == 0xF0000001 and attach.PAUSE == 0xF0000003
assert "B2L_CAM_SLOT_CAP        (64u * 1024u)" in (CAMERA / "b2l_cam_slot.h").read_text(encoding="utf-8") and attach.CAP == 65536
print("camera slot: found and written by the script, read by the kernel's code: PASS")
