#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 126: a video frame's two planes read as colours (scripts/mesa/b2l-target/b2l_ycc.h).

The conversion is run on the host over made-up planes, for every format, range and matrix it knows and for odd and
even sizes, and compared texel by texel with the same rule worked out in floating point: the nearer chroma pair
three times and the farther once along a halved axis, the range's scale, the matrix's weights. Known colours come
out as themselves, and nothing outside the planes' own codes is read (the planes sit between guard bytes that the
address sanitizer watches).
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_ycc.h"
static uint32_t seed = 12345;
static double gap(double a, double b) { return a > b ? a - b : b - a; }
static uint32_t rnd(void) { seed = seed * 1664525u + 1013904223u; return seed >> 8; }
static double code_at(const uint8_t *row, size_t i, int wide) { return wide ? (double)((row[2 * i] | row[2 * i + 1] << 8) >> 6) : (double)row[i]; }
static uint32_t cl(long v, uint32_t n) { return v < 0 ? 0 : (uint32_t)v >= n ? n - 1 : (uint32_t)v; }
/* the same rule, in floating point */
static void reference(const struct b2l_ycc *y, uint32_t w, uint32_t h, uint32_t x, uint32_t row, const uint8_t *luma, size_t ls,
    const uint8_t *chroma, size_t cs, double rgb[3])
{
	static const double k[3][2] = { { 0.299, 0.114 }, { 0.2126, 0.0722 }, { 0.2627, 0.0593 } };
	const double kr = k[y->matrix][0], kb = k[y->matrix][1], kg = 1 - kr - kb;
	const int wide = y->bits > 8, up = y->bits - 8;
	const uint32_t cw = b2l_ycc_pairs(y, w), ch = b2l_ycc_rows(y, h);
	uint32_t px[2] = { x, x }, py[2] = { row, row };
	if (y->sx) { px[0] = x / 2; px[1] = cl((long)px[0] + ((x & 1) ? 1 : -1), cw); }
	if (y->sy) { py[0] = row / 2; py[1] = cl((long)py[0] + ((row & 1) ? 1 : -1), ch); }
	double c[2] = { 0, 0 };
	for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) for (int e = 0; e < 2; e++)
		c[e] += (i ? 1 : 3) * (j ? 1 : 3) * code_at(chroma + py[j] * cs, 2 * px[i] + (size_t)e, wide);
	const double top = (double)((1 << y->bits) - 1);
	const double ys = y->video ? 255.0 / (219 << up) : 255.0 / top, cs2 = y->video ? 255.0 / (224 << up) : 255.0 / top;
	const double l = ys * (code_at(luma + row * ls, x, wide) - (y->video ? 16 << up : 0));
	const double cb = cs2 * (c[0] / 16 - (128 << up)), cr = cs2 * (c[1] / 16 - (128 << up));
	rgb[0] = l + 2 * (1 - kr) * cr;
	rgb[2] = l + 2 * (1 - kb) * cb;
	rgb[1] = l - 2 * kb * (1 - kb) / kg * cb - 2 * kr * (1 - kr) / kg * cr;
}
static unsigned compared;
static void run(uint32_t mtl, const char *type, unsigned matrix, uint32_t w, uint32_t h)
{
	struct b2l_ycc y, s;
	memset(&y, 0, sizeof(y)); memset(&s, 0, sizeof(s));
	assert(b2l_ycc_format(mtl, &y));
	assert(b2l_ycc_surface((uint32_t)type[0] << 24 | (uint32_t)type[1] << 16 | (uint32_t)type[2] << 8 | (uint32_t)type[3], &s));
	assert(s.bits == y.bits && s.sx == y.sx && s.sy == y.sy);
	y.video = s.video; y.matrix = (uint8_t)matrix;
	const uint32_t cw = b2l_ycc_pairs(&y, w), ch = b2l_ycc_rows(&y, h);
	const size_t ls = b2l_ycc_bytes(&y, w) + 5, cs = b2l_ycc_bytes(&y, 2 * cw) + 3, os = 4 * (size_t)w + 8;
	/* exactly the bytes the planes hold: one more read is the sanitizer's to catch */
	uint8_t *luma = malloc(ls * (h - 1) + b2l_ycc_bytes(&y, w)), *chroma = malloc(cs * (ch - 1) + b2l_ycc_bytes(&y, 2 * cw));
	uint8_t *out = malloc(os * (h - 1) + 4 * (size_t)w);
	int32_t *blend = malloc(sizeof(int32_t) * 2 * cw);
	for (size_t i = 0; i < ls * (h - 1) + b2l_ycc_bytes(&y, w); i++) luma[i] = (uint8_t)rnd();
	for (size_t i = 0; i < cs * (ch - 1) + b2l_ycc_bytes(&y, 2 * cw); i++) chroma[i] = (uint8_t)rnd();
	b2l_ycc_convert(&y, out, os, w, h, luma, ls, chroma, cs, blend);
	for (uint32_t row = 0; row < h; row++) for (uint32_t x = 0; x < w; x++) {
		double rgb[3];
		reference(&y, w, h, x, row, luma, ls, chroma, cs, rgb);
		const uint8_t *o = out + row * os + 4 * (size_t)x;
		for (int e = 0; e < 3; e++) {
			const double want = rgb[e] < 0 ? 0 : rgb[e] > 255 ? 255 : rgb[e];
			if (gap(want, o[e]) > 0.75) {
				printf("format %u '%s' matrix %u %ux%u at %u,%u channel %d: %u, expected %.3f\n", mtl, type, matrix, w, h, x, row, e, o[e], want);
				exit(1);
			}
		}
		assert(o[3] == 255);
		compared++;
	}
	free(luma); free(chroma); free(out); free(blend);
}
static void colour(const char *type, unsigned matrix, int yy, int cb, int cr, int r, int g, int b)
{
	struct b2l_ycc y; memset(&y, 0, sizeof(y));
	assert(b2l_ycc_format(500, &y));
	assert(b2l_ycc_surface((uint32_t)type[0] << 24 | (uint32_t)type[1] << 16 | (uint32_t)type[2] << 8 | (uint32_t)type[3], &y));
	y.matrix = (uint8_t)matrix;
	uint8_t luma[4 * 4], chroma[2 * 4], out[4 * 4 * 4]; int32_t blend[4];
	memset(luma, yy, sizeof(luma));
	for (int i = 0; i < 4; i++) { chroma[2 * i] = (uint8_t)cb; chroma[2 * i + 1] = (uint8_t)cr; }
	b2l_ycc_convert(&y, out, 16, 4, 4, luma, 4, chroma, 4, blend);
	for (int i = 0; i < 16; i++) {
		const uint8_t *o = out + 4 * i;
		if (gap(o[0], r) > 1 || gap(o[1], g) > 1 || gap(o[2], b) > 1 || o[3] != 255) {
			printf("'%s' matrix %u (%d, %d, %d): %u %u %u, expected %d %d %d\n", type, matrix, yy, cb, cr, o[0], o[1], o[2], r, g, b);
			exit(1);
		}
	}
}
int main(void)
{
	static const struct { uint32_t mtl; const char *video, *full; } formats[] = {
		{ 500, "420v", "420f" }, { 502, "422v", "422f" }, { 503, "444v", "444f" },
		{ 505, "x420", "xf20" }, { 506, "x422", "xf22" }, { 507, "x444", "xf44" },
		{ 520, "420v", "420f" }, { 525, "x420", "xf20" },
	};
	static const uint32_t sizes[][2] = { { 1, 1 }, { 2, 2 }, { 3, 5 }, { 8, 6 }, { 17, 9 }, { 64, 33 } };
	for (unsigned f = 0; f < sizeof(formats) / sizeof(formats[0]); f++)
		for (unsigned m = 0; m < 3; m++)
			for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
				run(formats[f].mtl, formats[f].video, m, sizes[s][0], sizes[s][1]);
				run(formats[f].mtl, formats[f].full, m, sizes[s][0], sizes[s][1]);
			}
	/* what the formats and the pixel types are, and what is not one */
	struct b2l_ycc y; memset(&y, 0, sizeof(y));
	assert(b2l_ycc_format(500, &y) && y.bits == 8 && y.sx && y.sy && !y.srgb);
	assert(b2l_ycc_format(503, &y) && y.bits == 8 && !y.sx && !y.sy);
	assert(b2l_ycc_format(506, &y) && y.bits == 10 && y.sx && !y.sy);
	assert(b2l_ycc_format(520, &y) && y.bits == 8 && y.srgb);
	for (uint32_t no = 0; no < 600; no++) {
		const int known = (no >= 500 && no <= 507 && no != 501 && no != 504) || (no >= 520 && no <= 527 && no != 521 && no != 524);
		assert(b2l_ycc_format(no, &y) == known);
	}
	assert(!b2l_ycc_surface(0x42475241, &y) && !b2l_ycc_surface(0, &y));      /* 'BGRA' */
	/* known colours: video range white, black, grey; full range; BT.709's and BT.601's red */
	colour("420v", 0, 235, 128, 128, 255, 255, 255);
	colour("420v", 1, 16, 128, 128, 0, 0, 0);
	colour("420v", 1, 126, 128, 128, 128, 128, 128);
	colour("420f", 0, 255, 128, 128, 255, 255, 255);
	colour("420f", 2, 77, 128, 128, 77, 77, 77);
	colour("420v", 1, 63, 102, 240, 255, 0, 0);
	colour("420v", 0, 81, 90, 240, 255, 0, 0);
	colour("420v", 0, 41, 240, 110, 0, 0, 255);
	colour("420v", 1, 0, 128, 128, 0, 0, 0);                 /* below black stays black */
	printf("ycbcr planes to colours: %u texels as the floating-point rule, known colours, formats PASS\n", compared);
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(ROOT / "scripts/mesa/b2l-target"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")
