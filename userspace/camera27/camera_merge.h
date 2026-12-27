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
 *      What is left of each cosine is then held against the noise that is left in it, all four colours' together, and kept by as
 *      much as it is more (round 154);
 *   3. how much noise is left is written down for each tile, and camera_still.h takes only that much off.
 *
 *   4. (round 152) where all of them are white, a frame taken for it with a quarter of the light, laid over them in the same way,
 *      says what is there: the sky over a street, a lamp in a room. The picture's white is then that much further up.
 *
 * How much noise there is, is reckoned (still_grain()) and then measured, level by level: merge_measured().
 *
 * Round 158: the work is cut finer. Four of the phone's eight processors are slow ones, and a photograph waited for what they had begun
 * last: a frame's coarse pictures (100 ms of theirs), where its tiles are (as much), 16 rows of tiles (200). Now each does four rows and
 * goes on with the next four, if nobody has them, where it is: a row that two would have made is made once. And a line is made black just before it is
 * written, not a hundred of them, which then are not in the processor's memory any more. The same bytes, however it is cut.
 */
#ifndef CAMERA_MERGE_H
#define CAMERA_MERGE_H

#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#define MERGE_LEVELS    4               /* cells, and halves of them each way */
#define MERGE_SIDE      16              /* a tile of them that is laid over */
#define MERGE_STEP      8               /* sites between the tiles that are merged */
#define MERGE_TRUST     24.0f           /* a difference of so many times one frame's noise counts half */
#define MERGE_CALM      2.0f            /* what is left and is so many times as much as noise alone would make is half kept ... */
#define MERGE_QUICK     1.0f            /* ... and for the quickest cosines so much more */
#define MERGE_LIGHT     1.6f            /* frames whose exposures are further apart are not merged */
#define MERGE_BANDS     8               /* a frame's coarse pictures, and where its tiles are, in so many pieces */
#define MERGE_ROWS      4               /* rows of tiles that are taken at a time */
#define PHOTO_WORKERS   8               /* as many as the phone has processors */

/*
 * A photograph's work in chunks, down the picture. Each worker takes one, then those after it, and when somebody has those, some that nobody
 * is near. photo_take(): it is this one's. photo_next(): the longest stretch that nobody has, from its middle on (whose is before it goes
 * on towards there), a short one from its beginning; UINT32_MAX: there is none.
 */
static bool
photo_take(uint8_t *taken, uint32_t chunks, uint32_t chunk)
{
	return chunk < chunks && !__atomic_exchange_n(&taken[chunk], 1, __ATOMIC_RELAXED);
}

static uint32_t
photo_next(uint8_t *taken, uint32_t chunks)
{
	for (;;) {
		uint32_t best = 0, at = 0;

		for (uint32_t i = 0, free_ones = 0; i <= chunks; i++) {
			if (i < chunks && !__atomic_load_n(&taken[i], __ATOMIC_RELAXED)) {
				free_ones++;
				continue;
			}
			if (free_ones > best) {
				best = free_ones;
				at = i - free_ones;
			}
			free_ones = 0;
		}
		if (best == 0) {
			return UINT32_MAX;
		}
		at += best > 3 ? best / 2 : 0;
		if (photo_take(taken, chunks, at)) {
			return at;
		}
	}
}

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
struct merge_lean;
struct merge_frame {
	const struct hakios_camera_frame *f;
	const uint8_t *raw;
	float times;                    /* what makes it as bright as the first */
	struct still_grain grain;       /* its sites' noise */
	struct merge_level level[MERGE_LEVELS];
	struct merge_place *place;      /* where the first's tiles of the finest level are on it; after them, the level's above */
	struct merge_lean *lean;        /* ... and to a part of a cell, as each tile sees it; and in the end, in sites */
	float *moved;
	uint64_t steps[MERGE_BANDS];    /* from each cell to the next, all together: */
	uint32_t sharp;
};
struct merge_way;
struct merge {
	struct merge_frame frame[ISP_MERGE_MOST + 1];   /* the darker one after the others */
	const struct merge_way *way;    /* of each but the first, the whole picture's */
	bool dark;
	unsigned frames, levels;
	uint8_t *taken;                 /* which rows somebody has: photo_take() */
	uint32_t chunks;
	int tiles_w, tiles_h;           /* of the finest level */
	float sigma;                    /* the noise of a cell's four sites together, at the picture's mean */
	struct still_grain grain;       /* one frame's noise, as it was measured */
	float noise;                    /* its square over the reckoned one's, at a middling level */
	struct isp_merged *out;
	uint16_t *memory;
};

/* the expected square of a site's noise, a level `v` above black */
static inline float
merge_noise(float v, struct still_grain grain)
{
	return (v > 0 ? v : 0) * grain.per + grain.reading;
}

/*
 * Eight numbers added or multiplied at once. (Round 155: what was still done one by one -- the sites taken out of their bytes, the
 * tiles put together, a tile's mean, how much of it is lit -- was two thirds of a photograph's time.)
 */
typedef float merge_line __attribute__((ext_vector_type(8)));
typedef int32_t merge_whole __attribute__((ext_vector_type(8)));
typedef int16_t merge_eight __attribute__((ext_vector_type(8)));
typedef int16_t merge_sites __attribute__((ext_vector_type(16)));
typedef uint8_t merge_bytes __attribute__((ext_vector_type(16)));

/* 16 sites of a line, from the first of a group of four (five bytes: four sites' upper eight bits, then the lower two of each) or from its third on */
static inline merge_sites
merge_unpack(const uint8_t *g, bool third)
{
	merge_bytes a, b, upper, lower;

	memcpy(&a, g, 16);
	memcpy(&b, g + (third ? 9 : 4), 16);
	if (third) {
		const merge_bytes by = { 4, 6, 0, 2, 4, 6, 0, 2, 4, 6, 0, 2, 4, 6, 0, 2 };

		upper = __builtin_shufflevector(a, b, 2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 15, 23, 24, 25, 27, 28);
		lower = __builtin_shufflevector(a, b, 4, 4, 9, 9, 9, 9, 14, 14, 14, 14, 26, 26, 26, 26, 31, 31) >> by;
	} else {
		const merge_bytes by = { 0, 2, 4, 6, 0, 2, 4, 6, 0, 2, 4, 6, 0, 2, 4, 6 };

		upper = __builtin_shufflevector(a, b, 0, 1, 2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 15, 28, 29, 30);
		lower = __builtin_shufflevector(a, b, 4, 4, 4, 4, 9, 9, 9, 9, 14, 14, 14, 14, 31, 31, 31, 31) >> by;
	}
	return __builtin_convertvector(upper, merge_sites) << 2 | __builtin_convertvector(lower & 3, merge_sites);
}

/* ---- laid over each other --------------------------------------------------------------------------------- */

/* the lines of level `l' in a band: of the coarsest as many as there are, of the others what those are made of */
static inline int
merge_band(const struct merge *m, const struct merge_frame *a, unsigned l, size_t band)
{
	const int coarsest = a->level[m->levels - 1].h;

	return band >= MERGE_BANDS ? a->level[l].h : (int)(band * (size_t)coarsest / MERGE_BANDS) << (m->levels - 1 - l);
}

/* a band of a frame's cells, each the sum of its four sites, as bright as the first's; then each level the mean of the one before */
static void
merge_levels(void *context, size_t which)
{
	struct merge *m = context;
	struct merge_frame *a = &m->frame[which / MERGE_BANDS];
	const size_t band = which % MERGE_BANDS;
	const struct hakios_camera_frame *f = a->f;
	const int black = 4 * (int)f->black, w = a->level[0].w;
	/* (each site no brighter than the first's can be: a darker frame has more there, and would be laid elsewhere for it) */
	const int cut = m->dark && which / MERGE_BANDS == m->frames ? (int)f->black + (int)(WHITE / a->times) : 1023;
	const merge_sites most = (merge_sites){ 0 } + (int16_t)cut;

	for (int y = merge_band(m, a, 0, band); y < merge_band(m, a, 0, band + 1); y++) {
		const uint8_t *restrict u = a->raw + (size_t)(2 * y) * f->stride;
		uint16_t *restrict o = a->level[0].p + (size_t)y * w;

		/* (sixteen sites at once; a line has eights of them, so the last may be some that are done already) */
		for (int x = 0; x < 2 * w; x += 16) {
			x = x > 2 * w - 16 ? 2 * w - 16 : x;
			merge_sites p = merge_unpack(u + x / 4 * 5, false), q = merge_unpack(u + f->stride + x / 4 * 5, false);

			p = (p & (p < most)) | (most & ~(p < most));
			q = (q & (q < most)) | (most & ~(q < most));
			p += q;
			const merge_eight cells = __builtin_shufflevector(p, p, 0, 2, 4, 6, 8, 10, 12, 14) + __builtin_shufflevector(p, p, 1, 3, 5, 7, 9, 11, 13, 15);

			memcpy(o + x / 2, &cells, sizeof(cells));
		}
		if (a->times != 1) {
			for (int x = 0; x < w; x++) {
				const float v = (float)(o[x] - black) * a->times + (float)black;

				o[x] = (uint16_t)(v < 0 ? 0 : v + 0.5f);
			}
		}
	}
	for (unsigned l = 1; l < m->levels; l++) {
		const struct merge_level *from = &a->level[l - 1], *to = &a->level[l];

		for (int y = merge_band(m, a, l, band); y < merge_band(m, a, l, band + 1); y++) {
			const uint16_t *restrict u = from->p + (size_t)(2 * y) * from->w, *restrict d = u + from->w;
			uint16_t *restrict o = to->p + (size_t)y * to->w;

			for (int x = 0; x < to->w; x++) {
				o[x] = (uint16_t)((u[2 * x] + u[2 * x + 1] + d[2 * x] + d[2 * x + 1] + 2) >> 2);
			}
		}
	}
	/* (the noise is in all of them alike) */
	const unsigned second = m->levels > 1 ? 1 : 0;
	const struct merge_level *half = &a->level[second];

	a->steps[band] = 0;
	for (int y = merge_band(m, a, second, band); y < merge_band(m, a, second, band + 1); y++) {
		const uint16_t *restrict p = half->p + (size_t)y * half->w;
		uint32_t line = 0;

		for (int x = 0; x + 1 < half->w; x++) {
			line += (uint32_t)(p[x] > p[x + 1] ? p[x] - p[x + 1] : p[x + 1] - p[x]);
		}
		a->steps[band] += line;
	}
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

/* where the tiles of the first frame's level `l' are on this one, rows [from, to) of them: into `places', by those of the level above (or NULL) */
static void
merge_find(const struct merge *m, const struct merge_frame *a, unsigned l, int from, int to, struct merge_place *restrict places, const struct merge_place *restrict above)
{
	const struct merge_level *first = &m->frame[0].level[l], *this = &a->level[l];
	const int w = merge_tiles(first->w), reach = l + 1 == m->levels ? 4 : l == 0 ? 1 : 2;
	const int above_w = above != NULL ? merge_tiles(first[1].w) : 0, above_h = above != NULL ? merge_tiles(first[1].h) : 0;
	/* a place is changed for one that is better by more than the noise might make it */
	const uint32_t doubt = (uint32_t)(0.06f * MERGE_SIDE * MERGE_SIDE * m->sigma / (float)(1u << l));

	for (int j = from; j < to; j++) {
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
}

/* ... of all levels but the finest */
static void
merge_lay(void *context, size_t which)
{
	const struct merge *m = context;
	const struct merge_frame *a = &m->frame[which + 1];
	struct merge_place *places = a->place, *above = a->place + (size_t)m->tiles_w * m->tiles_h;

	for (unsigned l = m->levels; l-- > 1;) {
		const int w = merge_tiles(a->level[l].w), h = merge_tiles(a->level[l].h);

		merge_find(m, a, l, 0, h, places, l + 1 == m->levels ? NULL : above);
		memcpy(above, places, sizeof(*above) * (size_t)w * h);
	}
}

/* ... and a band of the finest */
static void
merge_lay_finest(void *context, size_t which)
{
	const struct merge *m = context;
	const struct merge_frame *a = &m->frame[which / MERGE_BANDS + 1];
	const int band = (int)(which % MERGE_BANDS);

	merge_find(m, a, 0, band * m->tiles_h / MERGE_BANDS, (band + 1) * m->tiles_h / MERGE_BANDS, a->place,
	    m->levels > 1 ? a->place + (size_t)m->tiles_w * m->tiles_h : NULL);
}

/* ---- made one ----------------------------------------------------------------------------------------------- */

static inline int
merge_mirror(int at, int size)
{
	at = at < 0 ? -at : at;
	return at >= size ? 2 * (size - 1) - at : at;
}

static inline merge_line
merge_load(const float from[8])
{
	merge_line a;

	memcpy(&a, from, sizeof(a));
	return a;
}

/* the greater of each two */
static inline merge_line
merge_more(merge_line a, merge_line b)
{
	const merge_whole more = a > b;

	return (merge_line)(((merge_whole)a & more) | ((merge_whole)b & ~more));
}

static inline float
merge_sum(merge_line a)
{
	return ((a[0] + a[4]) + (a[1] + a[5])) + ((a[2] + a[6]) + (a[3] + a[7]));
}

/* one over it, to a ten thousandth or better: these processors divide four numbers in ten steps or more, and there are three hundred such in a tile */
static inline merge_line
merge_one_over(merge_line a)
{
#if defined(__aarch64__)
	const float32x4_t lo = (float32x4_t)a.lo, hi = (float32x4_t)a.hi;
	const float32x4_t l = vrecpeq_f32(lo), h = vrecpeq_f32(hi);
	merge_line one;

	one.lo = (__typeof__(one.lo))vmulq_f32(l, vrecpsq_f32(lo, l));
	one.hi = (__typeof__(one.hi))vmulq_f32(h, vrecpsq_f32(hi, h));
	return one;
#else
	return 1 / a;
#endif
}

/* ---- to a part of a site (round 170) ------------------------------------------------------------------------ */

/*
 * merge_find() lays whole cells over each other, and that is enough to take noise off. For camera_super.h it has to be known where a site of
 * another frame is on the first one to a tenth of a site: the way of Lucas and Kanade (1981), from the place that is known already. How a tile's
 * cells change from one to the next says by how much it is off when the two are not alike; three times, each from where the last one led.
 */
struct merge_lean {
	float xx, xy, yy;               /* the slopes' squares, all of the tile's: how surely it is known, and in which direction */
	float x, y;                     /* cells */
};

typedef uint16_t merge_cells __attribute__((ext_vector_type(8)));

static inline merge_line
merge_level_at(const uint16_t *from)
{
	merge_cells v;

	memcpy(&v, from, sizeof(v));
	return __builtin_convertvector(v, merge_line);
}

/* between the second and the third of four, `t' of the way: Catmull and Rom's cubic */
static inline void
merge_cubic(float t, float w[4])
{
	w[0] = ((-0.5f * t + 1) * t - 0.5f) * t;
	w[1] = (1.5f * t - 2.5f) * t * t + 1;
	w[2] = ((-1.5f * t + 2) * t + 0.5f) * t;
	w[3] = (0.5f * t - 0.5f) * t * t;
}

/*
 * How the whole picture lies on another frame: moved, and a little turned or slanted with every tile further on. By least squares, those that are far
 * from what the others say counting less each time: who walks through has his own way, and of stripes one looks like the next.
 */
struct merge_way {
	float x[3], y[3];               /* cells: in the first tile, and more for each tile across, and down */
};

static inline void
merge_way_at(const struct merge_way *g, int i, int j, float to[2])
{
	to[0] = g->x[0] + g->x[1] * (float)i + g->x[2] * (float)j;
	to[1] = g->y[0] + g->y[1] * (float)i + g->y[2] * (float)j;
}

static struct merge_way
merge_way(const struct merge *m, const struct merge_frame *a)
{
	const int w = m->tiles_w, h = m->tiles_h;
	const float calm = 512 * m->sigma * m->sigma;
	struct merge_way g = { { 0 }, { 0 } };
	uint32_t across[129] = { 0 }, down[129] = { 0 }, all = 0;

	/* to begin with, the place in the middle of all */
	for (int i = 0; i < w * h; i++) {
		const struct merge_place p = a->place[i];

		across[p.x < -64 ? 0 : p.x > 64 ? 128 : p.x + 64]++;
		down[p.y < -64 ? 0 : p.y > 64 ? 128 : p.y + 64]++;
	}
	for (int i = 0; i < 129 && all < (uint32_t)(w * h) / 2; g.x[0] = (float)(i++ - 64)) {
		all += across[i];
	}
	all = 0;
	for (int i = 0; i < 129 && all < (uint32_t)(w * h) / 2; g.y[0] = (float)(i++ - 64)) {
		all += down[i];
	}
	for (int round = 0; round < 6; round++) {
		double n[6] = { 1e-3, 0, 0, 1e-1, 0, 1e-1 }, u[3] = { 0 }, v[3] = { 0 };         /* 1, i, j, ii, ij, jj; (a turn that nothing speaks for is none) */
		const float room = round < 3 ? 0.25f : 1.5f;

		for (int j = 0; j < h; j++) {
			for (int i = 0; i < w; i++) {
				const struct merge_lean *t = &a->lean[j * w + i];
				const float slopes = t->xx < t->yy ? t->xx : t->yy;     /* (known in both directions) */
				float is[2];

				if (slopes < calm) {
					continue;
				}
				merge_way_at(&g, i, j, is);
				const float dx = t->x - is[0], dy = t->y - is[1], far = (dx * dx + dy * dy) * room, k = 1 / ((1 + far) * (1 + far));
				const double at[3] = { 1, i, j };

				n[0] += k;
				n[1] += k * at[1];
				n[2] += k * at[2];
				n[3] += k * at[1] * at[1];
				n[4] += k * at[1] * at[2];
				n[5] += k * at[2] * at[2];
				for (int q = 0; q < 3; q++) {
					u[q] += k * at[q] * dx;
					v[q] += k * at[q] * dy;
				}
			}
		}
		/* three by three, by its own cofactors */
		const double c0 = n[3] * n[5] - n[4] * n[4], c1 = n[2] * n[4] - n[1] * n[5], c2 = n[1] * n[4] - n[2] * n[3];
		const double c3 = n[0] * n[5] - n[2] * n[2], c4 = n[1] * n[2] - n[0] * n[4], c5 = n[0] * n[3] - n[1] * n[1];
		const double whole = n[0] * c0 + n[1] * c1 + n[2] * c2;

		if (n[0] < 6 || whole <= 0) {
			break;
		}
		const double inverse[3][3] = { { c0, c1, c2 }, { c1, c3, c4 }, { c2, c4, c5 } };

		for (int q = 0; q < 3; q++) {
			g.x[q] += (float)((inverse[q][0] * u[0] + inverse[q][1] * u[1] + inverse[q][2] * u[2]) / whole);
			g.y[q] += (float)((inverse[q][0] * v[0] + inverse[q][1] * v[1] + inverse[q][2] * v[2]) / whole);
		}
	}
	return g;
}

static void
merge_fine(void *context, size_t which)
{
	const struct merge *m = context;
	const struct merge_frame *a = &m->frame[which / MERGE_BANDS + 1];
	const int band = (int)(which % MERGE_BANDS);
	const struct merge_level *first = &m->frame[0].level[0], *this = &a->level[0];
	const float still = 32 * m->sigma * m->sigma;
	const uint32_t doubt = (uint32_t)(0.25f * MERGE_SIDE * MERGE_SIDE * m->sigma);

	for (int j = band * m->tiles_h / MERGE_BANDS; j < (band + 1) * m->tiles_h / MERGE_BANDS; j++) {
		for (int i = 0; i < m->tiles_w; i++) {
			const int x = i * MERGE_SIDE < first->w - MERGE_SIDE ? i * MERGE_SIDE : first->w - MERGE_SIDE;
			const int y = j * MERGE_SIDE < first->h - MERGE_SIDE ? j * MERGE_SIDE : first->h - MERGE_SIDE;
			struct merge_place p = a->place[j * m->tiles_w + i];
			struct merge_lean *o = &a->lean[j * m->tiles_w + i];
			merge_line is[16][2], sx[16][2], sy[16][2], xx = { 0 }, xy = { 0 }, yy = { 0 };
			float dx = 0, dy = 0;
			bool good = true;

			if (m->way != NULL) {
				/* the second time: of a tile that lies elsewhere than the picture, is it as much like what is where the picture lies? */
				float to[2];

				merge_way_at(&m->way[which / MERGE_BANDS], i, j, to);
				const float ox = o->x - to[0], oy = o->y - to[1];
				const struct merge_place g = { (int16_t)((int)(to[0] + 1024.5f) - 1024), (int16_t)((int)(to[1] + 1024.5f) - 1024) };

				if (ox * ox + oy * oy < 0.25f) {
					continue;
				}
				const uint32_t is_ = merge_apart(first, x, y, this, x + p.x, y + p.y), as = merge_apart(first, x, y, this, x + g.x, y + g.y);

				if (as == UINT32_MAX || as > is_ + is_ / 2 + doubt) {
					continue;
				}
				p = g;
			}
			*o = (struct merge_lean){ .x = p.x, .y = p.y };
			/* (at the picture's rim there is nothing beside it to tell a slope by) */
			if (x < 1 || y < 1 || x + MERGE_SIDE + 1 > first->w || y + MERGE_SIDE + 1 > first->h) {
				continue;
			}
			for (int l = 0; l < MERGE_SIDE; l++) {
				const uint16_t *restrict at = first->p + (size_t)(y + l) * first->w + x;

				for (int k = 0; k < 2; k++) {
					const uint16_t *restrict q = at + 8 * k;

					is[l][k] = merge_level_at(q);
					sx[l][k] = 0.5f * (merge_level_at(q + 1) - merge_level_at(q - 1));
					sy[l][k] = 0.5f * (merge_level_at(q + first->w) - merge_level_at(q - first->w));
					xx += sx[l][k] * sx[l][k];
					xy += sx[l][k] * sy[l][k];
					yy += sy[l][k] * sy[l][k];
				}
			}
			o->xx = merge_sum(xx);
			o->xy = merge_sum(xy);
			o->yy = merge_sum(yy);

			/* (of a bare wall nothing can be learnt) */
			if (o->xx + o->yy < 16 * still) {
				continue;
			}

			const float a_ = o->xx + still, d_ = o->yy + still, over = 1 / (a_ * d_ - o->xy * o->xy);

			for (int round = 0; round < 3 && good; round++) {
				const int wx = (int)(dx + 8) - 8, wy = (int)(dy + 8) - 8, bx = x + p.x + wx - 1, by = y + p.y + wy - 1;
				float across[4], down[4];
				merge_line ex = { 0 }, ey = { 0 }, line[MERGE_SIDE + 3][2];

				if (bx < 0 || by < 0 || bx + MERGE_SIDE + 3 > this->w || by + MERGE_SIDE + 3 > this->h) {
					good = false;
					break;
				}
				merge_cubic(dx - (float)wx, across);
				merge_cubic(dy - (float)wy, down);
				for (int l = 0; l < MERGE_SIDE + 3; l++) {
					const uint16_t *restrict q = this->p + (size_t)(by + l) * this->w + bx;

					for (int k = 0; k < 2; k++) {
						const uint16_t *restrict n = q + 8 * k;

						line[l][k] = across[0] * merge_level_at(n) + across[1] * merge_level_at(n + 1) + across[2] * merge_level_at(n + 2) +
						    across[3] * merge_level_at(n + 3);
					}
				}
				for (int l = 0; l < MERGE_SIDE; l++) {
					for (int k = 0; k < 2; k++) {
						const merge_line e = down[0] * line[l][k] + down[1] * line[l + 1][k] + down[2] * line[l + 2][k] + down[3] * line[l + 3][k] - is[l][k];

						ex += e * sx[l][k];
						ey += e * sy[l][k];
					}
				}
				const float u = merge_sum(ex), v = merge_sum(ey);

				const float right = (d_ * u - o->xy * v) * over, below = (a_ * v - o->xy * u) * over;

				dx -= right;
				dy -= below;
				good = dx > -1.5f && dx < 1.5f && dy > -1.5f && dy < 1.5f;
				if (right * right + below * below < 4e-4f) {
					break;                  /* (a fiftieth of a cell) */
				}
			}
			if (good) {
				o->x += dx;
				o->y += dy;
			} else {
				o->xx = o->xy = o->yy = 0;      /* (it says nothing: its neighbours do) */
			}
		}
	}
}

/*
 * A tile knows where it is along its slopes and not across them, and a bare wall not at all. So each asks its neighbours, by how surely
 * they know, and a little the whole picture. Into sites.
 */
static void
merge_settle(void *context, size_t which)
{
	const struct merge *m = context;
	const struct merge_frame *a = &m->frame[which + 1];
	const int w = m->tiles_w, h = m->tiles_h;
	const float little = 512 * m->sigma * m->sigma;

	for (int j = 0; j < h; j++) {
		for (int i = 0; i < w; i++) {
			const struct merge_lean *own = &a->lean[j * w + i];
			const bool sure = own->xx + own->yy > 4 * little;
			float xx = little, xy = 0, yy = little, x, y, to[2];

			merge_way_at(&m->way[which], i, j, to);
			x = little * to[0];
			y = little * to[1];

			for (int v = j > 0 ? j - 1 : 0; v <= j + 1 && v < h; v++) {
				for (int u = i > 0 ? i - 1 : 0; u <= i + 1 && u < w; u++) {
					const struct merge_lean *t = &a->lean[v * w + u];
					const float fx = t->x - own->x, fy = t->y - own->y, part = t == own ? 1 : sure && fx * fx + fy * fy > 1 ? 0 : 0.2f;

					xx += part * t->xx;
					xy += part * t->xy;
					yy += part * t->yy;
					x += part * (t->xx * t->x + t->xy * t->y);
					y += part * (t->xy * t->x + t->yy * t->y);
				}
			}
			const float over = 2 / (xx * yy - xy * xy);

			a->moved[2 * (j * w + i)] = (yy * x - xy * y) * over;
			a->moved[2 * (j * w + i) + 1] = (xx * y - xy * x) * over;
		}
	}
}

/* ---- a tile ------------------------------------------------------------------------------------------------- */

/* 16x16 sites from an even place on, sorted by where in the cell they are, above black */
static void
merge_take(const struct merge_frame *a, int x, int y, float out[4][8][8])
{
	const struct hakios_camera_frame *f = a->f;
	const int w = (int)f->width, h = (int)f->height, black = (int)f->black;
	const bool inside = x >= 0 && y >= 0 && x + 16 <= w && y + 16 <= h;
	int line[16];

	for (int l = 0; l < 16; l++) {
		const uint8_t *from = a->raw + (size_t)(inside ? y + l : merge_mirror(y + l, h)) * f->stride;
		float *restrict even = out[(l & 1) * 2][l >> 1], *restrict odd = out[(l & 1) * 2 + 1][l >> 1];

		if (inside) {
			const merge_sites v = merge_unpack(from + (x >> 2) * 5, (x & 2) != 0) - (int16_t)black;
			const merge_eight e = __builtin_shufflevector(v, v, 0, 2, 4, 6, 8, 10, 12, 14), o = __builtin_shufflevector(v, v, 1, 3, 5, 7, 9, 11, 13, 15);
			const merge_line these = __builtin_convertvector(e, merge_line) * a->times, those = __builtin_convertvector(o, merge_line) * a->times;

			memcpy(even, &these, sizeof(these));
			memcpy(odd, &those, sizeof(those));
			continue;
		}
		for (int k = 0; k < 16; k++) {
			const int at = merge_mirror(x + k, w);
			const uint8_t *g = from + (at >> 2) * 5;

			line[k] = (g[at & 3] << 2 | (g[4] >> (2 * (at & 3)) & 3)) - black;
		}
		for (int k = 0; k < 8; k++) {
			even[k] = (float)line[2 * k] * a->times;
			odd[k] = (float)line[2 * k + 1] * a->times;
		}
	}
}

/*
 * Into sums of cosines, and back. A line of eight floats is added and multiplied at once, eight columns side by side, and the 8x8 turned
 * on its side in between (round 153: with a sum along the line the processor did one number at a time, and that was most of a
 * photograph's time). A cosine and its mirror are made together: of eight places the sums and the differences of each pair.
 * The sums of cosines come out on their side, [across][down], and merge_back() takes them so.
 */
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
	merge_line sum = merge_load(t[0]);

	for (int y = 1; y < 8; y++) {
		sum += merge_load(t[y]);
	}
	return merge_sum(sum) / 64;
}

/*
 * How much of a cosine is the picture's and not the noise's, `over' being its square over what noise alone makes, the mean of the four
 * colours': an edge or a grain of a wall is in all of them, and four say it more surely than one. With noise alone it is 1, give or
 * take; the quicker a cosine goes up and down, the less of it is ever a picture's.
 */
static inline merge_line
merge_real(merge_line over, merge_line quick)
{
	const merge_line room = MERGE_CALM * (1 + MERGE_QUICK * quick);

	return over * over * merge_one_over(over * over + room * room);
}

/*
 * One tile, `x`, `y` its first site: the first frame's, less what the others say was noise, and less what of the rest is no more than
 * the noise that is still left. The noise's square left over one's.
 */
static float
merge_tile(const struct merge *m, int x, int y, float tile[4][8][8])
{
	float other[4][8][8], off[4][8][8] = { 0 }, share_sum[4][8][8] = { 0 }, share_squares[4][8][8] = { 0 }, noise[4], over[8][8] = { 0 };
	const merge_line across = { 0, 1, 2, 3, 4, 5, 6, 7 };
	merge_line left = across * 0;
	const float part = 1 / (float)m->frames;

	merge_take(&m->frame[0], x, y, tile);
	for (int c = 0; c < 4; c++) {
		noise[c] = merge_noise(merge_mean(tile[c]), m->grain);
	}
	for (unsigned z = 1; z < m->frames; z++) {
		const struct merge_place p = merge_where(m, &m->frame[z], x, y);
		const float times = m->frame[z].times;

		merge_take(&m->frame[z], x + 2 * p.x, y + 2 * p.y, other);
		for (int c = 0; c < 4; c++) {
			const float room = MERGE_TRUST * noise[c] * (0.5f + 0.5f * times);
			float apart[8][8], in[8][8];

			for (int j = 0; j < 8; j++) {
				for (int i = 0; i < 8; i++) {
					in[j][i] = tile[c][j][i] - other[c][j][i];
				}
			}
			merge_apply(in, apart);
			for (int j = 0; j < 8; j++) {
				const merge_line far = merge_load(apart[j]), share = room * merge_one_over(far * far + room);
				const merge_line a = merge_load(off[c][j]) + share * far, b = merge_load(share_sum[c][j]) + share;
				const merge_line d = merge_load(share_squares[c][j]) + share * share * times;

				memcpy(off[c][j], &a, sizeof(a));
				memcpy(share_sum[c][j], &b, sizeof(b));
				memcpy(share_squares[c][j], &d, sizeof(d));
			}
		}
	}
	/* what is left of the noise in each cosine is known; now what is left of the cosines over that */
	for (int c = 0; c < 4; c++) {
		float whole[8][8];

		merge_apply(tile[c], whole);
		for (int j = 0; j < 8; j++) {
			const merge_line kept = 1 - merge_load(share_sum[c][j]) * part, still = kept * kept + merge_load(share_squares[c][j]) * part * part;
			const merge_line now = merge_load(whole[j]) - merge_load(off[c][j]) * part;
			const merge_line sum = merge_load(over[j]) + 0.25f * now * now * merge_one_over(still * noise[c] + 1e-3f);

			memcpy(over[j], &sum, sizeof(sum));
			memcpy(off[c][j], &now, sizeof(now));
			memcpy(share_squares[c][j], &still, sizeof(still));
		}
	}
	for (int j = 0; j < 8; j++) {
		merge_line real = merge_real(merge_load(over[j]), (across + (float)j) / 14);

		if (j == 0) {
			real[0] = 1;            /* (the tile's mean) */
		}
		for (int c = 0; c < 4; c++) {
			const merge_line stays = merge_load(off[c][j]) * real;

			memcpy(off[c][j], &stays, sizeof(stays));
			left += real * real * merge_load(share_squares[c][j]);
		}
	}
	for (int c = 0; c < 4; c++) {
		merge_back(off[c], tile[c]);
	}
	return merge_sum(left) / 256;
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
 *
 * The sites the others saw well say how bright the cell is, too (round 170): half of it a rail and half the sky, its red is half the
 * sky's, and its green and blue from the darker frame were the whole sky's: a cyan line along every rail (boot 182). So what comes
 * from the darker one is as bright as those say, where the two do not agree by more than the noise.
 */
static float
merge_agree(float is, float reckoned)
{
	const float r = reckoned > 0.04f * WHITE ? is / reckoned : 1, apart = (0.85f - r) / 0.15f, whole = apart < 0 ? 0 : apart > 1 ? 1 : apart;

	return 1 + whole * (r - 1);
}

static void
merge_lights(const struct merge *m, int x, int y, float tile[4][8][8])
{
	const struct merge_frame *a = &m->frame[m->frames];
	const struct merge_place p = merge_where(m, a, x, y);
	const float white = a->times * WHITE;
	float other[4][8][8], share[8][8], lit[8][8];
	merge_line top = merge_load(tile[0][0]);

	/* (most tiles have nothing white in them) */
	for (int c = 0; c < 4; c++) {
		for (int j = 0; j < 8; j++) {
			top = merge_more(top, merge_load(tile[c][j]));
		}
	}
	top = merge_more(top, __builtin_shufflevector(top, top, 4, 5, 6, 7, 0, 1, 2, 3));
	if (top[0] <= 0.8f * WHITE && top[1] <= 0.8f * WHITE && top[2] <= 0.8f * WHITE && top[3] <= 0.8f * WHITE) {
		return;
	}
	for (int j = 0; j < 8; j++) {
		for (int i = 0; i < 8; i++) {
			const float v = (merge_top(tile, j, i) / WHITE - 0.8f) / 0.14f;

			share[j][i] = v < 0 ? 0 : v > 1 ? 1 : v;
		}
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
			const float beside = (1 - here) * lit[bj][bi], known = here + beside, unknown = 1 - known;
			float full[4], from[4], is = 0, reckoned = 0;

			for (int c = 0; c < 4; c++) {
				const float v = (tile[c][j][i] / WHITE - 0.4f) / 0.4f;

				full[c] = v < 0 ? 0 : v > 1 ? 1 : v;
				from[c] = known > 0 ? (here * other[c][j][i] + beside * other[c][bj][bi]) / known : 0;
				is += (1 - full[c]) * tile[c][j][i];
				reckoned += (1 - full[c]) * from[c];
			}
			const float as = merge_agree(is, reckoned);

			for (int c = 0; c < 4; c++) {
				const float had = tile[c][j][i], least = from[c] < had ? from[c] : had;
				/* (never less than the others saw: they were full) */
				const float now = as * from[c] < least ? least : as * from[c];

				tile[c][j][i] += share[j][i] * (full[c] * known * (now - had) + unknown * (white - had));
			}
		}
	}
}

/*
 * Row `j' of the tiles, laid onto the picture: its upper eight lines, where the row above it is already, and its lower eight, which are
 * the first there. Whoever makes a row's lower half says how much noise is left in it (of the last row, which has none, the upper).
 */
static void
merge_row(const struct merge *m, int j, bool upper, bool lower)
{
	struct isp_merged *o = m->out;
	const int y = (j - 1) * MERGE_STEP, a = upper && y >= 0 ? y : y + 8, b = lower ? y + 16 : y + 8, end = b < o->height ? b : o->height;
	float tile[4][8][8];

	for (int l = y + 8; l < end; l++) {
		memset(o->mosaic + (size_t)l * o->width, 0, sizeof(float) * (size_t)o->width);
	}
	for (int i = 0; i < o->tiles_w; i++) {
		const int x = (i - 1) * MERGE_STEP;
		const float left = merge_tile(m, x, y, tile);

		if (m->dark) {
			merge_lights(m, x, y, tile);
		}
		if (lower || j == o->tiles_h - 1) {
			o->less[j * o->tiles_w + i] = left;
		}
		for (int at = a; at < end; at++) {
			const int l = at - y;
			float *line = o->mosaic + (size_t)at * o->width;
			const float down = merge_share[l >> 1];

			if (x >= 0 && x + 16 <= o->width) {
				const merge_line part = merge_load(merge_share) * down;
				const merge_line s = part * merge_load(tile[(l & 1) * 2][l >> 1]), t = part * merge_load(tile[(l & 1) * 2 + 1][l >> 1]);
				const merge_line sum[2] = { merge_load(line + x) + __builtin_shufflevector(s, t, 0, 8, 1, 9, 2, 10, 3, 11),
					merge_load(line + x + 8) + __builtin_shufflevector(s, t, 4, 12, 5, 13, 6, 14, 7, 15) };

				memcpy(line + x, sum, sizeof(sum));
				continue;
			}
			for (int k = x < 0 ? -x : 0; k < 16 && x + k < o->width; k++) {
				line[x + k] += down * merge_share[k >> 1] * tile[(l & 1) * 2 + (k & 1)][l >> 1][k >> 1];
			}
		}
	}
}

/* chunk n: from the lower half of row n MERGE_ROWS on to the upper one of the next chunk's first */
static void
merge_worker(void *context, size_t which)
{
	const struct merge *m = context;
	const int last = m->out->tiles_h - 1;
	uint32_t chunk = (uint32_t)which * m->chunks / PHOTO_WORKERS;

	if (!photo_take(m->taken, m->chunks, chunk)) {
		chunk = photo_next(m->taken, m->chunks);
	}
	while (chunk != UINT32_MAX) {
		merge_row(m, (int)chunk * MERGE_ROWS, false, true);
		for (bool more = true; more; chunk++) {
			const int from = (int)chunk * MERGE_ROWS, to = from + MERGE_ROWS < last ? from + MERGE_ROWS : last;

			for (int j = from + 1; j < to; j++) {
				merge_row(m, j, true, true);
			}
			more = photo_take(m->taken, m->chunks, chunk + 1);
			merge_row(m, to, true, more);
		}
		chunk = photo_next(m->taken, m->chunks);
	}
}

/*
 * The noise as it is (round 154): what the first and the next frame differ in, tile by tile, in the cosines that go up and down
 * quickest, which few things in a picture do. The tiles are put in order by how bright they are, in groups; of each group the ones
 * with little: where nothing moved. Through the groups goes the line that says how the noise's square rises with the level.
 * (Until then one number was measured for all levels, and never less than a quarter of what was reckoned: in boot 164 all four
 * photographs were at that quarter, and what was calmed for noise four times too large was the picture.)
 */
struct merge_look {
	float level, noise;
};

static void
merge_sort(struct merge_look *a, int n, bool by_level)
{
	for (int gap = n / 2; gap > 0; gap /= 2) {
		for (int i = gap; i < n; i++) {
			const struct merge_look one = a[i];
			int at = i;

			for (; at >= gap && (by_level ? a[at - gap].level > one.level : a[at - gap].noise > one.noise); at -= gap) {
				a[at] = a[at - gap];
			}
			a[at] = one;
		}
	}
}

static struct still_grain
merge_measured(const struct merge *m)
{
	enum { ACROSS = 40, DOWN = 30, GROUPS = 10 };
	const struct merge_frame *a = &m->frame[0], *b = &m->frame[1];
	const int w = (int)a->f->width, h = (int)a->f->height;
	const struct still_grain said = a->grain;
	struct merge_look look[ACROSS * DOWN * 2];
	double s = 0, sv = 0, svv = 0, sn = 0, svn = 0;
	int n = 0;

	for (int j = 0; j < DOWN; j++) {
		for (int i = 0; i < ACROSS; i++) {
			const int x = (int)((int64_t)(w - 16) * (2 * i + 1) / (2 * ACROSS)) & ~1, y = (int)((int64_t)(h - 16) * (2 * j + 1) / (2 * DOWN)) & ~1;
			const struct merge_place p = merge_where(m, b, x, y);
			float one[4][8][8], two[4][8][8];

			merge_take(a, x, y, one);
			merge_take(b, x + 2 * p.x, y + 2 * p.y, two);
			/* (two of the four: a green and what is beside it, so that there are dark ones and bright ones) */
			for (int c = 0; c < 2; c++) {
				const float level = merge_mean(one[c]);
				float in[8][8], apart[8][8], sum = 0;

				if (level > 800) {
					continue;
				}
				for (int k = 0; k < 64; k++) {
					in[k / 8][k % 8] = one[c][k / 8][k % 8] - two[c][k / 8][k % 8];
				}
				merge_apply(in, apart);
				for (int v = 3; v < 8; v++) {
					for (int u = 10 - v; u < 8; u++) {
						sum += apart[v][u] * apart[v][u];
					}
				}
				look[n++] = (struct merge_look){ level > 0 ? level : 0, sum / 15 / (1 + b->times) };
			}
		}
	}
	if (n < 20 * GROUPS) {
		return said;
	}
	merge_sort(look, n, true);
	for (int g = 0; g < GROUPS; g++) {
		struct merge_look *these = look + n * g / GROUPS;
		const int count = n * (g + 1) / GROUPS - n * g / GROUPS;
		float level = 0;

		for (int i = 0; i < count; i++) {
			level += these[i].level / (float)count;
		}
		merge_sort(these, count, false);
		/* (three twentieths of the way up, such a sum of fifteen squares is at 0.64 of its mean) */
		const double noise = these[count * 3 / 20].noise / 0.64f, sure = 1 / (noise * noise + 1e-6);

		s += sure;
		sv += sure * level;
		svv += sure * level * level;
		sn += sure * noise;
		svn += sure * level * noise;
	}
	/* a line by least squares, each group by how surely it is known; neither end of it below nought */
	const double under = s * svv - sv * sv;
	double per = under > 1e-9 * s * svv ? (s * svn - sv * sn) / under : 0, reading = (sn - per * sv) / s;

	if (reading < 0.05) {
		reading = 0.05;
		per = (svn - reading * sv) / (svv > 0 ? svv : 1);
	} else if (per < 0.1 * said.per) {      /* (all of one level: what is reckoned says how it goes on from there) */
		per = 0.1 * said.per;
		reading = (sn - per * sv) / s;
		reading = reading < 0.05 ? 0.05 : reading;
	}
	per = per > 6 * said.per ? 6 * said.per : per < 0.02 * said.per ? 0.02 * said.per : per;
	reading = reading > 20 * said.reading + 4 ? 20 * said.reading + 4 : reading;
	return (struct still_grain){ (float)per, (float)reading };
}

/*
 * What a frame says it was exposed with is what the sensor was told, and when it does as it is told is reckoned. The ultra-wide
 * camera's darker frame was none (boot 182): as bright as the others, and made four times brighter still, it turned the sky cyan. So the
 * sites themselves are asked: those the first saw well, a brighter one more than a dim one, and of their answers the middle one,
 * whatever moves or stands before the sky. `sure': most say the same, and then it is their mean.
 */
float
isp_lighter(const struct hakios_camera_frame *f, const uint8_t *raw, const struct hakios_camera_frame *d, const uint8_t *dark_raw, bool *sure)
{
	enum { ROWS = 144, GROUPS = 256, FINE = 16, MOST = 24 * FINE };
	const int black = (int)f->black;
	uint32_t one[MOST + 1] = { 0 }, other[MOST + 1] = { 0 }, all = 0, below = 0, near_one = 0, near_other = 0;
	int middle = 0;

	*sure = false;
	if (f->width != d->width || f->height != d->height || f->stride != d->stride) {
		return 0;
	}
	for (uint32_t j = 0; j < ROWS; j++) {
		/* (a line of each kind in turn: all four sites of a cell) */
		const size_t y = (((2 * j + 1) * f->height / (2 * ROWS)) & ~1u) + (j & 1);
		const uint8_t *u = raw + y * f->stride, *v = dark_raw + y * f->stride;

		for (uint32_t i = 0; i < GROUPS; i++) {
			const size_t x = (size_t)((2 * i + 1) * (f->width / 4) / (2 * GROUPS)) * 5;

			for (int k = 0; k < 4; k++) {
				const int a = (u[x + k] << 2 | (u[x + 4] >> 2 * k & 3)) - black, b = (v[x + k] << 2 | (v[x + 4] >> 2 * k & 3)) - black;

				if (a > 48 && a < (int)(0.6f * WHITE)) {
					const int at = b < 1 ? MOST : (FINE * a + b / 2) / b;

					one[at < MOST ? at : MOST] += (uint32_t)a;
					other[at < MOST ? at : MOST] += (uint32_t)(b < 0 ? 0 : b);
					all += (uint32_t)a;
				}
			}
		}
	}
	if (all < ROWS * GROUPS * 4) {
		return 0;                       /* (a hundredth of them, middling) */
	}
	while (middle < MOST && (below += one[middle]) < all / 2) {
		middle++;
	}
	for (int at = middle - middle / 4; at <= middle + middle / 4 + 1 && at <= MOST; at++) {
		near_one += one[at];
		near_other += other[at];
	}
	*sure = middle < MOST && near_one > all / 5 * 3 && near_other != 0;
	return *sure ? (float)near_one / (float)near_other : (float)middle / FINE;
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
	struct merge m = { 0 };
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
		bool sure;
		const float said = merge_light(n) / merge_light(dark), seen = isp_lighter(n, raw[0], dark, dark_raw, &sure);
		/* (as it is said where the two are one but for the measure's own error, or nobody knows) */
		const float times = sure && (seen > 1.06f * said || seen < 0.94f * said) ? seen : said;

		m.dark = said > MERGE_LIGHT && times > MERGE_LIGHT && times <= 16 && !(seen > 0 && seen * seen < said);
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

	const int out_w = ((int)n->width + MERGE_STEP - 1) / MERGE_STEP + 1, out_h = ((int)n->height + MERGE_STEP - 1) / MERGE_STEP + 1;

	m.memory = malloc(count * (cells * sizeof(uint16_t) + 2 * tiles * sizeof(struct merge_place) + tiles * sizeof(struct merge_lean)));
	m.taken = calloc((size_t)out_h, 1);
	m.out = malloc(sizeof(*m.out) + sizeof(float) * ((size_t)n->width * n->height + (size_t)out_w * out_h + 2 * tiles * m.frames) + 3 * sizeof(uint32_t));
	if (m.memory == NULL || m.out == NULL || m.taken == NULL) {
		free(m.memory);
		free(m.taken);
		free(m.out);
		return NULL;
	}
	*m.out = (struct isp_merged){ .width = (int)n->width, .height = (int)n->height, .tiles_w = out_w, .tiles_h = out_h,
	    .times = m.dark ? m.frame[m.frames].times : 1 };
	m.out->mosaic = (float *)(void *)(m.out + 1);
	m.out->less = m.out->mosaic + (size_t)n->width * n->height;
	for (unsigned i = 0; i < count; i++) {
		struct merge_frame *a = &m.frame[i];
		struct merge_lean *leans = (struct merge_lean *)(void *)m.memory;
		struct merge_place *places = (struct merge_place *)(void *)(leans + tiles * count);
		uint16_t *p = (uint16_t *)(void *)(places + 2 * tiles * count) + cells * i;

		a->lean = leans + tiles * i;
		a->moved = m.out->less + (size_t)out_w * out_h + 2 * tiles * (i < m.frames ? i : 0);
		a->place = places + 2 * tiles * i;
		for (unsigned l = 0; l < m.levels; l++) {
			a->level[l] = (struct merge_level){ (int)n->width / 2 >> l, (int)n->height / 2 >> l, p };
			p += (size_t)a->level[l].w * a->level[l].h;
		}
	}
	m.chunks = (uint32_t)(out_h - 1 + MERGE_ROWS - 1) / MERGE_ROWS;
	run((size_t)count * MERGE_BANDS, &m, merge_levels);
	for (unsigned i = 0; i < count; i++) {
		const struct merge_level *half = &m.frame[i].level[m.levels > 1 ? 1 : 0];
		uint64_t steps = 0;

		for (int band = 0; band < MERGE_BANDS; band++) {
			steps += m.frame[i].steps[band];
		}
		m.frame[i].sharp = (uint32_t)(steps * 256 / ((uint64_t)half->w * half->h));
	}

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
	run(count - 1, &m, merge_lay);
	run((size_t)(count - 1) * MERGE_BANDS, &m, merge_lay_finest);

	struct merge_way way[ISP_MERGE_MOST];

	run((size_t)(m.frames - 1) * MERGE_BANDS, &m, merge_fine);
	for (unsigned i = 1; i < m.frames; i++) {
		way[i - 1] = merge_way(&m, &m.frame[i]);
	}
	m.way = way;
	run((size_t)(m.frames - 1) * MERGE_BANDS, &m, merge_fine);
	run(m.frames - 1, &m, merge_settle);
	m.grain = merge_measured(&m);
	m.noise = merge_noise(100, m.grain) / merge_noise(100, m.frame[0].grain);
	run(PHOTO_WORKERS, &m, merge_worker);

	double sum = 0;

	for (int i = 0; i < out_w * out_h; i++) {
		sum += m.out->less[i];
	}
	m.out->mean = (float)(sum / (out_w * out_h));
	m.out->noise = m.noise;
	m.out->per = m.grain.per;
	m.out->reading = m.grain.reading;
	m.out->frames = m.frames;
	m.out->parts = m.frames;
	m.out->tally = (uint32_t *)(void *)(m.out->less + (size_t)out_w * out_h + 2 * tiles * m.frames);
	memset(m.out->tally, 0, 3 * sizeof(uint32_t));
	m.out->parts_w = m.tiles_w;
	m.out->parts_h = m.tiles_h;
	for (unsigned i = 0; i < m.frames; i++) {
		m.out->part[i] = (struct isp_part){ m.frame[i].f, m.frame[i].raw, m.frame[i].times, i == 0 ? NULL : m.frame[i].moved };
	}
	for (unsigned i = 1; i < m.frames; i++) {
		const struct merge_place p = m.frame[i].place[(m.tiles_h / 2) * m.tiles_w + m.tiles_w / 2];
		const int far = 2 * (p.x * p.x > p.y * p.y ? p.x < 0 ? -p.x : p.x : p.y < 0 ? -p.y : p.y);

		m.out->moved = far > m.out->moved ? far : m.out->moved;
	}
	free(m.memory);
	free(m.taken);
	return m.out;
}
#endif
