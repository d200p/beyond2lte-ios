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
	if (y->codes) {         /* Cr, luma, Cb, each of the largest code */
		rgb[0] = 255.0 / top * c[1] / 16; rgb[1] = 255.0 / top * code_at(luma + row * ls, x, wide); rgb[2] = 255.0 / top * c[0] / 16;
		return;
	}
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
/* round 153: colours into the planes, against the same rule in floating point: luma of each texel, chroma of the mean of a pair's texels */
static unsigned stored;
static void store(uint32_t mtl, const char *type, unsigned matrix, uint32_t w, uint32_t h, int flat)
{
	static const double k[3][2] = { { 0.299, 0.114 }, { 0.2126, 0.0722 }, { 0.2627, 0.0593 } };
	struct b2l_ycc y;
	memset(&y, 0, sizeof(y));
	assert(b2l_ycc_format(mtl, &y) && b2l_ycc_surface((uint32_t)type[0] << 24 | (uint32_t)type[1] << 16 | (uint32_t)type[2] << 8 | (uint32_t)type[3], &y));
	y.matrix = (uint8_t)matrix;
	const int wide = y.bits > 8, up = y.bits - 8;
	const double kr = k[matrix][0], kb = k[matrix][1], kg = 1 - kr - kb, top = (double)((1 << y.bits) - 1);
	const uint32_t cw = b2l_ycc_pairs(&y, w), ch = b2l_ycc_rows(&y, h);
	const size_t lb = b2l_ycc_bytes(&y, w), cb = b2l_ycc_bytes(&y, 2 * cw), ls = lb + 5, cs = cb + 3, is = 4 * (size_t)w + 8;
	uint8_t *in = malloc(is * (h - 1) + 4 * (size_t)w), *luma = malloc(ls * (h - 1) + lb), *chroma = malloc(cs * (ch - 1) + cb);
	for (size_t i = 0; i < is * (h - 1) + 4 * (size_t)w; i++) in[i] = (uint8_t)rnd();
	if (flat) for (uint32_t row = 0; row < h; row++) for (uint32_t x = 0; x < w; x++) for (int e = 0; e < 3; e++) in[row * is + 4 * x + (size_t)e] = (uint8_t)(40 * e + 90);
	memset(luma, 0xa5, ls * (h - 1) + lb); memset(chroma, 0xa5, cs * (ch - 1) + cb);
	b2l_ycc_store(&y, in, is, w, h, luma, ls, chroma, cs);
	for (uint32_t row = 0; row < h; row++) for (uint32_t x = 0; x < w; x++) {
		const uint8_t *p = in + row * is + 4 * x;
		const double l = y.codes ? p[1] * top / 255 : (kr * p[0] + kg * p[1] + kb * p[2]) / 255 * (y.video ? 219 << up : top) + (y.video ? 16 << up : 0);
		if (gap(l, code_at(luma + row * ls, x, wide)) > 0.6) { printf("stored %u '%s' matrix %u %ux%u at %u,%u: luma %g, expected %.3f\n", mtl, type, matrix, w, h, x, row, code_at(luma + row * ls, x, wide), l); exit(1); }
		if (wide) assert((luma[row * ls + 2 * x] & 63) == 0);
		stored++;
	}
	for (uint32_t row = 0; row < ch; row++) for (uint32_t x = 0; x < cw; x++) {
		double m[3] = { 0, 0, 0 };
		for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) for (int e = 0; e < 3; e++)
			m[e] += in[cl(y.sy ? 2 * (long)row + j : row, h) * is + 4 * (size_t)cl(y.sx ? 2 * (long)x + i : x, w) + (size_t)e] / 4.0;
		const double l = kr * m[0] + kg * m[1] + kb * m[2], span = y.video ? 224 << up : top;
		double want[2] = { (m[2] - l) / (2 * (1 - kb)) / 255 * span + (128 << up), (m[0] - l) / (2 * (1 - kr)) / 255 * span + (128 << up) };
		if (y.codes) { want[0] = m[2] / 255 * top; want[1] = m[0] / 255 * top; }
		for (size_t e = 0; e < 2; e++) {
			const double w0 = want[e] < 0 ? 0 : want[e] > top ? top : want[e];
			if (gap(w0, code_at(chroma + row * cs, 2 * x + e, wide)) > 0.6) { printf("stored %u '%s' matrix %u %ux%u pair %u,%u %zu: %g, expected %.3f\n", mtl, type, matrix, w, h, x, row, e, code_at(chroma + row * cs, 2 * x + e, wide), w0); exit(1); }
		}
	}
	for (uint32_t row = 0; row + 1 < h; row++) for (size_t i = lb; i < ls; i++) assert(luma[row * ls + i] == 0xa5);          /* between the rows: not its own */
	for (uint32_t row = 0; row + 1 < ch; row++) for (size_t i = cb; i < cs; i++) assert(chroma[row * cs + i] == 0xa5);
	if (flat) {             /* a sheet of one colour reads as that colour again */
		uint8_t *out = malloc(is * h); int32_t *blend = malloc(sizeof(int32_t) * 2 * cw);
		b2l_ycc_convert(&y, out, is, w, h, luma, ls, chroma, cs, blend);
		for (uint32_t row = 0; row < h; row++) for (uint32_t x = 0; x < w; x++) for (int e = 0; e < 3; e++) assert(gap(out[row * is + 4 * x + (size_t)e], 40 * e + 90) <= 2);
		free(out); free(blend);
	}
	free(in); free(luma); free(chroma);
}
int main(void)
{
	static const struct { uint32_t mtl; const char *video, *full; } formats[] = {
		{ 500, "420v", "420f" }, { 502, "422v", "422f" }, { 503, "444v", "444f" },
		{ 505, "x420", "xf20" }, { 506, "x422", "xf22" }, { 507, "x444", "xf44" },
		{ 520, "420v", "420f" }, { 525, "x420", "xf20" },
		{ 540, "420v", "420f" }, { 541, "422v", "422f" }, { 542, "444v", "444f" },
		{ 543, "x420", "xf20" }, { 544, "x422", "xf22" }, { 545, "x444", "xf44" },
	};
	static const uint32_t sizes[][2] = { { 1, 1 }, { 2, 2 }, { 3, 5 }, { 8, 6 }, { 17, 9 }, { 64, 33 } };
	for (unsigned f = 0; f < sizeof(formats) / sizeof(formats[0]); f++)
		for (unsigned m = 0; m < 3; m++)
			for (unsigned s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
				run(formats[f].mtl, formats[f].video, m, sizes[s][0], sizes[s][1]);
				run(formats[f].mtl, formats[f].full, m, sizes[s][0], sizes[s][1]);
				for (int flat = 0; flat < 2; flat++) {
					store(formats[f].mtl, formats[f].video, m, sizes[s][0], sizes[s][1], flat);
					store(formats[f].mtl, formats[f].full, m, sizes[s][0], sizes[s][1], flat);
				}
			}
	/* what the formats and the pixel types are, and what is not one */
	struct b2l_ycc y; memset(&y, 0, sizeof(y));
	assert(b2l_ycc_format(500, &y) && y.bits == 8 && y.sx && y.sy && !y.srgb);
	assert(b2l_ycc_format(503, &y) && y.bits == 8 && !y.sx && !y.sy);
	assert(b2l_ycc_format(506, &y) && y.bits == 10 && y.sx && !y.sy);
	assert(b2l_ycc_format(520, &y) && y.bits == 8 && y.srgb);
	for (uint32_t no = 0; no < 600; no++) {
		const int known = (no >= 500 && no <= 507 && no != 501 && no != 504) || (no >= 520 && no <= 527 && no != 521 && no != 524) ||
		    (no >= 540 && no <= 545);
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
	printf("ycbcr planes to colours: %u texels as the floating-point rule, known colours, formats; back into the planes: %u PASS\n", compared, stored);
	return 0;
}
'''

# Round 139: the same rule as a shader (b2l_ycc_nir.h), run here one pixel at a time: each of Mesa's operations it uses
# works its value out at once. The real Mesa has its turn in b2l_pass_check.c; this one sees the arithmetic, the places
# and what is read outside a plane before anything is pushed.
SHADER = r'''
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef struct { union { int32_t i; uint32_t u; float f; } c[4]; } nir_def;
typedef struct { nir_def d; } nir_src;
typedef struct { struct { unsigned num_textures, num_ubos; unsigned textures_used[4], samplers_used[1]; } info; nir_def out; } nir_shader;
typedef struct { nir_shader *shader; } nir_builder;
typedef struct { struct { int location; } data; } nir_variable;
typedef struct { int src_type; nir_def *src; } nir_tex_src;
typedef struct nir_tex_instr { int instr, op, sampler_dim, dest_type; unsigned coord_components, texture_index, sampler_index; nir_tex_src src[2]; nir_def def; } nir_tex_instr;
typedef int nir_shader_compiler_options;
enum { MESA_SHADER_FRAGMENT, nir_texop_txf, GLSL_SAMPLER_DIM_2D, nir_type_uint32, nir_tex_src_coord, nir_tex_src_lod, nir_var_shader_out, FRAG_RESULT_DATA0 };
static nir_def pool[512]; static unsigned used;
static nir_tex_instr texes[8]; static unsigned texes_used;
static nir_shader the_shader; static nir_variable the_out;
static nir_def *def(void) { assert(used < 512); memset(&pool[used], 0, sizeof(nir_def)); return &pool[used++]; }
#define BITSET_SET(x, b) ((x)[(b) / 32] |= 1u << ((b) % 32))
static nir_builder nir_builder_init_simple_shader(int stage, const nir_shader_compiler_options *o, const char *name, ...) { (void)stage; (void)o; (void)name; used = texes_used = 0; memset(&the_shader, 0, sizeof(the_shader)); return (nir_builder){ &the_shader }; }
static nir_def *nir_imm_int(nir_builder *b, int v) { (void)b; nir_def *d = def(); d->c[0].i = v; return d; }
static nir_def *nir_imm_float(nir_builder *b, float v) { (void)b; nir_def *d = def(); d->c[0].f = v; return d; }
static nir_def *nir_channel(nir_builder *b, nir_def *a, unsigned c) { (void)b; assert(c < 4); nir_def *d = def(); d->c[0] = a->c[c]; return d; }
static nir_def *nir_vec2(nir_builder *b, nir_def *x, nir_def *y) { (void)b; nir_def *d = def(); d->c[0] = x->c[0]; d->c[1] = y->c[0]; return d; }
static nir_def *nir_vec4(nir_builder *b, nir_def *x, nir_def *y, nir_def *z, nir_def *w) { (void)b; nir_def *d = def(); d->c[0] = x->c[0]; d->c[1] = y->c[0]; d->c[2] = z->c[0]; d->c[3] = w->c[0]; return d; }
#define OP2(name, expr) static nir_def *name(nir_builder *b, nir_def *x, nir_def *y) { (void)b; nir_def *d = def(); const int32_t p = x->c[0].i, q = y->c[0].i; d->c[0].i = (expr); return d; }
#define OPI(name, expr) static nir_def *name(nir_builder *b, nir_def *x, int64_t q) { (void)b; nir_def *d = def(); const int32_t p = x->c[0].i; d->c[0].i = (int32_t)(expr); return d; }
OP2(nir_iadd, p + q) OP2(nir_isub, p - q) OP2(nir_imul, p * q) OP2(nir_imin, p < q ? p : q) OP2(nir_imax, p > q ? p : q)
OPI(nir_iadd_imm, p + q) OPI(nir_imul_imm, p * q) OPI(nir_iand_imm, p & q) OPI(nir_ishl_imm, (uint32_t)p << q) OPI(nir_ishr_imm, p >> q) OPI(nir_ushr_imm, (uint32_t)p >> q)
static nir_def *nir_i2f32(nir_builder *b, nir_def *x) { (void)b; nir_def *d = def(); d->c[0].f = (float)x->c[0].i; return d; }
static nir_def *nir_fmul_imm(nir_builder *b, nir_def *x, double v) { (void)b; nir_def *d = def(); d->c[0].f = x->c[0].f * (float)v; return d; }
static nir_def *nir_f2i32(nir_builder *b, nir_def *x) { (void)b; nir_def *d = def(); for (int c = 0; c < 4; c++) d->c[c].i = (int32_t)x->c[c].f; return d; }
static nir_tex_instr *nir_tex_instr_create(nir_shader *s, unsigned n) { (void)s; assert(n == 2 && texes_used < 8); memset(&texes[texes_used], 0, sizeof(texes[0])); return &texes[texes_used++]; }
#define nir_src_for_ssa(d) (d)
static void nir_def_init(int *instr, nir_def *d, unsigned comps, unsigned bits) { (void)instr; (void)d; assert(comps == 4 && bits == 32); }
static void insert_tex(nir_tex_instr *t);
#define nir_builder_instr_insert(b, i) ((void)(b), insert_tex((nir_tex_instr *)(void *)(i)))
static nir_def *load_ubo(unsigned at, unsigned mul);
struct ubo_indices { int align_mul, align_offset, range_base; unsigned range; };
static nir_def *load_ubo_(int comps, int bits, nir_def *block, nir_def *at, struct ubo_indices n) { assert(comps == 4 && bits == 32 && block->c[0].i == 0 && n.range_base == 0 && at->c[0].u + 16 <= n.range); return load_ubo(at->c[0].u, (unsigned)n.align_mul); }
#define nir_load_ubo(b, comps, bits, block, at, ...) ((void)(b), load_ubo_(comps, bits, block, at, (struct ubo_indices){ __VA_ARGS__ }))
static nir_def *nir_load_frag_coord(nir_builder *b);
static int glsl_vec4_type(void) { return 0; }
static nir_variable *nir_variable_create(nir_shader *s, int mode, int type, const char *name) { (void)s; (void)mode; (void)type; (void)name; return &the_out; }
static void nir_store_var(nir_builder *b, nir_variable *v, nir_def *d, unsigned mask) { assert(v->data.location == FRAG_RESULT_DATA0 && mask == 0xf); b->shader->out = *d; }
#include "b2l_ycc_nir.h"
static struct b2l_ycc Y; static uint32_t W, H, X, R; static uint8_t *P[2]; static size_t S[2]; static struct b2l_ycc_uniform U;
static nir_def *nir_load_frag_coord(nir_builder *b) { (void)b; nir_def *d = def(); d->c[0].f = (float)X + 0.5f; d->c[1].f = (float)R + 0.5f; d->c[3].f = 1; return d; }
static nir_def *load_ubo(unsigned at, unsigned mul) { assert(at % mul == 0 && at + 16 <= sizeof(U)); nir_def *d = def(); memcpy(d->c, (uint8_t *)&U + at, 16); return d; }
static void insert_tex(nir_tex_instr *t)
{
	const int32_t x = t->src[0].src->c[0].i, y = t->src[0].src->c[1].i; const unsigned p = t->texture_index;
	assert(t->op == nir_texop_txf && p < 2 && t->sampler_index == 0 && t->src[1].src->c[0].i == 0);
	assert(x >= 0 && y >= 0 && (uint32_t)x < (p == 0 ? W : b2l_ycc_pairs(&Y, W)) && (uint32_t)y < (p == 0 ? H : b2l_ycc_rows(&Y, H)));
	const uint8_t *row = P[p] + (size_t)y * S[p];
	for (unsigned c = 0; c <= p; c++) { const size_t i = p == 0 ? (size_t)x : 2 * (size_t)x + c; t->def.c[c].i = Y.bits > 8 ? row[2 * i] | row[2 * i + 1] << 8 : row[i]; }
	t->def.c[3].i = 1;
}
int main(void)
{
	static const uint32_t sizes[][2] = { { 1, 1 }, { 2, 2 }, { 3, 5 }, { 17, 9 }, { 34, 20 } };
	unsigned pixels = 0; uint32_t seed = 7;
	for (unsigned layout = 0; layout < 6; layout++) for (unsigned kind = 0; kind < 7; kind++) for (unsigned z = 0; z < 5; z++) {
		Y = (struct b2l_ycc){ .bits = layout < 3 ? 8 : 10, .sx = layout % 3 < 2, .sy = layout % 3 == 0, .video = kind & 1, .matrix = (uint8_t)(kind / 2 % 3), .codes = kind == 6 };
		W = sizes[z][0]; H = sizes[z][1]; U = b2l_ycc_uniform(&Y, W, H);
		S[0] = b2l_ycc_bytes(&Y, W); S[1] = b2l_ycc_bytes(&Y, 2 * (size_t)b2l_ycc_pairs(&Y, W));
		P[0] = malloc(S[0] * H); P[1] = malloc(S[1] * b2l_ycc_rows(&Y, H));
		uint8_t *want = malloc(4 * (size_t)W * H); int32_t *blend = malloc(8 * (size_t)b2l_ycc_pairs(&Y, W));
		for (size_t i = 0; i < S[0] * H; i++) P[0][i] = (uint8_t)((seed = seed * 1664525u + 1013904223u) >> 16);
		for (size_t i = 0; i < S[1] * b2l_ycc_rows(&Y, H); i++) P[1][i] = (uint8_t)((seed = seed * 1664525u + 1013904223u) >> 16);
		b2l_ycc_convert(&Y, want, 4 * (size_t)W, W, H, P[0], S[0], P[1], S[1], blend);
		for (R = 0; R < H; R++) for (X = 0; X < W; X++) {
			const nir_shader *n = b2l_ycc_shader(NULL, &Y);
			assert(n->info.num_textures == 2 && n->info.num_ubos == 1 && n->info.textures_used[0] == 3 && n->info.samplers_used[0] == 1);
			for (unsigned c = 0; c < 4; c++) if ((int)(n->out.c[c].f * 255.0f + 0.5f) != want[4 * (R * W + X) + c]) {
				printf("%u bits %u%u kind %u %ux%u at %u,%u channel %u: %f, not %u\n", Y.bits, Y.sx, Y.sy, kind, W, H, X, R, c, n->out.c[c].f * 255.0f, want[4 * (R * W + X) + c]);
				return 1;
			}
			pixels++;
		}
		free(P[0]); free(P[1]); free(want); free(blend);
	}
	printf("the same colours from the shader, the very same numbers: %u texels PASS\n", pixels);
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    for name, text in (("t", SRC), ("s", SHADER)):
        (tmp / (name + ".c")).write_text(text)
        subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                        "-fno-omit-frame-pointer", "-I", str(ROOT / "scripts/mesa/b2l-target"), str(tmp / (name + ".c")), "-o",
                        str(tmp / name)], check=True)
        print(subprocess.run([str(tmp / name)], check=True, capture_output=True, text=True).stdout, end="")

# the Metal layer's side
mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")


def body(head):
    part = mtl[mtl.index("\n" + head):]
    return part[:part.index("\n}\n")]


gpu = body("ycc_by_gpu(struct b2l_mtl_cmdbuf *cb, struct encoder_state *st, struct surface_shadow *s)\n{")
assert gpu.index("IOSurfaceGetSeed") < gpu.index("exec_pass_begin"), "a frame written meanwhile would be missed"
assert gpu.index("exec_pass_begin") < gpu.index("s->written = s->give_back = false"), "a shadow of a video taken for one drawn into"
assert ".bytes = (const uint8_t *)&s->uniform" in gpu, "bytes that do not outlive the command buffer (dev->bound)"
assert gpu.index("memset(st, 0, sizeof(*st))") < gpu.index("st->draws = after"), "unbind_all is skipped without draws"
run = body("cmdbuf_submit(")
assert run.index("shadows_refresh(dev, cb, st)") < run.index("OP_PASS_BEGIN"), "colours after the passes that show them"
gone = body("shadows_let_go(struct b2l_mtl_device *dev, uint64_t now)\n{")
assert "s->written ||" in gone and "reference.count) > 1" in gone, "a shadow in use, or drawn into, is let go"
assert "shadow_ready(t->dev, t->res)" in body("texture_get(")
print("a video's colours in the Metal layer: order, lifetimes PASS")
