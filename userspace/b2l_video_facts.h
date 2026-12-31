/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: two things the block's decoder in videocodecd (userspace/mfc27/mfc27.c) finds out about a film by itself.
 *
 * video_pace: how many pictures a second the film has, from its pictures' times, or how many are being asked for when that is
 * plainly more (an export, a film played at twice its speed). The kernel runs the block's clock by it (b2l_mfc_rate.h).
 *
 * video_light: what an HEVC stream says of the screen it was made on and of its brightest light, in the messages (SEI) before a
 * picture. CoreMedia reads them from a film's container and VideoToolbox gives them on with every picture; a stream whose
 * container has none carries them only here, and Apple's own decoder reads them there too. CoreVideo's attachments are these very
 * bytes, big-endian as they are written.
 *
 * Plain C: tests/test_video_facts.py.
 */
#ifndef B2L_VIDEO_FACTS_H
#define B2L_VIDEO_FACTS_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define PACE_WINDOW     16

struct video_pace {
	bool known;                     /* the last picture had a time */
	int64_t last;
	int64_t least;                  /* the least step between two pictures' times, in this window */
	uint64_t came[PACE_WINDOW];     /* when the last pictures were asked for */
	uint32_t n, lower, fps;
};

static uint32_t
video_pace_round(uint64_t period_us)    /* the pictures a second, to the next of the usual ones */
{
	static const uint16_t usual[] = { 25, 30, 50, 60, 120, 240 };

	for (unsigned i = 0; i < sizeof(usual) / sizeof(usual[0]); i++) {
		if (period_us * usual[i] >= 970000) {
			return usual[i];
		}
	}
	return 240;
}

/* One more picture, in the order they are decoded: with its time, or without; the pictures a second, 0 while not known. */
static uint32_t
video_pace_next(struct video_pace *p, bool known, int64_t time_us, uint64_t now_us)
{
	const uint32_t at = p->n % PACE_WINDOW;
	uint32_t fps = 0;

	if (at == 0) {
		p->least = 0;
	}
	if (known && p->known) {
		/* pictures are decoded out of their order: the least step, forth or back, is one picture's time */
		const int64_t step = time_us > p->last ? time_us - p->last : p->last - time_us;

		if (step >= 3500 && step <= 1000000 && (p->least == 0 || step < p->least)) {
			p->least = step;
		}
	}
	p->known = known;
	p->last = time_us;

	const uint64_t oldest = p->came[at];

	p->came[at] = now_us;
	if (++p->n < PACE_WINDOW / 2) {
		return 0;
	}
	if (p->least != 0) {
		fps = video_pace_round((uint64_t)p->least);
	}
	if (p->n > PACE_WINDOW && now_us > oldest) {
		const uint64_t each = (now_us - oldest) / PACE_WINDOW;
		const uint32_t asked = video_pace_round(each);

		if (fps == 0 || (asked > fps && each * fps * 3 < 2000000)) {
			fps = asked;            /* more than half as many again: not the film's own unevenness */
		}
	}
	/* up at once; down only when a good while has asked for less */
	p->lower = fps < p->fps ? p->lower + 1 : 0;
	if (fps > p->fps || p->lower >= 2 * PACE_WINDOW) {
		p->fps = fps;
		p->lower = 0;
	}
	return p->fps;
}

#define LIGHT_MASTERING 1u              /* of the screen it was mastered on: 24 bytes */
#define LIGHT_CONTENT   2u              /* the brightest picture and point: 4 */
#define LIGHT_AMBIENT   4u              /* the light of the room: 8 */

struct video_light {
	uint32_t has;
	uint8_t mastering[24], content[4], ambient[8];
};

/* One NAL unit of an HEVC stream (without its length): the messages of a prefix SEI are read; which of the three it carried. */
static uint32_t
video_light_read(struct video_light *l, const uint8_t *unit, size_t bytes)
{
	uint8_t raw[256];
	size_t n = 0, at = 0;
	uint32_t found = 0;

	if (bytes < 4 || ((unit[0] >> 1) & 63) != 39) {
		return 0;
	}
	for (size_t i = 2, zeros = 0; i < bytes && n < sizeof(raw); i++) {
		if (zeros >= 2 && unit[i] == 3) {
			zeros = 0;              /* put in so that nothing looks like a start code */
			continue;
		}
		zeros = unit[i] == 0 ? zeros + 1 : 0;
		raw[n++] = unit[i];
	}
	while (at + 2 < n) {                    /* the end's own bits are a byte: no message is that short */
		uint32_t type = 0, size = 0;

		for (; at < n && raw[at] == 0xFF; at++) {
			type += 255;
		}
		type += at < n ? raw[at++] : 0;
		for (; at < n && raw[at] == 0xFF; at++) {
			size += 255;
		}
		size += at < n ? raw[at++] : 0;
		if (size > n - at) {
			break;
		}
		if (type == 137 && size == sizeof(l->mastering)) {
			memcpy(l->mastering, raw + at, size);
			found |= LIGHT_MASTERING;
		} else if (type == 144 && size == sizeof(l->content)) {
			memcpy(l->content, raw + at, size);
			found |= LIGHT_CONTENT;
		} else if (type == 148 && size == sizeof(l->ambient)) {
			memcpy(l->ambient, raw + at, size);
			found |= LIGHT_AMBIENT;
		}
		at += size;
	}
	l->has |= found;
	return found;
}
#endif
