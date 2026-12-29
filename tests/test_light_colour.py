#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: the colour of the light for True Tone (b2l_light_colour.h): known lights where the CIE's tables have them, no step along
the curve, X, Y and Z from candle to full sun without running over, and the last good colour kept in the dark, under coloured lamps and
for nonsense. Then the logic broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HDR = ROOT / "xnu-overlay/iokit/Kernel/arm/hid/b2l_light_colour.h"
SRC = r"""
#include <stdio.h>
static int away(int a) { return a < 0 ? -a : a; }
#include "b2l_light_colour.h"
#define NEED(v) do { if (!(v)) { printf("%d: %s\n", __LINE__, #v); return 1; } } while (0)
int main(void)
{
	/* the CIE's own: D50, D55, D65, D75; the glowing body: A (2856 K), 3000 K */
	static const int32_t known[][3] = { { 5003, 345670, 358500 }, { 5503, 332420, 347430 }, { 6504, 312720, 329020 }, { 7504, 299020, 314850 },
		{ 2856, 447570, 407450 }, { 3000, 436900, 404100 } };
	struct b2l_light_colour c = { 0 };
	int64_t v[3], w[3];
	int32_t x, y, px = 0, py = 0;

	for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		b2l_light_point(known[i][0], &x, &y);
		if (away(x - known[i][1]) > 700 || away(y - known[i][2]) > 700) { printf("%d K: %d %d\n", known[i][0], x, y); return 1; }
	}
	for (int32_t k = B2L_LIGHT_COLDEST; k <= B2L_LIGHT_HOTTEST; k++) {
		b2l_light_point(k, &x, &y);
		if (px != 0) { NEED(x <= px + 1 && px - x < 200 && away(y - py) < 200); }      /* always bluer, never a step */
		px = x; py = y;
	}
	/* before the first good reading: the panel's white */
	NEED(b2l_light_xyz(&c, 5, 3000, v) == 6504 && c.kelvin == 0 && v[1] == 5 * 65536);
	NEED(v[0] > v[1] * 94 / 100 && v[0] < v[1] * 96 / 100 && v[2] > v[1] * 108 / 100 && v[2] < v[1] * 110 / 100);
	NEED(b2l_light_xyz(&c, 60, 3000, v) == 3000 && v[0] > v[1] && v[2] < v[1] / 2);
	NEED(b2l_light_xyz(&c, 59, 6500, v) == 3000);
	NEED(b2l_light_xyz(&c, 300, 12000, v) == 3000 && b2l_light_xyz(&c, 300, 20000, v) == 3000);     /* a violet lamp */
	NEED(b2l_light_xyz(&c, 300, 0, v) == 3000 && b2l_light_xyz(&c, 300, 1000, v) == 3000 && b2l_light_xyz(&c, 300, -5, v) == 3000);
	(void)b2l_light_xyz(&c, 1, 6500, w);
	NEED(b2l_light_xyz(&c, 0, 6500, v) == 3000 && v[1] == 4096 && v[0] >= w[0] / 16 - 1 && v[0] <= w[0] / 16 + 1 && v[2] >= w[2] / 16 - 1 && v[2] <= w[2] / 16 + 1);   /* no light, the same colour */
	NEED(b2l_light_xyz(&c, -7, 6500, v) == 3000 && v[1] == 4096);
	NEED(b2l_light_xyz(&c, 200, 2700, v) == 2700 && b2l_light_xyz(&c, 200, 8000, v) == 8000);
	for (int32_t k = B2L_LIGHT_COLDEST; k <= B2L_LIGHT_HOTTEST; k += 100) {        /* the two ways it is given: neither runs over */
		(void)b2l_light_xyz(&c, 19999, k, v);
		(void)b2l_light_xyz(&c, 200000, k, w);
		for (int i = 0; i < 3; i++) { NEED(v[i] >= 0 && v[i] < 0x7fffffffll && (w[i] >> 16) < 0x7fffffffll && w[i] > 0); }
	}
	printf("ok\n");
	return 0;
}
"""
BROKEN = [
    ("lux >= B2L_LIGHT_LEAST_LUX && ", "", "the panel's own light"),
    ("kelvin <= B2L_LIGHT_HOTTEST", "kelvin <= 99999", "a coloured lamp"),
    ("kelvin >= B2L_LIGHT_COLDEST && ", "", "no temperature at all"),
    ("t - 3500;", "0;", "a step where the curves meet"),
    ("t <= 7000 ? -4607", "t <= 5000 ? -4607", "the wrong half of daylight's curve"),
    ("xyz[2] = xyz[1] * (1000000 - x - y) / y;", "xyz[2] = xyz[1] * (1000000 - x - y) / 1000000;", "Z not over y"),
    ("lux > 0 ? (int64_t)lux * 65536", "true ? (int64_t)lux * 65536", "less than no light"),
    ("65536 : 4096;", "65536 : 0;", "no colour without light"),
    ("c->kelvin != 0 ? c->kelvin : B2L_LIGHT_WHITE", "c->kelvin", "no colour before the first"),
]


def run(tmp, text):
    (tmp / HDR.name).write_text(text, encoding="utf-8")
    (tmp / "t.c").write_text(SRC, encoding="utf-8")
    exe = tmp / "t.exe"
    subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-fno-sanitize-recover=all", f"-I{tmp}",
                    "-o", str(exe), str(tmp / "t.c")], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return r.returncode, r.stdout.strip()


text = HDR.read_text(encoding="utf-8")
with tempfile.TemporaryDirectory() as d:
    code, said = run(Path(d), text)
    assert code == 0 and said == "ok", said
for old, new, what in BROKEN:
    assert text.count(old) == 1, what
    with tempfile.TemporaryDirectory() as d:
        code, said = run(Path(d), text.replace(old, new))
        assert code != 0, f"not noticed: {what}"
print(f"the light's colour: {len(BROKEN)} faults noticed: PASS")
