// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10 port, round 170: what a camera made for photographers does to a photograph after it is taken, as far as numbers can do it. Part of
 * camera_isp.c; the photograph itself is camera_still.h's, which asks here for three things:
 *
 *   - its black. What hardly anything is darker than is black: the lens's stray light and a levels' curve that lifts the darks four times
 *     left the darkest of boot 182's photographs at 27 of 255, and of the magnified one at 80 -- a veil. The curve's power is made to fit, so
 *     that the picture is as bright in the middle as it was;
 *   - its local contrast. A curve that draws the levels together draws a wall and the cracks in it together too. So every place's level is
 *     taken apart into what is around it (large, and with the edges kept: the guided filter of He, Sun and Tang, by its published
 *     formula) and what it has over that, and the second is made larger by as much as the curve will make it smaller;
 *   - how unsharp it is, measured: at an edge that is sharp by itself the light goes from one side to the other in one step between two
 *     sites of a colour, and in a blurred one in several. The sharpest tenth of the picture's own edges says what the lens and the focus
 *     have done to it, and camera_still.h undoes that much (still_restore()).
 *
 * All of it from every eighth pair of the lines, once for a photograph.
 */
#ifndef CAMERA_LOOK_H
#define CAMERA_LOOK_H

#define LOOK_STEP       8               /* sensor sites from one point of the grid to the next */
#define LOOK_AROUND     8               /* its points around one, each way: what is "around" is 130 sites wide */
#define LOOK_EDGE       0.35f           /* in stops, squared: what differs by much more than its root is an edge, and stays as it is */
#define LOOK_BLACK      0.03f           /* the most that is taken for black, of the sensor's white */
#define LOOK_DARKEST    500             /* one point in so many is darker than black */
#define LOOK_FLOOR      0.0025f         /* of the picture's white: below that there is no contrast to be had, only noise */
#define LOOK_BLUR_LEAST 0.5f            /* sites: less than that nobody sees */
#define LOOK_EDGES      64u             /* fewer edges than that say nothing */
#define LOOK_BLUR_MOST  1.5f            /* and more is not the lens: it is out of focus, or it moved, and stays so */

struct isp_look {
	int     w, h;                   /* the grid's */
	float   detail;                 /* what a place has over what is around it counts so much more (0: as it is) */
	float   lights;                 /* 0 to 1: the curve has drawn the lights together, and their colours with them (look_lights()) */
	float   blur;                   /* sites, a bell's half width; 0: sharp, or nobody knows */
	float   *flat, *level;          /* at each point: what is around it is flat * the place's own + level, in stops */
};

/* stops: 2^v and back, near enough for a contrast (a thousandth), eight at once */
static inline merge_line
look_stops(merge_line v)
{
	const merge_whole bits = (merge_whole)v, e = (bits >> 23) - 127;
	const merge_line m = (merge_line)((bits & 0x7fffff) | 0x3f800000);

	return __builtin_convertvector(e, merge_line) + (m - 1) * (1 + (m - 2) * (-0.90667550f + m * (0.70527215f + m * (-0.28614333f + m * 0.04529644f))));
}

static inline merge_line
look_times(merge_line stops)
{
	const merge_line up = stops + 64;
	const merge_whole n = __builtin_convertvector(up, merge_whole);
	const merge_line f = up - __builtin_convertvector(n, merge_line);

	return (merge_line)((merge_whole)(1 + f * (1 + (f - 1) * (0.30694476f + f * (0.06554790f + f * 0.01370348f)))) + ((n - 64) << 23));
}

/* a line or a column of the grid, each the mean of those up to LOOK_AROUND away */
static void
look_mean(const float *from, float *to, int n, int apart)
{
	double sum = 0;
	int count = 0;

	for (int i = 0; i < LOOK_AROUND && i < n; i++, count++) {
		sum += from[(size_t)i * (size_t)apart];
	}
	for (int i = 0; i < n; i++) {
		if (i + LOOK_AROUND < n) {
			sum += from[(size_t)(i + LOOK_AROUND) * (size_t)apart];
			count++;
		}
		if (i > LOOK_AROUND) {
			sum -= from[(size_t)(i - LOOK_AROUND - 1) * (size_t)apart];
			count--;
		}
		to[(size_t)i * (size_t)apart] = (float)(sum / count);
	}
}

static void
look_means(float *grid, float *work, int w, int h)
{
	for (int y = 0; y < h; y++) {
		look_mean(grid + (size_t)y * w, work + (size_t)y * w, w, 1);
	}
	for (int x = 0; x < w; x++) {
		look_mean(work + x, grid + x, h, w);
	}
}

/*
 * A line's edges, green's sites alone (every second one), each a wall between two flat places: how much of it is one step. Counted in
 * hundredths. `noise': what a difference has to be well above.
 */
static void
look_edges(const float *line, int from, int to, float white, float noise, uint32_t found[101])
{
	for (int x = from + 6; x + 6 < to; x += 2) {
		const float *g = line + x, all = g[6] - g[-6], size = all < 0 ? -all : all, high = g[6] > g[-6] ? g[6] : g[-6];
		float most = 0;
		bool wall = size > noise && size > 0.25f * high && high < 0.9f * white;

		for (int k = -6; wall && k < 6; k += 2) {
			const float step = all < 0 ? g[k] - g[k + 2] : g[k + 2] - g[k];

			wall = step > -0.03f * size && (k != -6 || step < 0.07f * size) && (k != 4 || step < 0.07f * size);
			most = step > most ? step : most;
		}
		/* (the step in the middle: each edge is counted once, where it is between two sites) */
		if (wall && ((g[0] - g[-2] == most || g[-2] - g[0] == most) || (g[2] - g[0] == most || g[0] - g[2] == most))) {
			const int at = (int)(100 * most / size);

			found[at > 100 ? 100 : at]++;
		}
	}
}

/* a bell-shaped blur's half width, in sites, that leaves so much of an edge to one step of two sites */
static float
look_blur(float part)
{
	static const float width[13] = { 1.907f, 1.673f, 1.483f, 1.324f, 1.188f, 1.070f, 0.965f, 0.869f, 0.780f, 0.695f, 0.608f, 0.510f, 0.30f };
	const float at = (part - 0.4f) * 20;    /* (from 0.4 on, every twentieth) */
	const int i = at < 0 ? 0 : at >= 11 ? 11 : (int)at;
	const float t = at - (float)i;

	return width[i] + (width[i + 1] - width[i]) * (t < 0 ? 0 : t > 1 ? 1 : t);
}
#endif
