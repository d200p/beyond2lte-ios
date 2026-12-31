// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10 port, round 177: photographs at night, with iOS's own moon.
 *
 * The viewfinder keeps its thirty frames a second in the dark, so a frame has a thirtieth of a second of light and the rest is gain:
 * sixteen times the sensor's and up to four on top. A photograph was six such frames, a fifth of a second of light. At night the
 * sensor is now asked for frames as long as a hand allows (the kernel lets one take 400 ms, and only the wide lens is held against the hand),
 * with as much less gain; the same merge makes them one (camera_merge.h), and what moved is the first frame's.
 *
 * iOS calls it a digital flash: a scene is told to be one for it (1) or to want it (2: the moon is lit by itself), with the time a
 * photograph takes at the least and at the most, and a photograph is asked for without it (0), with the least (1) or with the most (2).
 * camera_moon.c has iOS's side; here is what is reckoned, tested by tests/test_camera_night.py.
 *
 * Six frames, for the merge takes no more, and one with an eighth of their light for the lamps; what is told to the app is the
 * whole time the phone is to be held still, the sensor's changes of mode in it. Under three seconds, from where on the app offers to stop.
 */
#ifndef CAMERA_NIGHT_H
#define CAMERA_NIGHT_H

#include <stdbool.h>
#include <stdint.h>

#define NIGHT_FRAMES    6
#define NIGHT_COULD     8.0             /* so much gain, the picture's own with it, and longer frames are worth waiting for ... */
#define NIGHT_SHOULD    24.0            /* ... and here the sensor is at its end */
#define NIGHT_BACK      0.75            /* it stays what it was down to so much of that: a light in between does not flicker */
#define NIGHT_HOLDS     12              /* frames that say something else before it is something else */
#define NIGHT_LIFT      2.0             /* what the viewfinder lacks to be as bright as it should: at most so much of it is made up for */
#define NIGHT_BEAT_MS   10.0            /* a lamp on the mains */
#define NIGHT_DARK      8.0             /* the one for the lamps: so much less light */
#define NIGHT_DARK_MS   30.0
#define NIGHT_TURNS_MS  230.0           /* the sensor to every pixel and back (96 to 136 ms, boots 183 to 190) */
#define NIGHT_FIRST_MS  100.0           /* and the frames until it does as it is told */

/* the longest frame, in ms: with the least, with the most. The wide lens is held against the hand (b2l_cam_steady.h); of the others
 * the longer they are the more a hand is seen */
static const float night_longest[][2] = { { 0, 0 }, { 160, 400 }, { 100, 250 }, { 120, 300 }, { 60, 120 } };

struct night {
	int     says;           /* 0 no, 1 it could be one, 2 it should */
	int     would;
	int     frames;         /* in a row that say something else than `says' */
};

struct night_plan {
	double  ms, gain, digital;      /* a frame's time, the sensor's gain and what is left for the picture */
	double  light;                  /* ms times gain, of a frame */
	double  dark_ms, dark_gain;
	double  takes_ms;
};

/* another frame of the viewfinder: its gain, all of it. Whether what is told has changed. */
static bool
night_frame(struct night *n, double gain)
{
	const double should = n->says == 2 ? NIGHT_SHOULD * NIGHT_BACK : NIGHT_SHOULD, could = n->says >= 1 ? NIGHT_COULD * NIGHT_BACK : NIGHT_COULD;
	const int now = gain >= should ? 2 : gain >= could ? 1 : 0;

	if (now == n->says) {
		n->frames = 0;
		return false;
	}
	/* (between two others: the one that is less far) */
	if (n->frames == 0 || (now > n->says) != (n->would > n->says)) {
		n->would = now;
		n->frames = 0;
	}
	n->would = (now > n->says) == (now < n->would) ? now : n->would;
	n->frames++;
	if (n->frames < NIGHT_HOLDS) {
		return false;
	}
	n->says = n->would;
	n->frames = 0;
	return true;
}

/*
 * How a photograph is taken: `light' what the viewfinder's picture is made of, in ms times gain, the picture's own gain in it; `lacks'
 * how many times more it should have; `most' the sensor's gain at the most. False: there is light enough for a frame of the usual length.
 */
static bool
night_plan(struct night_plan *p, uint32_t sensor, bool longest, double light, double lacks, double most)
{
	const double lift = lacks > NIGHT_LIFT ? NIGHT_LIFT : lacks > 1 ? lacks : 1, want = light * lift;
	double ms = sensor < sizeof(night_longest) / sizeof(night_longest[0]) ? night_longest[sensor][longest] : 0;

	if (ms <= 0 || !(want > 0) || most < 1) {
		return false;
	}
	/* (so much light that a frame of that length is too bright without any gain) */
	ms = want < ms ? (double)(int)(want / NIGHT_BEAT_MS) * NIGHT_BEAT_MS : ms;
	if (ms < 2 * NIGHT_DARK_MS) {
		return false;
	}
	p->ms = ms;
	p->gain = want / ms;
	p->gain = p->gain > most ? most : p->gain < 1 ? 1 : p->gain;
	p->light = ms * p->gain;
	p->digital = want / p->light;
	p->digital = p->digital > 4 ? 4 : p->digital < 1 ? 1 : p->digital;
	/* (no more gain than the others have: where they are that long, this one is longer too) */
	p->dark_gain = p->light / NIGHT_DARK / NIGHT_DARK_MS;
	p->dark_gain = p->dark_gain > p->gain ? p->gain : p->dark_gain < 1 ? 1 : p->dark_gain;
	p->dark_ms = p->light / NIGHT_DARK / p->dark_gain;
	p->takes_ms = NIGHT_TURNS_MS + NIGHT_FIRST_MS + NIGHT_FRAMES * ms + p->dark_ms;
	return true;
}
#endif
