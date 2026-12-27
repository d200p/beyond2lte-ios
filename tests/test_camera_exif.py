#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 167: what a photograph's file says of how it was taken (userspace/camera27/camera_exif.h, as it is), and that
camera_device.c gives it to every frame under the names iOS looks for."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = (ROOT / 'userspace/camera27/camera_exif.h').read_text(encoding='utf-8')
DEVICE = (ROOT / 'userspace/camera27/camera_device.c').read_text(encoding='utf-8')
SRC = r"""
#include <stdio.h>
#include <stdlib.h>
#include "camera_exif.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define NEAR(a, b) ((a) - (b) < 0.01 && (b) - (a) < 0.01)
int main(void)
{
	NEED(exif_lens(1, 15).f_number == 1.5 && exif_lens(1, 24).f_number == 2.4 && exif_lens(1, 0).f_number == 1.5 && exif_lens(1, 15).on_35mm == 26);
	NEED(exif_lens(2, 24).f_number == 1.9 && exif_lens(2, 0).millimetres == 3.32 && exif_lens(4, 0).on_35mm == 52 && exif_lens(4, 15).f_number == 2.4);
	NEED(exif_lens(3, 0).on_35mm == 13 && exif_lens(3, 24).f_number == 2.2);
	NEED(exif_iso(1) == 50 && exif_iso(0.5) == 50 && exif_iso(4) == 200);
	NEED(NEAR(exif_stops(256), 0) && NEAR(exif_stops(512), 1) && NEAR(exif_stops(128), -1) && NEAR(exif_stops(362), 0.5) && exif_stops(0) == 0);
	/* the rule of daylight: f/16, a hundredth of a second at ISO 100: 15 EV less the 5 of ISO 100, 10 */
	NEED(exif_brightness(0.01, 16, 100) > 9.6 && exif_brightness(0.01, 16, 100) < 9.7 && exif_brightness(0, 1.5, 50) == 0);
	NEED(NEAR(exif_brightness(0.01, 1.5, 50) - exif_brightness(0.01, 1.5, 100), 1) && NEAR(exif_brightness(0.01, 1.5, 50) - exif_brightness(0.02, 1.5, 50), 1));
	puts("what a photograph says of itself: ok"); return 0;
}
"""

# the one function it needs, by halving: the same on every computer
MATH = r"""
static inline double log2(double x)
{
	double r = 0, bit = 0.5;
	while (x >= 2) { x /= 2; r++; }
	while (x < 1) { x *= 2; r--; }
	for (int i = 0; i < 50; i++, bit /= 2) { x *= x; if (x >= 2) { x /= 2; r += bit; } }
	return r;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'math.h').write_text(MATH, encoding='utf-8')
        (d / 'camera_exif.h').write_text(header, encoding='utf-8')
        (d / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-fno-builtin', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
for old, new in [('aperture_tenths == 24', 'aperture_tenths == 15'), ('sensor == 1 && aperture', 'aperture'), ('log2(bias / 256.0)', 'bias'),
                 ('gain < 1 ? 1 : gain', 'gain'), (' - log2(iso / 3.125)', '')]:
    assert HEADER.count(old) == 1, old
    assert run(HEADER.replace(old, new)).returncode != 0, 'not noticed: ' + old
# as many names as keys, in the keys' order
keys = re.findall(r'\bMD_[A-Z0-9_]+\b', re.search(r'enum \{\s*(MD_PORT,.*?)\};', DEVICE, re.S).group(1))
names = re.findall(r'"(\w+)"', re.search(r'md_names\[MD_KEYS\] = \{(.*?)\};', DEVICE, re.S).group(1))
assert keys[-1] == 'MD_KEYS' and len(names) == len(keys) - 1
told = dict(zip(keys, names))
for key, name in {'MD_ISO': 'ISOSpeedRating', 'MD_MILLIMETRES': 'FocalLength', 'MD_ON_35MM': 'FocalLenIn35mmFilm', 'MD_BRIGHTNESS': 'BrightnessValue',
                  'MD_APERTURE': 'Fnumber', 'MD_FNUMBER': 'TargetFNumber', 'MD_BIAS': 'ExposureBias', 'MD_LENS': 'CurrentFocusPosition'}.items():
    assert told[key].replace('kFigCaptureStreamMetadata_', '') == name, key
    assert DEVICE.count(f'md_put(m, {key}, ') == 1, key
assert 'exif_lens(f->sensor, f->aperture)' in DEVICE and 'number_f(exif_stops(s->ae_bias))' in DEVICE and 'number_f(exif_iso(total))' in DEVICE
print(r.stdout.strip())
