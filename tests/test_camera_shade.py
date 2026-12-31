#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The lenses' own shades (userspace/camera27/camera_shade.h), on tables made up here: no real one is in the repository, nor may be.

However such a table could be written, it is read as what it was made from; one that is no lens's shade, or another lens's, or that could be two
things, is not believed; what comes out is even unless asked otherwise, and the ISP has it for the aperture in force, or the estimate.
"""
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
FAKES = runpy.run_path(str(ROOT / "tests/test_camera_isp.py"))["FAKES"]
HEADER = (CAMERA / "camera_shade.h").read_text(encoding="utf-8")
TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *test_getenv(const char *n) { (void)n; return NULL; }
#define getenv test_getenv
#include "camera_isp.c"
#include HEADER
static double size_of(double v) { return v < 0 ? -v : v; }
static uint8_t file[SHADE_BYTES + 8]; static const float known[2] = { 1.4f, 0.9f };
/* what is made up: how strong, where its middle is, how much more the one side has; the colours' own strengths; the first greens at 1 and 2 or as `order' says */
static struct { double k0, k1, mx, my, side; double colour[4]; double noise; unsigned from, lies; bool high, light; } how;
static double shade_at(int c, int x, int y) { const double dx = (x - 16) / 16.0 - how.mx, dy = (y - 12) / 12.0 - how.my, r2 = dx * dx * 0.64 + dy * dy * 0.36; return 1 + how.colour[c] * (how.k0 * r2 + how.k1 * r2 * r2) + how.side * dx * r2; }
static void write_it(void) { srand(3); for (size_t i = 0; i < sizeof file; i++) file[i] = (uint8_t)(rand() >> 5);
	for (int c = 0; c < 4; c++) for (int y = 0; y < 25; y++) for (int x = 0; x < 33; x++) { const double g = shade_at(c, x, y); const int v = (int)((how.light ? 900 / g : 1024 * g) + how.noise * ((rand() >> 4) % 200 / 100.0 - 1) + 0.5);
		const int n = how.lies == 0 ? (y * 33 + x) * 4 + c : how.lies == 1 ? (y * 4 + c) * 33 + x : (c * 25 + y) * 33 + x; uint8_t *p = file + how.from + 2 * n; p[how.high ? 0 : 1] = (uint8_t)(v >> 8); p[how.high ? 1 : 0] = (uint8_t)v; } }
static void usual(void) { memset(&how, 0, sizeof how); how.k0 = 1.6; how.k1 = 1.1; how.colour[0] = 1.12; how.colour[1] = how.colour[2] = 1; how.colour[3] = 0.94; how.noise = 2; how.from = 52; }
static float gain[3][LSC_H][LSC_W], uneven; static const char *why;
static bool good(enum shade_way way) { write_it(); why = shade_read(file, SHADE_BYTES, known, way, gain, &uneven); return why == NULL; }
int main(void) {
	/* every order, both ends of the light: the same comes out, and what was put in */
	for (unsigned from = 0; from <= 52; from += 4) for (unsigned lies = 0; lies < 3; lies++) for (int high = 0; high < 2; high++) for (int light = 0; light < 2; light++) { usual(); how.from = from; how.lies = lies; how.high = high; how.light = light; if (!good(SHADE_EVEN)) { printf("%u %u %d %d: %s\n", from, lies, high, light, why); return 1; }
		for (int y = 0; y < LSC_H; y++) for (int x = 0; x < LSC_W; x++) { const double green = 1 + (shade_at(1, 2 * x, 2 * y) - 1) * 5 / 6, other = 1 + ((shade_at(0, 2 * x, 2 * y) + shade_at(3, 2 * x, 2 * y)) / 2 - 1) * 5 / 6; assert(size_of(gain[1][y][x] - green) < 0.03 && size_of(gain[0][y][x] - other) < 0.03 && gain[0][y][x] == gain[2][y][x]); } assert(uneven < 0.01f); }
	/* the greens elsewhere: found */
	usual(); how.colour[0] = how.colour[3] = 1; how.colour[1] = 1.2; how.colour[2] = 1.1; assert(good(SHADE_EVEN)); assert(size_of(gain[1][0][0] - 1 - (shade_at(0, 0, 0) - 1) * 5 / 6) < 0.03);
	/* its middle is not the sensor's: even it is on both sides; as it lies, and turned, not */
	usual(); how.side = 0.25; how.mx = -0.04; assert(good(SHADE_EVEN) && size_of(gain[1][3][0] - gain[1][3][LSC_W - 1]) < 1e-5 && size_of(gain[1][0][5] - gain[1][LSC_H - 1][5]) < 1e-5 && uneven > 0.03f && uneven < 0.3f); const float mean = gain[1][3][0];
	assert(good(SHADE_AS_IT_LIES) && gain[1][3][0] < mean && gain[1][3][LSC_W - 1] > mean && size_of(gain[1][3][LSC_W - 1] - 1 - (shade_at(1, 32, 6) - 1) * 5 / 6) < 0.03); const float right = gain[1][3][LSC_W - 1]; assert(good(SHADE_TURNED) && gain[1][LSC_H - 1 - 3][0] == right);
	/* what is not believed */
	usual(); write_it(); assert(shade_read(file, SHADE_BYTES - 1, known, SHADE_EVEN, gain, &uneven) != NULL && shade_read(file, 13024, known, SHADE_EVEN, gain, &uneven) != NULL);
	for (size_t i = 0; i < sizeof file; i++) file[i] = (uint8_t)(rand() >> 5); assert(shade_read(file, SHADE_BYTES, known, SHADE_EVEN, gain, &uneven) != NULL); memset(file, 0, sizeof file); assert(shade_read(file, SHADE_BYTES, known, SHADE_EVEN, gain, &uneven) != NULL); memset(file, 0xff, sizeof file); assert(shade_read(file, SHADE_BYTES, known, SHADE_EVEN, gain, &uneven) != NULL); memset(file, 4, sizeof file); assert(shade_read(file, SHADE_BYTES, known, SHADE_EVEN, gain, &uneven) != NULL);
	usual(); how.k0 = 0.3; how.k1 = 0.1; assert(!good(SHADE_EVEN)); usual(); how.k0 = 4; how.k1 = 3; assert(!good(SHADE_EVEN)); usual(); how.side = 1.6; assert(!good(SHADE_EVEN)); usual(); how.colour[0] = 0.5; how.colour[3] = 1.7; assert(!good(SHADE_EVEN)); usual(); how.noise = 180; how.k0 = 1; how.k1 = 0.8; assert(!good(SHADE_EVEN) && strstr(why, "smooth") != NULL); usual(); how.noise = 400; assert(!good(SHADE_EVEN));
	usual(); how.k0 = 5; how.k1 = -3.1; assert(!good(SHADE_EVEN) || gain[1][0][0] < 5);
	/* written so: the file's facts */
	usual(); how.noise = 0; assert(good(SHADE_EVEN)); float corner[2]; shade_corner(gain[1], corner); assert(size_of(corner[0] - 1.6 * 5 / 6) < 0.03 && size_of(corner[1] - 1.1 * 5 / 6) < 0.03);
	/* the ISP: the table of the aperture in force; one alone for both; none, the estimate, as ever */
	static struct isp_shade two; two.tables = 2; for (int t = 0; t < 2; t++) for (int c = 0; c < 3; c++) for (int y = 0; y < LSC_H; y++) for (int x = 0; x < LSC_W; x++) two.table[t].gain[c][y][x] = 1 + (float)(x + y + c) / (t ? 40 : 20); two.table[0].corner[0] = 1.5f; two.table[1].corner[0] = 0.9f;
	static struct isp isp; float now[2]; isp_init(&isp); assert(isp_own_tuning(&isp, 1)); assert(isp.shade == NULL); isp.aperture = 15; isp.lsc.on = false; isp_general(&isp, 1); const float estimate = isp.lsc.gain[1][0][0]; assert(size_of(estimate - 3.3) < 1e-4); isp_corner(&isp, now); assert(size_of(now[0] - 1.4) < 1e-6);
	isp.shade = &two; isp.lsc.on = false; isp_general(&isp, 1); assert(!memcmp(isp.lsc.gain, two.table[0].gain, sizeof isp.lsc.gain) || size_of(isp.lsc.gain[2][4][9] - two.table[0].gain[2][4][9]) < 1e-6); isp_corner(&isp, now); assert(now[0] == 1.5f); isp.aperture = 24; isp.lsc.on = false; isp_general(&isp, 1); assert(size_of(isp.lsc.gain[0][4][9] - two.table[1].gain[0][4][9]) < 1e-6); isp_corner(&isp, now); assert(now[0] == 0.9f);
	two.tables = 1; isp.lsc.on = false; isp_general(&isp, 1); assert(size_of(isp.lsc.gain[0][4][9] - 1 - 0.7 * (two.table[0].gain[0][4][9] - 1)) < 1e-6); isp.shade = NULL; isp.aperture = 15; isp.lsc.on = false; isp_general(&isp, 1); assert(isp.lsc.gain[1][0][0] == estimate);
	puts("camera lens shade tests passed"); return 0;
}
'''
BROKEN = [
    ("anything is smooth, and only one thing", "if (!(least < 0.02f)) {\n\t\treturn \"no order of it is smooth\";\n\t}\n\tif (next < least * 1.5f + 0.0005f) {", "if (false) {"),
    ("only one way to write it", "for (unsigned lies = 0; lies < 3; lies++) {", "for (unsigned lies = 0; lies < 1; lies++) {"),
    ("light taken for gains", "edge > middle ? full[c][y][x] / middle : middle / full[c][y][x]", "full[c][y][x] / middle"),
    ("another lens's believed", "if (sum - 1 < 0.4f * (want - 1) || sum - 1 > 2.2f * (want - 1)) {", "if (false) {"),
    ("corners that are not alike", "if (high > low * 1.6f) {", "if (false) {"),
    ("colours that are not alike", "if (v > mean * 1.35f || v < mean / 1.35f) {", "if (false) {"),
    ("the greens where they always are", "if (i == 0 || off < nearest) {", "if (i == 0) {"),
    ("all of the corners' noise too", "#define SHADE_TAKEN     (5 / 6.0f)", "#define SHADE_TAKEN     (1.0f)"),
    ("one side for both", "+ full[c][Y][Xm] + full[c][Ym][X] + full[c][Ym][Xm]) / 4", "+ full[c][Y][X] + full[c][Ym][X] + full[c][Ym][X]) / 4"),
    ("every other size taken", "if (bytes != SHADE_BYTES) {", "if (bytes > SHADE_BYTES) {"),
]

if __name__ == "__main__":
    model = (ROOT / "xnu-overlay/bsd/dev/camera/b2l_cam_model.h").read_text(encoding="utf-8")
    device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
    # the kernel's list of the tables and this one's: two of the wide camera, then the telephoto's, the ultra-wide's, the front one's
    assert [w for w in model[model.index("b2l_cam_shades[] = {"):].split("};")[0].replace("{", " ").replace(",", " ").split() if w.startswith("B2L_CAM_")] == [
        "B2L_CAM_WIDE", "B2L_CAM_WIDE", "B2L_CAM_TELE", "B2L_CAM_ULTRA", "B2L_CAM_FRONT"]
    assert "files[5] = { { 0, 0 }, { 0, 2 }, { 4, 1 }, { 3, 1 }, { 2, 1 } }" in device
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)

        def made(name, text, *more):
            (tmp / f"{name}.h").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(TEST.replace("#include HEADER", f'#include "{name}.h"'), encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable",
                            "-Wno-unused-parameter", "-I", str(tmp / "fake"), "-I", str(CAMERA), "-I", str(tmp), *more, str(tmp / f"{name}.c"), "-o",
                            str(tmp / name), "-lm"], check=True)
            return tmp / name

        subprocess.run([str(made("t", HEADER))], check=True)
        for i, (what, old, new) in enumerate(BROKEN):
            assert HEADER.count(old) == 1, (what, HEADER.count(old))
            assert subprocess.run([str(made(f"b{i}", HEADER.replace(old, new), "-Wno-error", "-w"))], capture_output=True).returncode != 0, f"not noticed: {what}"
        print(f"{len(BROKEN)} wrong readings noticed")
