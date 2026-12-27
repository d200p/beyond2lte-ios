/* SPDX-License-Identifier: BSD-2-Clause
 * A light that has not changed keeps its white (round 167).
 *
 * Two photographs of the same dark room, seconds apart, had their red at 1.91 and at 1.59 (boot 175): six to eleven levels above
 * black at the highest gain, and what they say of the light goes up and down by a third with the noise. The white balance went
 * after it frame by frame. Now it stays where it is until the light, over some frames, is another one: by more than 6 mireds
 * (100 K at 4000), by up to 42 where the frames hardly say anything; and then goes all the way.
 *
 * Mireds, a million by the kelvins: the eye's steps, the same everywhere. Nothing but C's own types: tests/test_camera_white.py.
 */
#ifndef CAMERA_WHITE_H
#define CAMERA_WHITE_H
#include <stdbool.h>

#define WHITE_ROOM              6.0f
#define WHITE_ROOM_DARK         36.0f           /* more, where the frames say nothing */
#define WHITE_THERE             2.0f
#define WHITE_FRAMES            30u             /* looked at before it may rest: a second */

struct white_rest {
	float seen;             /* the light of the last frames, their mean until there are enough of them */
	unsigned frames;
	bool rests;
};

/* Somebody else has set the white: from there. */
static inline void
white_begins(struct white_rest *w, float mired)
{
	w->seen = mired;
	w->frames = 1;
	w->rests = false;
}

/* A frame's light, how far it is to be believed (0 to 1), and the one the picture is made by. True: towards w->seen. */
static inline bool
white_moves(struct white_rest *w, float now, float frame, float trust)
{
	const float room = WHITE_ROOM + WHITE_ROOM_DARK * (1 - trust);

	float share = 0.1f * trust;

	if (w->frames < WHITE_FRAMES) {
		w->frames++;
		share = share * w->frames > 1 ? share : 1.0f / w->frames;
	}
	w->seen += (frame - w->seen) * share;
	const float off = w->seen > now ? w->seen - now : now - w->seen;
	w->rests = w->rests ? off <= room : off < WHITE_THERE && w->frames >= WHITE_FRAMES;
	return !w->rests;
}
#endif
