// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10, round 148: a photograph out of one RAW10 frame. Part of camera_isp.c, which has what it stands on (struct pipe,
 * unpack_line(), cfa(), crop()).
 *
 * Until round 147 a photograph was the viewfinder's picture with more pixels: each colour the mean of its neighbours
 * (bilinear), the two missing ones guessed without looking at each other, then blown up twice each way by straight lines.
 * That is soft, has coloured fringes along every edge, and shows the sensor's noise as it is. Here, at the sensor's own
 * size and in this order:
 *
 *   1. black off, lens shading, white balance; a site far from all four of its own colour around it is a broken one and is
 *      brought to the nearest of them;
 *   2. green at every site, along the direction in which the picture changes less, helped by the site's own colour
 *      (the second differences: Hamilton and Adams, 1997); the two directions are blended, not chosen, so that noise
 *      makes no maze;
 *   2b. (round 170) where the photograph is of several frames, what their own sites say in place of that guess: camera_super.h;
 *   3. red and blue as their difference from green, which hardly changes over an edge. The noise of the differences is what
 *      is seen as coloured blotches: they are averaged with the cells around that differ by no more than noise would;
 *   4. green's noise drawn towards the mean of the neighbours that are like it: little in good light, more in the dark;
 *   5. the colour matrix and the tone curve;
 *   (4b, 5b, round 170: green made as sharp as the lens left it before it blurred it, and every place's own contrast kept through the
 *      curve: camera_look.h. Only with isp->look.)
 *   6. brightness a little sharpened, by less the more noise there is, and never by more than a few steps;
 *   7. brightness scaled to the picture by a cubic (Catmull-Rom), colours by straight lines.
 *
 * How much noise is to be expected is worked out, not measured: light comes in grains, so its noise is the root of how much
 * there is, plus the reading's own.
 *
 * Round 158: down the sensor once. Until then the picture was cut into 32 pieces, each made step by step with 48 of the sensor's lines around
 * it: half as much work again, 470 MB of memory asked for and given back, and none of it near the processor when the next step wanted
 * it; 1.8 to 3.1 s for a photograph (boot 174). Now each step follows the one before it by a few lines (still_step()), of every plane only the lines
 * that somebody still needs are kept, in a ring, and who has done some rows goes on with the next ones from where the steps are
 * (still_rows()); only a new place costs the lines around it. Any way of cutting the picture gives the same bytes.
 */
#ifndef CAMERA_STILL_H
#define CAMERA_STILL_H

#define STILL_PAD       32              /* sensor lines and columns around what is made: all that the steps reach */
#define STILL_AT_ONCE   8               /* lines more with every step; even */
#define STILL_SHORT     16              /* the lines kept of a plane ... */
#define STILL_LONG      32              /* ... and of those that later steps come back to: powers of two (what they reach back is in still_step()) */
#define STILL_REACH     7               /* lines and columns that step 4b looks at, each way */
#define STILL_SEAM      0.06f           /* an edge may go beyond its two sides by so much of its height */
#define STILL_CHUNK     48u             /* the picture's rows that are taken at a time; even */

/* beyond the sensor's edge the picture goes on as in a mirror; an odd site stays odd, so its colour is the same */
static inline int
still_mirror(int at, int size)
{
	at = at < 0 ? -at : at;
	return at >= size ? 2 * (size - 1) - at : at;
}

/* some lines of a plane: line `n' is where line n - lines was */
struct still_plane {
	float *p;
	int lines, wide;
};

static inline float *
still_line(const struct still_plane *a, int line)
{
	return a->p + (size_t)(line & (a->lines - 1)) * a->wide;
}

struct still {
	const struct isp *isp;
	const struct hakios_camera_frame *f;
	const uint8_t *raw;
	struct pipe p;
	int colour[4];
	int width, height, wide;        /* the sensor's; the planes' columns, with the pads */
	struct still_grain grain;       /* one frame's noise */
	float rough;                    /* the noise's square that is left, over a binned site's at the least gain */
	bool twice;                     /* step 3 a second time, further out */
	bool super;                     /* step 2b: camera_super.h, where the photograph is of several frames */
	/* the picture */
	uint8_t *y, *uv;
	size_t y_stride, uv_stride;
	uint32_t out_w, out_h, x0, y0;
	float sx, sy;                   /* sensor sites to a pixel */
	bool video, plain;              /* plain: a pixel is a site, neither scaled nor turned */
	/* the lines that are done, one past the last: the sensor's, or of cells (two lines, their colours one) */
	int levels_to, roots_to, green_to, super_to, once_to, twice_to, calm_to, crisp_to, curve_to, sharp_to;
	bool begun;
	uint32_t next;                  /* the picture's row that goes on from there */
	struct still_plane guess, guess_diff[2];        /* green and the differences as step 2 has them, for step 2b */
	struct still_plane bare, mosaic, green, smooth, crisp, luma, sharp, chroma[2], diff[3][2];
	float *memory, *shade, *times[2], *slack[2], *light[2], *reading[2], *red, *blue, *row, *weights;
	float *less[4], *less_cells[4];
	int less_row[4];
	int *line, *column, *node_at;
	/* camera_look.h's: the grid's rows a line lies between, made one, and where on it each column is; what undoes the blur */
	const struct isp_look *look;
	float *flat, *level, *between, *work;
	int *point;
	float bell[3][STILL_REACH + 1], amplified;
};

/* the expected square of the noise of a level `v` that has been multiplied by `times` */
static inline float
still_noise(float v, float times, struct still_grain grain)
{
	const float steps = v > 0 ? v / times : 0;

	return times * times * (steps * grain.per + grain.reading);
}

/*
 * Steps 2 to 4 go by the root of the levels (round 154). Beside a lamp that is ten times white a sum or a difference of levels is all the
 * lamp's: the colours made out of them were pink and green dots around every light. Of the roots, one step is about as much to the
 * eye, and about as much noise, wherever it is.
 */
#define STILL_UNDER     64.0f           /* what is let in below black, or the noise there would be cut off on one side */

static inline float
still_root(float v)
{
	return __builtin_sqrtf(v > -STILL_UNDER ? v + STILL_UNDER : 0);
}

/* still_noise() of a root */
static inline float
still_root_noise(float u, float times, struct still_grain grain)
{
	const float v = u * u > 1 ? u * u : 1;

	return still_noise(v - STILL_UNDER, times, grain) / (4 * v);
}

/* pairs of neighbours in a table: at each of eight places, and the one after it */
static inline void
still_pairs(const float *table, merge_whole at, merge_line *here, merge_line *next)
{
	typedef int64_t two __attribute__((ext_vector_type(2)));
	int64_t e[8];

	for (int i = 0; i < 8; i++) {
		memcpy(&e[i], table + at[i], sizeof(e[i]));
	}
	const two q[4] = { { e[0], e[1] }, { e[2], e[3] }, { e[4], e[5] }, { e[6], e[7] } };
	merge_line a, b;

	memcpy(&a, &q[0], sizeof(a));
	memcpy(&b, &q[2], sizeof(b));
	*here = __builtin_shufflevector(a, b, 0, 2, 4, 6, 8, 10, 12, 14);
	*next = __builtin_shufflevector(a, b, 1, 3, 5, 7, 9, 11, 13, 15);
}

static inline void
still_put(float *to, merge_line v)
{
	memcpy(to, &v, sizeof(v));
}

/* nothing below nought */
static inline merge_line
still_over(merge_line v)
{
	return (merge_line)((merge_whole)v & (v > 0));
}

static inline merge_line
still_least(merge_line a, merge_line b)
{
	const merge_whole less = a < b;

	return (merge_line)(((merge_whole)a & less) | ((merge_whole)b & ~less));
}

/* the noise's square left at each column of a line, over one frame's: 1 but where several were made one. A row of tiles lasts eight lines */
static const float *
still_less(struct still *s, int line, bool cells)
{
	const struct isp_merged *m = s->isp->merged;
	const int row = m == NULL ? 0 : (still_mirror(line, s->height) + 4) / 8, k = row & 3;

	if (s->less_row[k] != row) {
		s->less_row[k] = row;
		for (int x = 0; x < s->wide; x++) {
			s->less[k][x] = m == NULL ? 1 : m->less[(size_t)row * m->tiles_w + (still_mirror(x - STILL_PAD, s->width) + 4) / 8];
		}
		for (int i = 0; i < s->wide / 2; i++) {
			s->less_cells[k][i] = s->less[k][2 * i];
		}
	}
	return cells ? s->less_cells[k] : s->less[k];
}

/* 1: the lines as the sensor has them, levels in the tone curve's steps, every colour as bright as a grey makes it */
static void
still_levels(struct still *s, int from, int to)
{
	const float cells_h = s->height > 2 ? (float)(s->height / 2 - 1) : 1, clip = s->p.clip;
	const struct isp_merged *m = s->isp->merged;
	/* (with a range: what the sensor could not tell from white is white before the shading, or it would be pink) */
	const float most = s->isp->range > 1 ? clip * (m != NULL ? m->times : 1) / s->isp->range : clip * 1000;

	for (int j = from; j < to; j++) {
		const int y = still_mirror(j, s->height);
		float *restrict o = still_line(&s->bare, j) + STILL_PAD;
		const float *restrict merged = m != NULL ? m->mosaic + (size_t)y * s->width : NULL, *restrict times = s->times[y & 1] + STILL_PAD;
		float node[2][LSC_W];

		if (merged != NULL) {
			for (int x = 0; x < s->width; x++) {
				const float v = merged[x] * times[x];

				o[x] = v > most ? most : v;
			}
		} else {
			const int *restrict line = s->line;

			unpack_line(s->f, s->raw, y, s->line);
			for (int x = 0; x < s->width; x++) {
				const float v = (float)line[x] * times[x];

				o[x] = v > most ? most : v;
			}
		}
		if (s->isp->lsc.on) {
			const float gy = (float)(y / 2) / cells_h * (LSC_H - 1);
			int row = (int)gy;

			row = row > LSC_H - 2 ? LSC_H - 2 : row;
			for (int k = 0; k < 2; k++) {
				const float (*g)[LSC_W] = s->isp->lsc.gain[s->colour[(y & 1) * 2 + k]], (*local)[LSC_W] = s->isp->local;

				for (int i = 0; i < LSC_W; i++) {
					const float up = g[row][i] * local[row][i];

					node[k][i] = up + (g[row + 1][i] * local[row + 1][i] - up) * (gy - row);
				}
			}
			/* (between two of them: s->node_at says which, s->shade how far. The last eight may be some that are done already: from what they were) */
			for (int x = 0; x < s->width; x += 8) {
				const int n = s->width - x < 8 ? s->width - x : 8;
				merge_line here, next, v = { 0 };
				merge_whole at = { 0 };

				memcpy(&at, s->node_at + x, sizeof(int) * (size_t)n);
				memcpy(&v, o + x, sizeof(float) * (size_t)n);
				still_pairs(node[0], at, &here, &next);
				v *= here + (next - here) * merge_load(s->shade + x);
				memcpy(o + x, &v, sizeof(float) * (size_t)n);
			}
		}
		for (int x = 0; x < s->width; x++) {
			o[x] = o[x] > clip ? clip : o[x];
		}
		for (int x = 1; x <= STILL_PAD; x++) {
			o[-x] = o[still_mirror(-x, s->width)];
			o[s->width - 1 + x] = o[still_mirror(s->width - 1 + x, s->width)];
		}
	}
}

/* ... the broken sites, held against the four of their own colour around them; and the root of it */
static void
still_roots(struct still *s, int from, int to)
{
	const int W = s->wide;

	for (int j = from; j < to; j++) {
		const float *restrict m = still_line(&s->bare, j), *restrict up = still_line(&s->bare, j - 2), *restrict under = still_line(&s->bare, j + 2);
		const float *restrict slack = s->slack[j & 1], *restrict light = s->light[j & 1], *restrict reading = s->reading[j & 1];
		float *restrict o = still_line(&s->mosaic, j);

		for (int x = 2; x < W - 2; x++) {
			const float a = m[x - 2], b = m[x + 2], u = up[x], d = under[x];
			float most = a > b ? a : b, least = a > b ? b : a;

			most = u > most ? u : most;
			most = d > most ? d : most;
			least = u < least ? u : least;
			least = d < least ? d : least;
			const float room = slack[x] + 4 * __builtin_sqrtf((most > 0 ? most : 0) * light[x] + reading[x]);

			o[x] = still_root(m[x] > most + room ? most : m[x] < least - room ? least : m[x]);
		}
		for (int x = 0; x < 2; x++) {
			o[x] = still_root(m[x]);
			o[W - 1 - x] = still_root(m[W - 1 - x]);
		}
	}
}

/* 2: green everywhere, and the other colour's difference from it, a cell each */
static void
still_green(struct still *s, int from, int to)
{
	const int W = s->wide;
	const float white = still_root(s->p.clip);

	for (int j = 2 * from; j < 2 * to; j++) {
		const float *restrict m = still_line(&s->mosaic, j), *restrict up = still_line(&s->mosaic, j - 1), *restrict under = still_line(&s->mosaic, j + 1);
		const float *restrict above = still_line(&s->mosaic, j - 2), *restrict below = still_line(&s->mosaic, j + 2);
		float *restrict g = still_line(s->super ? &s->guess : &s->green, j);
		const int y = j & 1, k = s->colour[y * 2] == 1 ? 1 : 0;         /* the column that has no green */
		const int which = s->colour[y * 2 + k] == 0 ? 0 : 1;
		float *restrict diff = still_line(s->super ? &s->guess_diff[which] : &s->diff[0][which], j >> 1);

		memcpy(g, m, sizeof(*g) * (size_t)W);
		for (int i = 1; i < W / 2 - 1; i++) {
			const int x = 2 * i + k;
			const float l = m[x - 1], r = m[x + 1], u = up[x], d = under[x], own = m[x];
			const float across = 2 * own - m[x - 2] - m[x + 2], down = 2 * own - above[x] - below[x];
			const float least = l < r ? l : r, most = l < r ? r : l, low = u < d ? u : d, high = u < d ? d : u;
			float ax = (l > r ? l - r : r - l) + (across < 0 ? -across : across);
			float ay = (u > d ? u - d : d - u) + (down < 0 ? -down : down);

			ax = ax * ax + 0.02f;
			ay = ay * ay + 0.02f;
			float v = (((l + r) * 0.5f + across * 0.25f) * ay + ((u + d) * 0.5f + down * 0.25f) * ax) / (ax + ay);
			/* (beyond what is on both sides of it by half their difference at most, or a thin line would be lost) */
			const float bottom = least < low ? least : low, top = most > high ? most : high, room = (top - bottom) * 0.5f;

			v = v > top + room ? top + room : v < bottom - room ? bottom - room : v;
			v = v > white ? white : v < 0 ? 0 : v;
			g[x] = v;
			diff[i] = own - v;
		}
	}
}

/* still_root_noise() of eight */
static inline merge_line
still_root_noises(merge_line u, float times, struct still_grain grain)
{
	const merge_line v = merge_more(u * u, (merge_line){ 1, 1, 1, 1, 1, 1, 1, 1 });

	return (still_over(v - STILL_UNDER) * (times * grain.per) + times * times * grain.reading) * merge_one_over(4 * v);
}

/*
 * 3: the differences averaged with those of the 5x5 cells around, `step` cells apart, that could be the same colour. A
 * neighbour counts in full when it is the same, and not at all a little over twice the expected noise away.
 */
static void
still_colours(struct still *s, int stage, int from, int to)
{
	const int W = s->wide / 2, step = stage + 1, edge = 2 * step;
	const int r = s->colour[0] == 0 || s->colour[1] == 0 ? 0 : 1;   /* the line of a cell that has red */
	const int column = s->colour[r * 2] == 0 ? 0 : 1;

	for (int j = from; j < to; j++) {
		const float *restrict g = still_line(&s->green, 2 * j + r) + column, *restrict less = still_less(s, 2 * j, true);
		float *restrict or = still_line(&s->diff[stage + 1][0], j), *restrict ob = still_line(&s->diff[stage + 1][1], j);
		const float *dr[5], *db[5];

		for (int v = 0; v < 5; v++) {
			dr[v] = still_line(&s->diff[stage][0], j + (v - 2) * step);
			db[v] = still_line(&s->diff[stage][1], j + (v - 2) * step);
		}
		for (int i = 0; i < edge; i++) {
			or[i] = dr[2][i];
			ob[i] = db[2][i];
			or[W - 1 - i] = dr[2][W - 1 - i];
			ob[W - 1 - i] = db[2][W - 1 - i];
		}
		for (int i = edge; i < W - edge; i += 8) {
			i = i > W - edge - 8 ? W - edge - 8 : i;        /* (the last ones: some are done twice) */
			const merge_line own_r = merge_load(dr[2] + i), own_b = merge_load(db[2] + i);
			const merge_line green = __builtin_shufflevector(merge_load(g + 2 * i), merge_load(g + 2 * i + 8 - column), 0, 2, 4, 6, 8, 10, 12, 14);
			const merge_line shifted = column ? __builtin_shufflevector(green, merge_load(g + 2 * i + 7), 0, 1, 2, 3, 9, 11, 13, 15) : green;
			const merge_line n = still_root_noises(shifted + own_r, s->p.wb[0], s->grain) + still_root_noises(shifted + own_b, s->p.wb[2], s->grain) +
			    1.5f * still_root_noises(shifted, s->p.wb[1], s->grain);
			const merge_line limit = merge_one_over(5 * n * merge_load(less + i) + 0.01f);
			merge_line total = { 1, 1, 1, 1, 1, 1, 1, 1 }, red = own_r, blue = own_b;

			for (int v = 0; v < 5; v++) {
				for (int h = -2; h <= 2; h++) {
					if (v == 2 && h == 0) {
						continue;
					}
					const merge_line nr = merge_load(dr[v] + i + h * step), nb = merge_load(db[v] + i + h * step);
					const merge_line a = nr - own_r, b = nb - own_b, w = still_over(1 - (a * a + b * b) * limit);

					total += w;
					red += w * nr;
					blue += w * nb;
				}
			}
			const merge_line one = merge_one_over(total);

			still_put(or + i, red * one);
			still_put(ob + i, blue * one);
		}
	}
}

/* 4: green, `most` of the way towards the mean of the eight around that are like it */
static void
still_calm(struct still *s, int from, int to)
{
	const float most = s->rough <= 1 ? 0.25f * s->rough : s->rough >= 16 ? 0.7f : 0.25f + 0.45f * (s->rough - 1) / 15;
	const int W = s->wide;

	for (int j = from; j < to; j++) {
		const float *restrict g = still_line(&s->green, j), *restrict u = still_line(&s->green, j - 1), *restrict d = still_line(&s->green, j + 1);
		const float *restrict less = still_less(s, j, false);
		float *restrict o = still_line(&s->smooth, j);

		for (int x = 1; x < W - 1; x += 8) {
			x = x > W - 9 ? W - 9 : x;
			const merge_line own = merge_load(g + x), above = merge_load(u + x), below = merge_load(d + x), left = merge_load(g + x - 1), right = merge_load(g + x + 1);
			/* (by the level around it: a site the noise has made dark would be taken for one with little noise) */
			const merge_line level = (4 * own + left + right + above + below) * 0.125f;
			const merge_line limit = merge_one_over(9 * still_root_noises(merge_more(level, own), s->p.wb[1], s->grain) * merge_load(less + x) + 0.01f);
			const merge_line around[8] = { merge_load(u + x - 1), above, merge_load(u + x + 1), left, right, merge_load(d + x - 1), below, merge_load(d + x + 1) };
			merge_line total = { 1, 1, 1, 1, 1, 1, 1, 1 }, sum = { 0 };

			for (int i = 0; i < 8; i++) {
				const merge_line a = around[i] - own, w = still_over(1 - a * a * limit);

				total += w;
				sum += w * a;
			}
			still_put(o + x, own + most * sum * merge_one_over(total));
		}
		o[0] = g[0];
		o[W - 1] = g[W - 1];
	}
}

/*
 * 4b: what a blur has taken, put back (round 170). A blur of known width is undone by taking it for what it is: what blurring the picture
 * once more takes away is about what the first time took; added, and the same done with what is still missing, three times over (van
 * Cittert's way; with bells it is a sum of the picture and of three bells wider by a root). What a camera's own programs call lens
 * optimization or capture sharpening. It makes the noise larger as well, so what is no larger than noise gets nothing; and nothing
 * gets brighter or darker than what is around it by more than a little, or every edge would have a seam of light.
 */
static void
still_restore(struct still *s, int from, int to)
{
	const int W = s->wide;
	float *const row[3] = { s->work, s->work + W, s->work + 2 * W }, *const low = s->work + 3 * W, *const high = s->work + 4 * W;

	for (int j = from; j < to; j++) {
		const float *restrict g = still_line(&s->smooth, j), *restrict less = still_less(s, j, false);
		float *restrict o = still_line(&s->crisp, j);
		const float *line[2 * STILL_REACH + 1];

		memcpy(o, g, sizeof(float) * (size_t)W);
		if (s->look->blur <= 0) {
			continue;
		}
		for (int v = -STILL_REACH; v <= STILL_REACH; v++) {
			line[v + STILL_REACH] = still_line(&s->smooth, j + v);
		}
		for (int x = 0; x < W; x += 8) {
			x = x > W - 8 ? W - 8 : x;
			const merge_line own = merge_load(g + x);
			merge_line sum[3], least = own, most = own;

			for (int k = 0; k < 3; k++) {
				sum[k] = own * s->bell[k][0];
			}
			for (int v = 1; v <= STILL_REACH; v++) {
				const merge_line a = merge_load(line[STILL_REACH - v] + x), b = merge_load(line[STILL_REACH + v] + x), both = a + b;

				for (int k = 0; k < 3; k++) {
					sum[k] += both * s->bell[k][v];
				}
				if (v <= 3) {
					least = still_least(still_least(least, a), b);
					most = merge_more(merge_more(most, a), b);
				}
			}
			for (int k = 0; k < 3; k++) {
				still_put(row[k] + x, sum[k]);
			}
			still_put(low + x, least);
			still_put(high + x, most);
		}
		for (int x = STILL_REACH; x < W - STILL_REACH; x += 8) {
			x = x > W - STILL_REACH - 8 ? W - STILL_REACH - 8 : x;
			const merge_line own = merge_load(g + x);
			merge_line sum[3], least = merge_load(low + x), most = merge_load(high + x);

			for (int k = 0; k < 3; k++) {
				sum[k] = merge_load(row[k] + x) * s->bell[k][0];
				for (int h = 1; h <= STILL_REACH; h++) {
					sum[k] += (merge_load(row[k] + x - h) + merge_load(row[k] + x + h)) * s->bell[k][h];
				}
			}
			for (int h = 1; h <= 3; h++) {
				least = still_least(still_least(least, merge_load(low + x - h)), merge_load(low + x + h));
				most = merge_more(merge_more(most, merge_load(high + x - h)), merge_load(high + x + h));
			}
			const merge_line back = 3 * own - 6 * sum[0] + 4 * sum[1] - sum[2], square = back * back;
			const merge_line noise = still_root_noises(merge_more(sum[0], own), s->p.wb[1], s->grain) * merge_load(less + x) * s->amplified + 1e-3f;
			const merge_line now = own + back * square * merge_one_over(square + noise), room = STILL_SEAM * (most - least);

			still_put(o + x, merge_more(still_least(now, most + room), least - room));
		}
	}
}

/* a colour's difference from green at every site of a line: its own sites are every other line and column */
static void
still_between(const struct still *s, int j, int c, float *restrict o)
{
	const int H = s->wide / 2, rl = s->colour[0] == 0 || s->colour[1] == 0 ? 0 : 1, rc = s->colour[rl * 2] == 0 ? 0 : 1;
	const int own = c == 0 ? rl : 1 - rl, column = c == 0 ? rc : 1 - rc, y = j & 1, cell = j >> 1;
	const struct still_plane *from = &s->diff[s->twice ? 2 : 1][c];
	const float *restrict a = still_line(from, y == own ? cell : own == 1 ? cell - 1 : cell);
	const float *restrict b = y == own ? a : still_line(from, own == 1 ? cell : cell + 1);
	const int beside = column == 0 ? 1 : -1;

	for (int i = 1; i < H - 1; i += 8) {
		i = i > H - 9 ? H - 9 : i;
		const merge_line here = (merge_load(a + i) + merge_load(b + i)) * 0.5f, next = (merge_load(a + i + beside) + merge_load(b + i + beside)) * 0.5f;
		const merge_line half = (here + next) * 0.5f, first = column == 0 ? here : half, second = column == 0 ? half : here;

		still_put(o + 2 * i, __builtin_shufflevector(first, second, 0, 8, 1, 9, 2, 10, 3, 11));
		still_put(o + 2 * i + 8, __builtin_shufflevector(first, second, 4, 12, 5, 13, 6, 14, 7, 15));
	}
}

/* 5b: a line's place on camera_look.h's grid */
static void
still_around(struct still *s, int j)
{
	const struct isp_look *k = s->look;
	const float at = ((float)still_mirror(j, s->height) - 2.5f) / LOOK_STEP;
	const float down = at < 0 ? 0 : at > (float)(k->h - 1) ? (float)(k->h - 1) : at;
	const int row = (int)down > k->h - 2 ? k->h - 2 : (int)down;
	const float t = down - (float)row, *restrict a = k->flat + (size_t)row * k->w, *restrict b = k->level + (size_t)row * k->w;

	for (int x = 0; x < k->w; x++) {
		s->flat[x] = a[x] + (a[x + k->w] - a[x]) * t;
		s->level[x] = b[x] + (b[x + k->w] - b[x]) * t;
	}
}

/* ... and what each of eight sites has over what is around it, larger: the light it has, three colours'. `noise': its square, of green's root `u' */
static inline void
still_contrast(const struct still *s, int x, merge_line clip, merge_line u, merge_line noise, merge_line v[3])
{
	merge_whole at;
	merge_line here, next, flat, level;
	const merge_line t = merge_load(s->between + x), own = look_stops(0.25f * (v[0] + v[2]) + 0.5f * v[1] + LOOK_FLOOR * LUT_WHITE);

	memcpy(&at, s->point + x, sizeof(at));
	still_pairs(s->flat, at, &here, &next);
	flat = here + (next - here) * t;
	still_pairs(s->level, at, &here, &next);
	level = here + (next - here) * t;

	/* (a step of the root in stops: 2 / ln 2 of its share of it. What is no more than three times the noise stays nearly as it is) */
	const merge_line over = own - flat * own - level, square = over * over, small = 75 * noise * merge_one_over(merge_more(u * u, 1 + noise * 0));
	const merge_line by = s->look->detail * over * square * merge_one_over(square + small + 1e-5f), top = merge_more(merge_more(v[0], v[1]), merge_more(v[2], clip * 0.01f));
	merge_line times = look_times(merge_more(still_least(by, 1 - by * 0), by * 0 - 1));

	/* (up to white, and not past it: half of the way that is left) */
	times = still_least(times, 0.5f + 0.5f * clip * merge_one_over(top));
	for (int c = 0; c < 3; c++) {
		v[c] *= times;
	}
}

/*
 * 5a: the lights. A curve that raises the ground under a sky draws the sky's levels together, each colour's by itself, and it is pale: on
 * the photographs of 27 December its red was half of its blue on the sensor and three quarters in the picture, where the same sky by a
 * Galaxy S25 had two fifths. So what is above the middle, white itself left alone, comes down by up to LIGHTS_DOWN of 255, which is
 * where there is room for a colour, and its colours are made as much as twice as strong: least the reds (a face in the sun), and none past what a screen can show.
 */
#define LIGHTS_FROM     120.0f
#define LIGHTS_DOWN     14.0f
static inline void
still_lights(float some, merge_line *bright, merge_line *cb, merge_line *cr, const merge_line t[3])
{
	const merge_line zero = *bright * 0, was = *bright;
	const merge_line u = still_least(merge_more((was - LIGHTS_FROM) * (1 / (255 - LIGHTS_FROM)), zero), 1 - zero);
	const merge_line now = was - some * LIGHTS_DOWN * 6.75f * u * u * (1 - u), by = now * merge_one_over(merge_more(was, 1 - zero));
	const merge_line red = merge_more(*cr, -*cr), blue = merge_more(*cb, -*cb);
	const merge_line more = 1 + some * still_least(1.5f * u, 1 - zero) * (0.7f - 0.3f * *cr * merge_one_over(red + blue + 1));
	/* (how far each colour may go from the grey: to white, and to nothing) */
	const merge_line top = merge_more(merge_more(t[0], t[1]), t[2]) - was, low = was - still_least(still_least(t[0], t[1]), t[2]);
	const merge_line room = still_least((254 - now) * merge_one_over(merge_more(top * by, zero + 0.5f)), now * merge_one_over(merge_more(low * by, zero + 0.5f)));
	const merge_line times = by * still_least(more, merge_more(room, 1 - zero));

	*bright = now;
	*cb *= times;
	*cr *= times;
}

/* 5: brightness and the two colours, full range, 0 to 255 with what is after the point */
static void
still_curve(struct still *s, int from, int to)
{
	const int W = s->wide;
	const float *curve = s->isp->curve;     /* (between its steps too: the darks are raised, and a step of it is several of 255) */
	const struct pipe q = s->p;

	for (int j = from; j < to; j++) {
		const float *restrict g = still_line(s->look != NULL ? &s->crisp : &s->smooth, j), *restrict red = s->red, *restrict blue = s->blue;
		float *restrict oy = still_line(&s->luma, j), *restrict cb = still_line(&s->chroma[0], j), *restrict cr = still_line(&s->chroma[1], j);

		still_between(s, j, 0, s->red);
		still_between(s, j, 1, s->blue);
		const float *restrict less = still_less(s, j, false);

		if (s->look != NULL) {
			still_around(s, j);
		}
		for (int x = 2; x < W - 2; x += 8) {
			x = x > W - 10 ? W - 10 : x;
			const merge_line green = merge_load(g + x), clip = q.clip - green * 0;
			merge_line v[3] = { green + merge_load(red + x), green, green + merge_load(blue + x) }, t[3];

			for (int c = 0; c < 3; c++) {
				const merge_line u = still_over(v[c]);

				v[c] = still_least(u * u - STILL_UNDER, clip);
			}
			if (s->look != NULL && s->look->detail > 0) {
				still_contrast(s, x, clip, green, still_root_noises(green, s->p.wb[1], s->grain) * merge_load(less + x), v);
			}
			for (int c = 0; c < 3; c++) {
				const merge_line m = q.m[c][0] * v[0] + q.m[c][1] * v[1] + q.m[c][2] * v[2];
				const merge_line at = still_least(still_over(m), 4095 - green * 0);
				const merge_whole n = __builtin_convertvector(at, merge_whole);
				merge_line here, next;

				still_pairs(curve, n, &here, &next);
				t[c] = here + (next - here) * (at - __builtin_convertvector(n, merge_line));
			}
			merge_line bright = 0.299f * t[0] + 0.587f * t[1] + 0.114f * t[2];
			/* (next to black there is no telling a colour: the shade's blue and the noise's violet) */
			const merge_line some = s->look != NULL ? still_least(bright * (1 / 24.0f), 1 - bright * 0) : 1 - bright * 0;

			merge_line u = (-0.168736f * t[0] - 0.331264f * t[1] + 0.5f * t[2]) * some, w = (0.5f * t[0] - 0.418688f * t[1] - 0.081312f * t[2]) * some;

			if (s->look != NULL && s->look->lights > 0) {
				still_lights(s->look->lights, &bright, &u, &w, t);
			}
			still_put(oy + x, bright);
			still_put(cb + x, u);
			still_put(cr + x, w);
		}
	}
}

/* 6: what a pixel has over the 3x3 around it, once more; small differences, which may be noise, by less */
static void
still_sharpen(struct still *s, int from, int to)
{
	const int W = s->wide;
	/* (half of it where step 2b has been: it was for what the guess and the frames laid by whole cells had made soft) */
	const float more = (s->rough <= 2 ? 0.5f : s->rough >= 16 ? 0.2f : 0.5f - 0.3f * (s->rough - 2) / 14) * (s->super ? 0.5f : 1), core = 1.5f + 0.5f * s->rough;

	for (int j = from; j < to; j++) {
		const float *restrict m = still_line(&s->luma, j), *restrict u = still_line(&s->luma, j - 1), *restrict d = still_line(&s->luma, j + 1);
		float *restrict o = still_line(&s->sharp, j);

		for (int x = 3; x < W - 3; x++) {
			const float mean = (u[x - 1] + u[x + 1] + d[x - 1] + d[x + 1] + 2 * (u[x] + d[x] + m[x - 1] + m[x + 1]) + 4 * m[x]) * 0.0625f;
			const float over = m[x] - mean, size = over < 0 ? -over : over;
			float add = more * over * size / (size + core);

			add = add > 14 ? 14 : add < -14 ? -14 : add;
			o[x] = m[x] + add;
		}
	}
}

static inline void
still_cubic(float t, float w[4])
{
	w[0] = ((-0.5f * t + 1) * t - 0.5f) * t;
	w[1] = (1.5f * t - 2.5f) * t * t + 1;
	w[2] = ((-1.5f * t + 2) * t + 0.5f) * t;
	w[3] = (0.5f * t - 0.5f) * t * t;
}

static inline uint8_t
still_byte(float v)
{
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v + 0.5f);
}

/* eight of 0 to 255, to the nearest */
static inline void
still_bytes(uint8_t *to, merge_line v)
{
	typedef uint8_t eight __attribute__((ext_vector_type(8)));
	const eight b = __builtin_convertvector(__builtin_convertvector(still_least(still_over(v + 0.5f), 255 - v * 0), merge_whole), eight);

	memcpy(to, &b, sizeof(b));
}

/* 7: a row of the picture's brightness, `at' its place on the sensor */
static void
still_row(const struct still *s, uint32_t r, int line, float part)
{
	const float yk = s->video ? 219.0f / 255 : 1, yo = s->video ? 16 : 0;
	const float *restrict b = still_line(&s->sharp, line);
	uint8_t *restrict o = s->y + (size_t)r * s->y_stride;
	float w[4];

	if (s->plain && s->out_w >= 8) {
		b += s->column[0];
		for (uint32_t x = 0; x < s->out_w; x += 8) {
			x = x > s->out_w - 8 ? s->out_w - 8 : x;
			still_bytes(o + x, yo + yk * still_least(still_over(merge_load(b + x)), (merge_line){ 255, 255, 255, 255, 255, 255, 255, 255 }));
		}
		return;
	}
	const float *restrict a = still_line(&s->sharp, line - 1), *restrict c = still_line(&s->sharp, line + 1), *restrict d = still_line(&s->sharp, line + 2);

	still_cubic(part, w);
	for (int x = 0; x < s->wide; x++) {
		s->row[x] = a[x] * w[0] + b[x] * w[1] + c[x] * w[2] + d[x] * w[3];
	}
	for (uint32_t x = 0; x < s->out_w; x++) {
		const float *m = s->row + s->column[x] - 1, *k = s->weights + 4 * (size_t)x;
		const float v = m[0] * k[0] + m[1] * k[1] + m[2] * k[2] + m[3] * k[3];

		o[x] = (uint8_t)(yo + yk * (v < 0 ? 0 : v > 255 ? 255 : v) + 0.5f);
	}
}

/* ... and a pair of colours for 2x2 pixels, taken in the middle of them */
static void
still_pair(const struct still *s, uint32_t r, int line, float t)
{
	const float ck = s->video ? 224.0f / 255 : 1;
	uint8_t *restrict o = s->uv + (size_t)r * s->uv_stride;
	const uint32_t pairs = (s->out_w + 1) / 2;
	uint32_t i = 0;

	if (s->plain) {         /* the mean of four */
		for (; i + 8 <= pairs; i += 8) {
			merge_line v[2];
			uint8_t both[2][8];

			for (int c = 0; c < 2; c++) {
				const float *m = still_line(&s->chroma[c], line) + s->column[2 * i], *n = still_line(&s->chroma[c], line + 1) + s->column[2 * i];
				const merge_line a = merge_load(m) + merge_load(n), b = merge_load(m + 8) + merge_load(n + 8);

				v[c] = __builtin_shufflevector(a, b, 0, 2, 4, 6, 8, 10, 12, 14) + __builtin_shufflevector(a, b, 1, 3, 5, 7, 9, 11, 13, 15);
				still_bytes(both[c], 128 + ck * 0.25f * v[c]);
			}
			for (int k = 0; k < 8; k++) {
				o[2 * (i + (uint32_t)k)] = both[0][k];
				o[2 * (i + (uint32_t)k) + 1] = both[1][k];
			}
		}
	}
	for (; i < pairs; i++) {
		const float mid = 2 * i + (2 * i + 1 < s->out_w ? 0.5f : 0);
		const float ax = 2.0f * s->x0 + ((s->isp->turned ? s->out_w - 1 - mid : mid) + 0.5f) * s->sx - 0.5f + STILL_PAD, h = ax - (int)ax;

		for (int c = 0; c < 2; c++) {
			const float *m = still_line(&s->chroma[c], line) + (int)ax, *n = still_line(&s->chroma[c], line + 1) + (int)ax;

			o[2 * i + c] = still_byte(128 + ck * ((m[0] * (1 - h) + m[1] * h) * (1 - t) + (n[0] * (1 - h) + n[1] * h) * t));
		}
	}
}

#include "camera_super.h"

/* ---- down the sensor --------------------------------------------------------------------------------------------- */

/*
 * STILL_AT_ONCE lines more of the first step, and of each after it what that lets it make. What a step needs of the one before, and so how
 * far back a plane is read once line L is about to come in: the levels to L - 4, the roots to L - 6, green to L - 16, what is calmed to
 * L - 18, the differences to 12 cells back, brightness and colours to 10 and 11 lines.
 */
static void
still_step(struct still *s)
{
	int to = s->levels_to + STILL_AT_ONCE;

	still_levels(s, s->levels_to, to);
	s->levels_to = to;
#define STILL_GO(count, end, make) do { to = (end); if (to > (count)) { make; (count) = to; } } while (0)
	STILL_GO(s->roots_to, s->levels_to - 2, still_roots(s, s->roots_to, to));
	STILL_GO(s->green_to, (s->roots_to - 2) >> 1, still_green(s, s->green_to, to));
	if (s->super) {                 /* (a block's reach: two cells of the two others beyond it) */
		STILL_GO(s->super_to, (2 * s->green_to - 4) & ~(SUPER_SIDE - 1), still_super(s, s->super_to, to));
	}

	const int made = s->super ? s->super_to >> 1 : s->green_to;

	STILL_GO(s->once_to, made - 2, still_colours(s, 0, s->once_to, to));
	if (s->twice) {                 /* in the dark the blotches are larger */
		STILL_GO(s->twice_to, s->once_to - 4, still_colours(s, 1, s->twice_to, to));
	}
	STILL_GO(s->calm_to, 2 * made - 1, still_calm(s, s->calm_to, to));
	if (s->look != NULL) {
		STILL_GO(s->crisp_to, s->calm_to - STILL_REACH, still_restore(s, s->crisp_to, to));
	}

	const int cells = 2 * ((s->twice ? s->twice_to : s->once_to) - 1), bright = s->look != NULL ? s->crisp_to : s->calm_to;

	STILL_GO(s->curve_to, cells < bright ? cells : bright, still_curve(s, s->curve_to, to));
	STILL_GO(s->sharp_to, s->curve_to - 1, still_sharpen(s, s->sharp_to, to));
#undef STILL_GO
}

/* from nothing, so that line `top' is the first whose brightness, sharpened, is right */
static void
still_begin(struct still *s, int top)
{
	const int first = (top - (s->super ? STILL_PAD - 2 : STILL_PAD - 10)) & ~1, cell = first >> 1;

	s->levels_to = first;
	s->roots_to = first + 2;
	s->green_to = cell + 2;
	s->super_to = (2 * s->green_to + 4 + SUPER_SIDE - 1) & ~(SUPER_SIDE - 1);

	const int made = s->super ? s->super_to >> 1 : s->green_to;

	s->once_to = made + 2;
	s->twice_to = made + 6;
	s->calm_to = 2 * made + 1;
	s->crisp_to = s->calm_to + STILL_REACH;
	s->curve_to = 2 * ((s->twice ? s->twice_to : s->once_to) + 1);
	s->curve_to = s->look != NULL && s->crisp_to > s->curve_to ? s->crisp_to : s->curve_to;
	s->sharp_to = s->curve_to + 1;
	s->begun = true;
}

/* where on the sensor a row of the picture is (`middle': of a pair of rows, half a one further), and how far to the next line */
static inline int
still_where(const struct still *s, float middle, float *part)
{
	const float at = 2.0f * s->y0 + ((s->isp->turned ? s->out_h - 1 - middle : middle) + 0.5f) * s->sy - 0.5f + STILL_PAD;
	const int line = (int)at;

	*part = at - line;
	return line - STILL_PAD;
}

static inline float
still_pair_middle(const struct still *s, uint32_t pair)
{
	return 2 * pair + (2 * pair + 1 < s->out_h ? 0.5f : 0);
}

/* rows [first, end) of the picture, `first' even. They are made in the order of the sensor's lines; when they come after the last ones, from there on */
static void
still_rows(struct still *s, uint32_t first, uint32_t end)
{
	const bool turned = s->isp->turned;
	const uint32_t rows = end - first, pairs = (end + 1) / 2 - first / 2;
	uint32_t row = 0, pair = 0;
	float part, middle;

	if (!s->begun || s->next != (turned ? end : first)) {
		const int line = still_where(s, turned ? end - 1 : first, &part) - 1;
		const int colours = still_where(s, still_pair_middle(s, turned ? (end + 1) / 2 - 1 : first / 2), &middle);

		still_begin(s, line < colours ? line : colours);
	}
	while (row < rows || pair < pairs) {
		if (row < rows) {
			const uint32_t r = turned ? end - 1 - row : first + row;
			const int line = still_where(s, r, &part);

			if (line + 2 < s->sharp_to) {
				still_row(s, r, line, part);
				row++;
				continue;
			}
		}
		if (pair < pairs) {
			const uint32_t r = turned ? (end + 1) / 2 - 1 - pair : first / 2 + pair;
			const int line = still_where(s, still_pair_middle(s, r), &middle);

			if (line + 1 < s->curve_to) {
				still_pair(s, r, line, middle);
				pair++;
				continue;
			}
		}
		still_step(s);
	}
	s->next = turned ? first : end;
}

/* what isp->look wants of the memory: the levels of a line, where each column is among the grid's points, and the three bells */
static void
still_look(struct still *s)
{
	const struct isp_look *k = s->look;
	const float blur = k->blur;
	float whole = 9;

	s->level = s->flat + k->w;
	s->between = s->level + k->w;
	s->work = s->between + s->wide;
	s->crisp = (struct still_plane){ s->work + 5 * (size_t)s->wide, STILL_LONG, s->wide };
	for (int x = 0; x < s->wide; x++) {
		const float at = ((float)still_mirror(x - STILL_PAD, s->width) - 3.5f) / LOOK_STEP;
		const float on = at < 0 ? 0 : at > (float)(k->w - 1) ? (float)(k->w - 1) : at;

		s->point[x] = (int)on > k->w - 2 ? k->w - 2 : (int)on;
		s->between[x] = on - (float)s->point[x];
	}
	for (int n = 0; n < 3; n++) {
		const float square = blur * blur * (float)(n + 1);
		float sum = 0;

		for (int i = 0; i <= STILL_REACH; i++) {
			s->bell[n][i] = blur > 0 ? expf(-0.5f * (float)(i * i) / square) : i == 0;
			sum += (i == 0 ? 1 : 2) * s->bell[n][i];
		}
		for (int i = 0; i <= STILL_REACH; i++) {
			s->bell[n][i] /= sum;
		}
	}
	/* how much larger it makes a site's noise: the squares of all that a site is made of, and nine times that is let pass */
	for (int v = -STILL_REACH; v <= STILL_REACH; v++) {
		for (int h = -STILL_REACH; h <= STILL_REACH; h++) {
			const int a = v < 0 ? -v : v, b = h < 0 ? -h : h;
			const float w = -6 * s->bell[0][a] * s->bell[0][b] + 4 * s->bell[1][a] * s->bell[1][b] - s->bell[2][a] * s->bell[2][b];

			whole += a == 0 && b == 0 ? (3 + w) * (3 + w) - 9 : w * w;
		}
	}
	s->amplified = 9 * whole;
}

/* what one worker needs for this picture; false: it cannot be made, or there is no memory */
static bool
still_open(struct still *s, const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, bool video_range)
{
	uint32_t cw, ch;

	*s = (struct still){ .isp = isp, .look = isp->look, .f = f, .raw = raw, .width = (int)f->width, .height = (int)f->height, .y = y, .uv = uv, .y_stride = y_stride,
		.uv_stride = uv_stride, .out_w = width, .out_h = height, .video = video_range };
	if (width == 0 || height == 0 || s->width < 64 || s->height < 64 || (s->width & 1) != 0 ||
	    (isp->merged != NULL && (isp->merged->width != s->width || isp->merged->height != s->height))) {
		return false;
	}
	crop(isp, f, width, height, &s->x0, &s->y0, &cw, &ch);
	cfa(f->bayer, s->colour);
	pipe_init(isp, &s->p);
	s->grain = isp->merged != NULL ? (struct still_grain){ isp->merged->per, isp->merged->reading } : still_grain(f);
	/* how rough: the noise's square that is left at a middling level, over a binned site's at the least gain */
	s->rough = still_noise(100, 1, s->grain) * (isp->merged != NULL ? isp->merged->mean : 1) / (100 / STILL_GRAINS);
	s->twice = s->rough > 4;
	s->super = isp->merged != NULL && isp->merged->parts > 2 && isp->merged->parts_w > 1 && isp->merged->parts_h > 1;
	s->sx = 2.0f * cw / width;
	s->sy = 2.0f * ch / height;
	s->plain = s->sx == 1 && s->sy == 1 && !isp->turned;
	s->wide = s->width + 2 * STILL_PAD;

	const size_t W = (size_t)s->wide, cells = 6 * STILL_SHORT * (W / 2);
	const size_t looks = s->look != NULL ? (STILL_LONG + 6) * W + 2 * (size_t)s->look->w + 16 : 0;
	const size_t supers = s->super ? (STILL_LONG + STILL_SHORT) * W : 0;
	const size_t floats = (6 * STILL_SHORT + 2 * STILL_LONG) * W + cells + (1 + 8 + 3 + 6) * W + 4 * (size_t)width + 64 + looks + supers;
	struct still_plane *const of_lines[8] = { &s->bare, &s->mosaic, &s->luma, &s->sharp, &s->chroma[0], &s->chroma[1], &s->green, &s->smooth };
	float *p = malloc(sizeof(float) * floats + sizeof(int) * (3 * W + 24 + width));

	if ((s->memory = p) == NULL) {
		return false;
	}
	for (int i = 0; i < 8; i++) {
		*of_lines[i] = (struct still_plane){ p, i < 6 ? STILL_SHORT : STILL_LONG, s->wide };
		p += (size_t)of_lines[i]->lines * W;
	}
	memset(p, 0, sizeof(float) * cells);            /* (at their edges nobody ever writes anything else) */
	for (int i = 0; i < 6; i++, p += STILL_SHORT * (W / 2)) {
		s->diff[i / 2][i % 2] = (struct still_plane){ p, STILL_SHORT, s->wide / 2 };
	}
	for (int k = 0; k < 2; k++) {
		s->times[k] = p;
		s->slack[k] = p + W;
		s->light[k] = p + 2 * W;
		s->reading[k] = p + 3 * W;
		p += 4 * W;
		for (int x = 0; x < s->wide; x++) {
			const float times = s->p.wb[s->colour[k * 2 + (x & 1)]];

			s->times[k][x] = times;
			s->slack[k][x] = 3 * times;
			s->light[k][x] = times * s->grain.per;
			s->reading[k][x] = times * times * s->grain.reading;
		}
	}
	for (int k = 0; k < 4; k++, p += W + W / 2) {
		s->less[k] = p;
		s->less_cells[k] = p + W;
		s->less_row[k] = -1;
	}
	s->red = p;
	s->blue = p + W;
	s->row = p + 2 * W;
	s->shade = p + 3 * W;
	s->weights = p + 4 * W;
	s->flat = s->weights + 4 * (size_t)width + 8;
	s->guess = (struct still_plane){ s->flat + looks, STILL_LONG, s->wide };
	for (int c = 0; c < 2; c++) {
		s->guess_diff[c] = (struct still_plane){ s->guess.p + ((size_t)STILL_LONG + (size_t)c * STILL_SHORT / 2) * W, STILL_SHORT, s->wide / 2 };
	}
	memset(s->guess_diff[0].p, 0, s->super ? sizeof(float) * STILL_SHORT * W : 0);
	s->line = (int *)(void *)(s->flat + looks + supers);
	s->node_at = s->line + W;
	s->column = s->node_at + W + 8;
	s->point = s->column + width;
	if (s->look != NULL) {
		still_look(s);
	}
	for (int x = 0; x < s->width + 8; x++) {        /* (eight more: they are read eight at a time) */
		const float cells_w = s->width > 2 ? (float)(s->width / 2 - 1) : 1, gx = (float)(x / 2) / cells_w * (LSC_W - 1);
		const int n = (int)gx > LSC_W - 2 ? LSC_W - 2 : (int)gx;

		s->node_at[x] = (x & 1) * LSC_W + n;
		s->shade[x] = gx - n;
	}
	for (uint32_t x = 0; x < width; x++) {
		const float at = 2.0f * s->x0 + ((isp->turned ? width - 1 - x : x) + 0.5f) * s->sx - 0.5f + STILL_PAD;

		s->column[x] = (int)at;
		still_cubic(at - (int)at, s->weights + 4 * (size_t)x);
	}
	return true;
}

void
isp_render_still_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	struct still s;

	first_row &= ~1u;
	end_row = end_row > height ? height : end_row;
	if (first_row < end_row && still_open(&s, isp, f, raw, y, y_stride, uv, uv_stride, width, height, video_range)) {
		still_rows(&s, first_row, end_row);
		free(s.memory);
	}
}

/* the whole picture by as many at once as `run' has, STILL_CHUNK rows at a time: photo_take() */
struct still_whole {
	const struct isp *isp;
	const struct hakios_camera_frame *f;
	const uint8_t *raw;
	uint8_t *y, *uv, *taken;
	size_t y_stride, uv_stride;
	uint32_t width, height, chunks;         /* (counted down the sensor) */
	bool video;
};

static void
still_worker(void *context, size_t which)
{
	const struct still_whole *w = context;
	uint32_t chunk = (uint32_t)which * w->chunks / PHOTO_WORKERS;
	struct still s = { 0 };

	for (;; chunk++) {
		if (!photo_take(w->taken, w->chunks, chunk) && (chunk = photo_next(w->taken, w->chunks)) == UINT32_MAX) {
			break;
		}
		if (s.memory == NULL && !still_open(&s, w->isp, w->f, w->raw, w->y, w->y_stride, w->uv, w->uv_stride, w->width, w->height, w->video)) {
			/* (no memory here: another one makes it, if there is any) */
			__atomic_store_n(&w->taken[chunk], 0, __ATOMIC_RELAXED);
			break;
		}
		const uint32_t row = (w->isp->turned ? w->chunks - 1 - chunk : chunk) * STILL_CHUNK;

		still_rows(&s, row, row + STILL_CHUNK < w->height ? row + STILL_CHUNK : w->height);
	}
	free(s.memory);
}

void
isp_render_still(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride, uint8_t *uv,
    size_t uv_stride, uint32_t width, uint32_t height, bool video_range, isp_apply *run)
{
	struct still_whole w = { .isp = isp, .f = f, .raw = raw, .y = y, .uv = uv, .y_stride = y_stride, .uv_stride = uv_stride, .width = width,
		.height = height, .chunks = (height + STILL_CHUNK - 1) / STILL_CHUNK, .video = video_range };

	if (w.chunks == 0 || (w.taken = calloc(w.chunks, 1)) == NULL) {
		return;
	}
	run(PHOTO_WORKERS, &w, still_worker);
	still_worker(&w, 0);                    /* (what one without memory has left) */
	free(w.taken);
}

/* ---- what the photograph should look like ------------------------------------------------------------------------- */

void
isp_look_free(struct isp_look *look)
{
	free(look);
}

/* how much more the curve draws the lights together than the middle: a third more is what any picture's does, twice as much is a lot */
static float
look_lights(const float *curve)
{
	static const float at[4] = { 95, 125, 185, 215 };
	float where[4];

	for (int i = 0, n = 1; i < 4; i++) {
		while (n < LUT_WHITE && curve[n] < at[i]) {
			n++;
		}
		where[i] = logf((float)n);
	}
	const float middle = where[1] - where[0], lights = (where[3] - where[2]) * (logf(at[1] / at[0]) / logf(at[3] / at[2]));
	const float more = middle > 0 ? (lights / middle - 1.35f) / 0.65f : 0;

	return more < 0 ? 0 : more > 1 ? 1 : more;
}

struct isp_look *
isp_look(struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, int *blur, int *black)
{
	enum { BINS = 512 };
	const struct isp_toned plain = { 1, 1, 0 };
	const float range = isp->range > 1 ? isp->range : 1, unit = range / LUT_WHITE;
	struct isp_toned now = isp->tone.power > 0 ? isp->tone : plain;
	const int w = (int)f->width / LOOK_STEP, h = (int)f->height / LOOK_STEP;
	const size_t points = (size_t)w * h;
	uint32_t steps[101] = { 0 }, bins[BINS] = { 0 }, edges = 0, sharp = 0, dark = 0;
	struct isp_look *k;
	struct still s;

	isp->look = NULL;
	if (w < 2 * LOOK_AROUND || h < 2 * LOOK_AROUND || !still_open(&s, isp, f, raw, NULL, 0, NULL, 0, 8, 8, false)) {
		return NULL;
	}
	if ((k = malloc(sizeof(*k) + sizeof(float) * 4 * (points + 8))) == NULL) {
		free(s.memory);
		return NULL;
	}
	*k = (struct isp_look){ .w = w, .h = h };
	k->flat = (float *)(void *)(k + 1);
	k->level = k->flat + points + 8;

	float *const square = k->level + points + 8, *const work = square + points + 8;
	const float quiet = 12 * __builtin_sqrtf(still_noise(0.15f * s.p.clip, s.p.wb[1], s.grain) * (isp->merged != NULL ? isp->merged->mean : 1));

	for (int y = 0; y < h; y++) {
		const int at = y * LOOK_STEP + 2;

		still_levels(&s, at, at + 2);
		const float *const u = still_line(&s.bare, at) + STILL_PAD, *const d = still_line(&s.bare, at + 1) + STILL_PAD;

		for (int x = 0; x < w; x++) {
			float all = 0;

			for (int i = x * LOOK_STEP; i < (x + 1) * LOOK_STEP; i++) {
				all += u[i] + d[i];     /* (a quarter red, a quarter blue, half green: as still_contrast() has it) */
			}
			k->level[(size_t)y * w + x] = all / (2 * LOOK_STEP);
		}
		look_edges(u, s.colour[0] == 1 ? 0 : 1, (int)f->width, s.p.clip, quiet, steps);
		look_edges(d, s.colour[2] == 1 ? 0 : 1, (int)f->width, s.p.clip, quiet, steps);
	}
	free(s.memory);

	/* the light in stops; how dark the darkest are; and where the middle is, what is bright counting as a middling grey (isp_tone()) */
	const float least = LOOK_FLOOR * LUT_WHITE, middling = 0.2f / unit;
	double key = 0;

	for (size_t i = 0; i < points; i++) {
		const float v = k->level[i] > 0 ? k->level[i] : 0;
		const int bin = (int)(v * unit * (BINS / (2 * LOOK_BLACK)));

		bins[bin < BINS ? bin : BINS - 1]++;
		key += logf((v < middling ? v : middling) * unit + 0.002f);
	}
	for (size_t i = 0; i < points; i += 8) {
		const merge_line v = look_stops(still_over(merge_load(k->level + i)) + least);

		still_put(k->flat + i, v);
		still_put(square + i, v * v);
	}
	while (dark < BINS - 1 && (sharp += bins[dark]) * (uint64_t)LOOK_DARKEST < points) {
		dark++;
	}
	const float darkest = (float)dark * (2 * LOOK_BLACK / BINS) * 0.75f, is = darkest > LOOK_BLACK ? LOOK_BLACK : darkest;
	const float middle = expf((float)(key / (double)points)) - 0.002f;

	if (is > now.black) {
		const float had = (middle - now.black) / (1 - now.black), has = (middle - is) / (1 - is);

		if (has > 0.001f && had < 0.9f) {
			now.power *= logf(had) / logf(has);
			now.power = now.power < 0.42f ? 0.42f : now.power;
		}
		now.black = is;
	}
	tone_curve(isp, &now, range);

	/* what is around: the guided filter, the picture its own guide */
	look_means(k->flat, work, w, h);
	look_means(square, work, w, h);
	for (size_t i = 0; i < points; i++) {
		const float mean = k->flat[i], apart = square[i] - mean * mean, flat = apart > 0 ? apart / (apart + LOOK_EDGE) : 0;

		k->flat[i] = flat;
		k->level[i] = mean * (1 - flat);
	}
	look_means(k->flat, work, w, h);
	look_means(k->level, work, w, h);
	const float rough = s.rough <= 2 ? 1 : s.rough >= 16 ? 0.3f : 1 - 0.7f * (s.rough - 2) / 14, more = 0.95f / now.power - 1;

	k->detail = (more < 0 ? 0 : more > 0.7f ? 0.7f : more) * rough;
	k->lights = look_lights(isp->curve) * rough;

	/* the sharpest tenth of its edges */
	sharp = 0;
	for (int i = 0; i <= 100; i++) {
		edges += steps[i];
	}
	for (int i = 100; i >= 0 && edges >= LOOK_EDGES; i--) {
		if ((sharp += steps[i]) * 10 >= edges) {
			k->blur = look_blur((float)i / 100);
			break;
		}
	}
	if (blur != NULL) {
		*blur = (int)(100 * k->blur);
	}
	if (black != NULL) {
		*black = (int)(1000 * now.black + 0.5f);
	}
	k->blur = k->blur < LOOK_BLUR_LEAST ? 0 : k->blur > LOOK_BLUR_MOST ? LOOK_BLUR_MOST : k->blur;
	return k;
}
#endif
