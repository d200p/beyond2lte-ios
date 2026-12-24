#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""CarPlay's picture tried without a car (userspace/b2l-h264-check.c, b2l_h264_check.h).

Its parts that need no iPhone, on any computer: the pattern has the same detail in every quarter of the height and moves;
a picture that is all there measures 100 % and no error, one whose lowest quarter has lost its detail (what the car showed
in boot 153) shows it in that quarter alone; the pieces of a frame are counted and the last one's first macroblock is
read; data that does not add up is refused; and only a run with every picture there is called good.

On a Mac the program itself is built and run, with the car's encoder of this tree (userspace/b2l-vtenc-car.c) in front of the
Mac's own: what it prints goes to the log of the build, to be read before the phone gets it. A Mac's encoder that is not good
does not stop the build, it is another system's. Pictures that two programs cannot share do: those are ours to ask for. So
does a program that falls (boot 156: the car's encoder read an argument that is not there), and an encoder that keeps back as
many pictures as CarPlay lets be inside it (boot 158: each waited for the other).
Round 148: on the Mac of build 141 it did not come to an end, before the car's encoder had said a word. Where it stands then
goes to the log too (sample).
"""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
TEST = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_h264_check.h"
enum { W = 1920, H = 640, ROW = 2048 };
static uint8_t *picture;
static void draw(unsigned t) { for (unsigned y = 0; y < H; y++) for (unsigned x = 0; x < W; x++) picture[y * ROW + x] = b2l_h264_luma(x, y, t); }
static uint64_t gap(int a, int b) { return (uint64_t)(a > b ? a - b : b - a); }
static struct b2l_h264_result measure(unsigned t) {
 struct b2l_h264_result r; memset(&r, 0, sizeof(r));
 for (unsigned i = 0; i < 4; i++) b2l_h264_compare(picture, ROW, W, H / 4 * i, H / 4 * (i + 1), t, &r.error[i], &r.detail[i]);
 r.given = r.shared = r.out = 15; r.held = 1; r.decoded = 15; r.last = 14; return r;
}
int main(int argc, char **argv) {
 (void)argc; picture = malloc(ROW * H); assert(picture); memset(picture, 9, ROW * H);
 /* all there: 100 %, no error, in every quarter; and there is detail to lose in each, much the same */
 draw(14); struct b2l_h264_result r = measure(14);
 for (int i = 0; i < 4; i++) assert(r.detail[i] == 100 && r.error[i] == 0);
 assert(b2l_h264_good(&r));
 uint64_t edges[4] = { 0 };
 for (unsigned y = 0; y < H; y++) for (unsigned x = 1; x < W; x++) edges[y / (H / 4)] += gap(picture[y * ROW + x], picture[y * ROW + x - 1]);
 for (int i = 0; i < 4; i++) assert(edges[i] > W * H / 4 * 5ull && edges[i] * 10 > edges[0] * 8 && edges[i] * 8 < edges[0] * 10);
 /* it moves: the picture before is not this one */
 r = measure(13); assert(r.error[0] > 60 && !b2l_h264_good(&r));
 draw(3); { uint8_t was = picture[100 * ROW + 504]; draw(4); assert(picture[100 * ROW + 500] == was); }
 /* the car's picture of boot 153: the lowest quarter in flat blocks of 16 x 16 */
 draw(14);
 for (unsigned y = H / 4 * 3; y < H; y += 16) for (unsigned x = 0; x < W; x += 16) {
  unsigned sum = 0;
  for (unsigned j = 0; j < 256; j++) sum += picture[(y + j / 16) * ROW + x + j % 16];
  for (unsigned j = 0; j < 256; j++) picture[(y + j / 16) * ROW + x + j % 16] = (uint8_t)(sum / 256);
 }
 r = measure(14);
 for (int i = 0; i < 3; i++) assert(r.detail[i] == 100 && r.error[i] == 0);
 assert(r.detail[3] < 30 && r.error[3] > 50 && !b2l_h264_good(&r));
 /* each other way of not being good */
 draw(14);
 r = measure(14); r.dropped = 1; assert(!b2l_h264_good(&r));
 r = measure(14); r.out = 1; assert(!b2l_h264_good(&r));
 r = measure(14); r.shared = 0; assert(!b2l_h264_good(&r));                       /* boot 155 */
 r = measure(14); r.shared = 14; assert(!b2l_h264_good(&r));
 r = measure(14); r.held = 2; assert(!b2l_h264_good(&r));                         /* boot 158 */
 r = measure(14); r.failed = 1; assert(!b2l_h264_good(&r));
 r = measure(14); r.last = 0; assert(!b2l_h264_good(&r));
 r = measure(14); r.decoded = 0; assert(!b2l_h264_good(&r));
 memset(&r, 0, sizeof(r)); assert(!b2l_h264_good(&r));
 /* the pieces: 4-byte lengths; kinds 1 and 5 are pictures; first_mb 0 is '1', 3600 is 11 zeros and 0xe11 */
 unsigned first = 7;
 const uint8_t one[] = { 0,0,0,2, 6,1, 0,0,0,3, 0x65,0x88,0x80 };                /* an SEI, then an IDR piece from 0 */
 assert(b2l_h264_slices(one, sizeof(one), &first) == 1 && first == 0);
 const uint8_t two[] = { 0,0,0,2, 0x41,0x9a, 0,0,0,5, 0x41,0x00,0x1c,0x22,0x80 };
 assert(b2l_h264_slices(two, sizeof(two), &first) == 2 && first == 3600);
 assert(b2l_h264_slices(two, sizeof(two) - 1, &first) == -1);                     /* cut */
 assert(b2l_h264_whole(one, sizeof(one)) == 1 && !b2l_h264_whole(two, sizeof(two)) && !b2l_h264_whole(one, 11) && !b2l_h264_whole(one, 0));
 const uint8_t zero[] = { 0,0,0,0 }, tail[] = { 0,0,0,2, 0x41,0x9a, 0,0 }, blank[] = { 0,0,0,4, 0x41,0,0,0 };
 assert(b2l_h264_slices(zero, sizeof(zero), &first) == -1 && b2l_h264_slices(tail, sizeof(tail), &first) == -1);
 assert(b2l_h264_slices(blank, sizeof(blank), &first) == -1 && b2l_h264_slices(one, 0, &first) == 0);
 { /* whatever comes in, nothing outside is read (the sanitizer watches) */
  uint32_t seed = 1;
  for (int k = 0; k < 20000; k++) {
   size_t n = (seed = seed * 1103515245u + 12345u) >> 16 & 31; uint8_t *d = malloc(n + !n);
   for (size_t i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; d[i] = i % 4 < 3 && (seed >> 20 & 3) ? 0 : (uint8_t)(seed >> 16) & 15; }
   int got = b2l_h264_slices(d, n, &first); assert(got >= -1 && got < 8);
   got = b2l_h264_whole(d, n); assert(got == 0 || got == 1); free(d);
  }
 }
 { /* once in a boot, also when the first did not come back; without a name or a file, each time */
  char path[600]; snprintf(path, sizeof(path), "%s.boot", argv[0]); remove(path);
  assert(b2l_h264_first_time(path, "A-1") == 1 && b2l_h264_first_time(path, "A-1") == 0 && b2l_h264_first_time(path, "A-1") == 0);
  assert(b2l_h264_first_time(path, "A-12") == 1 && b2l_h264_first_time(path, "A-1") == 1 && b2l_h264_first_time(path, "A-1") == 0);
  assert(b2l_h264_first_time(path, "") == 1 && b2l_h264_first_time(path, NULL) == 1 && b2l_h264_first_time(path, "A-1") == 0);
  char far[640]; snprintf(far, sizeof(far), "%s/none/x", path);
  assert(b2l_h264_first_time(far, "A-1") == 1 && b2l_h264_first_time(far, "A-1") == 1); remove(path);
 }
 free(picture); puts("test_h264_check: ok"); return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I", str(ROOT / "userspace"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())
    if sys.platform == "darwin":
        program = tmp / "check"
        subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-four-char-constants", "-DB2L_H264_CHECK_MAIN",
                        "-I", str(ROOT / "userspace"), str(ROOT / "userspace/b2l-h264-check.c"), str(ROOT / "userspace/b2l-vtenc-car.c"),
                        "-framework", "CoreFoundation", "-framework", "CoreMedia", "-framework", "CoreVideo", "-framework", "VideoToolbox", "-o", str(program)], check=True)
        said = tmp / "said"
        with said.open("w") as out:
            ran = subprocess.Popen([str(program)], stdout=out, stderr=subprocess.STDOUT)
            fell = False
            try:
                ran.wait(timeout=60)
                how = f"exit {ran.returncode}"
                fell = ran.returncode < 0
            except subprocess.TimeoutExpired:
                how = "not finished in 60 s"
                at = subprocess.run(["sample", str(ran.pid), "1", "-mayDie"], capture_output=True, text=True, errors="replace").stdout
                lines = at.splitlines()
                first = next((i for i, l in enumerate(lines) if l.startswith("Call graph")), 0)
                how += "; it stands at:\n" + "\n".join(lines[first:first + 45])
                ran.kill()
                ran.wait()
        print(f"on this Mac ({how}):\n{said.read_text(errors='replace')}")
        assert ran.returncode != 2, "the car's encoder gives pictures two programs cannot share"
        assert ran.returncode != 4, "the car's encoder keeps pictures back: the virtual display would wait for them for ever"
        assert not fell, "the car's encoder ends the program it is in"
source = (ROOT / "userspace/b2l-h264-check.c").read_text(encoding="utf-8")
assert "kVTEncodeInfo_FrameDropped" in source and "kCFBooleanFalse };\n" in source
assert "IOSurfacePropertiesKey" not in source and "IOSurfaceProperties" not in source      # the virtual display does not ask for them
print("test_h264_check: sources ok")
