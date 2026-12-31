/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: what each lens loses towards its corners, by its maker's own measurement.
 *
 * The kernel leaves that table on the phone (round 171: /usr/local/lib/.b2l-lens-N, private to it, and in no repository). Nothing published says how it
 * is written. Its size does say something: 6652 bytes are 33 by 25 places of four colours in two bytes each, and 52 more. So it is not taken on trust:
 * every order that could be meant is tried (the 52 before, after or on both sides; the colours side by side, by rows or one after the other; either
 * byte first; gains, or what is left of the light), and one is believed only if what comes out is a lens's shade -- smooth, least in the middle,
 * the same in every corner within reason, alike in the colours, and near what our own photographs said of that lens (isp->corner,
 * round 152) -- and no other order is nearly as smooth. Anything else: that estimate, as before. The two colours that are the most alike are the greens;
 * of the other two nobody says which is the red one, and both get what is between them.
 *
 * Which way round it lies is not known either, and a wrong guess would be worse than none: each place is the mean of the four that mirror it, until a
 * grey wall says otherwise (cam_shade below; the line says how uneven it is).
 *
 * cam_shade on the boot line: 1 as above (the default), 0 the estimate, 2 as it lies in the table, 3 turned half round.
 */
#ifndef CAMERA_SHADE_H
#define CAMERA_SHADE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "camera_isp.h"

#define SHADE_W         33
#define SHADE_H         25
#define SHADE_BYTES     6652
#define SHADE_SPARE     (SHADE_BYTES - SHADE_W * SHADE_H * 4 * 2)
#define SHADE_TAKEN     (5 / 6.0f)      /* so much of it is made up for, as of the estimate: all of it is all of the corners' noise too */

enum shade_way { SHADE_NONE, SHADE_EVEN, SHADE_AS_IT_LIES, SHADE_TURNED };

/* one of the orders it could be in */
struct shade_order {
	unsigned        from;           /* bytes before the first */
	unsigned        lies;           /* 0 the colours side by side, 1 by rows, 2 one after the other */
	bool            high;           /* the high byte first */
};

static inline float
shade_value(const uint8_t *file, const struct shade_order *o, int c, int x, int y)
{
	const int n = o->lies == 0 ? (y * SHADE_W + x) * 4 + c : o->lies == 1 ? (y * 4 + c) * SHADE_W + x : (c * SHADE_H + y) * SHADE_W + x;
	const uint8_t *p = file + o->from + 2 * n;

	return (float)(o->high ? p[0] << 8 | p[1] : p[1] << 8 | p[0]);
}

/* how far each place is from the middle of its neighbours, over what there is of it all: a lens's shade has a hundredth */
static inline float
shade_rough(const uint8_t *file, const struct shade_order *o)
{
	double off = 0, all = 0;

	for (int c = 0; c < 4; c++) {
		for (int y = 0; y < SHADE_H; y++) {
			for (int x = 0; x < SHADE_W; x++) {
				const float v = shade_value(file, o, c, x, y);

				all += (double)v;
				if (x > 0 && x < SHADE_W - 1) {
					const float d = v - (shade_value(file, o, c, x - 1, y) + shade_value(file, o, c, x + 1, y)) / 2;

					off += (double)(d < 0 ? -d : d);
				}
				if (y > 0 && y < SHADE_H - 1) {
					const float d = v - (shade_value(file, o, c, x, y - 1) + shade_value(file, o, c, x, y + 1)) / 2;

					off += (double)(d < 0 ? -d : d);
				}
			}
		}
	}
	return all > 0 ? (float)(off / 2 / all) : 1;
}

/*
 * A table as gains for the ISP's grid, 1 in the middle; NULL, or why not. `corner': the estimate for the same lens, 1 + [0] r^2 +
 * [1] r^4. uneven: how far a place is from those that mirror it at the most.
 */
static inline const char *
shade_read(const uint8_t *file, size_t bytes, const float corner[2], enum shade_way way, float gain[3][LSC_H][LSC_W], float *uneven)
{
	struct shade_order best = { 0, 0, false };
	float least = 1, next = 1, full[4][SHADE_H][SHADE_W];

	*uneven = 0;
	if (bytes != SHADE_BYTES) {
		return "it is not 33 by 25 places of four colours";
	}
	for (unsigned from = 0; from <= SHADE_SPARE; from += 2) {
		for (unsigned lies = 0; lies < 3; lies++) {
			for (unsigned high = 0; high < 2; high++) {
				const struct shade_order o = { from, lies, high != 0 };
				const float rough = shade_rough(file, &o);

				/* (the same order a place further on is nearly as smooth, and nearly the same: it is no other one) */
				if (rough < least) {
					next = o.lies == best.lies && o.high == best.high ? next : least;
					least = rough;
					best = o;
				} else if (rough < next && (o.lies != best.lies || o.high != best.high)) {
					next = rough;
				}
			}
		}
	}
	if (!(least < 0.02f)) {
		return "no order of it is smooth";
	}
	if (next < least * 1.5f + 0.0005f) {
		return "more than one order of it is smooth";
	}

	/* gains, or what is left of the light: the middle says */
	for (int c = 0; c < 4; c++) {
		float middle = 0, edge = 0;

		for (int y = 0; y < SHADE_H; y++) {
			for (int x = 0; x < SHADE_W; x++) {
				const float v = full[c][y][x] = shade_value(file, &best, c, x, y);

				if (!(v > 0)) {
					return "there is a nothing in it";
				}
				middle += x > 14 && x < 18 && y > 10 && y < 14 ? v / 9 : 0;
				edge += (x == 0 || x == SHADE_W - 1) && (y == 0 || y == SHADE_H - 1) ? v / 4 : 0;
			}
		}
		for (int y = 0; y < SHADE_H; y++) {
			for (int x = 0; x < SHADE_W; x++) {
				full[c][y][x] = edge > middle ? full[c][y][x] / middle : middle / full[c][y][x];
			}
		}
	}
	const float want = 1 + corner[0] + corner[1];

	for (int c = 0; c < 4; c++) {
		float corners[4] = { full[c][0][0], full[c][0][SHADE_W - 1], full[c][SHADE_H - 1][0], full[c][SHADE_H - 1][SHADE_W - 1] }, low = corners[0], high = low, sum = 0;

		for (int i = 0; i < 4; i++) {
			low = corners[i] < low ? corners[i] : low;
			high = corners[i] > high ? corners[i] : high;
			sum += corners[i] / 4;
		}
		if (high > low * 1.6f) {
			return "its corners are not alike";
		}
		/* (the estimate is a sixth less than was seen, and of two apertures' one: from a little less than half to not quite twice as much) */
		if (sum - 1 < 0.4f * (want - 1) || sum - 1 > 2.2f * (want - 1)) {
			return "it is not the lens our photographs know";
		}
		for (int y = 0; y < SHADE_H; y++) {
			for (int x = 0; x < SHADE_W; x++) {
				const float mean = (full[0][y][x] + full[1][y][x] + full[2][y][x] + full[3][y][x]) / 4, v = full[c][y][x];

				if (v < 0.9f || v > high * 1.1f) {
					return "it is least light somewhere else than in the corners, or most not in the middle";
				}
				if (v > mean * 1.35f || v < mean / 1.35f) {
					return "its colours are not alike";
				}
			}
		}
	}
	static const uint8_t pairs[6][4] = { { 1, 2, 0, 3 }, { 0, 3, 1, 2 }, { 0, 1, 2, 3 }, { 2, 3, 0, 1 }, { 0, 2, 1, 3 }, { 1, 3, 0, 2 } };
	const uint8_t *is = pairs[0];
	double nearest = 0;

	for (int i = 0; i < 6; i++) {
		double off = 0;

		for (int n = 0; n < SHADE_W * SHADE_H; n++) {
			const float d = full[pairs[i][0]][0][n] - full[pairs[i][1]][0][n];

			off += (double)(d < 0 ? -d : d);
		}
		if (i == 0 || off < nearest) {
			nearest = off;
			is = pairs[i];
		}
	}
	for (int y = 0; y < LSC_H; y++) {
		for (int x = 0; x < LSC_W; x++) {
			const int X = 2 * x, Y = 2 * y, Xm = SHADE_W - 1 - X, Ym = SHADE_H - 1 - Y;
			float v[4];

			for (int c = 0; c < 4; c++) {
				const float here = full[c][Y][X], even = (here + full[c][Y][Xm] + full[c][Ym][X] + full[c][Ym][Xm]) / 4;
				const float apart = here / even > 1 ? here / even - 1 : 1 - here / even;

				*uneven = apart > *uneven ? apart : *uneven;
				v[c] = way == SHADE_AS_IT_LIES ? here : way == SHADE_TURNED ? full[c][Ym][Xm] : even;
			}
			const float green = (v[is[0]] + v[is[1]]) / 2, others = (v[is[2]] + v[is[3]]) / 2;

			gain[1][y][x] = 1 + (green - 1) * SHADE_TAKEN;
			gain[0][y][x] = gain[2][y][x] = 1 + (others - 1) * SHADE_TAKEN;
		}
	}
	return NULL;
}

/* the same as the estimate is written, for a file's facts (camera_raw.h): 1 + [0] r^2 + [1] r^4 nearest to the green's */
static inline void
shade_corner(const float gain[LSC_H][LSC_W], float corner[2])
{
	double a = 0, b = 0, c = 0, p = 0, q = 0;

	for (int y = 0; y < LSC_H; y++) {
		for (int x = 0; x < LSC_W; x++) {
			const double dx = (x - (LSC_W - 1) / 2.0) / ((LSC_W - 1) / 2.0), dy = (y - (LSC_H - 1) / 2.0) / ((LSC_H - 1) / 2.0);
			const double r2 = dx * dx * 0.64 + dy * dy * 0.36, v = (double)gain[y][x] - 1;

			a += r2 * r2;
			b += r2 * r2 * r2;
			c += r2 * r2 * r2 * r2;
			p += r2 * v;
			q += r2 * r2 * v;
		}
	}
	const double all = a * c - b * b;

	corner[0] = all > 0 ? (float)((p * c - q * b) / all) : 0;
	corner[1] = all > 0 ? (float)((a * q - b * p) / all) : 0;
}

#endif
