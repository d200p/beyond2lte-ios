#!/usr/bin/env python3
"""Round 148: the picture a point or two beside its place (xnu-overlay/iokit/Kernel/arm/b2l_pixel_shift.h)."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_pixel_shift.h"
static float bits(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static double off(double a, double b) { return a > b ? a - b : b - a; }
int main(void) {
	const uint64_t step = B2L_SHIFT_STEP_NS;
	unsigned seen[5][5] = { { 0 } };
	struct b2l_shift last = b2l_pixel_shift(0);
	assert(last.x == 0 && last.y == 0);                     /* where it was, for the first three minutes */
	for (unsigned i = 0; i < 48; i++) {
		const struct b2l_shift s = b2l_pixel_shift(i * step), same = b2l_pixel_shift((i + 1) * step - 1),
		    next = b2l_pixel_shift((i + 1) * step), round = b2l_pixel_shift((i + 48) * step);
		assert(s.x == same.x && s.y == same.y && s.x == round.x && s.y == round.y);
		assert(s.x >= -2 && s.x <= 2 && s.y >= -2 && s.y <= 2);
		const int dx = next.x - s.x, dy = next.y - s.y;
		assert(dx * dx + dy * dy == 1);                 /* one point at a time */
		seen[s.y + 2][s.x + 2]++;
	}
	for (unsigned y = 0; y < 5; y++) for (unsigned x = 0; x < 5; x++) assert(seen[y][x] == 1 || seen[y][x] == 2);
	/* what the GPU is told: the point read for each of the panel's is a whole one, so many beside */
	static const unsigned sizes[3] = { 1440, 3040, 2904 };
	for (unsigned k = 0; k < 3; k++) for (int a = -2; a <= 2; a++) {
		const unsigned n = sizes[k];
		const double from = bits(b2l_ratio_float(a, n)), to = bits(b2l_ratio_float((int)n + a, n));
		assert(off(from, (double)a / n) < 1e-9 && off(to, (double)((int)n + a) / n) < 1e-7);
		for (unsigned p = 0; p < n; p += 7) assert(off((from + (to - from) * (p + 0.5) / n) * n, p + 0.5 + a) < 1e-3);
	}
	assert(b2l_ratio_float(0, 1440) == 0 && b2l_ratio_float(1440, 1440) == 0x3f800000u);
	for (int n = 1; n < 16384; n += 37) for (unsigned d = 1; d < 16384; d += 101) {
		const float want = (float)((double)n / d);
		assert(off(bits(b2l_ratio_float(n, d)), want) <= want * 1.2e-7 && bits(b2l_ratio_float(-n, d)) == -bits(b2l_ratio_float(n, d)));
	}
	puts("the picture beside its place: 25 places, one point every three minutes, whole points PASS");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    d = Path(td)
    (d / "t.c").write_text(SRC)
    subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I" + str(ROOT / "xnu-overlay/iokit/Kernel/arm"), str(d / "t.c"), "-o", str(d / "t")], check=True)
    subprocess.run([str(d / "t")], check=True)
