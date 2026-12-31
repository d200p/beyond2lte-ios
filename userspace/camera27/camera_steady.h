/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: films held steady by the picture itself. Part of camera_device.c.
 *
 * An iPhone takes the hand's shaking out of a film by the gyroscope's values, a lens that moves, and a picture cut out of a larger one. Here the
 * wide lens is held by a processor that reads the gyroscope by wires of its own (bsd/dev/camera/b2l_cam_steady.h) and does not say where it has
 * put the lens: the turn the sensor hub measures is not what is left in the picture, and taking all of it out would shake it the other way. What is
 * left is in the picture. So each frame is laid over the one before it:
 *
 *   1. a small one of each is made, a sixteenth of its pixels, and two smaller of that (steady_small());
 *   2. how far the whole has gone, roughly: every place up to 6 of the smallest one's pixels away is tried (steady_rough());
 *   3. 70 pieces of it are followed from there to a hundredth of a pixel (steady_piece(); Lucas and Kanade's way, 1981); those with nothing in them
 *      to hold on to say nothing;
 *   4. what most of them agree on, a shift, a roll and a zoom together, is the hand; what the others say is somebody walking by
 *      (steady_agree()). Too few that agree: nothing is known of this frame.
 *
 * The part of the sensor that is shown goes along with that shift, and so the picture stands still; and it goes back to the middle by and by, the
 * faster the further it is out: a slow turn of the phone is followed, and the edge is never reached with a jerk (steady_path()). There is room for it
 * because a picture that is held is cut a tenth smaller each way (STEADY_CROP). The roll is measured and not taken out: the drawing
 * (camera_isp.c) puts whole rows, and a turned picture would cost it that.
 *
 * Two to five milliseconds of one processor a frame (reckoned, not measured on the phone), 1 MB; no frame is kept waiting, so there is no delay either.
 * Nothing of it unless somebody asks for it.
 */
#ifndef CAMERA_STEADY_H
#define CAMERA_STEADY_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define STEADY_CROP     1.1f            /* the picture that is held is so many times smaller */
#define STEADY_LEVELS   3
#define STEADY_ACROSS   10
#define STEADY_DOWN     7
#define STEADY_SIDE     24              /* of a piece, on the largest of the small pictures */
#define STEADY_REACH    6               /* of the smallest one's pixels: 48 cells, about 3 degrees of the wide lens, in a frame */
#define STEADY_FAR      64.0f           /* cells from the middle at the most, where a zoom leaves more room than that */
#define STEADY_CELLS    2.0f            /* a pixel of the largest small picture is so many cells */

struct steady {
	int             w, h;                   /* the largest small picture */
	uint16_t        *small[2][STEADY_LEVELS];
	int             now;                    /* which of the two is this frame's */
	bool            before;                 /* and the other one is the frame's before it */
	uint32_t        sensor;
	double          light;                  /* of that frame */
	float           x, y;                   /* where the shown part is, from the middle, in cells */
	float           moved_x, moved_y;       /* what the last frame brought, in cells */
	float           roll;                   /* and by how much it was turned, in radians */
	/* told every now and then */
	uint32_t        frames, unknown, edge;
	double          shook, left;            /* the frames' own steps, and those of what is shown, in cells */
};

static void
steady_end(struct steady *m)
{
	for (int i = 0; i < 2 * STEADY_LEVELS; i++) {
		free(m->small[i / STEADY_LEVELS][i % STEADY_LEVELS]);
	}
	*m = (struct steady){ 0 };
}

static bool
steady_begin(struct steady *m, const struct hakios_camera_frame *f)
{
	steady_end(m);
	m->w = (int)f->width / 4;
	m->h = (int)f->height / 4;
	if (m->w < STEADY_ACROSS * STEADY_SIDE || m->h < STEADY_DOWN * STEADY_SIDE || m->w > 4096 || m->h > 4096) {
		m->w = 0;
		return false;
	}
	for (int i = 0; i < 2 * STEADY_LEVELS; i++) {
		const int l = i % STEADY_LEVELS;

		if ((m->small[i / STEADY_LEVELS][l] = calloc((size_t)(m->w >> l) * (size_t)(m->h >> l), sizeof(uint16_t))) == NULL) {
			steady_end(m);
			return false;
		}
	}
	m->sensor = f->sensor;
	return true;
}

/* a pixel for sixteen of the sensor's, all its colours: their upper eight bits' sum above black, up to 3824; then halves of that each way, as bright */
static void
steady_small(const struct steady *m, const struct hakios_camera_frame *f, const uint8_t *raw, uint16_t *const to[STEADY_LEVELS])
{
	const int black = (int)f->black * 4;

	for (int y = 0; y < m->h; y++) {
		const uint8_t *a = raw + (size_t)y * 4 * f->stride, *b = a + f->stride, *c = b + f->stride, *d = c + f->stride;
		uint16_t *restrict o = to[0] + (size_t)y * (size_t)m->w;

		for (int x = 0; x < m->w; x++, a += 5, b += 5, c += 5, d += 5) {
			const int all = a[0] + a[1] + a[2] + a[3] + b[0] + b[1] + b[2] + b[3] + c[0] + c[1] + c[2] + c[3] + d[0] + d[1] + d[2] + d[3];

			o[x] = (uint16_t)(all > black ? all - black : 0);
		}
	}
	for (int l = 1; l < STEADY_LEVELS; l++) {
		const int w = m->w >> l, h = m->h >> l, had = m->w >> (l - 1);

		for (int y = 0; y < h; y++) {
			const uint16_t *restrict a = to[l - 1] + (size_t)y * 2 * (size_t)had, *restrict b = a + had;
			uint16_t *restrict o = to[l] + (size_t)y * (size_t)w;

			for (int x = 0; x < w; x++) {
				o[x] = (uint16_t)((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2);
			}
		}
	}
}

/* where the smallest picture before is found again in the one now; `times' that one's levels to be as bright (in 1/256ths) */
static void
steady_rough(const struct steady *m, uint32_t times, int found[2])
{
	enum { L = STEADY_LEVELS - 1, R = STEADY_REACH };
	const int w = m->w >> L, h = m->h >> L;
	const uint16_t *had = m->small[!m->now][L], *has = m->small[m->now][L];
	uint64_t best = UINT64_MAX;

	found[0] = found[1] = 0;
	for (int n = 0; n < (2 * R + 1) * (2 * R + 1); n++) {
		/* (from the middle on, which wins where all are the same) */
		const int dy = (n / (2 * R + 1) + 1) / 2 * (n / (2 * R + 1) % 2 ? 1 : -1), dx = (n % (2 * R + 1) + 1) / 2 * (n % (2 * R + 1) % 2 ? 1 : -1);
		uint64_t sum = 0;

		for (int y = R; y < h - R && sum < best; y += 2) {
			const uint16_t *restrict a = had + (size_t)y * (size_t)w, *restrict b = has + (size_t)(y + dy) * (size_t)w + dx;
			uint32_t row = 0;

			for (int x = R; x < w - R; x++) {
				const int32_t d = (int32_t)a[x] - (int32_t)(b[x] * times >> 8);

				row += (uint32_t)(d < 0 ? -d : d);
			}
			sum += row;
		}
		if (sum < best) {
			best = sum;
			found[0] = dx;
			found[1] = dy;
		}
	}
}

/*
 * A piece of the picture before, its middle at (cx, cy) of level `l', followed in the one now from `at' (pixels of that level) on. How well it can be
 * told: the lesser of the two ways' steepness, over what is left that does not fit; 0: not at all.
 */
static float
steady_piece(const struct steady *m, int l, int cx, int cy, float times, float at[2])
{
	enum { S = STEADY_SIDE, HALF = STEADY_SIDE / 2 };
	const int w = m->w >> l, h = m->h >> l, x0 = cx - HALF, y0 = cy - HALF;
	const uint16_t *had = m->small[!m->now][l], *has = m->small[m->now][l];
	float gx[S * S], gy[S * S], is[S * S], xx = 0, xy = 0, yy = 0, mean = 0, off = 0;

	if (x0 < 1 || y0 < 1 || x0 + S >= w || y0 + S >= h) {
		return 0;
	}
	for (int y = 0, i = 0; y < S; y++) {
		const uint16_t *a = had + (size_t)(y0 + y) * (size_t)w + x0;

		for (int x = 0; x < S; x++, i++) {
			gx[i] = ((float)a[x + 1] - (float)a[x - 1]) / 2;
			gy[i] = ((float)a[x + w] - (float)a[x - w]) / 2;
			is[i] = a[x];
			mean += is[i];
			xx += gx[i] * gx[i];
			xy += gx[i] * gy[i];
			yy += gy[i] * gy[i];
		}
	}
	const float all = xx * yy - xy * xy, trace = xx + yy;

	mean /= S * S;
	/* (less than about 4 steps of 3824 from one pixel to the next, or an edge that says nothing of the way along it) */
	if (trace < 16 * S * S || all < trace * trace / 64) {
		return 0;
	}
	for (int turn = 0; turn < 6; turn++) {
		const float fx = (float)x0 + at[0], fy = (float)y0 + at[1];
		const int ix = (int)fx, iy = (int)fy;
		float now = 0, bx = 0, by = 0;
		float seen[S * S];

		if (!(fx >= 0) || !(fy >= 0) || ix + S >= w || iy + S >= h) {
			return 0;
		}
		const float tx = fx - (float)ix, ty = fy - (float)iy;
		const float w00 = (1 - tx) * (1 - ty) * times, w01 = tx * (1 - ty) * times, w10 = (1 - tx) * ty * times, w11 = tx * ty * times;

		for (int y = 0, i = 0; y < S; y++) {
			const uint16_t *a = has + (size_t)(iy + y) * (size_t)w + ix;

			for (int x = 0; x < S; x++, i++) {
				seen[i] = a[x] * w00 + a[x + 1] * w01 + a[x + w] * w10 + a[x + w + 1] * w11;
				now += seen[i];
			}
		}
		now = now / (S * S) - mean;
		off = 0;
		for (int i = 0; i < S * S; i++) {
			const float d = is[i] - (seen[i] - now);

			bx += gx[i] * d;
			by += gy[i] * d;
			off += d * d;
		}
		const float sx = (yy * bx - xy * by) / all, sy = (xx * by - xy * bx) / all;

		at[0] += sx > 2 ? 2 : sx < -2 ? -2 : sx;
		at[1] += sy > 2 ? 2 : sy < -2 ? -2 : sy;
		if (sx * sx + sy * sy < 1e-4f) {
			break;
		}
	}
	/* (a third of all there is in it does not fit: it is not that piece any more) */
	return off > trace * 0.7f ? 0 : all / trace / (off / (S * S) + 4);
}

struct steady_says {
	float   x, y;           /* the piece, from the picture's middle */
	float   dx, dy, weight; /* where it went, and how sure that is */
};

/* the number that half of the weight is below; `by': 0 across, 1 down */
static float
steady_middle(const struct steady_says *s, int n, int by)
{
	float low = -1e4f, high = 1e4f, all = 0;

	for (int i = 0; i < n; i++) {
		all += s[i].weight;
	}
	for (int turn = 0; turn < 32; turn++) {
		const float middle = (low + high) / 2;
		float below = 0;

		for (int i = 0; i < n; i++) {
			below += (by ? s[i].dy : s[i].dx) < middle ? s[i].weight : 0;
		}
		if (below * 2 < all) {
			low = middle;
		} else {
			high = middle;
		}
	}
	return (low + high) / 2;
}

/* what most of them say: a shift, and a zoom and a roll about the middle. False: not enough of them do */
static bool
steady_agree(const struct steady_says *s, int n, float *dx, float *dy, float *zoom, float *roll)
{
	float all = 0;

	*dx = steady_middle(s, n, 0);
	*dy = steady_middle(s, n, 1);
	*zoom = *roll = 0;
	for (int i = 0; i < n; i++) {
		all += s[i].weight;
	}
	for (int turn = 0; turn < 4; turn++) {
		/* (at first a roll of two thirds of a degree is let in at the picture's sides; it is known then) */
		const float room = turn == 0 ? 3 : turn == 1 ? 1.2f : 0.6f;
		float sum = 0, mx = 0, my = 0, px = 0, py = 0, along = 0, round = 0, square = 0;
		int count = 0;

		for (int pass = 0; pass < 2; pass++) {
			for (int i = 0; i < n; i++) {
				const float ex = s[i].dx - *dx - *zoom * s[i].x + *roll * s[i].y, ey = s[i].dy - *dy - *zoom * s[i].y - *roll * s[i].x;

				if (ex * ex + ey * ey > room * room) {
					continue;
				}
				if (pass == 0) {
					count++;
					sum += s[i].weight;
					mx += s[i].weight * s[i].dx;
					my += s[i].weight * s[i].dy;
					px += s[i].weight * s[i].x;
					py += s[i].weight * s[i].y;
				} else {
					const float x = s[i].x - px, y = s[i].y - py, gone_x = s[i].dx - mx, gone_y = s[i].dy - my;

					along += s[i].weight * (x * gone_x + y * gone_y);
					round += s[i].weight * (x * gone_y - y * gone_x);
					square += s[i].weight * (x * x + y * y);
				}
			}
			if (pass == 0) {
				if (count < 8 || sum < 0.4f * all) {
					return false;
				}
				mx /= sum;
				my /= sum;
				px /= sum;
				py /= sum;
			}
		}
		*zoom = square > 0 ? along / square : 0;
		*roll = square > 0 ? round / square : 0;
		*dx = mx - *zoom * px + *roll * py;
		*dy = my - *zoom * py - *roll * px;
	}
	return *zoom > -0.1f && *zoom < 0.1f && *roll > -0.1f && *roll < 0.1f;
}

/* one way of the shown part's place: `moved' with the hand, back to the middle by and by, never further out than `room' */
static float
steady_path(float at, float moved, bool known, float room)
{
	if (!(room > 0.5f)) {
		return 0;
	}
	at += known ? moved : 0;
	at = at > room ? room : at < -room ? -room : at;

	const float out = at / room, back = !known ? 0.08f : 0.02f + 0.3f * out * out * out * out;

	return at - at * back;
}

/*
 * A frame: where the shown part of it goes, m->x and m->y in cells from the middle, no more than `room_x' and `room_y' of them. The shown part has to
 * be drawn from it before the next one comes.
 */
static void
steady_frame(struct steady *m, const struct hakios_camera_frame *f, const uint8_t *raw, float room_x, float room_y)
{
	const double light = (double)f->exposure_lines * f->line_ns * f->gain;
	struct steady_says says[STEADY_ACROSS * STEADY_DOWN];
	float zoom = 0, dx = 0, dy = 0;
	bool known = false;
	int n = 0;

	if ((m->w == 0 || m->sensor != f->sensor || m->w != (int)f->width / 4 || m->h != (int)f->height / 4) && !steady_begin(m, f)) {
		return;
	}
	m->now = !m->now;
	steady_small(m, f, raw, m->small[m->now]);

	/* (the exposure another by more than a half: nothing is laid over that) */
	const double times = light > 0 && m->light > 0 ? m->light / light : 1;

	if (m->before && times > 0.5 && times < 2) {
		int rough[2];

		steady_rough(m, (uint32_t)(times * 256 + 0.5), rough);
		for (int j = 0; j < STEADY_DOWN; j++) {
			for (int i = 0; i < STEADY_ACROSS; i++) {
				const int cx = (2 * i + 1) * m->w / (2 * STEADY_ACROSS), cy = (2 * j + 1) * m->h / (2 * STEADY_DOWN);
				float at[2] = { (float)(rough[0] * 2), (float)(rough[1] * 2) };
				struct steady_says *s = &says[n];

				/* (nothing to hold on to on the smaller one, or too near the edge there: it is tried from the rough place) */
				if (steady_piece(m, 1, cx / 2, cy / 2, (float)times, at) <= 0) {
					at[0] = (float)(rough[0] * 2);
					at[1] = (float)(rough[1] * 2);
				}
				at[0] *= 2;
				at[1] *= 2;
				s->weight = steady_piece(m, 0, cx, cy, (float)times, at);
				if (s->weight > 0) {
					s->weight = s->weight > 50 ? 50 : s->weight;   /* (one that is very sure is still one of 70) */
					s->x = (float)(cx - m->w / 2);
					s->y = (float)(cy - m->h / 2);
					s->dx = at[0];
					s->dy = at[1];
					n++;
				}
			}
		}
		known = n >= 8 && steady_agree(says, n, &dx, &dy, &zoom, &m->roll);
	}
	const float had_x = m->x, had_y = m->y;

	m->moved_x = known ? dx * STEADY_CELLS : 0;
	m->moved_y = known ? dy * STEADY_CELLS : 0;
	m->roll = known ? m->roll : 0;
	room_x = room_x > STEADY_FAR ? STEADY_FAR : room_x;
	room_y = room_y > STEADY_FAR ? STEADY_FAR : room_y;
	m->x = steady_path(m->x, m->moved_x, known, room_x);
	m->y = steady_path(m->y, m->moved_y, known, room_y);
	if (m->before) {
		const float ax = m->moved_x, ay = m->moved_y, bx = ax - (m->x - had_x), by = ay - (m->y - had_y);

		m->frames++;
		m->unknown += !known;
		m->edge += m->x > 0.9f * room_x || m->x < -0.9f * room_x || m->y > 0.9f * room_y || m->y < -0.9f * room_y;
		if (known) {
			m->shook += (ax < 0 ? -ax : ax) + (ay < 0 ? -ay : ay);
			m->left += (bx < 0 ? -bx : bx) + (by < 0 ? -by : by);
		}
	}
	m->before = true;
	m->light = light;
}
#endif
