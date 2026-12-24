/* SPDX-License-Identifier: BSD-2-Clause */
/* S10 port, round 146: the parts of b2l-h264-check.c that need no iPhone: the pictures it encodes, what is measured of
 * a picture that comes back, and what is counted in the encoder's data. tests/test_h264_check.py runs them on a computer. */
#ifndef B2L_H264_CHECK_H
#define B2L_H264_CHECK_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define B2L_CHECK_MARKER "/private/var/tmp/b2l-h264-check.boot"

/* 1 the first time this is asked in the boot of that name, 0 after: the file keeps the name of the last one. With no name
 * or no file to write there is nothing to go by, and it is 1. The file is written before the try, which may not come back. */
static inline int
b2l_h264_first_time(const char *path, const char *boot)
{
	char was[80];
	FILE *f;
	size_t n;
	if (boot == NULL || boot[0] == '\0') {
		return 1;
	}
	if ((f = fopen(path, "rb")) != NULL) {
		n = fread(was, 1, sizeof(was) - 1, f);
		fclose(f);
		was[n] = '\0';
		if (!strcmp(was, boot)) {
			return 0;
		}
	}
	if ((f = fopen(path, "wb")) != NULL) {
		fputs(boot, f);
		fclose(f);
	}
	return 1;
}

/* Brightness of the picture number t at (x, y): a slow slope with "letters" (cells of 16 x 16 with fine stripes) spread
 * evenly over the whole height, all of it moving 4 pixels to the left from one picture to the next, as a page does. */
static inline uint8_t
b2l_h264_luma(unsigned x, unsigned y, unsigned t)
{
	x += 4 * t;
	unsigned cell = ((x >> 4) * 73856093u) ^ ((y >> 4) * 19349663u);
	unsigned slope = 40 + (((x + y) >> 5) & 63);
	return ((cell >> 7) & 3) == 0 && ((x ^ (y >> 1)) & 4) ? 220 : (uint8_t)slope;
}

/* What is left of the picture t in rows [from, to) of `pixels`: *error is ten times the mean difference, *detail the
 * per cent of its fine detail (differences between neighbours) that is still there. */
static inline void
b2l_h264_compare(const uint8_t *pixels, size_t row, unsigned width, unsigned from, unsigned to, unsigned t,
    unsigned *error, unsigned *detail)
{
	uint64_t difference = 0, was = 0, is = 0;
	for (unsigned y = from; y < to; y++) {
		const uint8_t *p = pixels + (size_t)y * row;
		int before = 0;
		for (unsigned x = 0; x < width; x++) {
			int want = b2l_h264_luma(x, y, t), have = p[x];
			difference += (uint64_t)(want > have ? want - have : have - want);
			if (x != 0) {
				was += (uint64_t)(want > before ? want - before : before - want);
				is += (uint64_t)(have > p[x - 1] ? have - p[x - 1] : p[x - 1] - have);
			}
			before = want;
		}
	}
	uint64_t count = (uint64_t)(to - from) * width;
	*error = count ? (unsigned)(difference * 10 / count) : 0;
	*detail = was ? (unsigned)(is * 100 / was) : 0;
}

/* The pictures' pieces in one encoded frame (4-byte lengths): their number, and the first macroblock of the last one.
 * -1: the lengths do not add up. */
static inline int
b2l_h264_slices(const uint8_t *data, size_t bytes, unsigned *last_first)
{
	int slices = 0;
	size_t at = 0;
	*last_first = 0;
	while (at + 4 <= bytes) {
		size_t length = (size_t)data[at] << 24 | (size_t)data[at + 1] << 16 | (size_t)data[at + 2] << 8 | data[at + 3];
		at += 4;
		if (length == 0 || length > bytes - at) {
			return -1;
		}
		unsigned kind = data[at] & 31;
		if (kind == 1 || kind == 5) {
			/* first_mb_in_slice: an Exp-Golomb number right after the first byte */
			unsigned bit = 8, zeros = 0, limit = length > 8 ? 64 : (unsigned)length * 8, value = 1;
			while (bit < limit && !(data[at + bit / 8] >> (7 - bit % 8) & 1)) {
				zeros++;
				bit++;
			}
			bit++;
			if (zeros > 20 || bit + zeros > limit) {
				return -1;
			}
			for (unsigned i = 0; i < zeros; i++, bit++) {
				value = value << 1 | (data[at + bit / 8] >> (7 - bit % 8) & 1);
			}
			*last_first = value - 1;
			slices++;
		}
		at += length;
	}
	return at == bytes ? slices : -1;
}

/* 1 when a frame can be shown without the ones before it (a piece of kind 5) */
static inline int
b2l_h264_whole(const uint8_t *data, size_t bytes)
{
	size_t at = 0;
	while (at + 4 < bytes) {
		size_t length = (size_t)data[at] << 24 | (size_t)data[at + 1] << 16 | (size_t)data[at + 2] << 8 | data[at + 3];
		at += 4;
		if (length == 0 || length > bytes - at) {
			return 0;
		}
		if ((data[at] & 31) == 5) {
			return 1;
		}
		at += length;
	}
	return 0;
}

/* The pictures the virtual display lets be inside the encoder: with this many there it throws the next one away. */
#define B2L_CHECK_INSIDE 2u

struct b2l_h264_result {
	unsigned given, out, dropped, failed;       /* pictures given, encoded, thrown away by the encoder, refused */
	unsigned held;                              /* the most that were inside the encoder when the next one came */
	unsigned whole;                             /* encoded frames that need none before them */
	unsigned shared;                            /* of those given, how many two programs can share (IOSurfaces) */
	unsigned first_bytes, later_bytes;          /* the first frame, all the others together */
	int slices;
	unsigned last_first;
	unsigned decoded, last;                     /* pictures decoded again, and the number of the last of them */
	unsigned error[4], detail[4];               /* the last decoded picture, by quarters of its height */
	unsigned average_us, worst_us;              /* time of one encode call */
};

/* Good enough for the car: every picture one that backboardd can draw in, each back before the display's limit is reached
 * (boot 158: never), nothing thrown away, and every quarter of the last
 * picture there with its detail. */
static inline int
b2l_h264_good(const struct b2l_h264_result *r)
{
	if (r->given == 0 || r->shared != r->given || r->out != r->given || r->dropped != 0 || r->failed != 0 || r->decoded == 0 || r->last + 1 != r->given) {
		return 0;
	}
	if (r->held >= B2L_CHECK_INSIDE) {
		return 0;
	}
	for (int i = 0; i < 4; i++) {
		if (r->detail[i] < 60 || r->error[i] > 120) {
			return 0;
		}
	}
	return 1;
}
#endif
