/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: the video block's clock by the film that is decoded (b2l_mfc.c asks for it, and the firmware gives the
 * voltage with it: 267 MHz 581 mV, 400 613, 534 675, 666 744).
 *
 * How much a clock can do is Samsung's own account of the block, as this phone's device tree has it: macroblocks a second,
 * a picture of ten bits a sample counted as a third more, and the time a picture costs before and after the block works on it
 * taken off the second first. Theirs is half a millisecond; ours is most of all the picture's memory written out of the
 * processor's caches twice, 2.6 ms for 24 MB (boot 57), the pages named to the block, and the last look a millisecond late.
 * The bits a second ask for a clock of their own: at 666 MHz the block reads 240 Mbit.
 *
 * Plain C: tests/test_mfc_rate.py.
 */
#ifndef B2L_MFC_RATE_H
#define B2L_MFC_RATE_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_MFC_KHZ_LEAST       267000u         /* what a film of 1080 rows has had since round 174 */
#define B2L_MFC_KHZ_FAST        400000u         /* from here on the memory is not to rest either */
#define B2L_MFC_KHZ_MOST        666000u
#define B2L_MFC_BITS_MOST       240000000ull    /* a second, at the highest */

struct b2l_mfc_load {
	uint32_t width, height;
	uint32_t fps;                   /* 0: nobody knows yet */
	uint32_t frame_bytes;           /* one frame's memory */
	uint64_t bits;                  /* of the stream, a second; 0: not known yet */
	bool wide;                      /* ten bits a sample */
	/*
	 * round 179: pictures are encoded, not decoded. The one thing measured of that is a car's 1920 x 640 in 6.45 ms at 267 MHz
	 * (boots 187 to 191), 744 blocks a millisecond where the table below has 1100; reckoned twice, so that 4K at 30 has time left.
	 */
	bool encode;
};

static inline uint32_t
b2l_mfc_khz_for(const struct b2l_mfc_load *l)
{
	static const struct { uint32_t khz, blocks; } most[] = {         /* macroblocks a second, less than */
		{ 267000, 1099667 }, { 400000, 1706525 }, { 534000, 2400235 }, { B2L_MFC_KHZ_MOST, 0xffffffffu },
	};
	const uint64_t picture = (uint64_t)((l->width + 15) / 16) * ((l->height + 15) / 16);
	/* a large film whose times are not known: as if there were sixty a second, until they are */
	uint32_t fps = l->fps != 0 ? l->fps : picture > 16384 ? 60 : 30;
	uint64_t blocks, own;
	uint32_t khz = B2L_MFC_KHZ_MOST;

	fps = fps > 240 ? 240 : fps;
	own = fps * (1000ull + l->frame_bytes / 3800);                  /* microseconds of each second that are ours */
	own = own > 700000 ? 700000 : own;
	blocks = picture * fps * 1000000 / (1000000 - own);
	if (l->wide) {
		blocks = blocks * 4 / 3;
	}
	if (l->encode) {
		blocks *= 2;
	}
	for (uint32_t i = 0; i < sizeof(most) / sizeof(most[0]); i++) {
		if (blocks < most[i].blocks) {
			khz = most[i].khz;
			break;
		}
	}
	for (uint32_t i = 0; i < sizeof(most) / sizeof(most[0]) && l->bits != 0; i++) {
		if (most[i].khz > khz && l->bits > B2L_MFC_BITS_MOST * khz / B2L_MFC_KHZ_MOST) {
			khz = most[i].khz;
		}
	}
	return khz;
}
#endif
