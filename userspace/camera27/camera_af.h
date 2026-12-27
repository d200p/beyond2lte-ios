// SPDX-License-Identifier: MIT
/*
 * Focus, where the camera has a lens motor (the frames' focus is a position, not HAKIOS_CAMERA_NO_FOCUS): by contrast,
 * as the sensor's phase-detection pixels are not read. From Scion's camera_device.c; round 147 made it faster (boot 154:
 * 13 to 20 moves of the lens and a second and a half of waiting before each search).
 *
 * Included by camera_device.c, and by tests/test_camera_af.py with a lens of its own: write(), say(), fabsf(), logf() and
 * isp_sharpness() come from there.
 *
 *  - The picture is watched (AF_WATCH). AF_UNLIKE frames in a row a good deal less sharp or quite differently lit, and
 *    then AF_STILL frames alike (no searching while the phone is being moved), and the lens is looked for again.
 *  - The search by itself (AF_CLIMB): a step one way, on that way while the picture gets sharper, back the other way if the
 *    first step was not. Two frames to a place: the first was being exposed while the lens moved.
 *  - The search asked for (AF_SWEEP: a tap; also after a climb that found all alike, once): the lens goes towards the nearer
 *    end of its travel a step with every frame, and then the other way, until the sharpest is clearly behind it. Which place
 *    a frame shows the frame says (round 170: the kernel knows when it moved the lens and when the frame was exposed; until then it
 *    was taken to be the one before the last command); the sharpest is measured again standing still, at three places around it (AF_FINE_SEARCH).
 *  - The sharpest of three neighbours is not at the middle one: it is at the top of the curve through them (af_peak()), and
 *    the lens goes there at once, where it used to try five places more.
 *
 * The lens is only moved a step at a time, and never to its stop at 0: thrown across its travel it knocked, audibly.
 */
#ifndef CAMERA_AF_H
#define CAMERA_AF_H

enum { AF_WATCH, AF_STEADY, AF_CLIMB, AF_SWEEP, AF_FINE_SEARCH, AF_SETTLE };
#define AF_NEAR         16u             /* (off the stop at 0) */
#define AF_FAR          768u            /* (its module file's actuator region goes to 700; near 1023 the PM8008i's LDO5 said over-current) */
#define AF_STEP         48u             /* from one place measured to the next */
#define AF_ROOM         200u            /* below the place for far things */
#define AF_WALK         96u             /* the most in one frame, where nothing is measured on the way */
#define AF_FINE         24u             /* between the places around the sharpest */
#define AF_LAG          4              /* what a sweep's places are ahead of the frames that show them */
#define AF_UNLIKE       10u             /* frames: a third of a second */
#define AF_UNLIKE_HELD  45u             /* ... after a tap: what was tapped is kept, unless the scene is really another one */
#define AF_STILL        3u
#define AF_CLEAR        0.85f           /* clearly less sharp */
#define AF_PLACES       40u

struct af {
	int             state;
	uint32_t        low, high;      /* the places it may be sent to (af_range()) */
	uint32_t        at, target;     /* where the lens was told to go; where it is going a step at a time */
	uint32_t        stood;          /* where it stood for the frame being looked at */
	unsigned        held;           /* frames let go by in a row because it did not stand where it was told to */
	unsigned        wait;           /* frames before the next measurement */
	int             way;            /* +1 nearer, -1 further */
	bool            turned;         /* the other way has been tried too, or is being */
	unsigned        worse;          /* places in a row less sharp than the sharpest */
	uint32_t        start;
	uint32_t        home;           /* where it was when the search began: there it goes back to if there is nothing to be seen */
	float           best_sharpness; /* the sharpest of this search */
	uint32_t        best;
	struct {
		uint32_t        at;
		float           sharpness;
	} place[AF_PLACES];             /* what was measured, and where */
	unsigned        places, fine_left;
	uint32_t        fine[3];
	float           sharpness, level;       /* in focus: the middle's, to watch */
	float           last_sharpness, last_level;
	unsigned        unlike, steady, steps;
	bool            now;            /* asked for: no waiting for the picture to keep still */
	bool            sweep;          /* ... and the whole travel measured */
	bool            asked;          /* the search under way, or the last one, was asked for */
	bool            swept_flat;     /* a sweep found all alike: no other one by itself until something is sharp */
	bool            again;          /* the settled picture was less sharp than the sharpest measured: looked for standing still, once in a search */
	float           sum_sharpness, sum_level;
	uint32_t        block;          /* how fine the details looked at are: 2 cells, in the dark 4 */
	bool            other;          /* ... changed just now: what the settled picture measured is to be measured anew */
	float           last_measured;  /* the last frame measured (what the frames' FocusPeakSumArray says) */
	unsigned        measured, frames;       /* frames: since the search began */
};

/* the lens is being looked for (what the frames' AFStatus says) */
static bool
af_searching(const struct af *af)
{
	return af->now || af->state > AF_STEADY;
}

/* a focus asked for: from the next frame on, whatever it was doing */
static void
af_ask(struct af *af)
{
	af->state = AF_STEADY;
	af->now = af->sweep = af->asked = true;
	af->target = af->at;
	af->wait = 0;
	af->sum_sharpness = af->sum_level = 0;
	af->measured = 0;
}

static void
af_command(int device, struct af *af, uint32_t to)
{
	struct hakios_camera_command c = { .command = HAKIOS_CAMERA_FOCUS };

	c.a = af->at = to;
	af->steps++;
	(void)write(device, &c, sizeof(c));
}

/* towards TARGET, and a measurement there */
static void
af_go(int device, struct af *af, uint32_t target)
{
	af->target = target < af->low ? af->low : target > af->high ? af->high : target;
	af_command(device, af, af->at < af->target ? (af->target - af->at > AF_WALK ? af->at + AF_WALK : af->target) :
	    (af->at - af->target > AF_WALK ? af->at - AF_WALK : af->target));
	/*
	 * The lens settles in a few milliseconds; what is spoilt is the frame being exposed while it moved
	 * (written at a frame's end, the next one's exposure has begun): one frame let go by before a
	 * measurement, none on the way.
	 */
	af->wait = af->at == af->target ? 1 : 0;
	af->sum_sharpness = af->sum_level = 0;
	af->measured = 0;
}

static void
af_note(struct af *af, uint32_t at, float sharpness)
{
	if (af->places < AF_PLACES) {
		af->place[af->places].at = at;
		af->place[af->places++].sharpness = sharpness;
	}
	if (sharpness > af->best_sharpness) {
		af->best = at;
		af->best_sharpness = sharpness;
		af->worse = 0;
	} else {
		af->worse += sharpness < af->best_sharpness * (af->state == AF_SWEEP ? AF_CLEAR : 0.98f);
	}
}

/* the top of the curve through the sharpest place and its two neighbours (a parabola through their logarithms) */
static uint32_t
af_peak(const struct af *af)
{
	int below = -1, above = -1;
	float x0, x2, y0, y2, a, b, top;

	for (unsigned i = 0; i < af->places; i++) {
		uint32_t at = af->place[i].at;

		if (at < af->best && (below < 0 || at > af->place[below].at)) {
			below = (int)i;
		} else if (at > af->best && (above < 0 || at < af->place[above].at)) {
			above = (int)i;
		}
	}
	if (below < 0 || above < 0 || af->best_sharpness <= 0 || af->place[below].sharpness <= 0 || af->place[above].sharpness <= 0) {
		return af->best;
	}
	x0 = (float)af->place[below].at - (float)af->best;
	x2 = (float)af->place[above].at - (float)af->best;
	y0 = logf(af->place[below].sharpness / af->best_sharpness);
	y2 = logf(af->place[above].sharpness / af->best_sharpness);
	a = (y2 / x2 - y0 / x0) / (x2 - x0);
	b = y0 / x0 - a * x0;
	if (!(a < -1e-9f)) {
		return af->best;
	}
	top = -b / (2 * a);
	top = top < x0 / 2 ? x0 / 2 : top > x2 / 2 ? x2 / 2 : top;
	return (uint32_t)((float)af->best + top + 0.5f);
}

/* all the places alike (none less sharp than LEAST_OF_BEST of the sharpest): nothing in the picture says where the focus is */
static bool
af_flat(const struct af *af, float least_of_best)
{
	float least = af->best_sharpness;

	for (unsigned i = 0; i < af->places; i++) {
		least = af->place[i].sharpness < least ? af->place[i].sharpness : least;
	}
	return least > af->best_sharpness * least_of_best;
}

/* the places on both sides of the sharpest are there, near it, and less sharp by more than the noise */
static bool
af_clear(const struct af *af)
{
	bool below = false, above = false;

	for (unsigned i = 0; i < af->places; i++) {
		const int by = (int)af->place[i].at - (int)af->best;

		if (af->place[i].sharpness < af->best_sharpness * 0.97f && by != 0 && by <= (int)AF_STEP + 8 && by >= -(int)AF_STEP - 8) {
			below = below || by < 0;
			above = above || by > 0;
		}
	}
	return below && above;
}

static void
af_begin(struct af *af, int state, float sharpness)
{
	af->state = state;
	af->start = af->best = af->at;
	af->best_sharpness = -1;
	af->places = 0;
	af->worse = 0;
	af->turned = false;
	af_note(af, af->at, sharpness);
}

static void
af_settle(int device, struct af *af, uint32_t at)
{
	af->state = AF_SETTLE;
	af_go(device, af, at);
}

/* three places around AT, from the one nearest to the lens on */
static void
af_fine(int device, struct af *af, uint32_t at)
{
	at = at < af->low + AF_FINE ? af->low + AF_FINE : at > af->high - AF_FINE ? af->high - AF_FINE : at;
	af->state = AF_FINE_SEARCH;
	af->way = af->at <= at ? 1 : -1;
	af->fine[0] = (uint32_t)((int)at + af->way * (int)AF_FINE);
	af->fine[1] = at;
	af->fine_left = 2;
	af->places = 0;
	af->best_sharpness = -1;
	af->worse = 0;
	af_go(device, af, (uint32_t)((int)at - af->way * (int)AF_FINE));
}

static void
af_sweep_ends(int device, struct af *af, bool quick)
{
	if (af_flat(af, AF_CLEAR)) {
		/* nothing to go by: where it was */
		af->swept_flat = true;
		af_settle(device, af, af->home);
		return;
	}
	af->swept_flat = false;
	if (quick && af_clear(af)) {
		/* the curve's top is told by the places themselves: there, and one look whether it is so (AF_SETTLE) */
		af_settle(device, af, (uint32_t)((int)af_peak(af) + af->way * AF_LAG));
		return;
	}
	af_fine(device, af, quick ? (uint32_t)((int)af_peak(af) + af->way * AF_LAG) : af_peak(af));
}

/* a frame of a sweep: QUICK, a step with every frame (which says what place it shows), or standing still (in the dark) */
static void
af_sweep_frame(int device, struct af *af, float sharpness, bool quick)
{
	uint32_t shown = quick ? af->stood : af->at, end = af->way > 0 ? af->high : af->low;
	int next = (int)af->at + af->way * (int)AF_STEP;

	if (((int)shown - (int)af->start) * af->way > 0) {
		if (af->places == 0 || af->place[af->places - 1].at != shown) {
			af_note(af, shown, sharpness);
		}
		if (af->worse >= 2 && (af->best != af->start || af->turned)) {
			af_sweep_ends(device, af, quick);       /* the sharpest is behind it */
			return;
		}
		if (shown == end || af->worse >= 2) {
			/* the end of its travel, still getting sharper: that is it; else the other way, from where it began */
			if (af->turned || (af->best == end && af->best_sharpness * AF_CLEAR > af->place[0].sharpness)) {
				af_sweep_ends(device, af, quick);
				return;
			}
			af->turned = true;
			af->way = -af->way;
			af->worse = 0;
			af_go(device, af, af->start);
			af->wait = 0;
			return;
		}
	} else if (af->at == end && shown == end) {
		/* (it began at this very end) */
		af->turned = true;
		af->way = -af->way;
		next = (int)af->at + af->way * (int)AF_STEP;
	}
	if (af->at == end && af->way == (end == af->high ? 1 : -1)) {
		return;                         /* (told to be at the end: the next frame shows it) */
	}
	next = next < (int)af->low ? (int)af->low : next > (int)af->high ? (int)af->high : next;
	af->target = (uint32_t)next;
	af_command(device, af, (uint32_t)next);
	af->wait = quick ? 0 : 1;
}

/* a search begins, this frame's sharpness being the first place's */
static void
af_search(int device, struct af *af, float sharpness, bool sweep, bool quick)
{
	af->steps = 0;
	af->frames = 0;
	af->again = false;
	af->home = af->at;
	af_begin(af, sweep ? AF_SWEEP : AF_CLIMB, sharpness);
	if (sweep) {
		af->way = af->at - af->low < af->high - af->at ? -1 : 1;  /* the nearer end first: then never far back */
		af_sweep_frame(device, af, sharpness, quick);
		return;
	}
	af->way = af->at + AF_STEP > af->high ? -1 : 1;
	af_go(device, af, (uint32_t)((int)af->at + af->way * (int)AF_STEP));
}

static void
af_climb_frame(int device, struct af *af, float sharpness, bool quick)
{
	int next = (int)af->at + af->way * (int)AF_STEP;
	bool first = af->best == af->start, nothing;

	af_note(af, af->at, sharpness);
	/* the whole travel showed nothing before, and two steps this way show nothing now: no walking up and down before a wall */
	nothing = af->swept_flat && af->places >= (af->turned ? 5u : 3u) && af_flat(af, 0.93f);
	if (!nothing && af->worse < 2 && !(first && sharpness < af->best_sharpness * 0.93f) && next >= (int)af->low && next <= (int)af->high) {
		af_go(device, af, (uint32_t)next);
		return;
	}
	next = (int)af->start - af->way * (int)AF_STEP;
	if (!af->turned && (nothing || af->best == af->start) && next >= (int)af->low && next <= (int)af->high) {
		/* not sharper that way at all: the other way, from where it started */
		af->turned = true;
		af->way = -af->way;
		af->worse = 0;
		af_go(device, af, (uint32_t)next);
		return;
	}
	if (af_flat(af, 0.93f) && !af->swept_flat && !af->again) {
		/* all alike: far from the focus, or nothing to see. The whole travel, once */
		af_begin(af, AF_SWEEP, sharpness);
		af->way = af->at - af->low < af->high - af->at ? -1 : 1;
		af_sweep_frame(device, af, sharpness, quick);
		return;
	}
	af->swept_flat = af->swept_flat && af_flat(af, 0.93f);
	af_settle(device, af, af->swept_flat ? af->home : af_peak(af));
}

/*
 * Where there is anything to be found: from what the maker found out about this very lens (its memory: how it stands for what is
 * far, and for the nearest there is), with room for its warmth and for how the phone is held: far things were sharpest 40 to 60 below the
 * place written there for them (boot 162); and in the cold of a December street more than the 100 there was room for: a photograph of the wide
 * camera's was taken at that end, and soft, and the telephoto stood at its own (boot 174). Without it, the whole travel.
 */
static void
af_range(struct af *af, const struct hakios_camera_frame *f)
{
	af->low = AF_NEAR;
	af->high = AF_FAR;
	if (f->focus_far > AF_NEAR + AF_ROOM && f->focus_near > f->focus_far + 2 * AF_STEP && f->focus_far < AF_FAR - 2 * AF_STEP) {
		af->low = f->focus_far - AF_ROOM;
		af->high = f->focus_near + AF_STEP < AF_FAR ? f->focus_near + AF_STEP : AF_FAR;
	}
}

static void
af_frame(int device, struct af *af, const struct hakios_camera_frame *f, const uint8_t *raw, const float window[4], bool locked)
{
	float level, sharpness;
	bool dark = f->gain >= 16 * f->gain_unity, more;
	unsigned needed = dark && af->state != AF_SWEEP ? 2 : 1;      /* (in the dark, two frames to a measurement) */

	if (f->focus == HAKIOS_CAMERA_NO_FOCUS) {
		af->now = af->sweep = false;
		return;
	}
	af_range(af, f);
	if (af->at == 0 && af->target == 0) {
		af->at = af->target = f->focus & ~HAKIOS_CAMERA_FOCUS_MOVED;    /* (where the kernel put it) */
	}
	af->stood = f->focus & ~HAKIOS_CAMERA_FOCUS_MOVED;
	af->frames++;
	if (af->wait > 0) {
		af->wait--;
		return;
	}
	if (af->at != af->target) {
		af_go(device, af, af->target);          /* (the next step of a longer way) */
		if (af->state == AF_SWEEP) {
			af->wait = 0;
		}
		return;
	}
	/* standing still, only what was exposed with the lens there: how many frames are on their way to here is not always the same */
	if ((af->state != AF_SWEEP || dark) && ((f->focus & HAKIOS_CAMERA_FOCUS_MOVED) != 0 || af->stood != (af->at & ~1u)) && af->held < 6) {
		af->held++;
		return;
	}
	af->held = 0;
	if (af->at < af->low || af->at > af->high) {
		af_go(device, af, af->at);              /* (from where nothing is ever sharp, first to where something may be) */
		return;
	}
	/*
	 * One step of the lens from the focus, details of 4 cells are less sharp by a sixth, and of 2 by two fifths (boot 162's
	 * photographs, blurred by so much): the fine ones say much better where it is, and are the noise's alone in the dark.
	 */
	if (af->block == 0 || (af->state <= AF_STEADY && f->gain > (af->block == 2 ? 10 : 6) * f->gain_unity != (af->block == 4))) {
		af->other = af->block != 0;
		af->block = f->gain > (af->block == 2 ? 10 : 6) * f->gain_unity ? 4 : 2;
	}
	sharpness = isp_sharpness(f, raw, window[0], window[1], window[2], window[3], af->block, &level);
	af->last_measured = sharpness;
	af->sum_sharpness += sharpness;
	af->sum_level += level;
	if (++af->measured < needed) {
		return;
	}
	sharpness = af->sum_sharpness / af->measured;
	level = af->sum_level / af->measured;
	af->sum_sharpness = af->sum_level = 0;
	af->measured = 0;
	switch (af->state) {
	case AF_WATCH:
		if (af->other && af->sharpness > 0) {
			af->sharpness = sharpness;
		}
		af->other = false;
		/* (after a wall, anything with more to see in it is another scene, however it is lit) */
		more = af->swept_flat && af->sharpness > 0 && sharpness > af->sharpness * 1.5f;
		if (locked || (af->sharpness > 0 && sharpness > af->sharpness * 0.6f && !more && level > af->level * 0.7f &&
		    level < af->level * 1.4f)) {
			af->unlike = 0;
			return;
		}
		if (af->sharpness > 0 && ++af->unlike < (af->asked ? AF_UNLIKE_HELD : AF_UNLIKE)) {
			return;
		}
		af->swept_flat = af->swept_flat && !more;
		af->state = AF_STEADY;
		af->asked = false;
		af->steady = 0;
		af->last_sharpness = sharpness;
		af->last_level = level;
		return;
	case AF_STEADY:
		if (fabsf(sharpness - af->last_sharpness) < 0.15f * af->last_sharpness && fabsf(level - af->last_level) < 0.1f * af->last_level) {
			af->steady++;
		} else {
			af->steady = 0;
		}
		af->last_sharpness = sharpness;
		af->last_level = level;
		if (af->steady < AF_STILL && !af->now) {
			return;
		}
		af->now = false;
		af_search(device, af, sharpness, af->sweep, !dark);
		af->sweep = false;
		return;
	case AF_CLIMB:
		af_climb_frame(device, af, sharpness, !dark);
		return;
	case AF_SWEEP:
		af_sweep_frame(device, af, sharpness, !dark);
		return;
	case AF_FINE_SEARCH:
		af_note(af, af->at, sharpness);
		if (af->fine_left > 0) {
			af_go(device, af, af->fine[--af->fine_left]);
			return;
		}
		if (af->places < 6 && af->best == af->at && (int)af->at + af->way * (int)AF_FINE >= (int)af->low &&
		    af->at + AF_FINE <= af->high) {
			af_go(device, af, (uint32_t)((int)af->at + af->way * (int)AF_FINE));    /* (sharper still beyond) */
			return;
		}
		af_settle(device, af, af_peak(af));
		return;
	case AF_SETTLE:
		if (!af->again && sharpness < af->best_sharpness * 0.8f) {
			/*
			 * Moved meanwhile, no such curve, or the places were not where the frames showed them (round 170: in boot 182 a sweep's
			 * frames were two commands behind and not one; the sharpest was put down a step further than it was, and until then it was that
			 * place the lens went to now: every photograph was as unsharp as a step makes it). Standing still at each, from here.
			 */
			const int way = af->best < af->at ? -1 : 1, next = (int)af->at + way * (int)AF_STEP;

			af->again = true;
			af_begin(af, AF_CLIMB, sharpness);
			af->way = next < (int)af->low || next > (int)af->high ? -way : way;
			af_go(device, af, (uint32_t)((int)af->at + af->way * (int)AF_STEP));
			return;
		}
		af->state = AF_WATCH;
		af->sharpness = sharpness;
		af->level = level;
		af->unlike = 0;
		say("focus: the lens at %u after %u moves, %u frames (sharpness %.3f%s)", af->at, af->steps, af->frames, sharpness,
		    af->swept_flat ? "; the same everywhere" : "");
		return;
	}
}

#endif
