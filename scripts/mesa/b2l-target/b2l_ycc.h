/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * A video frame's two planes read as one texture of colours (round 126).
 *
 * Boot 126: a video in Safari was a black rectangle. backboardd asked 1061
 * times for a texture of pixel format 500 over plane 0 of the frames'
 * surfaces, and b2l_mtl.c knew no such format. 500 is the first of Metal's
 * two-plane YCbCr formats: one texture over a surface of two planes, luma and
 * then pairs of chroma, whose every texel reads as red, green and blue
 * already, converted by the GPU. No Mali format reads two planes, so the
 * texture is a shadow of the surface (b2l_mtl.c, texture_shadow) in RGBA8,
 * filled here from the planes whenever the surface changes.
 *
 * What a texel of such a format reads is Metal's behaviour as the Scion
 * project measured it on Apple GPUs and wrote it down (ios-b1lte's
 * gpu/scion27/mali-metal/src/ycbcr.h, MIT; docs/third-party.md). The facts
 * taken from there, the code here being this port's own:
 *  - the formats: 500, 502, 503 are 8 bits a code with the chroma halved both
 *    ways (4:2:0), across only (4:2:2), not at all (4:4:4); 505, 506, 507 the
 *    same with 10 bits, held in the high bits of a little-endian 16-bit word;
 *    520, 522, 523, 525, 526, 527 their twins that decode sRGB on top;
 *  - a pair of the chroma plane is Cb then Cr; along a halved axis a texel
 *    takes the nearer pair three times and the farther once (the one before
 *    for an even coordinate, the one after for an odd one, kept inside the
 *    plane), along an axis not halved its own pair;
 *  - the range is the surface's pixel type's (video: luma 16-235 and chroma
 *    16-240 of 8 bits; full: the whole code) and the matrix the surface's
 *    kIOSurfaceYCbCrMatrix when the texture is made: BT.601 when it has
 *    none, BT.709 (SMPTE 240M is read as that too), BT.2020; alpha is 1.
 *  - 540 to 545 (RGB8_420_2P and on, round 143) read the codes themselves: red
 *    is Cr, green the luma, blue Cb, each over the largest code, whatever the
 *    surface's range and matrix. VideoToolbox does the colours in a shader of
 *    its own then, which puts the three in that order (its swizzle 3); boot
 *    146's Maps asked for one over every tile it had decoded, more than 256
 *    times, and none was handled.
 * Not done here: the packed 10-bit formats (508-510, 528-530, 546-548), and
 * writing a texture drawn into back to its planes; each is refused by name as
 * before. The result is 8 bits a channel: a 10-bit frame loses its last two.
 *
 * Tested on the host against the same arithmetic in floating point by
 * tests/test_ycc.py.
 */
#ifndef B2L_YCC_H
#define B2L_YCC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct b2l_ycc {
	uint8_t bits;                           /* 8 or 10; 0: not such a format */
	uint8_t sx, sy;                         /* the chroma is halved across, down */
	uint8_t video;                          /* the surface's range */
	uint8_t matrix;                         /* 0 BT.601, 1 BT.709, 2 BT.2020 */
	uint8_t srgb;                           /* the texture decodes sRGB */
	uint8_t codes;                          /* the codes and not their colour */
};

/* A Metal pixel format's layout: bits, sx, sy and srgb. */
static inline bool
b2l_ycc_format(uint32_t mtl, struct b2l_ycc *y)
{
	static const struct { uint16_t mtl; uint8_t bits, sub, srgb, codes; } known[] = {
		{ 500, 8, 0, 0, 0 }, { 502, 8, 1, 0, 0 }, { 503, 8, 2, 0, 0 },
		{ 505, 10, 0, 0, 0 }, { 506, 10, 1, 0, 0 }, { 507, 10, 2, 0, 0 },
		{ 520, 8, 0, 1, 0 }, { 522, 8, 1, 1, 0 }, { 523, 8, 2, 1, 0 },
		{ 525, 10, 0, 1, 0 }, { 526, 10, 1, 1, 0 }, { 527, 10, 2, 1, 0 },
		{ 540, 8, 0, 0, 1 }, { 541, 8, 1, 0, 1 }, { 542, 8, 2, 0, 1 },
		{ 543, 10, 0, 0, 1 }, { 544, 10, 1, 0, 1 }, { 545, 10, 2, 0, 1 },
	};
	for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		if (known[i].mtl == mtl) {
			y->bits = known[i].bits;
			y->sx = known[i].sub < 2;
			y->sy = known[i].sub == 0;
			y->srgb = known[i].srgb;
			y->codes = known[i].codes;
			return true;
		}
	}
	return false;
}

/* A surface's pixel type (CoreVideo's bi-planar ones): its bits, its chroma
 * and its range; false for any other. */
static inline bool
b2l_ycc_surface(uint32_t type, struct b2l_ycc *y)
{
	static const struct { char code[5]; uint8_t bits, sub, video; } known[] = {
		{ "420v", 8, 0, 1 }, { "420f", 8, 0, 0 }, { "422v", 8, 1, 1 }, { "422f", 8, 1, 0 },
		{ "444v", 8, 2, 1 }, { "444f", 8, 2, 0 }, { "x420", 10, 0, 1 }, { "xf20", 10, 0, 0 },
		{ "x422", 10, 1, 1 }, { "xf22", 10, 1, 0 }, { "x444", 10, 2, 1 }, { "xf44", 10, 2, 0 },
	};
	for (unsigned i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
		const uint8_t *c = (const uint8_t *)known[i].code;
		if (type == ((uint32_t)c[0] << 24 | (uint32_t)c[1] << 16 | (uint32_t)c[2] << 8 | c[3])) {
			y->bits = known[i].bits;
			y->sx = known[i].sub < 2;
			y->sy = known[i].sub == 0;
			y->video = known[i].video;
			return true;
		}
	}
	return false;
}

/* The chroma plane's pairs across and rows down for a texture of w x h. */
static inline uint32_t b2l_ycc_pairs(const struct b2l_ycc *y, uint32_t w) { return y->sx ? (w + 1) / 2 : w; }
static inline uint32_t b2l_ycc_rows(const struct b2l_ycc *y, uint32_t h) { return y->sy ? (h + 1) / 2 : h; }
/* The bytes a row of n codes takes. */
static inline size_t b2l_ycc_bytes(const struct b2l_ycc *y, size_t n) { return y->bits > 8 ? 2 * n : n; }

struct b2l_ycc_coef {
	int32_t y_off, c_mid;                   /* codes: black's luma, no colour's chroma */
	int32_t y;                              /* 65536 times what a luma code is worth, of 255 */
	int32_t y_rb;                           /* in red and blue: the same, or nothing where those are Cr and Cb */
	int32_t r_cr, g_cb, g_cr, b_cb;         /* 4096 times what a sixteenth of a chroma code is worth */
};

static inline int32_t
b2l_ycc_round(double v)
{
	return (int32_t)(v < 0 ? v - 0.5 : v + 0.5);
}

static inline struct b2l_ycc_coef
b2l_ycc_coefficients(const struct b2l_ycc *y)
{
	static const double k[3][2] = { { 0.299, 0.114 }, { 0.2126, 0.0722 }, { 0.2627, 0.0593 } };     /* red's, blue's */
	const double kr = k[y->matrix % 3][0], kb = k[y->matrix % 3][1], kg = 1.0 - kr - kb;
	const unsigned up = y->bits > 8 ? y->bits - 8u : 0;
	const double top = (double)((1u << (8 + up)) - 1);
	const double ys = y->video ? 255.0 / (double)(219u << up) : 255.0 / top;
	const double cs = y->video ? 255.0 / (double)(224u << up) : 255.0 / top;
	struct b2l_ycc_coef c;
	if (y->codes) {
		const int32_t code = b2l_ycc_round(255.0 / top * 65536.0), sixteenth = b2l_ycc_round(255.0 / top * 4096.0);
		return (struct b2l_ycc_coef){ .y_off = 0, .c_mid = 0, .y = code, .y_rb = 0, .r_cr = sixteenth, .b_cb = sixteenth };
	}
	c.y_off = y->video ? (int32_t)(16u << up) : 0;
	c.c_mid = (int32_t)(128u << up);
	c.y = c.y_rb = b2l_ycc_round(ys * 65536.0);
	c.r_cr = b2l_ycc_round(2.0 * (1.0 - kr) * cs * 4096.0);
	c.b_cb = b2l_ycc_round(2.0 * (1.0 - kb) * cs * 4096.0);
	c.g_cb = b2l_ycc_round(-2.0 * kb * (1.0 - kb) / kg * cs * 4096.0);
	c.g_cr = b2l_ycc_round(-2.0 * kr * (1.0 - kr) / kg * cs * 4096.0);
	return c;
}

static inline uint8_t
b2l_ycc_clamp(int32_t v)
{
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

/* One texel: its luma code, and 16 times its Cb and Cr with the middle taken off. */
static inline void
b2l_ycc_texel(const struct b2l_ycc_coef *c, uint8_t *out, int32_t luma, int32_t cb, int32_t cr)
{
	const int32_t l = c->y * (luma - c->y_off) + 32768, rb = c->y_rb * (luma - c->y_off) + 32768;
	out[0] = b2l_ycc_clamp((rb + c->r_cr * cr) >> 16);
	out[1] = b2l_ycc_clamp((l + c->g_cb * cb + c->g_cr * cr) >> 16);
	out[2] = b2l_ycc_clamp((rb + c->b_cb * cb) >> 16);
	out[3] = 255;
}

static inline int32_t
b2l_ycc_code(const uint8_t *p, size_t i, bool wide)
{
	return wide ? (int32_t)((uint32_t)p[2 * i] | (uint32_t)p[2 * i + 1] << 8) >> 6 : (int32_t)p[i];
}

/*
 * w x h texels of RGBA8 into out (rows of out_stride bytes) from the luma
 * plane (rows of luma_stride bytes) and the chroma plane (rows of
 * chroma_stride). The planes hold at least w codes by h rows of luma and
 * b2l_ycc_pairs(w) pairs by b2l_ycc_rows(h) rows of chroma. blend: room for
 * 2 * b2l_ycc_pairs(w) numbers, a row of chroma blended down the rows.
 */
static inline void
b2l_ycc_convert(const struct b2l_ycc *y, uint8_t *out, size_t out_stride, uint32_t w, uint32_t h,
    const uint8_t *luma, size_t luma_stride, const uint8_t *chroma, size_t chroma_stride, int32_t *blend)
{
	const struct b2l_ycc_coef c = b2l_ycc_coefficients(y);
	const uint32_t cw = b2l_ycc_pairs(y, w), ch = b2l_ycc_rows(y, h);
	const bool wide = y->bits > 8;
	const int32_t mid = 16 * c.c_mid;
	for (uint32_t row = 0; row < h; row++) {
		uint32_t nearer = row, farther = row;
		if (y->sy) {
			nearer = row / 2;
			farther = (row & 1) ? (nearer + 1 < ch ? nearer + 1 : nearer) : (nearer > 0 ? nearer - 1 : nearer);
		}
		const uint8_t *n = chroma + (size_t)nearer * chroma_stride, *f = chroma + (size_t)farther * chroma_stride;
		if (wide) {
			for (uint32_t i = 0; i < 2 * cw; i++) {
				blend[i] = 3 * b2l_ycc_code(n, i, true) + b2l_ycc_code(f, i, true);
			}
		} else {
			for (uint32_t i = 0; i < 2 * cw; i++) {
				blend[i] = 3 * (int32_t)n[i] + (int32_t)f[i];
			}
		}
		const uint8_t *l = luma + (size_t)row * luma_stride;
		uint8_t *o = out + (size_t)row * out_stride;
		if (!y->sx) {
			for (uint32_t x = 0; x < w; x++) {
				b2l_ycc_texel(&c, o + 4 * x, b2l_ycc_code(l, x, wide), 4 * blend[2 * x] - mid,
				    4 * blend[2 * x + 1] - mid);
			}
			continue;
		}
		/* across: a pair's two texels; the even one leans on the pair before, the odd one on the pair after */
		for (uint32_t pair = 0; pair < cw; pair++) {
			const uint32_t before = pair > 0 ? pair - 1 : pair, after = pair + 1 < cw ? pair + 1 : pair;
			const int32_t cb = 3 * blend[2 * pair], cr = 3 * blend[2 * pair + 1];
			const uint32_t x = 2 * pair;
			b2l_ycc_texel(&c, o + 4 * x, b2l_ycc_code(l, x, wide), cb + blend[2 * before] - mid,
			    cr + blend[2 * before + 1] - mid);
			if (x + 1 < w) {
				b2l_ycc_texel(&c, o + 4 * (x + 1), b2l_ycc_code(l, x + 1, wide), cb + blend[2 * after] - mid,
				    cr + blend[2 * after + 1] - mid);
			}
		}
	}
}

#endif
