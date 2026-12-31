/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: the film of a Live Photo: whether it is offered, what waits for the shutter, what is said of it, and the frames that
 * would be missing in its middle. (What iOS does and what is done here: camera_live.c.)
 *
 * While a photograph of every pixel is taken (camera_whole.h) the sensor gives no viewfinder frames for half a second, and that half second
 * is the moment the film is about. But the photograph's own frames are of that moment: each, four of its pixels made one, is what the
 * viewfinder's would have been.
 *
 * (Each of the two that include this uses a part of it: hence the "inline"s.)
 */
#ifndef CAMERA_LIVE_H
#define CAMERA_LIVE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LIVE_FRAMES     75              /* as many wait at the most: the 1.5 s before a shutter, and a second for the film being written */
#define LIVE_LASTS      60              /* so many frames put aside, and the film's part of iOS's graph works */

/* May iOS offer Live Photos? `mode' is cam_live's, `sound' film_sound.h's letter, `tries' those that ended cameracaptured. */
enum live_offer { LIVE_OFFERED, LIVE_OFF, LIVE_NO_SOUND_YET, LIVE_FELL };

static inline enum live_offer
live_offer(long mode, char sound, unsigned tries, unsigned most)
{
	if (mode < 1 || mode > 2) {
		return LIVE_OFF;
	}
	/* (iOS's writer begins a film when every input has given something: with a sound that never comes there is no film, and no Live Photo) */
	return tries >= most ? LIVE_FELL : mode == 1 && sound == 0 ? LIVE_NO_SOUND_YET : LIVE_OFFERED;
}

/* What has gone into a film, by the frames that were taken out for it. */
struct live_film {
	unsigned        frames;
	double          first, last, gap;       /* seconds; the longest between two */
};

static inline void
live_film_frame(struct live_film *m, double at)
{
	if (m->frames++ == 0) {
		m->first = m->last = at;
		m->gap = 0;
		return;
	}
	m->gap = at - m->last > m->gap ? at - m->last : m->gap;
	m->last = at > m->last ? at : m->last;
}

/* one plane, its rows as long as the shorter of the two */
static inline void
live_plane(uint8_t *to, size_t to_stride, const uint8_t *from, size_t from_stride, size_t rows)
{
	const size_t n = to_stride < from_stride ? to_stride : from_stride;

	if (to_stride == from_stride) {
		memcpy(to, from, n * rows);
		return;
	}
	for (size_t y = 0; y < rows; y++) {
		memcpy(to + y * to_stride, from + y * from_stride, n);
	}
}

/*
 * Rows `from' to `to' of a frame half as wide and as high, `groups' of four pixels across: each pixel the mean of the four of its colour
 * next to one another. Both have ten bits a pixel: four bytes of the upper eight, and one with the lower two of each.
 */
static inline void
live_half(uint8_t *out, size_t out_stride, const uint8_t *in, size_t in_stride, uint32_t groups, uint32_t from, uint32_t to)
{
	for (uint32_t y = from; y < to; y++) {
		const uint8_t *a = in + (size_t)(y / 2 * 4 + y % 2) * in_stride, *b = a + 2 * in_stride;
		uint8_t *o = out + (size_t)y * out_stride;

		for (uint32_t g = 0; g < groups; g++, a += 10, b += 10, o += 5) {
			uint8_t low = 0;

			for (uint32_t k = 0; k < 4; k++) {
				const uint8_t *p = a + k / 2 * 5, *q = b + k / 2 * 5;
				const uint32_t c = k % 2, high = (uint32_t)p[c] + p[c + 2] + q[c] + q[c + 2];
				const uint32_t lows = (p[4] >> 2 * c & 3u) + (p[4] >> (2 * c + 4) & 3u) + (q[4] >> 2 * c & 3u) + (q[4] >> (2 * c + 4) & 3u);
				const uint32_t mean = high + (lows + 2) / 4;    /* (white is 1023: it is no more than that) */

				o[k] = (uint8_t)(mean >> 2);
				low |= (uint8_t)((mean & 3) << 2 * k);
			}
			o[4] = low;
		}
	}
}
#endif
