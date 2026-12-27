#!/usr/bin/env python3
"""The wide lens held against the hand's shaking (round 168): what of the module's memory is believed, and what the processor
beside the lens is told. The driver that says it is tried whole in test_camera_driver.py."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "xnu-overlay/bsd/dev/camera"
PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_cam_steady.h"
static void bytes_of(float v, uint8_t out[4]) { uint32_t w; memcpy(&w, &v, 4); for (int i = 0; i < 4; i++) out[i] = (uint8_t)(w >> (8 * i)); }
static const struct b2l_cam_steady_write *find(const struct b2l_cam_steady_write *all, unsigned n, uint16_t reg) { const struct b2l_cam_steady_write *f = NULL; for (unsigned i = 0; i < n; i++) if (all[i].reg == reg) { assert(f == NULL); f = &all[i]; } return f; }
int
main(void)
{
    struct b2l_cam_steady_write all[B2L_CAM_STEADY_WRITES + 1];
    uint8_t gains[8], shifts[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, b[4];
    /* numbers: those a gain can be, either way round; not what an empty or a foreign memory holds */
    static const float good[] = { 0.02f, 0.5f, 1.0f, -1.25f, 12.5f, 127.0f }, bad[] = { 0.0f, -0.0f, 0.001f, 128.0f, 5000.0f, 1e30f, 1e-30f };
    for (unsigned i = 0; i < sizeof(good) / sizeof(good[0]); i++) { bytes_of(good[i], b); assert(b2l_cam_steady_number(b)); }
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) { bytes_of(bad[i], b); assert(!b2l_cam_steady_number(b)); }
    memset(b, 0xff, 4); assert(!b2l_cam_steady_number(b));
    memset(gains, 0xff, 8); assert(b2l_cam_steady_plan(gains, shifts, all) == 0);
    memset(gains, 0, 8); assert(b2l_cam_steady_plan(gains, shifts, all) == 0);
    bytes_of(1.1f, gains); assert(b2l_cam_steady_plan(gains, shifts, all) == 0);      /* one of the two is not enough */
    bytes_of(0.9f, gains + 4);
    memset(all, 0xa5, sizeof(all));
    const unsigned n = b2l_cam_steady_plan(gains, shifts, all);
    assert(n > 8 && n <= B2L_CAM_STEADY_WRITES && all[B2L_CAM_STEADY_WRITES].bytes == 0xa5);
    const struct b2l_cam_steady_write *x = find(all, n, 0x254), *y = find(all, n, 0x258);
    assert(x->bytes == 4 && !memcmp(x->value, gains, 4) && y->bytes == 4 && !memcmp(y->value, gains + 4, 4));
    assert(!memcmp(find(all, n, 0x442)->value, shifts, 2) && !memcmp(find(all, n, 0x444)->value, shifts + 2, 2) && find(all, n, 0x440)->value[0] == 1);
    assert(find(all, n, 0x240)->value[0] == 1 && find(all, n, 0x241)->value[0] == 1 && find(all, n, 0x242)->value[0] == 0x20);
    assert(find(all, n, 0xbe)->value[0] == 1 && find(all, n, B2L_CAM_STEADY_HOW)->value[0] == 0);
    assert(find(all, n, 0x238)->bytes == 2 && (find(all, n, 0x238)->value[0] | find(all, n, 0x238)->value[1] << 8) == 1000);
    for (unsigned i = 0; i < n; i++) assert(all[i].bytes >= 1 && all[i].bytes <= 4 && all[i].reg != B2L_CAM_STEADY_GO);     /* "hold" is the driver's to say, last */
    memset(shifts, 0xff, 4); const unsigned less = b2l_cam_steady_plan(gains, shifts, all);
    assert(less == n - 3 && !find(all, less, 0x442) && !find(all, less, 0x440));       /* never written: not told */
    const unsigned tests = sizeof(b2l_cam_steady_test) / sizeof(b2l_cam_steady_test[0]);
    assert(b2l_cam_steady_test[tests - 1].reg == B2L_CAM_STEADY_TEST && find(b2l_cam_steady_test, tests, 0xbe)->value[0] == 1);
    puts("steady: the memory's numbers, what is told, the maker's test PASS");
    return 0;
}
'''
def run(header):
    with tempfile.TemporaryDirectory() as tmp:
        d = Path(tmp)
        (d / "b2l_cam_steady.h").write_text(header, encoding="utf-8")
        (d / "t.c").write_text(PROGRAM, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-const-variable", "-fsanitize=address,undefined", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True)
real = (CAMERA / "b2l_cam_steady.h").read_text(encoding="utf-8")
good = run(real)
assert good.returncode == 0, good.stdout + good.stderr
print(good.stdout, end="")
for what, old, new in (
        ("an empty memory believed", "power < 127 + 7", "power <= 255"),
        ("one gain enough", "!b2l_cam_steady_number(gains) || !b2l_cam_steady_number(gains + 4)", "!b2l_cam_steady_number(gains)"),
        ("the two axes changed over", "0x0254 + 4 * i", "0x0258 - 4 * i"),
        ("a memory never written told", "!= 0xff) {", "!= 0x100) {"),
        ("the gyroscope the wrong way round", "{ 0x0242, 1, { 0x20 } }", "{ 0x0242, 1, { 0 } }")):
    assert real.count(old) == 1, what
    assert run(real.replace(old, new)).returncode != 0, "not told: " + what
print("5 broken variants told")
