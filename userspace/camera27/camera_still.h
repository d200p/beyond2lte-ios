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
 * there is, plus the reading's own. A piece of the picture is made with enough of the sensor around it that any way of cutting
 * it into pieces gives the same bytes.
 */
#ifndef CAMERA_STILL_H
#define CAMERA_STILL_H

#define STILL_PAD       24              /* sensor lines and columns around what is made: all that the steps reach */

/* beyond the sensor's edge the picture goes on as in a mirror; an odd site stays odd, so its colour is the same */
static inline int
still_mirror(int at, int size)
{
	at = at < 0 ? -at : at;
	return at >= size ? 2 * (size - 1) - at : at;
}

struct still {
	const struct isp *isp;
	const struct hakios_camera_frame *f;
	const uint8_t *raw;
	struct pipe p;
	int colour[4];
	int width, height;              /* the sensor's */
	int wide, first, lines;         /* the planes': columns with the pads, the first line's number (even), how many */
	struct still_grain grain;       /* one frame's noise */
	float rough;                    /* the noise's square that is left, over a binned site's at the least gain */
	float *mosaic, *green, *smooth, *diff[2], *tmp[2], *luma, *sharp, *chroma[2];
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

/* the noise's square left at each column of a line of the planes, over one frame's: 1 but where several were made one */
static void
still_less(const struct still *s, int j, float *restrict o)
{
	const struct isp_merged *m = s->isp->merged;

	if (m == NULL) {
		for (int x = 0; x < s->wide; x++) {
			o[x] = 1;
		}
		return;
	}
	const float *row = m->less + (size_t)((still_mirror(s->first + j, s->height) + 4) / 8) * m->tiles_w;

	for (int x = 0; x < s->wide; x++) {
		o[x] = row[(still_mirror(x - STILL_PAD, s->width) + 4) / 8];
	}
}

/* 1: the lines as the sensor has them, levels in the tone curve's steps, every colour as bright as a grey makes it */
static void
still_levels(struct still *s, int *line)
{
	const float cells_w = s->width > 2 ? (float)(s->width / 2 - 1) : 1, cells_h = s->height > 2 ? (float)(s->height / 2 - 1) : 1;

	for (int j = 0; j < s->lines; j++) {
		const int y = still_mirror(s->first + j, s->height);
		float *restrict o = s->mosaic + (size_t)j * s->wide;
		float node[2][LSC_W];

		const float *merged = s->isp->merged != NULL ? s->isp->merged->mosaic + (size_t)y * s->width : NULL;

		if (merged == NULL) {
			unpack_line(s->f, s->raw, y, line);
		}
		if (s->isp->lsc.on) {
			const float gy = (float)(y / 2) / cells_h * (LSC_H - 1);
			int row = (int)gy;

			row = row > LSC_H - 2 ? LSC_H - 2 : row;
			for (int k = 0; k < 2; k++) {
				const float (*g)[LSC_W] = s->isp->lsc.gain[s->colour[(y & 1) * 2 + k]], (*o)[LSC_W] = s->isp->local;

				for (int i = 0; i < LSC_W; i++) {
					const float up = g[row][i] * o[row][i];

					node[k][i] = up + (g[row + 1][i] * o[row + 1][i] - up) * (gy - row);
				}
			}
		}
		for (int k = 0; k < 2; k++) {
			const float times = s->p.wb[s->colour[(y & 1) * 2 + k]], clip = s->p.clip;
			/* (with a range: what the sensor could not tell from white is white before the shading, or it would be pink) */
			const float most = s->isp->range > 1 ? clip * (merged != NULL ? s->isp->merged->times : 1) / s->isp->range : clip * 1000;

			for (int x = k; x < s->width; x += 2) {
				float v = (merged != NULL ? merged[x] : line[x]) * times;

				v = v > most ? most : v;
				if (s->isp->lsc.on) {
					const float gx = (float)(x / 2) / cells_w * (LSC_W - 1);
					const int n = (int)gx > LSC_W - 2 ? LSC_W - 2 : (int)gx;

					v *= node[k][n] + (node[k][n + 1] - node[k][n]) * (gx - n);
				}
				o[STILL_PAD + x] = v > clip ? clip : v;
			}
		}
		for (int x = 1; x <= STILL_PAD; x++) {
			o[STILL_PAD - x] = o[STILL_PAD + still_mirror(-x, s->width)];
			o[STILL_PAD + s->width - 1 + x] = o[STILL_PAD + still_mirror(s->width - 1 + x, s->width)];
		}
	}
	/* the broken sites: compared with lines two away, so what is put right is written apart */
	const float slack[3] = { 3 * s->p.wb[0], 3 * s->p.wb[1], 3 * s->p.wb[2] };

	for (int j = 2; j < s->lines - 2; j++) {
		const float *restrict m = s->mosaic + (size_t)j * s->wide;
		float *restrict o = s->smooth + (size_t)j * s->wide;
		const int y = (s->first + j) & 1;

		memcpy(o, m, sizeof(*o) * (size_t)s->wide);
		for (int k = 0; k < 2; k++) {
			const int c = s->colour[y * 2 + k];
			const float times = s->p.wb[c];

			for (int x = 2 + k; x < s->wide - 2; x += 2) {
				const float a = m[x - 2], b = m[x + 2], u = m[x - 2 * s->wide], d = m[x + 2 * s->wide];
				float most = a > b ? a : b, least = a > b ? b : a;

				most = u > most ? u : most;
				most = d > most ? d : most;
				least = u < least ? u : least;
				least = d < least ? d : least;
				const float room = slack[c] + 4 * __builtin_sqrtf(still_noise(most, times, s->grain));

				o[x] = m[x] > most + room ? most : m[x] < least - room ? least : m[x];
			}
		}
	}
	for (int j = 2; j < s->lines - 2; j++) {
		float *restrict o = s->mosaic + (size_t)j * s->wide;
		const float *restrict m = s->smooth + (size_t)j * s->wide;

		for (int x = 0; x < s->wide; x++) {
			o[x] = still_root(m[x]);
		}
	}
}

/* 2: green everywhere, and the other colour's difference from it, a cell each */
static void
still_green(struct still *s)
{
	const int W = s->wide;
	const float white = still_root(s->p.clip);

	for (int j = 2; j < s->lines - 2; j++) {
		const float *restrict m = s->mosaic + (size_t)j * W;
		float *restrict g = s->green + (size_t)j * W;
		const int y = (s->first + j) & 1, k = s->colour[y * 2] == 1 ? 1 : 0;        /* the column that has no green */
		const int which = s->colour[y * 2 + k] == 0 ? 0 : 1;
		float *restrict diff = s->diff[which] + (size_t)(j / 2) * (W / 2);

		memcpy(g, m, sizeof(*g) * (size_t)W);
		for (int i = 1; i < W / 2 - 1; i++) {
			const int x = 2 * i + k;
			const float l = m[x - 1], r = m[x + 1], u = m[x - W], d = m[x + W], own = m[x];
			const float across = 2 * own - m[x - 2] - m[x + 2], down = 2 * own - m[x - 2 * W] - m[x + 2 * W];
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

/*
 * 3: the differences averaged with those of the 5x5 cells around, `step` cells apart, that could be the same colour. A
 * neighbour counts in full when it is the same, and not at all a little over twice the expected noise away.
 */
static void
still_colours(struct still *s, int step, int from, int to)
{
	const int W = s->wide / 2;
	const int r = s->colour[0] == 0 || s->colour[1] == 0 ? 0 : 1;   /* the line of a cell that has red */
	float *restrict total = s->tmp[0] + (size_t)(s->lines / 2) * W, *restrict red = total + W, *restrict blue = red + W, *restrict limit = blue + W, *restrict less = limit + W;
	const int column = s->colour[r * 2] == 0 ? 0 : 1;

	for (int j = from; j < to; j++) {
		const float *restrict dr = s->diff[0] + (size_t)j * W, *restrict db = s->diff[1] + (size_t)j * W;
		const float *restrict g = s->green + (size_t)(2 * j + r) * s->wide;
		float *restrict or = s->tmp[0] + (size_t)j * W, *restrict ob = s->tmp[1] + (size_t)j * W;

		still_less(s, 2 * j, less);
		for (int i = 0; i < W; i++) {
			const float v = g[2 * i + column], green = still_root_noise(v, s->p.wb[1], s->grain);
			const float n = still_root_noise(v + dr[i], s->p.wb[0], s->grain) + still_root_noise(v + db[i], s->p.wb[2], s->grain) + 1.5f * green;

			total[i] = 1;
			red[i] = dr[i];
			blue[i] = db[i];
			limit[i] = 1 / (5 * n * less[2 * i] + 0.01f);
		}
		for (int v = -2; v <= 2; v++) {
			for (int h = -2; h <= 2; h++) {
				const float *restrict nr = dr + (ptrdiff_t)v * step * W + h * step, *restrict nb = db + (ptrdiff_t)v * step * W + h * step;

				if (v == 0 && h == 0) {
					continue;
				}
				for (int i = 2 * step; i < W - 2 * step; i++) {
					const float a = nr[i] - dr[i], b = nb[i] - db[i];
					float w = 1 - (a * a + b * b) * limit[i];

					w = w < 0 ? 0 : w;
					total[i] += w;
					red[i] += w * nr[i];
					blue[i] += w * nb[i];
				}
			}
		}
		for (int i = 0; i < W; i++) {
			or[i] = red[i] / total[i];
			ob[i] = blue[i] / total[i];
		}
	}
	for (int j = from; j < to; j++) {
		memcpy(s->diff[0] + (size_t)j * W, s->tmp[0] + (size_t)j * W, sizeof(float) * (size_t)W);
		memcpy(s->diff[1] + (size_t)j * W, s->tmp[1] + (size_t)j * W, sizeof(float) * (size_t)W);
	}
}

/* 4: green, `most` of the way towards the mean of the eight around that are like it */
static void
still_calm(struct still *s, int from, int to, float *restrict total, float *restrict sum, float *restrict limit, float *restrict less)
{
	const float most = s->rough <= 1 ? 0.25f * s->rough : s->rough >= 16 ? 0.7f : 0.25f + 0.45f * (s->rough - 1) / 15;
	const int W = s->wide;

	for (int j = from; j < to; j++) {
		const float *restrict g = s->green + (size_t)j * W, *restrict u = g - W, *restrict d = g + W;
		float *restrict o = s->smooth + (size_t)j * W;

		const float *const around[8] = { u - 1, u, u + 1, g - 1, g + 1, d - 1, d, d + 1 };

		still_less(s, j, less);
		for (int x = 1; x < W - 1; x++) {
			total[x] = 1;
			sum[x] = 0;
			/* (by the level around it: a site the noise has made dark would be taken for one with little noise) */
			const float level = (4 * g[x] + g[x - 1] + g[x + 1] + u[x] + d[x]) * 0.125f;

			limit[x] = 1 / (9 * still_root_noise(level > g[x] ? level : g[x], s->p.wb[1], s->grain) * less[x] + 0.01f);
		}
		for (int i = 0; i < 8; i++) {
			const float *n = around[i];

			for (int x = 1; x < W - 1; x++) {
				const float a = n[x] - g[x];
				float w = 1 - a * a * limit[x];

				w = w < 0 ? 0 : w;
				total[x] += w;
				sum[x] += w * a;
			}
		}
		for (int x = 1; x < W - 1; x++) {
			o[x] = g[x] + most * sum[x] / total[x];
		}
		o[0] = g[0];
		o[W - 1] = g[W - 1];
	}
}

/* 5: brightness and the two colours, full range, 0 to 255 with what is after the point */
static void
still_curve(struct still *s, int from, int to, float *red, float *blue)
{
	const int W = s->wide, H = W / 2, rl = s->colour[0] == 0 || s->colour[1] == 0 ? 0 : 1, rc = s->colour[rl * 2] == 0 ? 0 : 1;
	const float *restrict curve = s->isp->curve;    /* (between its steps too: the darks are raised, and a step of it is several of 255) */
	const struct pipe q = s->p;

	for (int j = from; j < to; j++) {
		const int y = (s->first + j) & 1, cell = j / 2;
		const float *restrict g = s->smooth + (size_t)j * W;
		float *restrict oy = s->luma + (size_t)j * W, *restrict cb = s->chroma[0] + (size_t)j * W, *restrict cr = s->chroma[1] + (size_t)j * W;

		/* the differences where this line's sites are: a colour's own sites are every other line and column */
		for (int c = 0; c < 2; c++) {
			const int own = c == 0 ? rl : 1 - rl, column = c == 0 ? rc : 1 - rc;
			const float *restrict a = s->diff[c] + (size_t)(y == own ? cell : own == 1 ? cell - 1 : cell) * H;
			const float *restrict b = y == own ? a : a + H;
			float *restrict o = c == 0 ? red : blue;

			for (int i = 1; i < H - 1; i++) {
				const float here = (a[i] + b[i]) * 0.5f;

				o[2 * i + column] = here;
				o[2 * i + 1 - column] = column == 0 ? (here + (a[i + 1] + b[i + 1]) * 0.5f) * 0.5f : (here + (a[i - 1] + b[i - 1]) * 0.5f) * 0.5f;
			}
		}
		for (int x = 2; x < W - 2; x++) {
			float v[3] = { g[x] + red[x], g[x], g[x] + blue[x] };
			float t[3];

			for (int c = 0; c < 3; c++) {
				v[c] = v[c] > 0 ? v[c] * v[c] - STILL_UNDER : -STILL_UNDER;
				v[c] = v[c] > q.clip ? q.clip : v[c];
			}
			for (int c = 0; c < 3; c++) {
				const float m = q.m[c][0] * v[0] + q.m[c][1] * v[1] + q.m[c][2] * v[2];

				const float at = m < 0 ? 0 : m > 4095 ? 4095 : m;
				const int n = (int)at;

				t[c] = curve[n] + (curve[n + 1] - curve[n]) * (at - n);
			}
			oy[x] = 0.299f * t[0] + 0.587f * t[1] + 0.114f * t[2];
			cb[x] = -0.168736f * t[0] - 0.331264f * t[1] + 0.5f * t[2];
			cr[x] = 0.5f * t[0] - 0.418688f * t[1] - 0.081312f * t[2];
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
		const float *restrict m = s->luma + (size_t)j * W, *restrict u = m - W, *restrict d = m + W;
		float *restrict o = s->sharp + (size_t)j * W;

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

void
isp_render_still_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	struct still s = { .isp = isp, .f = f, .raw = raw, .width = (int)f->width, .height = (int)f->height };
	uint32_t x0, y0, cw, ch;

	first_row &= ~1u;
	end_row = end_row > height ? height : end_row;
	if (first_row >= end_row || width == 0 || s.width < 64 || s.height < 64) {
		return;
	}
	crop(isp, f, width, height, &x0, &y0, &cw, &ch);
	cfa(f->bayer, s.colour);
	pipe_init(isp, &s.p);

	s.grain = isp->merged != NULL ? (struct still_grain){ isp->merged->per, isp->merged->reading } : still_grain(f);
	if (isp->merged != NULL && (isp->merged->width != s.width || isp->merged->height != s.height)) {
		return;
	}
	/* how rough: the noise's square that is left at a middling level, over a binned site's at the least gain */
	s.rough = still_noise(100, 1, s.grain) * (isp->merged != NULL ? isp->merged->mean : 1) / (100 / STILL_GRAINS);

	/* where a row or column of the picture is on the sensor; its rows go up when it is turned */
	const float sx = 2.0f * cw / width, sy = 2.0f * ch / height;
	const uint32_t up = isp->turned ? height - end_row : first_row, down = isp->turned ? height - 1 - first_row : end_row - 1;
	const int top = (int)(2.0f * y0 + (up + 0.5f) * sy - 0.5f) - 2, bottom = (int)(2.0f * y0 + (down + 0.5f) * sy - 0.5f) + 4;

	s.first = (top - (STILL_PAD - 2)) & ~1;
	s.lines = ((bottom + STILL_PAD - s.first) | 1) + 1;
	s.wide = s.width + 2 * STILL_PAD;
	if (s.first < 1 - s.height || s.first + s.lines > 2 * s.height - 2) {
		return;                 /* (never: a mirror is as long as what is before it) */
	}

	const size_t plane = (size_t)s.wide * s.lines, cells = plane / 4;
	float *memory = malloc(sizeof(float) * (7 * plane + 4 * cells + 10 * (size_t)s.wide + 5 * (size_t)width) + sizeof(int) * (s.f->width + 8 + width));

	if (memory == NULL) {
		return;
	}
	s.mosaic = memory;
	s.green = s.mosaic + plane;
	s.smooth = s.green + plane;
	s.luma = s.smooth + plane;
	s.sharp = s.luma + plane;
	s.chroma[0] = s.sharp + plane;
	s.chroma[1] = s.chroma[0] + plane;
	s.diff[0] = s.chroma[1] + plane;
	s.diff[1] = s.diff[0] + cells;
	s.tmp[1] = s.diff[1] + cells;
	s.tmp[0] = s.tmp[1] + cells;                    /* (with four rows of cells and one of sites after it, still_colours()'s) */
	float *row = s.tmp[0] + cells + 3 * (size_t)s.wide, *red = row + 2 * (size_t)s.wide, *blue = red + 2 * (size_t)s.wide;
	float *less = blue + 2 * (size_t)s.wide, *weights = less + (size_t)s.wide;
	int *line = (int *)(void *)(weights + 5 * (size_t)width), *column = line + s.f->width + 8;

	still_levels(&s, line);
	memset(s.diff[0], 0, sizeof(float) * cells * 2);
	still_green(&s);
	still_colours(&s, 1, 3, s.lines / 2 - 3);
	if (s.rough > 4) {
		still_colours(&s, 2, 7, s.lines / 2 - 7);       /* in the dark the blotches are larger */
	}
	still_calm(&s, 15, s.lines - 15, row, red, blue, less);
	still_curve(&s, 16, s.lines - 16, red, blue);
	still_sharpen(&s, 17, s.lines - 17);

	for (uint32_t x = 0; x < width; x++) {
		const float at = 2.0f * x0 + ((isp->turned ? width - 1 - x : x) + 0.5f) * sx - 0.5f + STILL_PAD;

		column[x] = (int)at;
		still_cubic(at - (int)at, weights + 4 * (size_t)x);
	}
	const float yk = video_range ? 219.0f / 255 : 1, yo = video_range ? 16 : 0, ck = video_range ? 224.0f / 255 : 1;

	for (uint32_t r = first_row; r < end_row; r++) {
		const float at = 2.0f * y0 + ((isp->turned ? height - 1 - r : r) + 0.5f) * sy - 0.5f - s.first;
		const float *restrict a = s.sharp + (size_t)((int)at - 1) * s.wide, *restrict b = a + s.wide, *restrict c = b + s.wide, *restrict d = c + s.wide;
		uint8_t *restrict o = y + (size_t)r * y_stride;
		float w[4];

		still_cubic(at - (int)at, w);
		for (int x = 0; x < s.wide; x++) {
			row[x] = a[x] * w[0] + b[x] * w[1] + c[x] * w[2] + d[x] * w[3];
		}
		for (uint32_t x = 0; x < width; x++) {
			const float *m = row + column[x] - 1, *k = weights + 4 * (size_t)x;

			const float v = m[0] * k[0] + m[1] * k[1] + m[2] * k[2] + m[3] * k[3];

			o[x] = (uint8_t)(yo + yk * (v < 0 ? 0 : v > 255 ? 255 : v) + 0.5f);
		}
	}
	/* a pair of colours for 2x2 pixels, taken in the middle of them */
	for (uint32_t r = first_row / 2; r < (end_row + 1) / 2; r++) {
		const uint32_t second = 2 * r + 1 < height ? 1 : 0;
		const float middle = 2 * r + 0.5f * second, at = 2.0f * y0 + ((isp->turned ? height - 1 - middle : middle) + 0.5f) * sy - 0.5f - s.first;
		const size_t j = (size_t)(int)at * s.wide;
		const float t = at - (int)at;
		uint8_t *restrict o = uv + (size_t)r * uv_stride;

		for (uint32_t i = 0; i < (width + 1) / 2; i++) {
			const float mid = 2 * i + (2 * i + 1 < width ? 0.5f : 0);
			const float ax = 2.0f * x0 + ((isp->turned ? width - 1 - mid : mid) + 0.5f) * sx - 0.5f + STILL_PAD, h = ax - (int)ax;

			for (int c = 0; c < 2; c++) {
				const float *m = s.chroma[c] + j + (int)ax, *n = m + s.wide;

				o[2 * i + c] = still_byte(128 + ck * ((m[0] * (1 - h) + m[1] * h) * (1 - t) + (n[0] * (1 - h) + n[1] * h) * t));
			}
		}
	}
	free(memory);
}
#endif
