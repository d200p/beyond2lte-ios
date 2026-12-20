/* SPDX-License-Identifier: MIT */
#ifndef B2L_WRITTEN_H
#define B2L_WRITTEN_H
/*
 * S10 port, the Metal layer on Panfrost: what the CPU wrote into a small texture, kept beside it, and how the
 * texture's own pixels differ from that.
 *
 * Round 131 (boot 131). Maps draws its map, but of its labels some letters are missing and some are a filled
 * rectangle. Boot 131's lines of the glyphs' draws (round 130's glyph_look) cleared what could be read at the draw:
 * the fragment function's number is there (15), its constants are supplied, the atlas has a sampler and is no
 * texture on a buffer; the three inputs the linker called unmatched are ones the function is told not to use.
 * What the function then does is short: the letter's pass takes the atlas' first channel as coverage, the halo's
 * pass its second as a distance. A letter that is not there is a cell whose first channel reads 0, a filled
 * rectangle a cell that reads full everywhere. So either the atlas does not hold what Maps wrote into it, or the
 * draw reads the wrong place of a good atlas. This tells the two apart: the rows of every replaceRegion are kept
 * for a few small one- and two-channel textures, and at a glyph's draw the texture is read back and compared.
 * With it, two things an iPhone does and this layer did not: a new texture reads zero (b2l_written_blank_wanted),
 * and a copy from a buffer takes no more of the buffer than its pixels (b2l_written_source_bytes).
 *
 * Header-only, no allocation, nothing logged, no Mesa. tests/test_written.py.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define B2L_WRITTEN_MOST        8u              /* textures with a kept copy at a time, a process */
#define B2L_WRITTEN_BYTES       (1u << 20)      /* the most one copy takes (the atlas at its largest is 256x1536x2) */
#define B2L_WRITTEN_LINE        216             /* a line of the log is 255 characters with its start */
#define B2L_WRITTEN_BLANK_MOST  (4ull << 20)    /* the largest texture written with zeroes when it is made */

/*
 * A new texture reads zero on an iPhone: its memory comes new from the kernel. Here it comes from Panfrost's cache
 * of freed memory, with what it held. The textures the CPU fills are written with zeroes when they are made, the
 * small ones (a large one is an image, written whole: 12 MB of zeroes before a wallpaper would be felt). bytes is
 * all of the texture, every level and layer.
 */
static inline bool
b2l_written_blank_wanted(uint64_t bytes, bool compressed, unsigned samples)
{
	return bytes != 0 && bytes <= B2L_WRITTEN_BLANK_MOST && !compressed && samples <= 1;
}

/*
 * What a copy between a buffer and a texture takes of the buffer, past its offset: Metal's own rule. The last row
 * of the last image ends where its pixels do, not where a whole bytesPerRow would: a buffer made just large enough
 * is a good one. rows and row_used are the region's rows (of blocks) and the bytes of one of them. 0: nothing, or
 * numbers that cannot be.
 */
static inline uint64_t
b2l_written_source_bytes(uint64_t rows, uint64_t row_used, uint64_t bytes_per_row, uint64_t bytes_per_image,
    uint64_t depth)
{
	const uint64_t most = 1ull << 40;
	if (rows == 0 || row_used == 0 || depth == 0 || rows > most || row_used > most || depth > most ||
	    bytes_per_row > most || bytes_per_image > most) {
		return 0;
	}
	const uint64_t row = bytes_per_row != 0 ? bytes_per_row : row_used;
	const uint64_t image = bytes_per_image != 0 ? bytes_per_image : row * rows;
	if ((depth - 1) > most / (image != 0 ? image : 1) || (rows - 1) > most / row) {
		return 0;
	}
	return (depth - 1) * image + (rows - 1) * row + row_used;
}

/* MTLPixelFormat: A8Unorm 1, R8Unorm 10, RG8Unorm 30. One level, at least two pixels each way, not too large. */
static inline bool
b2l_written_wanted(uint32_t pixel_format, uint32_t width, uint32_t height, uint32_t levels, unsigned bytes_per_pixel)
{
	if (pixel_format != 1 && pixel_format != 10 && pixel_format != 30) {
		return false;
	}
	if (levels != 1 || width < 2 || height < 2 || bytes_per_pixel == 0 || bytes_per_pixel > 2) {
		return false;
	}
	return (uint64_t)width * height * bytes_per_pixel <= B2L_WRITTEN_BYTES;
}

/*
 * The rows of one replaceRegion into the kept copy (packed rows of the whole texture). false, and nothing copied,
 * when the box is not inside the texture or a row of the caller's is shorter than the box.
 */
static inline bool
b2l_written_put(uint8_t *kept, uint32_t width, uint32_t height, unsigned bytes_per_pixel, uint32_t x, uint32_t y,
    uint32_t w, uint32_t h, const uint8_t *bytes, uint64_t bytes_per_row)
{
	if (kept == NULL || bytes == NULL || w == 0 || h == 0 || x >= width || y >= height || w > width - x ||
	    h > height - y || bytes_per_row < (uint64_t)w * bytes_per_pixel) {
		return false;
	}
	for (uint32_t row = 0; row < h; row++) {
		memcpy(kept + ((size_t)(y + row) * width + x) * bytes_per_pixel, bytes + (size_t)row * bytes_per_row,
		    (size_t)w * bytes_per_pixel);
	}
	return true;
}

struct b2l_written_diff {
	uint64_t set;                   /* pixels of the kept copy that are not zero: what was written and is not blank */
	uint64_t differ;                /* pixels the texture has otherwise */
	uint64_t lost, stray, other;    /* of them: written and now zero; never written and now not zero; the rest */
	uint32_t rows;                  /* rows with such a pixel */
	uint32_t first_x, first_y;      /* the first one */
};

static inline void
b2l_written_compare(const uint8_t *kept, const uint8_t *now, uint32_t width, uint32_t height, unsigned bytes_per_pixel,
    struct b2l_written_diff *d)
{
	memset(d, 0, sizeof(*d));
	for (uint32_t y = 0; y < height; y++) {
		bool row = false;
		for (uint32_t x = 0; x < width; x++) {
			const size_t at = ((size_t)y * width + x) * bytes_per_pixel;
			bool was = false, is = false, same = true;
			for (unsigned b = 0; b < bytes_per_pixel; b++) {
				was |= kept[at + b] != 0;
				is |= now[at + b] != 0;
				same &= kept[at + b] == now[at + b];
			}
			d->set += was;
			if (same) {
				continue;
			}
			if (d->differ++ == 0) {
				d->first_x = x;
				d->first_y = y;
			}
			d->lost += was && !is;
			d->stray += !was && is;
			d->other += was && is;
			row = true;
		}
		d->rows += row;
	}
}

/* What a look says of a texture with a kept copy. */
static inline int
b2l_written_line(char *line, size_t size, const struct b2l_written_diff *d, uint32_t width, uint32_t height,
    uint32_t replaces, uint32_t parts)
{
	int n = snprintf(line, size, "%u replaceRegion (%u partial) left %llu of %llu pixels set; ", replaces, parts,
	    (unsigned long long)d->set, (unsigned long long)width * height);
	if (n < 0 || (size_t)n >= size) {
		return n;
	}
	if (d->differ == 0) {
		return n + snprintf(line + n, size - (size_t)n, "it reads back the same");
	}
	/* lost: written and now blank; nobody wrote: blank in the copy and not in the texture */
	return n + snprintf(line + n, size - (size_t)n, "it reads back with %llu others on %u rows (%llu lost, %llu nobody "
	    "wrote, %llu changed), first at %u,%u", (unsigned long long)d->differ, d->rows, (unsigned long long)d->lost,
	    (unsigned long long)d->stray, (unsigned long long)d->other, d->first_x, d->first_y);
}

#endif /* B2L_WRITTEN_H */
