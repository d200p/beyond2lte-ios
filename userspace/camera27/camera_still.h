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
 *   3. red and blue as their difference from green, which hardly changes over an edge. The noise of the differences is what
 *      is seen as coloured blotches: they are averaged with the cells around that differ by no more than noise would;
 *   4. green's noise drawn towards the mean of the neighbours that are like it: little in good light, more in the dark;
 *   5. the colour matrix and the tone curve;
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

#define STILL_PAD       24              /* sensor lines and columns around what is made: all that the steps reach */
#define STILL_AT_ONCE   8               /* lines more with every step; even */
#define STILL_SHORT     16              /* the lines kept of a plane ... */
#define STILL_LONG      32              /* ... and of those that later steps come back to: powers of two (what they reach back is in still_step()) */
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
	/* the picture */
	uint8_t *y, *uv;
	size_t y_stride, uv_stride;
	uint32_t out_w, out_h, x0, y0;
	float sx, sy;                   /* sensor sites to a pixel */
	bool video, plain;              /* plain: a pixel is a site, neither scaled nor turned */
	/* the lines that are done, one past the last: the sensor's, or of cells (two lines, their colours one) */
	int levels_to, roots_to, green_to, once_to, twice_to, calm_to, curve_to, sharp_to;
	bool begun;
	uint32_t next;                  /* the picture's row that goes on from there */
	struct still_plane bare, mosaic, green, smooth, luma, sharp, chroma[2], diff[3][2];
	float *memory, *shade, *times[2], *slack[2], *light[2], *reading[2], *red, *blue, *row, *weights;
	float *less[4], *less_cells[4];
	int less_row[4];
	int *line, *column, *node_at;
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
		float *restrict g = still_line(&s->green, j);
		const int y = j & 1, k = s->colour[y * 2] == 1 ? 1 : 0;         /* the column that has no green */
		const int which = s->colour[y * 2 + k] == 0 ? 0 : 1;
		float *restrict diff = still_line(&s->diff[0][which], j >> 1);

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

/* 5: brightness and the two colours, full range, 0 to 255 with what is after the point */
static void
still_curve(struct still *s, int from, int to)
{
	const int W = s->wide;
	const float *curve = s->isp->curve;     /* (between its steps too: the darks are raised, and a step of it is several of 255) */
	const struct pipe q = s->p;

	for (int j = from; j < to; j++) {
		const float *restrict g = still_line(&s->smooth, j), *restrict red = s->red, *restrict blue = s->blue;
		float *restrict oy = still_line(&s->luma, j), *restrict cb = still_line(&s->chroma[0], j), *restrict cr = still_line(&s->chroma[1], j);

		still_between(s, j, 0, s->red);
		still_between(s, j, 1, s->blue);
		for (int x = 2; x < W - 2; x += 8) {
			x = x > W - 10 ? W - 10 : x;
			const merge_line green = merge_load(g + x), clip = q.clip - green * 0;
			merge_line v[3] = { green + merge_load(red + x), green, green + merge_load(blue + x) }, t[3];

			for (int c = 0; c < 3; c++) {
				const merge_line u = still_over(v[c]);

				v[c] = still_least(u * u - STILL_UNDER, clip);
			}
			for (int c = 0; c < 3; c++) {
				const merge_line m = q.m[c][0] * v[0] + q.m[c][1] * v[1] + q.m[c][2] * v[2];
				const merge_line at = still_least(still_over(m), 4095 - green * 0);
				const merge_whole n = __builtin_convertvector(at, merge_whole);
				merge_line here, next;

				still_pairs(curve, n, &here, &next);
				t[c] = here + (next - here) * (at - __builtin_convertvector(n, merge_line));
			}
			still_put(oy + x, 0.299f * t[0] + 0.587f * t[1] + 0.114f * t[2]);
			still_put(cb + x, -0.168736f * t[0] - 0.331264f * t[1] + 0.5f * t[2]);
			still_put(cr + x, 0.5f * t[0] - 0.418688f * t[1] - 0.081312f * t[2]);
		}
	}
}

/* 6: what a pixel has over the 3x3 around it, once more; small differences, which may be noise, by less */
static void
still_sharpen(struct still *s, int from, int to)
{
	const int W = s->wide;
	const float more = s->rough <= 2 ? 0.5f : s->rough >= 16 ? 0.2f : 0.5f - 0.3f * (s->rough - 2) / 14, core = 1.5f + 0.5f * s->rough;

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
	STILL_GO(s->once_to, s->green_to - 2, still_colours(s, 0, s->once_to, to));
	if (s->twice) {                 /* in the dark the blotches are larger */
		STILL_GO(s->twice_to, s->once_to - 4, still_colours(s, 1, s->twice_to, to));
	}
	STILL_GO(s->calm_to, 2 * s->green_to - 1, still_calm(s, s->calm_to, to));

	const int cells = 2 * ((s->twice ? s->twice_to : s->once_to) - 1);

	STILL_GO(s->curve_to, cells < s->calm_to ? cells : s->calm_to, still_curve(s, s->curve_to, to));
	STILL_GO(s->sharp_to, s->curve_to - 1, still_sharpen(s, s->sharp_to, to));
#undef STILL_GO
}

/* from nothing, so that line `top' is the first whose brightness, sharpened, is right */
static void
still_begin(struct still *s, int top)
{
	const int first = (top - (STILL_PAD - 2)) & ~1, cell = first >> 1;

	s->levels_to = first;
	s->roots_to = first + 2;
	s->green_to = cell + 2;
	s->once_to = cell + 4;
	s->twice_to = cell + 8;
	s->calm_to = 2 * s->green_to + 1;
	s->curve_to = 2 * ((s->twice ? s->twice_to : s->once_to) + 1);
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

/* what one worker needs for this picture; false: it cannot be made, or there is no memory */
static bool
still_open(struct still *s, const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, bool video_range)
{
	uint32_t cw, ch;

	*s = (struct still){ .isp = isp, .f = f, .raw = raw, .width = (int)f->width, .height = (int)f->height, .y = y, .uv = uv, .y_stride = y_stride,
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
	s->sx = 2.0f * cw / width;
	s->sy = 2.0f * ch / height;
	s->plain = s->sx == 1 && s->sy == 1 && !isp->turned;
	s->wide = s->width + 2 * STILL_PAD;

	const size_t W = (size_t)s->wide, cells = 6 * STILL_SHORT * (W / 2);
	const size_t floats = (6 * STILL_SHORT + 2 * STILL_LONG) * W + cells + (1 + 8 + 3 + 6) * W + 4 * (size_t)width + 64;
	struct still_plane *const of_lines[8] = { &s->bare, &s->mosaic, &s->luma, &s->sharp, &s->chroma[0], &s->chroma[1], &s->green, &s->smooth };
	float *p = malloc(sizeof(float) * floats + sizeof(int) * (2 * W + 16 + width));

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
	s->line = (int *)(void *)(s->weights + 4 * (size_t)width + 8);
	s->node_at = s->line + W;
	s->column = s->node_at + W + 8;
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
#endif
