/* SPDX-License-Identifier: MIT */
#ifndef B2L_TEXTURE_SOURCE_H
#define B2L_TEXTURE_SOURCE_H
/*
 * S10 port, after boot 150: how much of a picture that comes in texture memory is really there.
 *
 * iOS keeps the pictures of the wallpapers in files whose blocks lie in the GPU's own order (docs/metal-on-panfrost.md,
 * "Texture memory"). To draw one with the processor, ImageIO maps the file and asks the device's MTLTextureLayout to
 * take the blocks out, with an address and no length: on an iPhone a file with the device's mark is whole. Here it may
 * not be. Until round 142 the device had no such object: a program that saw the device was told a size of zero, and
 * wrote the file with its header, its padding and no picture (16392 bytes; 39 of the 43 on the phone at boot 150).
 * The mark of these is zero as ours is, so they are opened, and 3 MB were read from behind a file of two pages:
 * PosterBoard ended there again and again, at whichever row the memory after the file ended; where that was long
 * enough, other things' memory was taken for blocks, and ImageIO refused the picture.
 *
 * What is mapped there says how much there is: a file, or what a file was read into, is one stretch of memory whose
 * offsets go on from one entry of the process's map to the next. Another thing's memory begins again at its own
 * offset, even when it follows without a gap.
 *
 * For userspace/b2l-metal.c. Header-only, no system call of its own. tests/test_texture_source.py.
 */
#include <stdbool.h>
#include <stdint.h>

/* One entry of the process's map: where it begins, how long it is, and at which byte of its file or object. */
struct b2l_map_entry {
	uint64_t start, size, offset;
	bool readable;
};

/* The entry that holds an address, or else the first after it: 1. 0: there is none. -1: the map cannot be asked. */
typedef int (*b2l_map_ask)(uint64_t address, struct b2l_map_entry *entry);

/* How many of the `want` bytes from `address` belong to what is mapped at `address`. All of them when the map cannot
 * be asked: then the caller goes on as if it had not. */
static inline uint64_t
b2l_texture_source_bytes(uint64_t address, uint64_t want, b2l_map_ask ask)
{
	uint64_t have = 0, next = 0;
	while (have < want) {
		const uint64_t at = address + have;
		struct b2l_map_entry e = { 0, 0, 0, false };
		const int found = at >= address ? ask(at, &e) : 0;
		if (found < 0) {
			return want;
		}
		if (found == 0 || !e.readable || e.start > at || e.size <= at - e.start ||
		    (have != 0 && e.offset + (at - e.start) != next)) {
			break;
		}
		next = e.offset + e.size;
		have += e.size - (at - e.start);
	}
	return have < want ? have : want;
}
#endif
