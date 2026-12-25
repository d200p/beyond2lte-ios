#!/usr/bin/env python3
"""Round 151: the speakers' protection in the image: the script's writing and the kernel's reading agree.

Made-up files in the vendor's two formats (tests/made_up_amp.py) go through
scripts/attach-amp-firmware.py into an image that holds the C structure; the C
side (b2l_amp_plan.h) reads the pieces back and writes them into the three
memories of a made-up processor, where every byte must be the files'. What is
no program, no tuning, or names a register outside those memories is refused on
both sides.
"""
from pathlib import Path
import hashlib, importlib.util, struct, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
CORE = ROOT / "xnu-overlay/iokit/Kernel/arm"
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tests"))
import made_up_amp as made
spec = importlib.util.spec_from_file_location("attach_amp", ROOT / "scripts/attach-amp-firmware.py")
attach_amp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(attach_amp)
DUMP = r'''
#include <stdio.h>
#include "b2l_amp_plan.h"
__attribute__((used)) volatile struct b2l_amp_slot image = { B2L_AMP_SLOT_MAGIC_INIT, 0, 0, { 0 }, { 0 } };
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
#include "b2l_amp_plan.h"
#include "filled.h"
static unsigned char x[2][0x3000], y[2][0x1800], p[2][0x5000];
static unsigned char *place(unsigned a, uint32_t reg) {     /* a register's four bytes, through either view */
 if (reg >> 16 == 0x0380) return p[a] + (reg & 0xffff);
 if (reg >> 16 == 0x0200) return x[a] + (reg & 0xffff);
 return y[a] + (reg & 0xffff);
}
int main(void) {
 static struct b2l_amp_slot in;
 struct b2l_amp_piece piece;
 uint32_t at = 0;
 assert(sizeof(filled) == sizeof(in));
 memcpy(&in, filled, sizeof(in));
 assert(in.length > 0 && in.length <= B2L_AMP_SLOT_CAP && in.reserved == 0);
 assert(b2l_amp_plan_good(in.data, in.length));
 while (b2l_amp_plan_next(in.data, in.length, &at, &piece) == 1)
  for (unsigned a = 0; a < 2; a++)
   for (uint32_t i = 0; piece.who >> a & 1 && i < piece.bytes; i += 4) {
    const uint32_t reg = piece.reg + i;
    if (reg >> 16 == 0x0340) {                              /* a word a register: into the packed three bytes, low first */
     const uint32_t word = (reg & 0xffff) / 4, first = word / 4 * 12;
     unsigned long long low = 0; uint32_t r[3]; unsigned char *g = y[a] + first;
     for (int k = 0; k < 3; k++) r[k] = (uint32_t)g[4 * k] << 24 | g[4 * k + 1] << 16 | g[4 * k + 2] << 8 | g[4 * k + 3];
     for (int bit = 0; bit < 24; bit++) {
      const unsigned to = word % 4 * 24 + bit, v = piece.data[i + 3 - bit / 8] >> (bit % 8) & 1;
      r[to / 32] = (r[to / 32] & ~(1u << to % 32)) | (uint32_t)v << to % 32;
     }
     (void)low;
     for (int k = 0; k < 12; k++) g[k] = (unsigned char)(r[k / 4] >> (24 - 8 * (k % 4)));
    } else memcpy(place(a, reg), piece.data + i, 4);
   }
 assert(at == in.length);
 for (int a = 0; a < 2; a++) {
  for (size_t i = 0; i < sizeof(x[a]); i++) printf("%02x", x[a][i]);
  for (size_t i = 0; i < sizeof(y[a]); i++) printf("%02x", y[a][i]);
  for (size_t i = 0; i < sizeof(p[a]); i++) printf("%02x", p[a][i]);
  printf("\n");
 }
 /* cut anywhere, a plan is none; nor is one that names something else than the three memories */
 for (uint32_t n = 0; n < in.length; n += 1 + n / 50) assert(!b2l_amp_plan_good(in.data, n));
 for (unsigned bit = 0; bit < 32; bit++) {
  unsigned char bad[24]; memset(bad, 0, sizeof(bad));
  const uint32_t reg = 0x02000000u ^ (1u << bit), head = 3u << 30 | 16;
  memcpy(bad, &reg, 4); memcpy(bad + 4, &head, 4);
  at = 0;
  const int want = bit >= 2 && bit < 14 && reg + 16 <= 0x02003000u ? 1 : bit == 23 ? 1 : -1;
  assert(b2l_amp_plan_next(bad, sizeof(bad), &at, &piece) == want);
 }
 static const struct { uint32_t reg, head; int r; } some[] = {
  { 0x02002ff0u, 3u << 30 | 16, 1 }, { 0x02002ff4u, 3u << 30 | 16, -1 }, { 0x03804ff0u, 1u << 30 | 16, 1 }, { 0x03804ff4u, 1u << 30 | 16, -1 },
  { 0x02c017f0u, 2u << 30 | 16, 1 }, { 0x03401ff0u, 2u << 30 | 16, 1 }, { 0x02b80000u, 3u << 30 | 16, -1 }, { 0x00002014u, 3u << 30 | 16, -1 },
  { 0x02000000u, 16, -1 }, { 0x02000000u, 3u << 30, -1 }, { 0x02000000u, 3u << 30 | 14, -1 }, { 0x02000002u, 3u << 30 | 16, -1 },
  { 0x02000000u, 3u << 30 | 20, -1 }, { 0x02000000u, 0xffffffffu, -1 }, { 0x02000000u, 0xfffffffcu, -1 },
 };
 for (unsigned i = 0; i < sizeof(some) / sizeof(some[0]); i++) {
  unsigned char b[24]; memset(b, 0, sizeof(b)); memcpy(b, &some[i].reg, 4); memcpy(b + 4, &some[i].head, 4);
  at = 0;
  assert(b2l_amp_plan_next(b, sizeof(b), &at, &piece) == some[i].r);
 }
 at = 25; { unsigned char b[24] = { 0 }; assert(b2l_amp_plan_next(b, sizeof(b), &at, &piece) == -1); }
 return 0;
}
'''


def build(tmp, name, text):
    (tmp / (name + ".c")).write_text(text)
    exe = tmp / name
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(CORE), "-I", str(tmp),
                    str(tmp / (name + ".c")), "-o", str(exe)], check=True)
    return exe


def refused(call, *arguments, why=None):
    try:
        call(*arguments)
    except ValueError as error:
        assert why is None or why in str(error), error
        return
    raise AssertionError("not refused")


def expected(program, tuning):
    """The three memories, from the two files, the other way round: word by word."""
    x, y, p = bytearray(0x3000), bytearray(0x1800), bytearray(0x5000)
    _, words = attach_amp.program(program)
    at = 40
    while at < len(program):
        head, size = struct.unpack_from("<II", program, at)
        kind, offset, data = head >> 24, head & 0xffffff, program[at + 8:at + 8 + size]
        at += 8 + size
        if kind == made.X_PACKED: x[offset * 3:offset * 3 + size] = data
        elif kind == made.Y_PACKED: y[offset * 3:offset * 3 + size] = data
        elif kind == made.P: p[offset * 5:offset * 5 + size] = data
    base = words[14]

    def y_word(n, v):
        g = n // 4 * 12
        group = sum(r << 32 * k for k, r in enumerate(struct.unpack_from(">3I", y, g)))
        group = group & ~(0xffffff << 24 * (n % 4)) | v << 24 * (n % 4)
        struct.pack_into(">3I", y, g, *(group >> 32 * k & 0xffffffff for k in range(3)))
    at = 16
    while at < len(tuning):
        offset, kind, _, _, _, size = struct.unpack_from("<HHIIII", tuning, at)
        data = tuning[at + 20:at + 20 + size]
        at += 20 + size + 3 & ~3
        if kind == made.Y_WORDS:
            for i in range(0, size, 4): y_word(base + (offset + i) // 4, struct.unpack_from(">I", data, i)[0])
        elif kind == made.Y_PACKED:
            y[(base * 3 & ~3) + offset:(base * 3 & ~3) + offset + size] = data    # the file counts from the register, not from the word
    return bytes(x + y + p)


with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    slot = bytes.fromhex(subprocess.run([str(build(tmp, "dump", DUMP))], check=True, capture_output=True, text=True).stdout.strip())
    assert len(slot) == attach_amp.HEADER + attach_amp.CAP and slot[:16] == attach_amp.MAGIC and not any(slot[16:])
    empty = b"leading bytes of the image" + slot + b"and what follows"
    for programs in ((made.wmfw(1), made.wmfw(1)), (made.wmfw(1), made.wmfw(5))):       # the same for both, as the vendor's; and not
        tunings = made.tuning(1), made.tuning(9)
        plan = attach_amp.plan(programs, tunings)
        filled, at = attach_amp.attach(empty, plan)
        assert at == 26 and len(filled) == len(empty) and filled[:26] == empty[:26] and filled[26 + len(slot):] == empty[26 + len(slot):]
        body = filled[at:at + len(slot)]
        assert body[24:56] == hashlib.sha256(plan).digest() and body[56:56 + len(plan)] == plan
        (tmp / "filled.h").write_text("static const unsigned char filled[] = {" + ",".join(map(str, body)) + "};\n")
        run = subprocess.run([str(build(tmp, "read", READ))], capture_output=True, text=True, timeout=60)
        assert run.returncode == 0, run.stderr[-800:]
        assert [bytes.fromhex(line) for line in run.stdout.split()] == [expected(programs[a], tunings[a]) for a in range(2)]
        refused(attach_amp.attach, filled, plan, why="already filled")
    # once for both when the programs are the same file, twice when they are not
    assert len(plan) > len(attach_amp.plan((made.wmfw(1),) * 2, tunings)) + 3000
    refused(attach_amp.attach, empty + slot, plan, why="more than one")
    refused(attach_amp.attach, b"nothing here", plan, why="no slot")
    refused(attach_amp.attach, empty, bytes(attach_amp.CAP + 4), why="does not fit")

good, fine = made.wmfw(), made.tuning()
where = attach_amp.algorithms(attach_amp.program(good)[1])
assert where == {made.FIRMWARE: (0x14, 0), made.ALGORITHM: (0x90, 9)}
refused(attach_amp.program, b"WMFX" + good[4:], why="not a .wmfw")
refused(attach_amp.program, made.wmfw(version=2), why="not a program for this")
refused(attach_amp.program, made.wmfw(core=2), why="not a program for this")
refused(attach_amp.program, good[:-3], why="cut short")
refused(attach_amp.program, good + b"\0\0\0", why="cut short")
refused(attach_amp.program, made.wmfw(extra=made.region(0x33, 0, bytes(12))), why="not known")
refused(attach_amp.program, made.wmfw(extra=made.region(made.X_PACKED, 4092, bytes(24))), why="does not fit")
refused(attach_amp.program, made.wmfw(extra=made.region(made.X_PACKED, 4100, bytes(12))), why="outside")
refused(attach_amp.program, made.wmfw(extra=made.region(made.X_PACKED, 2, bytes(12))))
refused(attach_amp.program, made.wmfw(extra=made.region(made.P, 0, bytes(24))), why="inside a word")
refused(attach_amp.algorithms, {}, why="own list")
refused(attach_amp.tuning, b"WMDX" + fine[4:], where, why="not a tuning")
refused(attach_amp.tuning, fine[:-6], where, why="cut short")
refused(attach_amp.tuning, made.tuning(algorithm=0x78), where, why="has not")

audio = (CORE / "B2LAudio.h").read_text(encoding="utf-8")
assert 'section("__DATA,__b2l_ampdsp")' in audio and "b2l_sha256(plan, n, have);" in audio and "b2l_amp_plan_good(plan, n)" in audio
print("test_amp_plan: ok")
