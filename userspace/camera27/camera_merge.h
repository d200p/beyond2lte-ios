// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10, round 149: a photograph out of several frames. Part of camera_isp.c, before camera_still.h, which goes on from the one frame
 * this makes.
 *
 * What a small sensor lacks is light: at 10 bits and a few thousand electrons most of what is wrong with a picture is noise, and
 * what takes the noise off one frame takes the fine detail with it. The frames before the shutter are there anyway, a thirtieth
 * of a second apart; six of them have six times the light. The way is the one Google published for its phones (Hasinoff and
 * others, "Burst photography for high dynamic range and low-light imaging on mobile cameras", 2016), written from the paper:
 *
 *   1. the sharpest of the newest three is what the photograph looks like; the hand moved for the others, so they are laid
 *      over it, tile by tile, from a coarse picture to a fine one, by whole cells (so that every site keeps its colour);
 *   2. each colour's 8x8 sites (16x16 of the sensor, each tile half over the next) are compared with the others' as sums of
 *      cosines. Where a difference is no more than noise makes, the frames are averaged; where it is more, because something moved
 *      or was not laid right, the first frame's own is kept. That is decided for each cosine: a passer-by leaves no ghost;
 *   3. how much noise is left is written down for each tile, and camera_still.h takes only that much off.
 *
 *   4. (round 152) where all of them are white, a frame taken for it with a quarter of the light, laid over them in the same way,
 *      says what is there: the sky over a street, a lamp in a room. The picture's white is then that much further up.
 *
 * How much noise there is, is reckoned (still_noise()) and then measured: by the quickest cosines of what two frames differ in.
 */
#ifndef CAMERA_MERGE_H
#define CAMERA_MERGE_H

#define MERGE_LEVELS    4               /* cells, and halves of them each way */
#define MERGE_SIDE      16              /* a tile of them that is laid over */
#define MERGE_STEP      8               /* sites between the tiles that are merged */
#define MERGE_TRUST     8.0f            /* a difference of so many times one frame's noise counts half */
#define MERGE_LIGHT     1.6f            /* frames whose exposures are further apart are not merged */
#define MERGE_PIECES    12              /* so many, or a piece for each 16 rows of tiles: the last ones are not to be waited for on one slow core */

/* the cosines of 8 places, each of length 1 */
static const float merge_cosine[8][8] = {
	{ 0.35355339f, 0.35355339f, 0.35355339f, 0.35355339f, 0.35355339f, 0.35355339f, 0.35355339f, 0.35355339f },
	{ 0.49039264f, 0.41573481f, 0.27778512f, 0.09754516f, -0.09754516f, -0.27778512f, -0.41573481f, -0.49039264f },
	{ 0.46193977f, 0.19134172f, -0.19134172f, -0.46193977f, -0.46193977f, -0.19134172f, 0.19134172f, 0.46193977f },
	{ 0.41573481f, -0.09754516f, -0.49039264f, -0.27778512f, 0.27778512f, 0.49039264f, 0.09754516f, -0.41573481f },
	{ 0.35355339f, -0.35355339f, -0.35355339f, 0.35355339f, 0.35355339f, -0.35355339f, -0.35355339f, 0.35355339f },
	{ 0.27778512f, -0.49039264f, 0.09754516f, 0.41573481f, -0.41573481f, -0.09754516f, 0.49039264f, -0.27778512f },
	{ 0.19134172f, -0.46193977f, 0.46193977f, -0.19134172f, -0.19134172f, 0.46193977f, -0.46193977f, 0.19134172f },
	{ 0.09754516f, -0.27778512f, 0.41573481f, -0.49039264f, 0.49039264f, -0.41573481f, 0.27778512f, -0.09754516f },
};
/* a tile's share of a site, 8 places of a colour: with the next tile's, half over it, one */
static const float merge_share[8] = { 0.03806023f, 0.30865828f, 0.69134172f, 0.96193977f, 0.96193977f, 0.69134172f, 0.30865828f, 0.03806023f };

struct merge_level {
	int w, h;
	uint16_t *p;
};
struct merge_place {
	int16_t x, y;                   /* cells */
};
struct merge_frame {
	const struct hakios_camera_frame *f;
	const uint8_t *raw;
	float times;                    /* what makes it as bright as the first */
	struct still_grain grain;       /* its sites' noise */
	struct merge_level level[MERGE_LEVELS];
	struct merge_place *place;      /* where the first's tiles of the finest level are on it */
	uint32_t sharp;
};
struct merge {
	struct merge_frame frame[ISP_MERGE_MOST + 1];   /* the darker one after the others */
	bool dark;
	unsigned frames, levels;
	int pieces;
	int tiles_w, tiles_h;           /* of the finest level */
	float sigma;                    /* the noise of a cell's four sites together, at the picture's mean */
	float noise;                    /* the measured noise's square over the reckoned one's */
	struct isp_merged *out;
	uint16_t *memory;
};

/* the expected square of a site's noise, a level `v` above black */
static inline float
merge_noise(float v, struct still_grain grain)
{
	return (v > 0 ? v : 0) * grain.per + grain.reading;
}

/* ---- laid over each other --------------------------------------------------------------------------------- */

/* a frame's cells, each the sum of its four sites, as bright as the first's; then each level the mean of the one before */
static void
merge_levels(void *context, size_t which)
{
	struct merge *m = context;
	struct merge_frame *a = &m->frame[which];
	const struct hakios_camera_frame *f = a->f;
	const int black = 4 * (int)f->black;

	for (int y = 0; y < a->level[0].h; y++) {
		const uint8_t *restrict u = a->raw + (size_t)(2 * y) * f->stride, *restrict d = u + f->stride;
		uint16_t *restrict o = a->level[0].p + (size_t)y * a->level[0].w;

		for (int x = 0; x + 1 < a->level[0].w; x += 2, u += 5, d += 5) {
			const int l = (u[0] + u[1] + d[0] + d[1]) * 4 + (u[4] & 3) + (u[4] >> 2 & 3) + (d[4] & 3) + (d[4] >> 2 & 3);
			const int r = (u[2] + u[3] + d[2] + d[3]) * 4 + (u[4] >> 4 & 3) + (u[4] >> 6) + (d[4] >> 4 & 3) + (d[4] >> 6);

			o[x] = (uint16_t)l;
			o[x + 1] = (uint16_t)r;
		}
		if (m->dark && which == m->frames) {
			/* (each site no brighter than the first's can be: a darker frame has more there, and would be laid elsewhere for it) */
			const int cut = (int)f->black + (int)(WHITE / a->times);

			u = a->raw + (size_t)(2 * y) * f->stride;
			d = u + f->stride;
			for (int x = 0; x < a->level[0].w; x++) {
				const int k = 2 * (x & 1);
				const uint8_t *restrict p = u + (x >> 1) * 5, *restrict q = d + (x >> 1) * 5;
				const int s[4] = { p[k] << 2 | (p[4] >> 2 * k & 3), p[k + 1] << 2 | (p[4] >> (2 * k + 2) & 3),
					q[k] << 2 | (q[4] >> 2 * k & 3), q[k + 1] << 2 | (q[4] >> (2 * k + 2) & 3) };
				int l = 0;

				for (int i = 0; i < 4; i++) {
					l += s[i] < cut ? s[i] : cut;
				}
				const float v = (float)(l - black) * a->times + (float)black;

				o[x] = (uint16_t)(v < 0 ? 0 : v + 0.5f);
			}
		} else if (a->times != 1) {
			for (int x = 0; x < a->level[0].w; x++) {
				const float v = (float)(o[x] - black) * a->times + (float)black;

				o[x] = (uint16_t)(v < 0 ? 0 : v + 0.5f);
			}
		}
	}
	for (unsigned l = 1; l < m->levels; l++) {
		const struct merge_level *from = &a->level[l - 1], *to = &a->level[l];

		for (int y = 0; y < to->h; y++) {
			const uint16_t *restrict u = from->p + (size_t)(2 * y) * from->w, *restrict d = u + from->w;
			uint16_t *restrict o = to->p + (size_t)y * to->w;

			for (int x = 0; x < to->w; x++) {
				o[x] = (uint16_t)((u[2 * x] + u[2 * x + 1] + d[2 * x] + d[2 * x + 1] + 2) >> 2);
			}
		}
	}
	/* (the noise is in all of them alike) */
	const struct merge_level *half = &a->level[m->levels > 1 ? 1 : 0];
	uint64_t steps = 0;

	for (int y = 0; y < half->h; y++) {
		const uint16_t *restrict p = half->p + (size_t)y * half->w;
		uint32_t line = 0;

		for (int x = 0; x + 1 < half->w; x++) {
			line += (uint32_t)(p[x] > p[x + 1] ? p[x] - p[x + 1] : p[x + 1] - p[x]);
		}
		steps += line;
	}
	a->sharp = (uint32_t)(steps * 256 / ((uint64_t)half->w * half->h));
}

/* how unlike two tiles are; UINT32_MAX: the second is not all in its picture */
static inline uint32_t
merge_apart(const struct merge_level *a, int ax, int ay, const struct merge_level *b, int bx, int by)
{
	uint32_t sum = 0;

	if (bx < 0 || by < 0 || bx + MERGE_SIDE > b->w || by + MERGE_SIDE > b->h) {
		return UINT32_MAX;
	}
	for (int y = 0; y < MERGE_SIDE; y++) {
		const uint16_t *restrict p = a->p + (size_t)(ay + y) * a->w + ax, *restrict q = b->p + (size_t)(by + y) * b->w + bx;

		for (int x = 0; x < MERGE_SIDE; x++) {
			const int d = p[x] - q[x];

			sum += (uint32_t)(d < 0 ? -d : d);
		}
	}
	return sum;
}

static inline int
merge_tiles(int cells)
{
	return (cells + MERGE_SIDE - 1) / MERGE_SIDE;
}

/* where each tile of the first frame is on this one */
static void
merge_lay(void *context, size_t which)
{
	struct merge *m = context;
	struct merge_frame *a = &m->frame[which];
	struct merge_place *places = a->place, *above = a->place + (size_t)m->tiles_w * m->tiles_h;
	int above_w = 0, above_h = 0;

	if (which == 0) {
		return;
	}
	for (unsigned l = m->levels; l-- > 0;) {
		const struct merge_level *first = &m->frame[0].level[l], *this = &a->level[l];
		const int w = merge_tiles(first->w), h = merge_tiles(first->h), reach = l + 1 == m->levels ? 4 : l == 0 ? 1 : 2;
		/* a place is changed for one that is better by more than the noise might make it */
		const uint32_t doubt = (uint32_t)(0.06f * MERGE_SIDE * MERGE_SIDE * m->sigma / (float)(1u << l));

		for (int j = 0; j < h; j++) {
			for (int i = 0; i < w; i++) {
				const int x = i * MERGE_SIDE < first->w - MERGE_SIDE ? i * MERGE_SIDE : first->w - MERGE_SIDE;
				const int y = j * MERGE_SIDE < first->h - MERGE_SIDE ? j * MERGE_SIDE : first->h - MERGE_SIDE;
				int bx = 0, by = 0;
				uint32_t best = UINT32_MAX;

				if (above_w != 0) {
					/* the tile above it, and its neighbours on this one's side */
					const int px = i / 2 < above_w ? i / 2 : above_w - 1, py = j / 2 < above_h ? j / 2 : above_h - 1;
					const int nx = px + (i & 1 ? 1 : -1), ny = py + (j & 1 ? 1 : -1);
					const int from[3][2] = { { px, py }, { nx, py }, { px, ny } };

					for (int k = 0; k < 3; k++) {
						if (from[k][0] < 0 || from[k][1] < 0 || from[k][0] >= above_w || from[k][1] >= above_h) {
							continue;
						}
						const struct merge_place p = above[from[k][1] * above_w + from[k][0]];
						const uint32_t d = merge_apart(first, x, y, this, x + 2 * p.x, y + 2 * p.y);

						if (best == UINT32_MAX ? d != best : d + doubt < best) {
							best = d;
							bx = 2 * p.x;
							by = 2 * p.y;
						}
					}
				} else {
					best = merge_apart(first, x, y, this, x, y);
				}
				const int cx = bx, cy = by;

				for (int dy = -reach; dy <= reach; dy++) {
					for (int dx = -reach; dx <= reach; dx++) {
						const uint32_t d = dx == 0 && dy == 0 ? UINT32_MAX : merge_apart(first, x, y, this, x + cx + dx, y + cy + dy);

						if (d != UINT32_MAX && (best == UINT32_MAX || d + (bx == cx && by == cy ? doubt : 0) < best)) {
							best = d;
							bx = cx + dx;
							by = cy + dy;
						}
					}
				}
				places[j * w + i] = (struct merge_place){ (int16_t)bx, (int16_t)by };
			}
		}
		if (l != 0) {
			memcpy(above, places, sizeof(*above) * (size_t)w * h);
			above_w = w;
			above_h = h;
		}
	}
}

/* ---- made one ----------------------------------------------------------------------------------------------- */

static inline int
merge_mirror(int at, int size)
{
	at = at < 0 ? -at : at;
	return at >= size ? 2 * (size - 1) - at : at;
}

/* 16x16 sites from an even place on, sorted by where in the cell they are, above black */
static void
merge_take(const struct merge_frame *a, int x, int y, float out[4][8][8])
{
	const struct hakios_camera_frame *f = a->f;
	const int w = (int)f->width, h = (int)f->height, black = (int)f->black;
	const bool inside = x >= 0 && y >= 0 && x + 16 <= w && y + 16 <= h;
	int line[20];

	for (int l = 0; l < 16; l++) {
		const uint8_t *from = a->raw + (size_t)(inside ? y + l : merge_mirror(y + l, h)) * f->stride;
		float *restrict even = out[(l & 1) * 2][l >> 1], *restrict odd = out[(l & 1) * 2 + 1][l >> 1];
		const int *p = line;

		if (inside) {
			const uint8_t *g = from + (x >> 2) * 5;
			const int groups = (x & 2) ? 5 : 4;

			for (int k = 0; k < groups; k++, g += 5) {
				line[4 * k] = (g[0] << 2 | (g[4] & 3)) - black;
				line[4 * k + 1] = (g[1] << 2 | (g[4] >> 2 & 3)) - black;
				line[4 * k + 2] = (g[2] << 2 | (g[4] >> 4 & 3)) - black;
				line[4 * k + 3] = (g[3] << 2 | (g[4] >> 6)) - black;
			}
			p += x & 2;
		} else {
			for (int k = 0; k < 16; k++) {
				const int at = merge_mirror(x + k, w);
				const uint8_t *g = from + (at >> 2) * 5;

				line[k] = (g[at & 3] << 2 | (g[4] >> (2 * (at & 3)) & 3)) - black;
			}
		}
		for (int k = 0; k < 8; k++) {
			even[k] = (float)p[2 * k] * a->times;
			odd[k] = (float)p[2 * k + 1] * a->times;
		}
	}
}

/*
 * Into sums of cosines, and back. A line of eight floats is added and multiplied at once, eight columns side by side, and the 8x8 turned
 * on its side in between (round 153: with a sum along the line the processor did one number at a time, and that was most of a
 * photograph's time). A cosine and its mirror are made together: of eight places the sums and the differences of each pair.
 * The sums of cosines come out on their side, [across][down], and merge_back() takes them so.
 */
typedef float merge_line __attribute__((ext_vector_type(8)));

static inline void
merge_turn(merge_line a[8])
{
	merge_line b[8], c[8];

	for (int i = 0; i < 4; i++) {
		b[2 * i] = __builtin_shufflevector(a[i], a[i + 4], 0, 8, 1, 9, 2, 10, 3, 11);
		b[2 * i + 1] = __builtin_shufflevector(a[i], a[i + 4], 4, 12, 5, 13, 6, 14, 7, 15);
	}
	for (int i = 0; i < 4; i++) {
		c[2 * i] = __builtin_shufflevector(b[i], b[i + 4], 0, 8, 1, 9, 2, 10, 3, 11);
		c[2 * i + 1] = __builtin_shufflevector(b[i], b[i + 4], 4, 12, 5, 13, 6, 14, 7, 15);
	}
	for (int i = 0; i < 4; i++) {
		a[2 * i] = __builtin_shufflevector(c[i], c[i + 4], 0, 8, 1, 9, 2, 10, 3, 11);
		a[2 * i + 1] = __builtin_shufflevector(c[i], c[i + 4], 4, 12, 5, 13, 6, 14, 7, 15);
	}
}

static inline void
merge_down(merge_line a[8])
{
	const merge_line s0 = a[0] + a[7], s1 = a[1] + a[6], s2 = a[2] + a[5], s3 = a[3] + a[4];
	const merge_line d0 = a[0] - a[7], d1 = a[1] - a[6], d2 = a[2] - a[5], d3 = a[3] - a[4];
	const merge_line e0 = s0 + s3, e1 = s1 + s2, e2 = s0 - s3, e3 = s1 - s2;

	a[0] = merge_cosine[0][0] * (e0 + e1);
	a[4] = merge_cosine[4][0] * (e0 - e1);
	a[2] = merge_cosine[2][0] * e2 + merge_cosine[2][1] * e3;
	a[6] = merge_cosine[6][0] * e2 + merge_cosine[6][1] * e3;
	for (int k = 1; k < 8; k += 2) {
		a[k] = merge_cosine[k][0] * d0 + merge_cosine[k][1] * d1 + merge_cosine[k][2] * d2 + merge_cosine[k][3] * d3;
	}
}

static inline void
merge_up(merge_line a[8])
{
	const merge_line e0 = merge_cosine[0][0] * (a[0] + a[4]), e1 = merge_cosine[0][0] * (a[0] - a[4]);
	const merge_line e2 = merge_cosine[2][0] * a[2] + merge_cosine[6][0] * a[6], e3 = merge_cosine[2][1] * a[2] + merge_cosine[6][1] * a[6];
	const merge_line s[4] = { e0 + e2, e1 + e3, e1 - e3, e0 - e2 };
	merge_line d[4];

	for (int n = 0; n < 4; n++) {
		d[n] = merge_cosine[1][n] * a[1] + merge_cosine[3][n] * a[3] + merge_cosine[5][n] * a[5] + merge_cosine[7][n] * a[7];
	}
	for (int n = 0; n < 4; n++) {
		a[n] = s[n] + d[n];
		a[7 - n] = s[n] - d[n];
	}
}

static inline void
merge_apply(const float in[8][8], float out[8][8])
{
	merge_line a[8];

	memcpy(a, in, sizeof(a));
	merge_down(a);
	merge_turn(a);
	merge_down(a);
	memcpy(out, a, sizeof(a));
}

static inline void
merge_back(const float in[8][8], float out[8][8])
{
	merge_line a[8];

	memcpy(a, in, sizeof(a));
	merge_up(a);
	merge_turn(a);
	merge_up(a);
	memcpy(out, a, sizeof(a));
}

static inline struct merge_place
merge_where(const struct merge *m, const struct merge_frame *a, int x, int y)
{
	int i = (x + MERGE_STEP) / 2 / MERGE_SIDE, j = (y + MERGE_STEP) / 2 / MERGE_SIDE;

	i = i < 0 ? 0 : i >= m->tiles_w ? m->tiles_w - 1 : i;
	j = j < 0 ? 0 : j >= m->tiles_h ? m->tiles_h - 1 : j;
	return a->place[j * m->tiles_w + i];
}

static float
merge_mean(const float t[8][8])
{
	float sum = 0;

	for (int y = 0; y < 8; y++) {
		for (int x = 0; x < 8; x++) {
			sum += t[y][x];
		}
	}
	return sum / 64;
}

/* one tile, `x`, `y` its first site: the first frame's, less what the others say was noise; the noise's square left over one's */
static float
merge_tile(const struct merge *m, int x, int y, float tile[4][8][8])
{
	float other[4][8][8], off[4][8][8] = { 0 }, noise[4], kept = 1, left = 0;

	merge_take(&m->frame[0], x, y, tile);
	for (int c = 0; c < 4; c++) {
		noise[c] = m->noise * merge_noise(merge_mean(tile[c]), m->frame[0].grain);
	}
	for (unsigned z = 1; z < m->frames; z++) {
		const struct merge_place p = merge_where(m, &m->frame[z], x, y);
		float own = 0;

		merge_take(&m->frame[z], x + 2 * p.x, y + 2 * p.y, other);
		for (int c = 0; c < 4; c++) {
			const float room = MERGE_TRUST * noise[c] * (0.5f + 0.5f * m->frame[z].times);
			float apart[8][8], in[8][8];

			for (int j = 0; j < 8; j++) {
				for (int i = 0; i < 8; i++) {
					in[j][i] = tile[c][j][i] - other[c][j][i];
				}
			}
			merge_apply(in, apart);
			for (int j = 0; j < 8; j++) {
				for (int i = 0; i < 8; i++) {
					const float share = room / (apart[j][i] * apart[j][i] + room);

					off[c][j][i] += share * apart[j][i];
					own += share;
				}
			}
		}
		own /= 256;
		kept -= own / (float)m->frames;
		left += own * own * m->frame[z].times;
	}
	for (int c = 0; c < 4; c++) {
		float less[8][8];

		merge_back(off[c], less);
		for (int j = 0; j < 8; j++) {
			for (int i = 0; i < 8; i++) {
				tile[c][j][i] -= less[j][i] / (float)m->frames;
			}
		}
	}
	return kept * kept + left / (float)(m->frames * m->frames);
}

/* a cell's brightest site, and how surely it is one of the lights rather than what is before them */
static float
merge_top(float tile[4][8][8], int j, int i)
{
	float top = tile[0][j][i];

	for (int c = 1; c < 4; c++) {
		top = tile[c][j][i] > top ? tile[c][j][i] : top;
	}
	return top;
}

static float
merge_lit(float top)
{
	const float v = (top / WHITE - 0.55f) / 0.2f;

	return v < 0 ? 0 : v > 1 ? 1 : v;
}

/*
 * Where the others are near white it is the darker frame's, as bright as they are. The sites of such a cell that are far from
 * white were seen well by the others, and stay: at an edge that one, laid by whole cells, may be a site off. Where it has a cell
 * much darker, that is such an edge, and the brightest cell beside it is taken; or something was there that has moved: nobody
 * knows what is behind it, and all four of its sites are as white as white gets (left as it is, or one by one, it would be pink
 * or green beside what is brighter).
 */
static void
merge_lights(const struct merge *m, int x, int y, float tile[4][8][8])
{
	const struct merge_frame *a = &m->frame[m->frames];
	const struct merge_place p = merge_where(m, a, x, y);
	const float white = a->times * WHITE;
	float other[4][8][8], share[8][8], lit[8][8], most = 0;

	for (int j = 0; j < 8; j++) {
		for (int i = 0; i < 8; i++) {
			const float v = (merge_top(tile, j, i) / WHITE - 0.8f) / 0.14f;

			share[j][i] = v < 0 ? 0 : v > 1 ? 1 : v;
			most = v > most ? v : most;
		}
	}
	if (most <= 0) {
		return;
	}
	merge_take(a, x + 2 * p.x, y + 2 * p.y, other);
	for (int j = 0; j < 8; j++) {
		for (int i = 0; i < 8; i++) {
			lit[j][i] = merge_lit(merge_top(other, j, i));
		}
	}
	for (int j = 0; j < 8; j++) {
		for (int i = 0; i < 8; i++) {
			const float here = lit[j][i];
			int bj = j, bi = i;

			if (share[j][i] <= 0) {
				continue;
			}
			for (int v = j > 0 ? j - 1 : 0; here < 1 && v <= j + 1 && v < 8; v++) {
				for (int h = i > 0 ? i - 1 : 0; h <= i + 1 && h < 8; h++) {
					if (lit[v][h] > lit[bj][bi]) {
						bj = v;
						bi = h;
					}
				}
			}
			for (int c = 0; c < 4; c++) {
				const float had = tile[c][j][i], v = (had / WHITE - 0.4f) / 0.4f, full = v < 0 ? 0 : v > 1 ? 1 : v;
				const float beside = (1 - here) * lit[bj][bi], unknown = 1 - here - beside;

				tile[c][j][i] += share[j][i] * (full * here * (other[c][j][i] - had) + full * beside * (other[c][bj][bi] - had) + unknown * (white - had));
			}
		}
	}
}

static void
merge_piece(void *context, size_t piece)
{
	struct merge *m = context;
	struct isp_merged *o = m->out;
	const int rows = (o->tiles_h - 1 + m->pieces - 1) / m->pieces, from = (int)piece * rows;
	const int to = from + rows < o->tiles_h - 1 ? from + rows : o->tiles_h - 1;
	const int a = from * MERGE_STEP, b = to * MERGE_STEP < o->height ? to * MERGE_STEP : o->height;
	float tile[4][8][8];

	if (from >= to) {
		return;
	}
	memset(o->mosaic + (size_t)a * o->width, 0, sizeof(float) * (size_t)(b - a) * o->width);
	for (int j = from; j <= to; j++) {
		for (int i = 0; i < o->tiles_w; i++) {
			const int x = (i - 1) * MERGE_STEP, y = (j - 1) * MERGE_STEP;
			const float left = merge_tile(m, x, y, tile);

			if (m->dark) {
				merge_lights(m, x, y, tile);
			}

			/* (a row of tiles that two pieces need is made by both) */
			if (j < to || to == o->tiles_h - 1) {
				o->less[j * o->tiles_w + i] = left * m->noise;
			}
			for (int l = y < a ? a - y : 0; l < 16 && y + l < b; l++) {
				float *line = o->mosaic + (size_t)(y + l) * o->width;
				const float down = merge_share[l >> 1];

				for (int k = x < 0 ? -x : 0; k < 16 && x + k < o->width; k++) {
					line[x + k] += down * merge_share[k >> 1] * tile[(l & 1) * 2 + (k & 1)][l >> 1][k >> 1];
				}
			}
		}
	}
}

/*
 * The noise as it is: what the first and the next frame differ in, tile by tile, in the cosines that go up and down quickest,
 * which few things in a picture do. Of many tiles the ones with little: where nothing moved.
 */
static float
merge_measured(const struct merge *m)
{
	enum { ACROSS = 24, DOWN = 18 };
	const struct merge_frame *a = &m->frame[0], *b = &m->frame[1];
	const int w = (int)a->f->width, h = (int)a->f->height;
	float found[ACROSS * DOWN];
	int n = 0;

	for (int j = 0; j < DOWN; j++) {
		for (int i = 0; i < ACROSS; i++) {
			const int x = (int)((int64_t)(w - 16) * (2 * i + 1) / (2 * ACROSS)) & ~1, y = (int)((int64_t)(h - 16) * (2 * j + 1) / (2 * DOWN)) & ~1;
			const struct merge_place p = merge_where(m, b, x, y);
			float one[4][8][8], two[4][8][8], in[8][8], apart[8][8], sum = 0;

			merge_take(a, x, y, one);
			merge_take(b, x + 2 * p.x, y + 2 * p.y, two);
			for (int k = 0; k < 64; k++) {
				in[k / 8][k % 8] = one[1][k / 8][k % 8] - two[1][k / 8][k % 8];
			}
			merge_apply(in, apart);
			for (int v = 3; v < 8; v++) {
				for (int u = 10 - v; u < 8; u++) {
					sum += apart[v][u] * apart[v][u];
				}
			}
			const float level = merge_mean(one[1]);

			if (level < 850) {
				const float part = sum / 15 / (merge_noise(level, a->grain) * (1 + b->times));
				int at = n++;

				for (; at > 0 && found[at - 1] > part; at--) {
					found[at] = found[at - 1];
				}
				found[at] = part;
			}
		}
	}
	if (n < 40) {
		return 1;
	}
	/* (three tenths of the way up, such a sum of fifteen squares is at 0.8 of its mean) */
	const float noise = found[n * 3 / 10] / 0.8f;

	return noise < 0.25f ? 0.25f : noise > 4 ? 4 : noise;
}

static float
merge_light(const struct hakios_camera_frame *f)
{
	return (float)f->exposure_lines * (f->gain_unity ? (float)f->gain / f->gain_unity : 1);
}

void
isp_merged_free(struct isp_merged *merged)
{
	free(merged);
}

struct isp_merged *
isp_merge(const struct hakios_camera_frame *const *f, const uint8_t *const *raw, unsigned frames, const struct hakios_camera_frame *dark,
    const uint8_t *dark_raw, isp_apply *run, unsigned *first)
{
	struct merge m = { .noise = 1 };
	const struct hakios_camera_frame *n = f[0];
	unsigned index[ISP_MERGE_MOST];
	size_t cells = 0, tiles;

	*first = 0;
	if (n->width < 64 || n->height < 64 || (n->width & 7) != 0 || (n->height & 1) != 0 || merge_light(n) <= 0) {
		return NULL;
	}
	for (unsigned i = 0; i < frames && m.frames < ISP_MERGE_MOST; i++) {
		const float times = merge_light(f[i]) > 0 ? merge_light(n) / merge_light(f[i]) : 0;

		if (f[i]->width != n->width || f[i]->height != n->height || f[i]->stride != n->stride || f[i]->sensor != n->sensor || f[i]->aperture != n->aperture ||
		    f[i]->bayer != n->bayer || f[i]->black != n->black || times > MERGE_LIGHT || times * MERGE_LIGHT < 1) {
			continue;
		}
		index[m.frames] = i;
		m.frame[m.frames++] = (struct merge_frame){ .f = f[i], .raw = raw[i], .times = times, .grain = still_grain(f[i]) };
	}
	if (m.frames < 2) {
		return NULL;
	}
	if (dark != NULL && dark_raw != NULL && merge_light(dark) > 0 && dark->width == n->width && dark->height == n->height && dark->stride == n->stride &&
	    dark->sensor == n->sensor && dark->bayer == n->bayer && dark->black == n->black && dark->aperture == n->aperture) {
		const float times = merge_light(n) / merge_light(dark);

		m.dark = times > MERGE_LIGHT && times <= 16;
		m.frame[m.frames] = (struct merge_frame){ .f = dark, .raw = dark_raw, .times = times };
	}
	const unsigned count = m.frames + m.dark;

	for (int w = (int)n->width / 2, h = (int)n->height / 2; m.levels < MERGE_LEVELS && w >= 2 * MERGE_SIDE && h >= 2 * MERGE_SIDE; w /= 2, h /= 2) {
		cells += (size_t)w * h;
		m.levels++;
	}
	if (m.levels == 0) {
		return NULL;
	}
	m.tiles_w = merge_tiles((int)n->width / 2);
	m.tiles_h = merge_tiles((int)n->height / 2);
	tiles = (size_t)m.tiles_w * m.tiles_h;
	m.memory = malloc(count * (cells * sizeof(uint16_t) + 2 * tiles * sizeof(struct merge_place)));

	const int out_w = ((int)n->width + MERGE_STEP - 1) / MERGE_STEP + 1, out_h = ((int)n->height + MERGE_STEP - 1) / MERGE_STEP + 1;

	m.out = malloc(sizeof(*m.out) + sizeof(float) * ((size_t)n->width * n->height + (size_t)out_w * out_h));
	if (m.memory == NULL || m.out == NULL) {
		free(m.memory);
		free(m.out);
		return NULL;
	}
	*m.out = (struct isp_merged){ .width = (int)n->width, .height = (int)n->height, .tiles_w = out_w, .tiles_h = out_h,
	    .times = m.dark ? m.frame[m.frames].times : 1 };
	m.out->mosaic = (float *)(void *)(m.out + 1);
	m.out->less = m.out->mosaic + (size_t)n->width * n->height;
	for (unsigned i = 0; i < count; i++) {
		struct merge_frame *a = &m.frame[i];
		struct merge_place *places = (struct merge_place *)(void *)m.memory;
		uint16_t *p = (uint16_t *)(void *)(places + 2 * tiles * count) + cells * i;

		a->place = places + 2 * tiles * i;
		for (unsigned l = 0; l < m.levels; l++) {
			a->level[l] = (struct merge_level){ (int)n->width / 2 >> l, (int)n->height / 2 >> l, p };
			p += (size_t)a->level[l].w * a->level[l].h;
		}
	}
	run(count, &m, merge_levels);

	/* the sharpest of the newest three (of the same exposure as the newest, whose tone curve it gets), if it is so by a little */
	unsigned best = 0;

	for (unsigned i = 1; i < m.frames && i < 3; i++) {
		if (m.frame[i].times == 1 && m.frame[i].sharp > m.frame[best].sharp + m.frame[best].sharp / 25) {
			best = i;
		}
	}
	const struct merge_frame chosen = m.frame[best];

	m.frame[best] = m.frame[0];
	m.frame[0] = chosen;
	*first = index[best];

	uint64_t level = 0;
	const struct merge_level *top = &m.frame[0].level[m.levels - 1];

	for (int i = 0; i < top->w * top->h; i++) {
		level += top->p[i];
	}
	m.sigma = 2 * __builtin_sqrtf(merge_noise((float)(level / (uint64_t)(top->w * top->h)) / 4 - n->black, m.frame[0].grain));
	run(count, &m, merge_lay);
	m.noise = merge_measured(&m);
	m.pieces = out_h / 16 > MERGE_PIECES ? out_h / 16 : MERGE_PIECES;
	run((size_t)m.pieces, &m, merge_piece);

	double sum = 0;

	for (int i = 0; i < out_w * out_h; i++) {
		sum += m.out->less[i];
	}
	m.out->mean = (float)(sum / (out_w * out_h));
	m.out->noise = m.noise;
	m.out->frames = m.frames;
	for (unsigned i = 1; i < m.frames; i++) {
		const struct merge_place p = m.frame[i].place[(m.tiles_h / 2) * m.tiles_w + m.tiles_w / 2];
		const int far = 2 * (p.x * p.x > p.y * p.y ? p.x < 0 ? -p.x : p.x : p.y < 0 ? -p.y : p.y);

		m.out->moved = far > m.out->moved ? far : m.out->moved;
	}
	free(m.memory);
	return m.out;
}
#endif
