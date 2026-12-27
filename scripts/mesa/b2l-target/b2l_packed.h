// SPDX-License-Identifier: MIT
/*
 * S10 port, round 166 (boot 178: the Control Center at 40 pictures a second, waiting for the GPU).
 *
 * The Mali-G76 can keep a texture compressed (AFBC): the GPU writes and reads fewer bytes, and at the size of the panel the
 * bytes are what a pass costs. Panfrost does it by itself for red-green-blue-alpha. For blue first it cannot: this
 * generation of the chip (v7) compresses no format with red and blue exchanged. And blue first (BGRA8Unorm) is what Core
 * Animation makes every one of its layers in: nothing the interface draws was ever compressed.
 *
 * The order of the bytes in a private texture is nobody's business but the GPU's. So such a texture is made red first, and
 * all that names its colours, a pass, a blend, a sampler, gets the same as before: red is red, only its place in memory is
 * another. What takes the bytes as they are puts them back in Metal's order here: a copy from or to a buffer, getBytes, a
 * view in another format.
 *
 * Which textures: BGRA8Unorm and its sRGB twin, private, two-dimensional, one level, one sample, drawn into, and neither
 * written by compute (an image has no compressed form) nor declared to be looked at in another format.
 */
#ifndef B2L_PACKED_H
#define B2L_PACKED_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define B2L_PACKED_LEAST        32u             /* a side shorter than this gains nothing */
#define B2L_PACKED_LEAST_PIXELS 16384u          /* nor does so small a texture: its headers are written at its birth */

/* MTLTextureUsage: ShaderRead 1, ShaderWrite 2, RenderTarget 4, PixelFormatView 16; Core Animation adds two of its own. */
#define B2L_PACKED_USAGE        (1u | 4u | 0x4000u | 0x10000u)

static inline bool
b2l_packed_wanted(uint32_t metal_format, uint32_t usage, uint32_t storage, uint32_t type, uint32_t width, uint32_t height,
    uint32_t levels, uint32_t samples)
{
	return (metal_format == 80 || metal_format == 81) && storage == 2 && type == 2 && levels <= 1 && samples <= 1 &&
	    (usage & 4) != 0 && (usage & ~B2L_PACKED_USAGE) == 0 && width >= B2L_PACKED_LEAST && height >= B2L_PACKED_LEAST &&
	    (uint64_t)width * height >= B2L_PACKED_LEAST_PIXELS;
}

/* Red and blue change places in `pixels` pixels of four bytes. */
static inline void
b2l_packed_turn(uint8_t *row, size_t pixels)
{
	for (size_t i = 0; i < pixels; i++) {
		const uint8_t first = row[4 * i];
		row[4 * i] = row[4 * i + 2];
		row[4 * i + 2] = first;
	}
}

/* The caller's pixels, turned, without gaps between rows and images; NULL without memory. Freed by whoever asked. */
static inline uint8_t *
b2l_packed_turned(const void *from, uint32_t width, uint32_t height, uint32_t depth, uint64_t row, uint64_t image)
{
	const size_t packed = (size_t)width * 4;
	uint8_t *to = malloc(packed * height * depth + 1);

	for (uint32_t z = 0; to != NULL && z < depth; z++) {
		for (uint32_t y = 0; y < height; y++) {
			uint8_t *at = to + packed * ((size_t)z * height + y);
			memcpy(at, (const uint8_t *)from + z * image + y * row, packed);
			b2l_packed_turn(at, width);
		}
	}
	return to;
}

/*
 * A copy from texture to texture that the GPU can make as a drawing, exact to the bit: eight bits a channel, one sample, the
 * same number of channels on both sides. The number of the family, 0: none. (Panfrost's own copy is the processor's: it
 * waits for the GPU, takes both textures through its memory, and a compressed one through a third.)
 */
static inline unsigned
b2l_packed_family(uint32_t metal_format)
{
	switch (metal_format) {
	case 10: case 11: return 1;                     /* R8 */
	case 30: case 31: return 2;                     /* RG8 */
	case 70: case 71: case 80: case 81: return 4;   /* RGBA8, BGRA8 */
	default: return 0;
	}
}

#endif /* B2L_PACKED_H */
