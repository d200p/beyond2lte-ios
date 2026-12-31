#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""RAW photographs (userspace/camera27/camera_raw.h).

The values that go into the file are the sensor's, each sixteen times over and in its own place, half turned for the sensor that lies the other way
up; the order of the colours that is named is the one that is given; a frame that is not what was promised is not taken for it; the file's facts
make a grey card grey and flat, by the sums a program that opens it does; and which photographs were asked for with a RAW is not mixed up.
"""
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
FAKES = runpy.run_path(str(ROOT / "tests/test_camera_isp.py"))["FAKES"]
HEADER = (CAMERA / "camera_raw.h").read_text(encoding="utf-8")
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
enum { W = 64, H = 24, S = W / 4 * 5 + 6, T = 2 * W + 10 };
static unsigned at(const uint8_t *raw, unsigned x, unsigned y) { const uint8_t *g = raw + y * S + x / 4 * 5; return (unsigned)g[x % 4] << 2 | (g[4] >> 2 * (x % 4) & 3); }
/* red 0, green 1, blue 2 at a place of the order `n' names */
static int colour(uint32_t n, unsigned x, unsigned y) { const char order[4][5] = { "rggb", "grbg", "gbrg", "bggr" }; const char a = (char)(n >> 24), b = (char)(n >> 16); assert((n & 0xff) == '4');
	for (int i = 0; i < 4; i++) { const char *o = order[i]; if (o[0] == a && o[1] == b && o[2] == (char)(n >> 8)) return o[y % 2 * 2 + x % 2] == 'r' ? 0 : o[y % 2 * 2 + x % 2] == 'g' ? 1 : 2; } assert(0); return -1; }
int main(void) {
	static uint8_t raw[H * S], out[H * T], whole[H * T]; struct hakios_camera_frame f = { .width = W, .height = H, .stride = S, .format = 1, .sensor = 1 }; srand(7); for (size_t i = 0; i < sizeof raw; i++) raw[i] = (uint8_t)(rand() >> 4);
	for (int turned = 0; turned < 2; turned++) { memset(out, 0xAB, sizeof out); memset(whole, 0xAB, sizeof whole); raw_rows(&f, raw, whole, T, turned, 0, H); for (unsigned i = 0; i < 7; i++) raw_rows(&f, raw, out, T, turned, H * i / 7, H * (i + 1) / 7); assert(!memcmp(out, whole, sizeof out));
		for (unsigned y = 0; y < H; y++) { const uint16_t *o = (const void *)(out + y * T); for (unsigned x = 0; x < W; x++) assert(o[x] == 16 * (turned ? at(raw, W - 1 - x, H - 1 - y) : at(raw, x, y)) && o[x] <= RAW_WHITE); for (unsigned i = 2 * W; i < T; i++) assert(out[y * T + i] == 0xAB); }
		/* the colours are where the name says, in the turned one too */
		for (uint32_t b = 0; b < 4; b++) for (unsigned y = 0; y < 4; y++) for (unsigned x = 0; x < 4; x++) assert(colour(raw_format(b, turned), x, y) == (turned ? colour(raw_format(b, false), W - 1 - x, H - 1 - y) : colour(raw_format(b, false), x, y))); }
	assert(raw_format(1, false) == 0x67726234 && raw_format(1, true) == 0x67627234 && raw_format(0, false) == 0x72676734 && raw_format(3, false) == 0x62676734);
	/* what was promised, and nothing else */
	f = (struct hakios_camera_frame){ .width = 4032, .height = 3024, .stride = 5040, .format = 1, .sensor = 1, .black = 64, .bayer = 1 }; assert(raw_fits(&f)); f.width = 2016; assert(!raw_fits(&f)); f.width = 4032; f.height = 1512; assert(!raw_fits(&f)); f.height = 3024; f.stride = 5039; assert(!raw_fits(&f)); f.stride = 5040; f.format = 2; assert(!raw_fits(&f)); f.format = 1; f.sensor = 0; assert(!raw_fits(&f)); f.sensor = 9; assert(!raw_fits(&f)); f.sensor = 3; assert(!raw_fits(&f)); f.width = 4608; f.height = 3456; f.stride = 5760; assert(raw_fits(&f));
	/* the facts: a white card under each light, as the sensor sees it, is grey by the file's own sums; and as light in the corner as in the middle */
	static const float lights[2][3] = { { 1.0985f, 1, 0.3558f }, { 0.9505f, 1, 1.0891f } };
	for (uint32_t sensor = 1; sensor < 5; sensor++) for (int l = 0; l < 2; l++) { struct isp isp; struct raw_facts r; float c[3] = { 0 }; isp_init(&isp); assert(isp_own_tuning(&isp, sensor)); f.sensor = sensor;
		const struct sensor_colour *s = NULL; for (size_t i = 0; i < sizeof sensor_colours / sizeof *sensor_colours; i++) if (sensor_colours[i].sensor == sensor) s = &sensor_colours[i];
		for (int j = 0; j < 9; j++) c[j / 3] += s->from_xyz[1 - l][j] / 1024.0f * lights[l][j % 3];
		isp.wb[0] = c[1] / c[0]; isp.wb[1] = 1; isp.wb[2] = c[1] / c[2]; isp.digital = 2.828427f; assert(raw_facts(&r, &f, &isp)); assert(r.black == 1024 && size_of(r.exposure - 1.5) < 1e-4 && r.width == f.width && strstr(r.name, "Galaxy S10") != NULL);
		float most = 0, seen[3] = { 0 }; for (int j = 0; j < 9; j++) seen[j / 3] += r.from_xyz[l][j] * lights[l][j % 3]; for (int k = 0; k < 3; k++) most = r.neutral[k] > most ? r.neutral[k] : most; assert(most == 1);
		for (int k = 0; k < 3; k++) assert(size_of(r.neutral[k] / r.neutral[1] - seen[k] / seen[1]) < 1e-3);
		isp.aperture = 15; isp.lsc.on = false; isp_general(&isp, 1); assert(raw_facts(&r, &f, &isp)); for (int y = 0; y < LSC_H; y += 3) for (int x = 0; x < LSC_W; x += 4) { const double X = (double)x / (LSC_W - 1) - r.vignette[5], Y = (double)y / (LSC_H - 1) - r.vignette[6], r2 = (X * X * 16 + Y * Y * 9) / 6.25; assert(size_of(1 + r.vignette[0] * r2 + r.vignette[1] * r2 * r2 - isp.lsc.gain[1][y][x]) < 1e-3); }
		isp.aperture = 24; isp.lsc.on = false; isp_general(&isp, 1); assert(raw_facts(&r, &f, &isp)); assert(size_of(1 + r.vignette[0] + r.vignette[1] - isp.lsc.gain[1][0][0]) < 1e-3); isp.wb[2] = 0; assert(!raw_facts(&r, &f, &isp)); isp.wb[2] = 1; isp.digital = 0; assert(!raw_facts(&r, &f, &isp)); isp.digital = 1; f.sensor = 0; assert(!raw_facts(&r, &f, &isp)); }
	/* which of those that wait: a RAW, two plain ones, a RAW; one that is put back is the first again */
	uint32_t which = 0; unsigned n = 0; const bool asked[6] = { 1, 0, 0, 1, 0, 1 }; for (n = 0; n < 6; n++) which = raw_asked(which, n, asked[n]); for (unsigned i = 0; i < 6; i++) { assert((which & 1) == asked[i]); which = which >> 1 << 1 | (which & 1); which >>= 1; } assert(which == 0); assert(raw_asked(5, 40, true) == 5);
	puts("camera RAW tests passed"); return 0;
}
'''
BROKEN = [
    ("ten bits as they are", "#define RAW_STEPS       16", "#define RAW_STEPS       1"),
    ("the lower bits of the next one", "o[1] = (uint16_t)((g[1] << 2 | (low >> 2 & 3)) * RAW_STEPS);", "o[1] = (uint16_t)((g[1] << 2 | (low >> 4 & 3)) * RAW_STEPS);"),
    ("turned, and called what it was", "names[turned ? 3 - (bayer & 3) : bayer & 3]", "names[bayer & 3]"),
    ("the rows turned and not the columns", "*--o = (uint16_t)((g[0]", "*o++ = (uint16_t)((g[0]"),
    ("one for four taken", "f->width == raw_sizes[f->sensor][0] && ", ""),
    ("the lights the wrong way round", "r->from_xyz[0][j] = (float)s->from_xyz[1][j] / 1024;", "r->from_xyz[0][j] = (float)s->from_xyz[0][j] / 1024;"),
    ("the gains for what is grey", "r->neutral[c] = least / isp->wb[c];", "r->neutral[c] = isp->wb[c] / least;"),
    ("black in the sensor's steps", "(int)f->black * RAW_STEPS", "(int)f->black"),
    ("the smaller aperture forgotten", "isp_corner(isp, r->vignette);", "r->vignette[0] = isp->corner[0]; r->vignette[1] = isp->corner[1];"),
    ("a RAW for whoever asks next", "raw && n < 32 ? which | 1u << n : which", "raw ? which | 1u : which"),
]

if __name__ == "__main__":
    device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
    # it hangs on the picture before the graph has it, and the graph finds the file's facts on it
    make = device[device.index("\nphoto_make(void *context"):]
    make = make[:make.index("\n}\n")]
    assert make.index("picture_raw(") < make.index("picture_give(")
    assert (CAMERA / "camera27.c").read_text(encoding="utf-8").count("hakios_camera_raw_says(sample_buffer);") == 1
    # every place that takes a photograph off the count takes its bit too
    assert device.count("s->stills_raw >>= 1;") == device.count("s->stills_wanted--;") + device.count("s->stills_wanted -= s->stills_wanted != 0;") == 2
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)

        def made(name, text, *more):
            (tmp / f"{name}.h").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(TEST.replace("#include HEADER", f'#include "{name}.h"'), encoding="utf-8")
            subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter",
                            "-I", str(tmp / "fake"), "-I", str(CAMERA), "-I", str(tmp), *more, str(tmp / f"{name}.c"), "-o", str(tmp / name), "-lm"], check=True)
            return tmp / name

        subprocess.run([str(made("t", HEADER))], check=True)
        for i, (what, old, new) in enumerate(BROKEN):
            assert HEADER.count(old) == 1, (what, HEADER.count(old))
            assert subprocess.run([str(made(f"b{i}", HEADER.replace(old, new), "-Wno-error", "-w"))], capture_output=True).returncode != 0, f"not noticed: {what}"
        print(f"{len(BROKEN)} wrong RAWs noticed")
