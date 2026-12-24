/* SPDX-License-Identifier: MIT */
#ifndef B2L_WRITTEN_H
#define B2L_WRITTEN_H
/*
 * S10 port, the Metal layer on Panfrost: two things an iPhone does with a texture the CPU writes and this layer did not
 * (round 131): a new texture reads zero (b2l_written_blank_wanted), and a copy from a buffer takes no more of the buffer
 * than its pixels (b2l_written_source_bytes).
 *
 * (Until round 149 this also kept a second copy of the small one- and two-channel textures, and compared it with the
 * texture at the draws of Maps' letters. The letters have been whole since round 137.)
 *
 * Header-only, no allocation, nothing logged, no Mesa. tests/test_written.py.
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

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

#endif /* B2L_WRITTEN_H */
