// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10 port, round 170: the other frames' sites in place of guesses. Part of camera_still.h.
 *
 * A site of the sensor sees one colour, and the two others there are guessed from its neighbours (still_green()): where lines are about as
 * thin as the sites, the guess is wrong, and there are coloured waves and steps in what should be a line. But the hand moved between the
 * frames, by parts of a site: where the first frame has a red site another has a green one, or one half way to the next. What Google's phones do
 * with it since 2018 (Wronski and others, "Handheld Multi-Frame Super-Resolution", 2019: no guess at all, each picture element the mean of what all
 * frames saw near it) wants the whole picture in memory several times over. Here the photograph there is already is taken for
 * a first answer and put to the test, 8x8 sites at a time:
 *
 *   1. what would each frame's sites have seen, if it were right? Where they are on it is known to a tenth of a site (merge_fine()), and
 *      between its sites a cubic says what is there;
 *   2. what they did see, less that, is what is wrong with it. Each site's difference goes to the places near where it was, by a bell of
 *      about half a site, green's to green, red's to red. The frames' mean of it is what the answer is changed by -- as far as it is
 *      more than what noise would make;
 *   3. a frame that is wrong by more than its place could be wrong, and by whole cells, saw something else there: somebody who walked. It
 *      has no say in that block. Nor has one with sites near white.
 *
 * With frames that have not moved against each other, or one alone, there is nothing to learn and the first answer stays. Nothing here is larger than a
 * worker's lines; the frames' bytes are there until the photograph is made.
 *
 * What it cannot do: bring back what the lens has blurred away (still_restore() does what can be done), or make more pixels than the sensor has.
 */
#ifndef CAMERA_SUPER_H
#define CAMERA_SUPER_H

#define SUPER_SIDE      8               /* sites, a block each way */
#define SUPER_NEAR      0.45f           /* sites, the bell's half width for green ... */
#define SUPER_NEAR_TWO  0.65f           /* ... and for the two others, whose sites lie twice as far apart */
#define SUPER_FIRST     0.10f           /* how much the first answer weighs beside one frame's site at the very place */
#define SUPER_NOISE     6.0f            /* a change of so many times the noise's square is half made */
#define SUPER_LAID      0.16f           /* sites that a frame may be laid wrong */
#define SUPER_PLAIN     1.2f            /* where a site differs from the next by less than so many times the noise's square, and what is left of it, there is nothing to win */
#define SUPER_TINT      0.15f           /* a guess may have a block's colour wrong by so much of its steepness (squares) */
#define SUPER_ELSE      3.0f            /* so many times what that and the noise make, and it has half a say */

typedef float super_four __attribute__((ext_vector_type(4)));

/* a line of the test: twelve sites */
struct super_line {
	merge_line a;
	super_four b;
};

static inline float
super_bell(float d, float near)
{
	/* e^(-d^2 / 2 n^2), as (1 - d^2 / 16 n^2)^8: near enough, and nought far out */
	const float v = 1 - d * d / (16 * near * near), w = v > 0 ? v * v : 0;

	return w * w * w * w;
}

/* where the middle of the block at `x', `y' is on a frame, less where it is on the first */
static void
super_moved(const struct isp_merged *m, const struct isp_part *a, int x, int y, float to[2])
{
	const float tile = 2 * MERGE_SIDE, middle = MERGE_SIDE - 0.5f;
	const float u = ((float)x + 3.5f - middle) / tile, v = ((float)y + 3.5f - middle) / tile;
	const int i = u < 0 ? 0 : (int)u > m->parts_w - 2 ? m->parts_w - 2 : (int)u, j = v < 0 ? 0 : (int)v > m->parts_h - 2 ? m->parts_h - 2 : (int)v;
	/* (the last tiles end where the picture does, and overlap those before them) */
	const float last = (float)(m->height - 2 * MERGE_SIDE) + middle, under = (float)j * tile + middle, next = under + tile < last ? under + tile : last;
	const float aside = (float)(m->width - 2 * MERGE_SIDE) + middle, left = (float)i * tile + middle, right = left + tile < aside ? left + tile : aside;
	float s = ((float)x + 3.5f - left) / (right - left), t = ((float)y + 3.5f - under) / (next - under);
	const float *p = a->moved + 2 * (size_t)(j * m->parts_w + i), *q = p + 2 * (size_t)m->parts_w;

	s = s < 0 ? 0 : s > 1 ? 1 : s;
	t = t < 0 ? 0 : t > 1 ? 1 : t;
	/* (between two things that move apart there is no middle: it is the nearer one's) */
	for (int k = 0; k < 2; k++) {
		const float least = __builtin_fminf(__builtin_fminf(p[k], p[k + 2]), __builtin_fminf(q[k], q[k + 2]));
		const float most = __builtin_fmaxf(__builtin_fmaxf(p[k], p[k + 2]), __builtin_fmaxf(q[k], q[k + 2]));

		if (most - least > 1) {
			s = s < 0.5f ? 0 : 1;
			t = t < 0.5f ? 0 : 1;
		}
	}
	for (int k = 0; k < 2; k++) {
		const float up = p[k] + (p[k + 2] - p[k]) * s;

		to[k] = up + (q[k] + (q[k + 2] - q[k]) * s - up) * t;
	}
}

/* what still_levels() multiplies a colour's sites with around a place, but for the white balance: there, and by how much more a site further on, and down */
static void
super_shade(const struct isp *isp, int width, int height, float x, float y, int c, float to[3])
{
	const float cells_w = width > 2 ? (float)(width / 2 - 1) : 1, cells_h = height > 2 ? (float)(height / 2 - 1) : 1;
	const float gx = 0.5f * x / cells_w * (LSC_W - 1), gy = 0.5f * y / cells_h * (LSC_H - 1);
	const int i = (int)gx > LSC_W - 2 ? LSC_W - 2 : (int)gx, j = (int)gy > LSC_H - 2 ? LSC_H - 2 : (int)gy;
	const float s = gx - (float)i, t = gy - (float)j;
	float v[2][2];

	to[0] = 1;
	to[1] = to[2] = 0;
	if (!isp->lsc.on) {
		return;
	}
	for (int k = 0; k < 4; k++) {
		v[k >> 1][k & 1] = isp->lsc.gain[c][j + (k >> 1)][i + (k & 1)] * isp->local[j + (k >> 1)][i + (k & 1)];
	}
	const float up = v[0][0] + (v[0][1] - v[0][0]) * s, down = v[1][0] + (v[1][1] - v[1][0]) * s;
	const float left = v[0][0] + (v[1][0] - v[0][0]) * t, right = v[0][1] + (v[1][1] - v[0][1]) * t;

	to[0] = up + (down - up) * t;
	to[1] = (right - left) * 0.5f / cells_w * (LSC_W - 1);
	to[2] = (down - up) * 0.5f / cells_h * (LSC_H - 1);
}

/* eight numbers from the n-th of sixteen on, n known when it is compiled */
#define SUPER_FROM(a, b, n)     __builtin_shufflevector(a, b, n, (n) + 1, (n) + 2, (n) + 3, (n) + 4, (n) + 5, (n) + 6, (n) + 7)
#define SUPER_THEN(a, b, n)     __builtin_shufflevector(a, b, (n) + 8, (n) + 9, (n) + 10, (n) + 11)

/* the first answer: green, and what red or blue is over it, a cell each */
struct super_first {
	const float *green[14];         /* lines y - 3 to y + 10, from site x - 3 on */
	const float *over[2][8];        /* red's and blue's cells: y / 2 - 2 to y / 2 + 5, from x / 2 - 2 on */
	int     line, column;           /* of a cell, where its red is; blue is in the other line and the other column */
	float   noise[2];               /* the square of a green site's; and of red's and blue's, the mean of them */
	float   steep;                  /* the square of how much green changes from a site to the next */
	float   most;                   /* no site is further off than that, but a broken one */
};

/* one frame's say in the block at `x', `y': its sums are added to; false: it has none */
static bool
super_frame(const struct still *s, const struct isp_part *a, int x, int y, const struct super_first *f, const float shade[3][3], merge_line sum[8],
    merge_line other[8], float share[2], float squares[2], float *other_share, float *other_squares)
{
	const struct hakios_camera_frame *h = a->f;
	const int black = (int)h->black;
	float moved[2] = { 0, 0 };

	if (a->moved != NULL) {
		super_moved(s->isp->merged, a, x, y, moved);
	}
	/* whole sites, and the part of one: what is here at x + n was seen at x + n - ax by the first */
	const int ix = (int)(moved[0] + 1024.5f) - 1024, iy = (int)(moved[1] + 1024.5f) - 1024, x0 = x - 1 + ix, y0 = y - 1 + iy, even = x0 & ~1;
	const float ax = moved[0] - (float)ix, ay = moved[1] - (float)iy;

	if (even < 0 || y0 < 0 || even + 16 > s->width || y0 + 10 > s->height) {
		return false;
	}

	/* 1: the answer where the sites are, green ... */
	const int up = ay > 0, left = ax > 0;
	float down[4], across[4];
	struct super_line is[10];

	merge_cubic(up ? 1 - ay : -ay, down);
	merge_cubic(left ? 1 - ax : -ax, across);
	for (int l = 0; l < 10; l++) {
		const float *const *g = &f->green[l + 1 - up];
		const merge_line p = down[0] * merge_load(g[0]) + down[1] * merge_load(g[1]) + down[2] * merge_load(g[2]) + down[3] * merge_load(g[3]);
		const merge_line q = down[0] * merge_load(g[0] + 8) + down[1] * merge_load(g[1] + 8) + down[2] * merge_load(g[2] + 8) + down[3] * merge_load(g[3] + 8);

		if (left) {
			is[l].a = across[0] * p + across[1] * SUPER_FROM(p, q, 1) + across[2] * SUPER_FROM(p, q, 2) + across[3] * SUPER_FROM(p, q, 3);
			is[l].b = across[0] * SUPER_THEN(p, q, 0) + across[1] * SUPER_THEN(p, q, 1) + across[2] * SUPER_THEN(p, q, 2) + across[3] * SUPER_THEN(p, q, 3);
		} else {
			is[l].a = across[0] * SUPER_FROM(p, q, 1) + across[1] * SUPER_FROM(p, q, 2) + across[2] * SUPER_FROM(p, q, 3) + across[3] * SUPER_FROM(p, q, 4);
			is[l].b = across[0] * SUPER_THEN(p, q, 1) + across[1] * SUPER_THEN(p, q, 2) + across[2] * SUPER_THEN(p, q, 3) + across[3] * SUPER_THEN(p, q, 4);
		}
	}
	/* ... and red and blue, which change more slowly: straight lines from cell to cell */
	for (int c = 0; c < 2; c++) {
		const int line = c == 0 ? f->line : 1 - f->line, column = c == 0 ? f->column : 1 - f->column;
		const int l0 = (y0 ^ line) & 1, k0 = (x0 ^ column) & 1;         /* the first of its sites */
		const float v = (float)(l0 - 1 - line) * 0.5f - 0.5f * ay + 2, u = (float)(k0 - 1 - column) * 0.5f - 0.5f * ax + 2;
		const int j = (int)v, i = (int)u;
		const float t = v - (float)j, r = u - (float)i;

		for (int l = 0; l < 5; l++) {
			const float *p = f->over[c][j + l] + i, *q = f->over[c][j + l + 1] + i;
			const merge_line here = merge_load(p) + (merge_load(q) - merge_load(p)) * t, next = merge_load(p + 1) + (merge_load(q + 1) - merge_load(p + 1)) * t;
			const merge_line v_ = here + (next - here) * r, none = { 0 };
			struct super_line *o = &is[l0 + 2 * l];

			if (k0 == 0) {
				o->a += __builtin_shufflevector(v_, none, 0, 8, 1, 9, 2, 10, 3, 11);
				o->b += __builtin_shufflevector(v_, none, 4, 12, 5, 13);
			} else {
				o->a += __builtin_shufflevector(v_, none, 8, 0, 9, 1, 10, 2, 11, 3);
				o->b += __builtin_shufflevector(v_, none, 12, 4, 13, 5);
			}
		}
	}

	/* 2: what the sites saw, less that */
	const merge_line first_a = { 0, 1, 2, 3, 4, 5, 6, 7 };
	const super_four first_b = { 8, 9, 10, 11 };
	merge_sites brightest = { 0 };
	struct super_line off[10];
	merge_line cells = { 0 }, kinds[2] = { { 0 }, { 0 } };

	for (int l = 0; l < 10; l++) {
		const uint8_t *from = a->raw + (size_t)(y0 + l) * h->stride + (size_t)(even >> 2) * 5;
		merge_sites v = merge_unpack(from, (even & 2) != 0);
		float k[2], more[2];

		if (x0 & 1) {
			v = __builtin_shufflevector(v, v, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 15);
		}
		brightest = (brightest & (brightest > v)) | (v & ~(brightest > v));
		v -= (int16_t)black;
		for (int n = 0; n < 2; n++) {
			const int c = s->colour[((y0 + l) & 1) * 2 + ((x0 + n) & 1)];
			const float times = a->times * s->p.wb[c];

			k[n] = times * (shade[c][0] + shade[c][1] * ((float)ix - 4.5f) + shade[c][2] * ((float)(iy + l) - 4.5f));
			more[n] = times * shade[c][1];
		}
		const merge_line ka = { k[0], k[1], k[0], k[1], k[0], k[1], k[0], k[1] }, ma = { more[0], more[1], more[0], more[1], more[0], more[1], more[0], more[1] };
		const merge_line wide = __builtin_convertvector(__builtin_shufflevector(v, v, 0, 1, 2, 3, 4, 5, 6, 7), merge_line) * (ka + ma * first_a);
		const super_four rest = __builtin_convertvector(__builtin_shufflevector(v, v, 8, 9, 10, 11), super_four) * (ka.lo + ma.lo * first_b);
		/* (of the roots, for a small difference: the levels' over twice the root) */
		const merge_line root = merge_more(is[l].a, 4 + ka * 0), end = __builtin_shufflevector(is[l].b, is[l].b, 0, 1, 2, 3, 0, 1, 2, 3), tail = merge_more(end, 4 + ka * 0);
		const merge_line one = 0.5f * merge_one_over(root), two = 0.5f * merge_one_over(tail), most = f->most + ka * 0;
		const merge_line p = still_least(merge_more((wide + STILL_UNDER - root * root) * one, -most), most);
		const merge_line q = still_least(merge_more((__builtin_shufflevector(rest, rest, 0, 1, 2, 3, 0, 1, 2, 3) + STILL_UNDER - tail * tail) * two, -most), most);

		off[l].a = p;
		off[l].b = q.lo;
		kinds[l & 1] += p;
		if (l & 1) {
			const merge_line m = off[l].a + off[l - 1].a, n = __builtin_shufflevector(off[l].b + off[l - 1].b, off[l].b, 0, 1, 2, 3, -1, -1, -1, -1);
			const merge_line sums = __builtin_shufflevector(m, n, 0, 2, 4, 6, 8, 10, 8, 10) + __builtin_shufflevector(m, n, 1, 3, 5, 7, 9, 11, 9, 11);
			const merge_line sixth = { 1, 1, 1, 1, 1, 1, 0, 0 };

			cells += sums * sums * sixth;
		}
	}
	/* 3: near white a site says nothing; and is it the same thing that they saw? */
	for (int n = 0; n < 16; n++) {
		if (brightest[n] > black + (int)(0.9f * WHITE)) {
			return false;
		}
	}
	const float room = 2 * (f->noise[0] + f->noise[1]) + 16 * SUPER_LAID * SUPER_LAID * f->steep;
	float strange = 0;

	if (a->moved != NULL) {
		/* (as bright, and of another colour: grass where there was a stone. Four kinds of sites, twenty of each) */
		const float tint = (f->noise[0] + f->noise[1]) / 10 + 4 * SUPER_TINT * f->steep;
		float means = 0;

		for (int n = 0; n < 4; n++) {
			const merge_line k = kinds[n >> 1];
			const float mean = (k[n & 1] + k[(n & 1) + 2] + k[(n & 1) + 4] + k[(n & 1) + 6]) / 20;

			means += mean * mean;
		}
		strange = (merge_sum(cells) / (30 * room) + means / tint) / SUPER_ELSE;
	}
	const float says = 1 / (1 + strange * strange);

	if (says < 0.02f) {
		return false;
	}

	/* each to the places near it: the site itself and those beside it, in three lines */
	float x_[3], y_[3], u_[3], v_[3];

	for (int n = 0; n < 3; n++) {
		x_[n] = super_bell((float)(n - 1) - ax, SUPER_NEAR);
		y_[n] = super_bell((float)(n - 1) - ay, SUPER_NEAR);
		/* (red's and blue's sites lie as this frame lies on the first: the very place, or both beside it) */
		u_[n] = ((ix ^ n) & 1) != 0 ? super_bell((float)(n - 1) - ax, SUPER_NEAR_TWO) : 0;
		v_[n] = ((iy ^ n) & 1) != 0 ? super_bell((float)(n - 1) - ay, SUPER_NEAR_TWO) : 0;
	}
	const float xs = x_[0] + x_[2], ys = y_[0] + y_[2], xx = x_[0] * x_[0] + x_[2] * x_[2], yy = y_[0] * y_[0] + y_[2] * y_[2];
	const float x1 = x_[1] * x_[1], y1 = y_[1] * y_[1];
	merge_line own[10], beside[10], two[10];
	const int odd = (ix ^ iy) & 1, green = s->colour[0] == 1 ? 0 : 1;       /* green is where line and column together are even, or odd */
	const merge_whole step = { 0, -1, 0, -1, 0, -1, 0, -1 };

	for (int l = 0; l < 10; l++) {
		const merge_line wide = __builtin_shufflevector(off[l].b, off[l].b, 0, 1, 2, 3, -1, -1, -1, -1);

		own[l] = x_[1] * SUPER_FROM(off[l].a, wide, 1);
		beside[l] = x_[0] * off[l].a + x_[2] * SUPER_FROM(off[l].a, wide, 2);
		two[l] = u_[0] * off[l].a + u_[1] * SUPER_FROM(off[l].a, wide, 1) + u_[2] * SUPER_FROM(off[l].a, wide, 2);
	}
	for (int l = 0; l < 8; l++) {
		/* the site there with the four corners, and the four that are beside it, above it and below */
		const merge_line in = y_[1] * own[l + 1] + y_[0] * beside[l] + y_[2] * beside[l + 2], out = y_[1] * beside[l + 1] + y_[0] * own[l] + y_[2] * own[l + 2];
		const merge_whole here = ((l ^ odd ^ green) & 1) != 0 ? step : ~step;   /* the places whose own site is green on this frame */

		sum[l] += says * (merge_line)(((merge_whole)in & here) | ((merge_whole)out & ~here));
		other[l] += says * (v_[0] * two[l] + v_[1] * two[l + 1] + v_[2] * two[l + 2]);
	}
	for (int e = 0; e < 2; e++) {
		const bool in = ((e ^ odd) & 1) == green;

		share[e] += says * (in ? x_[1] * y_[1] + xs * ys : xs * y_[1] + x_[1] * ys);
		squares[e] += says * says * a->times * (in ? x1 * y1 + xx * yy : xx * y1 + x1 * yy);
	}
	*other_share += says * (u_[0] + u_[1] + u_[2]) * (v_[0] + v_[1] + v_[2]);
	*other_squares += says * says * a->times * (u_[0] * u_[0] + u_[1] * u_[1] + u_[2] * u_[2]) * (v_[0] * v_[0] + v_[1] * v_[1] + v_[2] * v_[2]);
	return true;
}

/* lines [from, to) of green and its cells of the two others, from the first answer: both of them on a block's edge */
static void
still_super(struct still *s, int from, int to)
{
	const struct isp_merged *m = s->isp->merged;
	const int W = s->wide;
	struct super_first f = { .line = s->colour[0] == 0 || s->colour[1] == 0 ? 0 : 1 };

	uint32_t tally[3] = { 0 };

	f.column = s->colour[f.line * 2] == 0 ? 0 : 1;
	for (int y = from; y < to; y += SUPER_SIDE) {
		for (int l = 0; l < SUPER_SIDE; l++) {
			memcpy(still_line(&s->green, y + l), still_line(&s->guess, y + l), sizeof(float) * (size_t)W);
		}
		for (int l = 0; l < SUPER_SIDE / 2; l++) {
			for (int c = 0; c < 2; c++) {
				memcpy(still_line(&s->diff[0][c], (y >> 1) + l), still_line(&s->guess_diff[c], (y >> 1) + l), sizeof(float) * (size_t)(W / 2));
			}
		}
		/* (what lies beyond the picture is there for the steps that look around them) */
		if (y < 0 || y + SUPER_SIDE > s->height) {
			continue;
		}
		const float *less = still_less(s, y + SUPER_SIDE / 2, false) + STILL_PAD + SUPER_SIDE / 2;

		for (int x = 0; x + SUPER_SIDE <= s->width; x += SUPER_SIDE) {
			merge_line sum[8] = { 0 }, other[8] = { 0 }, least, most, mean = { 0 }, steep = { 0 }, over = { 0 };
			float share[2] = { 0 }, squares[2] = { 0 }, other_share = 0, other_squares = 0, shade[3][3];
			unsigned say = 0;

			for (int l = 0; l < 14; l++) {
				f.green[l] = still_line(&s->guess, y - 3 + l) + STILL_PAD + x - 3;
			}
			for (int l = 0; l < 8; l++) {
				f.over[0][l] = still_line(&s->guess_diff[0], (y >> 1) - 2 + l) + (STILL_PAD + x) / 2 - 2;
				f.over[1][l] = still_line(&s->guess_diff[1], (y >> 1) - 2 + l) + (STILL_PAD + x) / 2 - 2;
			}
			least = most = merge_load(f.green[2] + 3);
			for (int l = 2; l < 12; l++) {
				const merge_line v = merge_load(f.green[l] + 3), r = merge_load(f.green[l] + 4) - v, d = merge_load(f.green[l + 1] + 3) - v;

				least = still_least(least, v);
				most = merge_more(most, v);
				mean += v;
				steep += r * r + d * d;
			}
			f.steep = merge_sum(steep) / 160;
			const float level = merge_sum(mean) / 80;

			f.noise[0] = still_root_noise(level, s->p.wb[1], s->grain);
			if (f.steep < (SUPER_PLAIN + 4 * less[x]) * f.noise[0]) {
				continue;
			}
			for (int l = 2; l < 6; l++) {
				over += merge_load(f.over[0][l] + 2) + merge_load(f.over[1][l] + 2);
			}
			const float others = level + (over[0] + over[1] + over[2] + over[3]) / 32;
			float low = least[0], high = most[0];

			for (int i = 1; i < 8; i++) {
				low = least[i] < low ? least[i] : low;
				high = most[i] > high ? most[i] : high;
			}
			f.noise[1] = 0.5f * (still_root_noise(others, s->p.wb[0], s->grain) + still_root_noise(others, s->p.wb[2], s->grain));
			f.most = 4 * __builtin_sqrtf(f.noise[1] > f.noise[0] ? f.noise[1] : f.noise[0]) + 0.5f * (high - low);
			for (int c = 0; c < 3; c++) {
				super_shade(s->isp, s->width, s->height, (float)x + 3.5f, (float)y + 3.5f, c, shade[c]);
			}
			for (unsigned k = 0; k < m->parts; k++) {
				say += super_frame(s, &m->part[k], x, y, &f, (const float (*)[3])shade, sum, other, share, squares, &other_share, &other_squares);
			}
			tally[0]++;
			tally[2] += m->parts - say;
			if (say < 2) {
				continue;
			}
			tally[1]++;

			/* the mean of what they say, as far as it is more than noise */
			const float w0 = 1 / (share[0] + SUPER_FIRST), w1 = 1 / (share[1] + SUPER_FIRST), w2 = 1 / (other_share + SUPER_FIRST);
			const float n0 = SUPER_NOISE * f.noise[0] * squares[0] * w0 * w0, n1 = SUPER_NOISE * f.noise[0] * squares[1] * w1 * w1;
			const float n2 = SUPER_NOISE * f.noise[1] * other_squares * w2 * w2;

			for (int l = 0; l < SUPER_SIDE; l++) {
				const float a = l & 1 ? w1 : w0, b = l & 1 ? w0 : w1, na = l & 1 ? n1 : n0, nb = l & 1 ? n0 : n1;
				const merge_line by = { a, b, a, b, a, b, a, b }, noise = { na, nb, na, nb, na, nb, na, nb };
				float *g = still_line(&s->green, y + l) + STILL_PAD + x;
				merge_line v = sum[l] * by, u = other[l] * w2;

				v = v * v * v * merge_one_over(v * v + noise + 1e-6f);
				u = u * u * u * merge_one_over(u * u + n2 + 1e-6f) - v;
				still_put(g, still_over(merge_load(g) + v));

				/* (of the places without green in this line, red's or blue's) */
				const int c = (l & 1) == f.line ? 0 : 1, column = c == 0 ? f.column : 1 - f.column;
				float *d = still_line(&s->diff[0][c], (y + l) >> 1) + (STILL_PAD + x) / 2;
				const super_four its = column == 0 ? __builtin_shufflevector(u, u, 0, 2, 4, 6) : __builtin_shufflevector(u, u, 1, 3, 5, 7);
				super_four now;

				memcpy(&now, d, sizeof(now));
				now += its;
				memcpy(d, &now, sizeof(now));
			}
		}
	}
	for (int i = 0; i < 3 && m->tally != NULL; i++) {
		__atomic_fetch_add(&m->tally[i], tally[i], __ATOMIC_RELAXED);
	}
}
#endif
