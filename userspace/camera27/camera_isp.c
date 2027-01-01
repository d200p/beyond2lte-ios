/*
 * The cameras' frames made into pictures by the processor (see camera_isp.h): one pixel per 2x2
 * cell, the nearest cell for each pixel of the picture (previews), or every pixel of the sensor
 * (stills: camera_still.h); per pixel, in this order: the black level off, lens shading (a grid of gains per
 * colour, when there is one), the white balance's and AE's gains, the colour matrix, the tone curve
 * (isp_tone()). Grey-world white balance. The colour matrix and the lens shading come from the camera's own
 * tuning (isp_load_tuning(), isp_tune()), or are what is typical of a phone's (isp_general()).
 */
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include "camera_isp.h"
#include "camera_sensors.h"

#define WHITE           959             /* 1023 less the black level of 64 */
#define LUT_WHITE       3836            /* WHITE in the gamma table's steps */

void
isp_init(struct isp *isp)
{
	memset(isp, 0, sizeof(*isp));
	isp->wb[0] = isp->wb[1] = isp->wb[2] = 1;
	isp->digital = 1;
	isp->beat_ns = 10e6;            /* (cam_beat, in microseconds) */
	isp->zoom = 1;
	for (int i = 0; i < 3; i++) {
		isp->ccm[i][i] = 1;
	}
	for (int i = 0; i < 4096; i++) {
		double v = i >= LUT_WHITE ? 1 : (double)i / LUT_WHITE;

		v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
		isp->srgb[i] = (float)(v * 255);
		isp->gamma[i] = (uint8_t)(v * 255 + 0.5);
		isp->curve[i] = (float)(v * 255);
	}
	isp->curve[4096] = 255;
	for (int i = 0; i < 1024; i++) {        /* (a level's logarithm; what is black is not without an end) */
		isp->logs[i] = logf((i >= WHITE ? 1 : (float)i / WHITE) + 0.002f);
	}
	for (int y = 0; y < LSC_H; y++) {
		for (int x = 0; x < LSC_W; x++) {
			isp->local[y][x] = 1;
		}
	}
	isp->corner[0] = 0.4f;
	isp->detail = 1.2f;
}

/*
 * The tone: what makes a picture out of the sensor's levels.
 *
 * Out of doors the sky is many times as bright as the ground, and the exposure is held back so that it does not turn white
 * (isp_ae()). With sRGB's curve alone all the rest is then dark: the photographs of boot 162 had 40 to 80 of 255 in the
 * mean, and raising the darks by as much as AE had held back, as it was done until then, was not nearly enough. So the scene
 * itself says how much:
 *
 *  - its key is the mean of its levels' logarithms, the middle counting for more; a picture looks well lit with a key of about a
 *    seventh of white. What is brighter than a middle grey counts as one: a sky over half of the picture does not make the
 *    ground under it any brighter. The levels are raised to the power that brings the key there: the darks by a lot, the lights drawn together,
 *    white stays white. No level by more than `most', less in the dark, where it would be the noise that is raised;
 *  - some of it is the place's own (local): where it is dark around, up to two and a half times as much, so that the sky keeps its clouds and the
 *    ground is not flat. It is laid over the lens shading's grid, coarse and smooth: no edge is seen;
 *  - what hardly anything is darker than is black: haze and the lens's own stray light would be raised too;
 *  - more contrast around the middle, as a print has, and the more the levels were drawn together. The colours, which that
 *    makes paler, are made up for in the colour matrix (isp_general()).
 *
 * At night a picture is to look like night: the key is lower. The slider's more or less light is in the levels already, and the
 * key wanted goes with it. Locked with the exposure. A little of the way at a time, so that it is not seen to happen.
 */
#define TONE_KEY        0.145f
#define TONE_KEY_NIGHT  0.09f
#define TONE_LOCAL      0.4f
#define TONE_POWER      0.5f
#define TONE_BLACK      0.012f
/*
 * The table, for a white of `range' times the sensor's. Up to TONE_BEND of white the picture is what it is with a range of 1; from
 * there on everything up to `range' is drawn into what is left, evenly at first and by less and less.
 */
#define TONE_BEND       0.35f
static void
tone_curve(struct isp *isp, const struct isp_toned *now, float range)
{
	const float least = 1 / (now->most * now->most * now->most), bend = 3 * (1 - now->power), one = cbrtf(least + 1);
	const float contrast = 0.2f + 0.36f * (1 - now->power), white = range * one / cbrtf(least + powf(range, bend));
	const float slope = (white - TONE_BEND) / (1 - TONE_BEND);

	for (int i = 0; i <= 4096; i++) {
		const float of = i >= LUT_WHITE ? range : (float)i / LUT_WHITE * range, v = of > now->black ? (of - now->black) * range / (range - now->black) : 0;
		float at = v * one / cbrtf(least + powf(v > 1e-6f ? v : 1e-6f, bend));

		if (range > 1 && at > TONE_BEND) {
			const float t = (at - TONE_BEND) / (white - TONE_BEND);

			at = TONE_BEND + (1 - TONE_BEND) * t * slope / (1 + (slope - 1) * t);
		}
		at *= LUT_WHITE;
		const int n = at >= LUT_WHITE ? LUT_WHITE - 1 : (int)at;
		const float t = (isp->srgb[n] + (isp->srgb[n + 1] - isp->srgb[n]) * (at - n)) / 255;

		isp->curve[i] = (t + contrast * (t * t * (3 - 2 * t) - t)) * 255;
		isp->curve[i] = isp->curve[i] > 255 ? 255 : isp->curve[i];
		if (i < 4096) {
			isp->gamma[i] = (uint8_t)(isp->curve[i] + 0.5f);
		}
	}
}

void
isp_tone(struct isp *isp, const struct isp_stats *s, float gain, float lux)
{
	const bool first = !(isp->toned.power > 0);
	const float share = first ? 1 : 0.12f, night = lux <= 300 ? 0 : lux >= 420 ? 1 : (lux - 300) / 120;
	const float bias = isp->bias > 0 ? isp->bias : 1;
	struct isp_toned want;
	float place[LSC_H][LSC_W], sorted[LSC_H * LSC_W], all = 0, weights = 0, high, key, target;

	want.most = gain <= 2 ? 4.2f : gain >= 16 ? 2.2f : 4.2f - 2 * log2f(gain / 2) / 3;
	want.black = s->low * 0.8f > TONE_BLACK ? TONE_BLACK : s->low * 0.8f;
	/* the places: smoothed with their neighbours, and against the brightest tenth of them */
	for (int y = 0; y < LSC_H; y++) {
		for (int x = 0; x < LSC_W; x++) {
			float sum = 0, n = 0;

			for (int v = -1; v <= 1; v++) {
				for (int h = -1; h <= 1; h++) {
					if (y + v >= 0 && y + v < LSC_H && x + h >= 0 && x + h < LSC_W) {
						const float w = (v == 0 ? 2.0f : 1) * (h == 0 ? 2 : 1);

						sum += w * s->around[y + v][x + h];
						n += w;
					}
				}
			}
			place[y][x] = sum / n;
			int at = y * LSC_W + x;

			for (; at > 0 && sorted[at - 1] > place[y][x]; at--) {
				sorted[at] = sorted[at - 1];
			}
			sorted[at] = place[y][x];
		}
	}
	high = sorted[LSC_H * LSC_W * 9 / 10];
	const float room = logf(1 + (want.most - 1) / 2.133f);

	for (int y = 0; y < LSC_H; y++) {
		for (int x = 0; x < LSC_W; x++) {
			const float dx = (x - (LSC_W - 1) / 2.0f) / ((LSC_W - 1) / 2.0f), dy = (y - (LSC_H - 1) / 2.0f) / ((LSC_H - 1) / 2.0f);
			const float w = 1 / (1 + 1.5f * (dx * dx * 0.64f + dy * dy * 0.36f));
			float more = (high - place[y][x]) * TONE_LOCAL;

			more = more < 0 ? 0 : more > room ? room : more;
			all += w * more;
			weights += w;
			isp->local[y][x] += (expf(more) - isp->local[y][x]) * (first ? 1 : 0.08f);
		}
	}
	key = s->key + all / weights;
	if (s->spot_cells >= 16) {
		key = 0.25f * key + 0.75f * s->spot_key;        /* (what was tapped is what is to look right) */
	}
	key = (expf(key) - want.black) / (1 - want.black);
	target = (TONE_KEY + (TONE_KEY_NIGHT - TONE_KEY) * night) * bias;
	target = target > 0.45f ? 0.45f : target;
	want.power = key > 0.0005f ? (key < target ? logf(target) / logf(key) : 1) : TONE_POWER;
	want.power = want.power < TONE_POWER ? TONE_POWER : want.power;
	if (first || !isp->ae_locked) {
		isp->tone.power += (want.power - isp->tone.power) * share;
		isp->tone.most += (want.most - isp->tone.most) * share;
		isp->tone.black += (want.black - isp->tone.black) * share;
	}
	const struct isp_toned now = isp->tone;

	if (!first && fabsf(now.power - isp->toned.power) < 0.004f && fabsf(now.most - isp->toned.most) < 0.05f &&
	    fabsf(now.black - isp->toned.black) < 0.0003f) {
		return;
	}
	isp->toned = now;
	tone_curve(isp, &now, 1);
}

/* a photograph's: with more above the sensor's white, its own frames' tone and the rest rolled off */
void
isp_tone_range(struct isp *isp, float range)
{
	const struct isp_toned plain = { 1, 1, 0 };     /* (before the first isp_tone()) */

	isp->range = range;
	tone_curve(isp, isp->tone.power > 0 ? &isp->tone : &plain, range);
}

/*
 * For a sensor whose own tuning there is none of (round 148: all four of the S10's). Until now that meant none at all: colours
 * as the sensor sees them, whose red, green and blue overlap -- everything looked washed out -- and corners as dark as
 * the lens leaves them.
 *
 * The matrix is the one that turns the colours of a phone's sensor of these years, in daylight, into sRGB's; between two such
 * sensors it differs by less than either does from none. (Round 149: the S10's four have their own, isp_own_tuning(): the
 * wide one's red wants 0.9 of green taken off it where the typical one takes 0.27, and everything still looked washed out.)
 * It makes the noise larger, so in the dark there is less of it. Where the tone draws the levels together (isp_tone()) the
 * colours go with them, and are made as much stronger here. Greys stay grey in all of it.
 *
 * The corners get what the lens loses there (isp->corner, isp_own_tuning()), or 1.4 times the middle where that is not known:
 * too little rather than too much, which would show as a bright frame.
 */
static float lamplight(float cct);

/* the measured table for the aperture in force (NULL: none), and how much of its shade that aperture has */
static int
shade_now(const struct isp *isp, float *closed)
{
	const bool small = isp->iris && isp->aperture == 24;

	if (isp->shade != NULL && isp->shade->tables > 1) {
		*closed = 1;
		return small ? 1 : 0;
	}
	/* (a smaller aperture is less cut off by the lens's own rim: by how much is not measured yet) */
	*closed = small ? 0.7f : 1;
	return isp->shade != NULL && isp->shade->tables != 0 ? 0 : -1;
}

void
isp_corner(const struct isp *isp, float corner[2])
{
	float closed;
	const int table = shade_now(isp, &closed);

	for (int i = 0; i < 2; i++) {
		corner[i] = closed * (table >= 0 ? isp->shade->table[table].corner[i] : isp->corner[i]);
	}
}

void
isp_general(struct isp *isp, float gain)
{
	static const float typical[9] = { 1.45f, -0.27f, -0.18f, -0.20f, 1.44f, -0.24f, -0.01f, -0.45f, 1.46f };
	const float some = gain <= 4 ? 1 : gain >= 16 ? 0.5f : 1 - 0.5f * (gain - 4) / 12;
	const bool own = isp->tuning != NULL && isp->tuning->own;
	const float lamp = own ? lamplight(isp_cct(isp)) : 0;
	float closed;
	const int table = shade_now(isp, &closed);

	for (int i = 0; i < 9; i++) {
		const float m = own ? (1 - lamp) * isp->tuning->to_srgb[0][i] + lamp * isp->tuning->to_srgb[1][i] : typical[i];

		isp->ccm[i / 3][i % 3] = (i % 4 == 0 ? 1 - some : 0) + some * m;
	}
	const float strong = isp->tone.power > 0 ? 1 + 0.4f * (1 / isp->tone.power - 1) * some : 1;

	if (strong > 1.001f) {
		for (int j = 0; j < 3; j++) {
			const float bright = 0.2126f * isp->ccm[0][j] + 0.7152f * isp->ccm[1][j] + 0.0722f * isp->ccm[2][j];

			for (int c = 0; c < 3; c++) {
				isp->ccm[c][j] = bright + strong * (isp->ccm[c][j] - bright);
			}
		}
	}
	if (isp->lsc.on) {
		return;
	}
	for (int y = 0; y < LSC_H; y++) {
		for (int x = 0; x < LSC_W; x++) {
			const float dx = (x - (LSC_W - 1) / 2.0f) / ((LSC_W - 1) / 2.0f), dy = (y - (LSC_H - 1) / 2.0f) / ((LSC_H - 1) / 2.0f);
			/* the corner is 1 from the middle; the sensor is 4 by 3 */
			const float r2 = dx * dx * 0.64f + dy * dy * 0.36f;

			for (int c = 0; c < 3; c++) {
				isp->lsc.gain[c][y][x] = 1 + closed * (table >= 0 ? isp->shade->table[table].gain[c][y][x] - 1 :
				    isp->corner[0] * r2 + isp->corner[1] * r2 * r2);
			}
		}
	}
	isp->lsc.on = true;
}

/* where red and blue are in a cell (0 top left, 1 top right, 2 bottom left, 3 bottom right) */
static void
cell_places(uint32_t bayer, int *r, int *b)
{
	static const int red[4] = { 0, 1, 2, 3 }, blue[4] = { 3, 2, 1, 0 };

	*r = red[bayer & 3];
	*b = blue[bayer & 3];
}

/* the four values of the cell at cx of the pair of lines from `top' (above black, 0 and up) */
static inline void
cell(const uint8_t *top, const struct hakios_camera_frame *f, uint32_t cx, int v[4])
{
	const size_t stride = f->stride;
	const int black = (int)f->black;
	const uint8_t *g0 = top + (size_t)(cx >> 1) * 5, *g1 = g0 + stride;
	unsigned o = (cx & 1) * 2;

	v[0] = (g0[o] << 2 | (g0[4] >> (o * 2) & 3)) - black;
	v[1] = (g0[o + 1] << 2 | (g0[4] >> (o * 2 + 2) & 3)) - black;
	v[2] = (g1[o] << 2 | (g1[4] >> (o * 2) & 3)) - black;
	v[3] = (g1[o + 1] << 2 | (g1[4] >> (o * 2 + 2) & 3)) - black;
	/*
	 * Signed: not cut off at the black level. Cut there, the noise's lower half was thrown away and its
	 * upper half kept, a lift of every colour the same; then the white balance's gains (red ~2x, blue
	 * ~1.5x indoors, green 1x) made that lift purple in every dark and middle part of the picture (12 Nov,
	 * the S9: both cameras purple at 7-64x gain). The picture's own clamp is at its end (curve()).
	 */
}

/* the same, cut off at 0 (statistics that index by value) */
static inline void
cell_clamped(const uint8_t *top, const struct hakios_camera_frame *f, uint32_t cx, int v[4])
{
	cell(top, f, cx, v);
	for (int i = 0; i < 4; i++) {
		v[i] = v[i] < 0 ? 0 : v[i];
	}
}

float
isp_sharpness(const struct hakios_camera_frame *f, const uint8_t *raw, float x0, float y0, float x1, float y1, uint32_t block, float *level)
{
	enum { MAX_BLOCKS = 512 };
	const uint32_t BLOCK = block;
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	uint32_t cx0 = (uint32_t)(x0 * cells_w), cx1 = (uint32_t)(x1 * cells_w), cy0 = (uint32_t)(y0 * cells_h),
	    cy1 = (uint32_t)(y1 * cells_h);
	float above[MAX_BLOCKS], here[MAX_BLOCKS];
	double steps = 0, sum = 0;
	uint32_t blocks_w, rows = 0, n = 0;
	int r, b;

	cell_places(f->bayer, &r, &b);
	cx1 = cx1 > cells_w ? cells_w : cx1;
	cy1 = cy1 > cells_h ? cells_h : cy1;
	blocks_w = cx1 > cx0 ? (cx1 - cx0) / BLOCK : 0;
	blocks_w = blocks_w > MAX_BLOCKS ? MAX_BLOCKS : blocks_w;
	/*
	 * Green's mean over blocks of 2x2 cells, in the dark of 4x4, and the squares of the steps between neighbouring
	 * blocks: a cell's own noise is a quarter of itself in a block's mean, and the picture's edges are
	 * not -- in the dark, at 32x and more, the steps from cell to cell were the noise's alone and the
	 * focus went wherever it liked.
	 */
	for (uint32_t by = cy0; by + BLOCK <= cy1; by += BLOCK, rows++) {
		for (uint32_t bx = 0; bx < blocks_w; bx++) {
			int g = 0;      /* (signed, as cell()'s values: near black, a sum below it wrapped round to 4 billion) */

			for (uint32_t cy = by; cy < by + BLOCK; cy++) {
				const uint8_t *top = raw + (size_t)cy * 2 * f->stride;

				for (uint32_t cx = cx0 + bx * BLOCK; cx < cx0 + bx * BLOCK + BLOCK; cx++) {
					int v[4];

					cell(top, f, cx, v);
					for (int i = 0; i < 4; i++) {
						g += i != r && i != b ? v[i] : 0;
					}
				}
			}
			here[bx] = g / (2.0f * BLOCK * BLOCK);
			sum += here[bx];
			n++;
			if (bx > 0) {
				steps += (here[bx] - here[bx - 1]) * (here[bx] - here[bx - 1]);
			}
			if (rows > 0) {
				steps += (here[bx] - above[bx]) * (here[bx] - above[bx]);
			}
		}
		memcpy(above, here, sizeof(float) * blocks_w);
	}
	double mean = n ? sum / n : 0;

	if (level != NULL) {
		*level = (float)mean;
	}
	return mean > 0 ? (float)(steps / n / (mean * mean)) : 0;
}

void
isp_measure(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, struct isp_stats *s)
{
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	double sum[3] = { 0, 0, 0 }, grey[2] = { 0, 0 }, neutral[2] = { 0, 0 };
	const bool lens = isp != NULL && isp->lsc.on;
	float shade[3][LSC_W + 1];
	int r, b;
	uint32_t from_x = 0, from_y = 0, to_x = 0, to_y = 0;    /* AE's window in cells, when it is a small one */
	double spot = 0, key = 0, weights = 0, spot_key = 0;
	const float bright = isp != NULL ? isp->logs[WHITE / 5] : 0;    /* (the middle grey: see isp_tone()) */
	const float near_x = isp != NULL && isp->zoom > 1 ? 1 / isp->zoom : 1;
	uint32_t shown = 0;
	uint32_t dark[17] = { 0 }, places[LSC_H][LSC_W] = { { 0 } };
	const float per_cell = cells_w > 1 ? (float)(LSC_W - 1) / (float)(cells_w - 1) : 0;

	memset(s, 0, sizeof(*s));
	cell_places(f->bayer, &r, &b);
	if (isp != NULL && (isp->ae_window[2] - isp->ae_window[0]) * (isp->ae_window[3] - isp->ae_window[1]) < 0.6f) {
		from_x = (uint32_t)(isp->ae_window[0] * (float)cells_w);
		from_y = (uint32_t)(isp->ae_window[1] * (float)cells_h);
		to_x = (uint32_t)(isp->ae_window[2] * (float)cells_w);
		to_y = (uint32_t)(isp->ae_window[3] * (float)cells_h);
	}
	for (uint32_t cy = 0; cy < cells_h; cy += 4) {
		const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
		const float down = (cells_h > 1 ? (float)cy / (float)(cells_h - 1) : 0) * (LSC_H - 1), dy = down * (2.0f / (LSC_H - 1)) - 1;
		const float dy2 = dy * dy * 0.36f;

		if (lens) {             /* the lens's gains at this row, for each of its columns (lsc_at()'s sums, half of them done here) */
			const float gy = (cells_h > 1 ? (float)cy / (cells_h - 1) : 0) * (LSC_H - 1);
			const int y0 = gy >= LSC_H - 1 ? LSC_H - 2 : (int)gy;

			for (int c = 0; c < 3; c++) {
				for (int i = 0; i < LSC_W; i++) {
					shade[c][i] = isp->lsc.gain[c][y0][i] + (isp->lsc.gain[c][y0 + 1][i] - isp->lsc.gain[c][y0][i]) * (gy - (float)y0);
				}
				shade[c][LSC_W] = shade[c][LSC_W - 1];
			}
		}
		for (uint32_t cx = 0; cx < cells_w; cx += 4) {
			int v[4], g = 0, top_v = 0;

			cell(top, f, cx, v);
			for (int i = 0; i < 4; i++) {
				g += i != r && i != b ? v[i] : 0;
				top_v = v[i] > top_v ? v[i] : top_v;
			}
			g /= 2;
			/* zoomed, the light is measured where the picture is (the white balance has the whole frame: the same light) */
			const float across = (float)cx * per_cell * (2.0f / (LSC_W - 1)) - 1;
			const bool in = near_x >= 1 || (across > -near_x && across < near_x && dy > -near_x && dy < near_x);

			if (in) {
				sum[0] += v[r];
				sum[1] += g;
				sum[2] += v[b];
				shown++;
			}
			if (cx >= from_x && cx < to_x && cy >= from_y && cy < to_y) {
				spot += g;
				s->spot_cells++;
			}
			/*
			 * The white balance leaves out a cell with a colour near white -- a lamp, a screen:
			 * green, the most sensitive, stops there first and the cell would count as magenta --
			 * and one near black, where noise cut off at the black level is all there is.
			 */
			if (top_v < WHITE * 9 / 10 && g >= 24) {
				float cr = v[r] > 0 ? (float)v[r] : 0, cg = (float)g, cb = v[b] > 0 ? (float)v[b] : 0;

				/*
				 * As the picture will have it: the lens shading raises the corners several times, and
				 * the light there counts for that much more than in the frame as it comes.
				 */
				if (lens) {
					const float gx = (float)cx * per_cell;
					const int x0 = (int)gx;
					const float fx = gx - (float)x0;

					cr *= shade[0][x0] + (shade[0][x0 + 1] - shade[0][x0]) * fx;
					cg *= shade[1][x0] + (shade[1][x0 + 1] - shade[1][x0]) * fx;
					cb *= shade[2][x0] + (shade[2][x0 + 1] - shade[2][x0]) * fx;
				}
				/*
				 * Each cell's colour, not its light: summed, a lamp or a screen in the picture -- tens of
				 * times brighter than the room it is in -- would have the white balance to itself, and
				 * the room would be left the colour of its light.
				 */
				grey[0] += cr / cg;
				grey[1] += cb / cg;
				s->grey_cells++;
				/*
				 * Grey, or within a third of it in red and blue, with the white balance as it is: what
				 * the white balance should make grey, without the coloured things around it (the
				 * colour matrix makes any mistake in it twice as plain).
				 */
				if (isp != NULL) {
					float wr = cr * isp->wb[0] / cg, wb = cb * isp->wb[2] / cg;
					bool near = wr > 0.75f && wr < 1.33f && wb > 0.75f && wb < 1.33f;

					/*
					 * With the sensor's own colours known: what can be a grey under some light, whatever the white
					 * balance is at now. Grass, a blue door, a red jumper are not, and no longer pull it to them.
					 */
					if (isp->tuning != NULL && isp->tuning->own) {
						const float qr = cr / cg, qb = cb / cg, weight = 1 + (g > 600 ? 600 : g) * 0.005f;
						const int at = qr < 63.0f / 32 && qb < 63.0f / 32 ? isp->tuning->place[(int)(qr * 32)][(int)(qb * 32)] : GREY_PLACES;

						near = at < GREY_PLACES;
						if (near) {
							s->at[at] += weight;
							s->at_grey[at][0] += weight * qr;
							s->at_grey[at][1] += weight * qb;
						}
					}
					if (near) {
						neutral[0] += cr / cg;
						neutral[1] += cb / cg;
						s->neutral_cells++;
					}
				}
			}
			s->hist[g < 0 ? 0 : g >> 4 > 63 ? 63 : g >> 4] += in;
			s->cells++;
			if (isp != NULL) {
				/* for the tone: green's level as the picture will have it, by its logarithm */
				const float gx = (float)cx * per_cell, dx = gx * (2.0f / (LSC_W - 1)) - 1;
				const int x0 = (int)gx;
				const float seen = (float)(g < 0 ? 0 : g) * (lens ? shade[1][x0] + (shade[1][x0 + 1] - shade[1][x0]) * (gx - (float)x0) : 1);
				const int level = seen >= WHITE ? WHITE : (int)(seen + 0.5f), px = (int)(gx + 0.5f), py = (int)(down + 0.5f);
				const float l = isp->logs[level], w = 1 / (1 + 1.5f * (dx * dx * 0.64f + dy2));

				key += in ? w * (l < bright ? l : bright) : 0;
				weights += in ? w : 0;
				dark[level < 16 ? level : 16] += in;
				s->around[py][px] += l;
				places[py][px]++;
				spot_key += cx >= from_x && cx < to_x && cy >= from_y && cy < to_y ? l : 0;
			}
		}
	}
	for (int c = 0; c < 3; c++) {
		s->mean[c] = shown ? sum[c] / shown : 0;
	}
	s->spot = s->spot_cells ? spot / s->spot_cells : 0;
	s->key = weights > 0 ? (float)(key / weights) : 0;
	s->spot_key = s->spot_cells ? (float)(spot_key / s->spot_cells) : 0;
	for (int y = 0; y < LSC_H; y++) {
		for (int x = 0; x < LSC_W; x++) {
			s->around[y][x] = places[y][x] ? s->around[y][x] / (float)places[y][x] : s->key;
		}
	}
	for (uint32_t i = 0, below = 0; i < 17; i++) {
		below += dark[i];
		s->low = (float)i / WHITE;
		if (below * 150 >= shown) {
			break;
		}
	}
	for (int c = 0; c < 2; c++) {
		s->grey[c] = s->grey_cells ? grey[c] / s->grey_cells : 0;
		s->neutral[c] = s->neutral_cells ? neutral[c] / s->neutral_cells : 0;
	}
	for (int i = 63, above = 0; i >= 0; i--) {
		above += s->hist[i];
		if (above * 100 >= (int)shown) {
			s->bright = i * 16 + 8;
			break;
		}
	}
}

/*
 * So much exposure (lines times gains) for the frames to come, true when there is something to tell the sensor. Longest
 * first: the frame's lines at the shortest frame, then gain to 16x, then frames up to max_frame_lines, then gain to the
 * most; beyond that, digital gain (up to 4x).
 */
static bool
ae_set(struct isp *isp, const struct hakios_camera_frame *f, double want, struct hakios_camera_command *c)
{
	uint32_t fast = f->frame_lines_min - f->margin, longest = isp->max_frame_lines ? isp->max_frame_lines : f->frame_lines_min;  /* 30 fps kept: the dark costs gain, not smoothness (owner, 0529: 15 fps felt slow) */
	/*
	 * S10 port, round 171: a lamp on the mains beats a hundred times a second. A picture exposed for whole beats has as much of it as the
	 * next one; one of 33 ms had 3.3, and the viewfinder pulsed and had bands. From one beat on, then, only whole ones, the rest by gain;
	 * under a beat nothing helps. From one number of beats to the next with a tenth to spare, or a light in between would go to and fro.
	 */
	const double beat = f->line_ns ? isp->beat_ns / f->line_ns : 0;
	const uint32_t slow = beat > 0 && fast >= beat ? (uint32_t)((uint32_t)(fast / beat) * beat) & ~1u : fast;
	uint32_t lines, gain, frame_lines = 0;
	double digital = 1;
	bool same;

	if (beat > 0 && want >= beat && want < slow) {
		uint32_t beats = (uint32_t)(want / beat);
		const uint32_t had = (uint32_t)(f->exposure_lines / beat + 0.5);

		beats = beats > 1 && had == beats - 1 && want < beats * beat * 1.1 ? had : beats;
		lines = (uint32_t)(beats * beat) & ~1u;
		gain = (uint32_t)(want / lines * f->gain_unity);
	} else if (want <= slow) {
		lines = want < 4 ? 4 : (uint32_t)want;
		lines = lines < 16 ? lines : lines & ~1u;               /* (the wide sensor counts them by two) */
		gain = f->gain_unity;
	} else if (want <= (double)slow * 16) {
		lines = slow;
		gain = (uint32_t)(want / lines * f->gain_unity);
		/*
		 * (held to the sensor's most: a sensor whose most is under 16x -- 15.5x on two of them -- is held there by the
		 * kernel, and the frames' gain would never again be what was asked: the exposure would stop for good)
		 */
		gain = gain > f->gain_max ? f->gain_max : gain;
	} else {
		lines = (uint32_t)(want / 16);
		lines = lines > longest - f->margin ? longest - f->margin : lines;
		lines = beat > 0 && lines >= beat ? (uint32_t)((uint32_t)(lines / beat) * beat) & ~1u : lines;
		lines = lines < slow ? slow : lines;
		frame_lines = lines + f->margin;
		double g = want / lines;

		if (g > (double)f->gain_max / f->gain_unity) {
			digital = g / ((double)f->gain_max / f->gain_unity);
			digital = digital > 4 ? 4 : digital;
			g = (double)f->gain_max / f->gain_unity;
		}
		gain = (uint32_t)(g * f->gain_unity);
	}
	same = lines == f->exposure_lines && gain == f->gain && (float)digital == isp->digital;
	isp->digital = (float)digital;
	isp->asked_lines = lines;
	isp->asked_gain = gain;
	isp->asked_frame_lines = frame_lines;
	isp->asked = true;
	isp->asked_total = (double)lines * gain / f->gain_unity * digital;
	isp->ae_at_limit = want > isp->asked_total * 1.1 || want < isp->asked_total * 0.9;
	if (!isp->ae_at_limit) {
		isp->asked_total = want;        /* (not the whole lines and gains it became: a slider drawn along would lose a little at each) */
	}
	isp->unseen = 0;
	if (same) {
		isp->ae_stable = true;          /* (as bright, or as dark, as it can be) */
		return false;
	}
	isp->ae_stable = false;
	memset(c, 0, sizeof(*c));
	c->command = HAKIOS_CAMERA_EXPOSURE;
	c->a = lines;
	c->b = gain;
	c->c = frame_lines;
	return true;
}

/* green's mean towards 15 % of white, unless that would put 1 % of the picture into white (camera_isp.h) */
bool
isp_ae(struct isp *isp, const struct hakios_camera_frame *f, const struct isp_stats *s, struct hakios_camera_command *c)
{
	double now = (double)f->exposure_lines * f->gain / f->gain_unity * isp->digital, ratio, wanted;
	double target = 0.15 * WHITE, mean = s->mean[1] * isp->digital > 0.5 ? s->mean[1] * isp->digital : 0.5;
	double bright = s->bright * isp->digital;
	double bias = isp->bias > 0 ? isp->bias : 1, had = isp->bias_had > 0 ? isp->bias_had : 1, step = bias / had;
	bool changed = step > 1.003 || step < 0.997;

	isp->held = isp->held > 0 ? isp->held : 1;
	if (isp->asked && (f->exposure_lines != isp->asked_lines || f->gain != isp->asked_gain) && ++isp->unseen < 10) {
		/* (the last change not in the frames yet) */
		if (!changed) {
			return false;
		}
		isp->bias_had = (float)bias;
		return ae_set(isp, f, isp->asked_total * step, c);
	}
	/* (never in them: the kernel held it to what the sensor can do, or it was lost. From what the frames have, then:
	 * waited for without an end, the exposure would stop for good) */
	isp->unseen = 0;
	isp->bias_had = (float)bias;
	isp->lacks = 1;
	/*
	 * Round 177: sixty frames a second, or thirty again. As bright as it was, or it would be left as it is: a longer exposure than the frame has room for
	 * keeps the frame long, and a short one at sixty has more gain than thirty needs. So it is shared out anew between the two.
	 */
	const bool anew = isp->least_lines != 0 && isp->least_ns == f->line_ns && isp->least_lines != f->frame_lines_min;

	isp->least_lines = f->frame_lines_min;
	isp->least_ns = f->line_ns;
	changed = changed || anew;
	if (isp->ae_locked) {
		if (!changed) {
			isp->ae_stable = true;
			return false;
		}
		return ae_set(isp, f, now * step, c);
	}
	/* (the measured levels are the sensor's: digital gain is applied to the picture only) */
	if (s->spot_cells >= 16) {
		mean = 0.75 * s->spot * isp->digital + 0.25 * mean;
		mean = mean > 0.5 ? mean : 0.5;
		isp->held = 1;
	} else if (had <= 1 || s->bright < 0.93 * WHITE) {
		/*
		 * (with more light asked for, what is bright is white, and no longer says how bright it is: held back as it was
		 * before, or the picture would go on getting brighter by itself)
		 */
		isp->held = bright * target / mean > 0.9 * WHITE ? 0.9 * WHITE * mean / (bright * target) : 1;
		isp->held = isp->held < 0.5 ? 0.5 : isp->held;
	}
	wanted = target * isp->held * bias;
	/* (as bright as a picture can be with something left in it) */
	wanted = bias > 1 && wanted > 0.65 * WHITE ? 0.65 * WHITE : wanted;
	isp->lacks = wanted / mean;
	ratio = wanted / mean / step;
	ratio = ratio < 0.25 ? 0.25 : ratio > 4 ? 4 : ratio;
	if (ratio > 0.94 && ratio < 1.06) {
		if (!changed) {
			isp->ae_stable = true;
			isp->ae_at_limit = false;
			return false;
		}
		ratio = 1;
	}
	bool kept = isp->ae_stable && !changed && ratio > 0.87 && ratio < 1.15, set = ae_set(isp, f, now * pow(ratio, 0.7) * step, c);

	isp->ae_stable = isp->ae_stable || kept;        /* (a little out: put right without a word) */
	return set;
}

/*
 * f/2.4 where there is light enough for it: the corners lose less, more of the depth is sharp, and the lens draws finer. f/1.5
 * lets in 2.56 times the light. Closed when at f/2.4 the least gain would still do with a hundredth of a second, which a hand
 * holds still; open again when that would have become a thirtieth. Between the two is more than the step itself, and seconds lie
 * between two moves: for a tenth of one the pictures stand still. Not while the exposure is locked, nor while it is on its way.
 */
#define IRIS_STEP       2.56
#define IRIS_CLOSE_NS   10e6
#define IRIS_OPEN_NS    30e6
#define IRIS_REST       90
bool
isp_iris(struct isp *isp, const struct hakios_camera_frame *f, struct hakios_camera_command *c)
{
	const double light = (double)f->exposure_lines * f->gain / f->gain_unity * isp->digital, ns = light * f->line_ns;
	uint32_t to = 0;

	isp->iris_rest = isp->iris_rest > 0 ? isp->iris_rest - 1 : 0;
	if (!isp->ae_stable || isp->ae_locked || isp->iris_rest > 0) {
		return false;
	}
	if (f->aperture == 15 && ns * IRIS_STEP <= IRIS_CLOSE_NS) {
		to = 24;
	} else if (f->aperture == 24 && ns >= IRIS_OPEN_NS) {
		to = 15;
	}
	if (to == 0 || !ae_set(isp, f, to == 24 ? light * IRIS_STEP : light / IRIS_STEP, c)) {
		return false;
	}
	c->c = c->b;
	c->b = c->a;
	c->a = to;
	c->command = HAKIOS_CAMERA_APERTURE;
	isp->iris_rest = IRIS_REST;
	return true;
}

/*
 * The point of the reference lights' line nearest a light seen as red over green rg and blue over
 * green bg, on their logarithms: where along it (segment i and how far into it, 0 to 1).
 */
static void
on_reference_line(const struct isp_tuning *t, float rg, float bg, uint32_t *segment, float *along)
{
	float x = logf(rg), y = logf(bg), best = INFINITY;

	*segment = 0;
	*along = 0;
	for (uint32_t i = 0; i + 1 < t->refs; i++) {
		float x0 = logf(t->ref[i][0]), y0 = logf(t->ref[i][1]), dx = logf(t->ref[i + 1][0]) - x0,
		    dy = logf(t->ref[i + 1][1]) - y0, length = dx * dx + dy * dy;
		float u = length > 0 ? ((x - x0) * dx + (y - y0) * dy) / length : 0, d;

		u = u < 0 ? 0 : u > 1 ? 1 : u;
		d = (x0 + u * dx - x) * (x0 + u * dx - x) + (y0 + u * dy - y) * (y0 + u * dy - y);
		if (d < best) {
			best = d;
			*segment = i;
			*along = u;
		}
	}
}

/* what a grey is on that line at a colour temperature, no further than its ends */
static void
reference_at(const struct isp_tuning *t, float cct, float *rg, float *bg)
{
	uint32_t i = 0;
	float u;

	while (i + 2 < t->refs && cct < t->ref[i + 1][2]) {
		i++;
	}
	u = (t->ref[i][2] - cct) / (t->ref[i][2] - t->ref[i + 1][2]);
	u = u < 0 ? 0 : u > 1 ? 1 : u;
	*rg = expf(logf(t->ref[i][0]) + u * (logf(t->ref[i + 1][0]) - logf(t->ref[i][0])));
	*bg = expf(logf(t->ref[i][1]) + u * (logf(t->ref[i + 1][1]) - logf(t->ref[i][1])));
}

/* the colour temperature nearest to a grey of these */
static float
line_cct(const struct isp_tuning *t, float rg, float bg)
{
	uint32_t i;
	float u;

	on_reference_line(t, rg, bg, &i, &u);
	return t->ref[i][2] + u * (t->ref[i + 1][2] - t->ref[i][2]);
}

float
isp_cct(const struct isp *isp)
{
	const struct isp_tuning *t = isp->tuning;

	if (t == NULL || t->refs < 2 || isp->wb[0] <= 0 || isp->wb[2] <= 0) {
		return isp->cct;
	}
	return line_cct(t, 1 / isp->wb[0], 1 / isp->wb[2]);
}

void
isp_light(struct isp *isp, float cct, float room)
{
	float rg, bg;

	if (isp->tuning == NULL || !isp->tuning->own || !(cct >= 2000 && cct <= 12000)) {
		return;
	}
	reference_at(isp->tuning, cct, &rg, &bg);
	isp->wb[0] = 1 / rg;
	isp->wb[2] = 1 / bg;
	isp->white = true;
	white_begins(&isp->settled, 1e6f / cct);
	isp->light = 1e6f / cct;
	isp->light_room = room;
}

/*
 * With the sensor's own colours known (S10 port, round 149): the light by which the most of the picture would be grey.
 *
 * Not the mean of what may be grey: skin, wood, brick lie on the line of the lights too, and the mean of a white wall and a wooden
 * table is a light that neither has seen (the chart of tests/test_camera_colours.py by daylight: 4800 K for 6500). A white or grey
 * thing under one light is a heap at one place of the line. And most of what is neither white nor grey is warmer than it, so of
 * two heaps nearly alike the bluer one is the grey. Outdoors a lamp is not likely, nor indoors the blue of the shade.
 */
static bool
awb_heap(const struct isp *isp, const struct isp_stats *s, float *rg, float *bg)
{
	const struct isp_tuning *t = isp->tuning;
	const float day = isp->daylight < 0 ? 0 : isp->daylight > 1 ? 1 : isp->daylight;
	float score[GREY_PLACES], best = 0, weight = 0, sum[2] = { 0, 0 };
	int now = -10, at = -1;

	if (s->neutral_cells * 64 < s->cells) {
		return false;
	}
	if (isp->white) {
		uint32_t i;
		float u;

		on_reference_line(t, 1 / isp->wb[0], 1 / isp->wb[2], &i, &u);
		now = (int)((i + u) * 3);
	}
	for (int i = 0; i < GREY_PLACES; i++) {
		const uint32_t step = i / 3 + 1 < (int)t->refs ? (uint32_t)i / 3 : t->refs - 2;
		const float cct = t->ref[step][2] + (i % 3 + 0.5f) / 3 * (t->ref[step + 1][2] - t->ref[step][2]);
		const float outside = cct >= 4800 ? 1 : cct <= 4000 ? 0.1f : 0.1f + 0.9f * (cct - 4000) / 800, inside = cct > 7000 ? 0.6f : 1;

		score[i] = (s->at[i] + (i > 0 ? s->at[i - 1] : 0) + (i + 1 < GREY_PLACES ? s->at[i + 1] : 0)) *
		    (day * outside + (1 - day) * inside) * (i - now <= 1 && now - i <= 1 ? 1.2f : 1);
		best = score[i] > best ? score[i] : best;
	}
	for (int i = 0; i < GREY_PLACES && at < 0; i++) {
		if (score[i] > 0 && score[i] >= 0.6f * best && (i == 0 || score[i] >= score[i - 1]) &&
		    (i + 1 == GREY_PLACES || score[i] >= score[i + 1])) {
			at = i;
		}
	}
	for (int i = at - 1; at >= 0 && i <= at + 1; i++) {
		if (i >= 0 && i < GREY_PLACES) {
			weight += s->at[i];
			sum[0] += s->at_grey[i][0];
			sum[1] += s->at_grey[i][1];
		}
	}
	if (weight <= 0) {
		return false;
	}
	*rg = sum[0] / weight;
	*bg = sum[1] / weight;
	return true;
}

void
isp_awb(struct isp *isp, const struct isp_stats *s)
{
	const bool own = isp->tuning != NULL && isp->tuning->own;
	float rg, bg;
	/*
	 * The nearly grey cells, when there are enough of them (1 in 32); else every cell neither near
	 * white nor near black, when there are enough of those (1 in 16); else every cell's light.
	 */
	float r, b;

	if (own && awb_heap(isp, s, &rg, &bg)) {
		r = 1 / rg;
		b = 1 / bg;
	} else if (own && s->grey_cells * 16 >= s->cells) {
		/* colours only (leaves, a red wall close to): they say nothing of the light. As it was, or what there is most of */
		if (!isp->white) {
			reference_at(isp->tuning, isp->daylight > 0.3f ? 5500 : 4000, &rg, &bg);
			isp->wb[0] = 1 / rg;
			isp->wb[2] = 1 / bg;
		}
		return;
	} else if (s->neutral_cells * 32 >= s->cells && s->neutral[0] > 0.01 && s->neutral[1] > 0.01) {
		r = (float)(1 / s->neutral[0]);
		b = (float)(1 / s->neutral[1]);
	} else if (s->grey_cells * 16 >= s->cells && s->grey[0] > 0.01 && s->grey[1] > 0.01) {
		r = (float)(1 / s->grey[0]);
		b = (float)(1 / s->grey[1]);
	} else if (s->mean[0] >= 2 && s->mean[1] >= 2 && s->mean[2] >= 2) {
		r = (float)(s->mean[1] / s->mean[0]);
		b = (float)(s->mean[1] / s->mean[2]);
	} else {
		return;
	}

	/*
	 * Onto the line of the reference lights: a scene's own colours pull grey world off it -- a pink
	 * screen, a green wall -- and off it is what shows as green or magenta, while along it is a
	 * warmer or colder white. (The wide camera under a warm white LED: grey world of the room with a
	 * screen in it 15 % short in both red and blue, the light measured on a white sheet; kept to the
	 * line, 2 % off.)
	 */
	if (isp->tuning != NULL && isp->tuning->refs >= 2) {
		const struct isp_tuning *t = isp->tuning;
		uint32_t i;
		float u;

		on_reference_line(t, 1 / r, 1 / b, &i, &u);
		r = 1 / expf(logf(t->ref[i][0]) + u * (logf(t->ref[i + 1][0]) - logf(t->ref[i][0])));
		b = 1 / expf(logf(t->ref[i][1]) + u * (logf(t->ref[i + 1][1]) - logf(t->ref[i][1])));
	}
	/*
	 * Where there is as much light as only the sky gives, it is not a lamp's: a wall of brick, a wooden table or a face that
	 * fills the picture lies on that line too, and would have been taken for a white one by lamplight.
	 */
	if (own && isp->daylight > 0) {
		const float least = 2300 + (isp->daylight > 1 ? 1 : isp->daylight) * 2900;

		reference_at(isp->tuning, least, &rg, &bg);
		if (1 / r > rg) {
			r = 1 / rg;
			b = 1 / bg;
		}
	}
	/*
	 * Another lens has just seen the light (round 153). The telephoto has a sixth of the wide camera's picture before it, a roof
	 * or the sky, and each lens began anew: the same street was 3770 K, 9986 K and 2856 K one after the other (boot 163), and a
	 * photograph taken at once had the sky yellow or cyan. No further from it than there is room for, more of it with every frame:
	 * after half a minute the lens is on its own.
	 */
	if (own && isp->light > 0) {
		const float mired = 1e6f / line_cct(isp->tuning, 1 / r, 1 / b);
		const float low = isp->light - isp->light_room, high = isp->light + isp->light_room;

		if (mired < low || mired > high) {
			reference_at(isp->tuning, 1e6f / (mired < low ? low : high), &rg, &bg);
			r = 1 / rg;
			b = 1 / bg;
		}
		isp->light_room += 0.15f;
		isp->light = isp->light_room > 120 ? 0 : isp->light;
	}
	r = r < 0.5f ? 0.5f : r > 4 ? 4 : r;
	b = b < 0.5f ? 0.5f : b > 4 ? 4 : b;
	/*
	 * A few levels above black say little of the light: a level of error in what black is, is a tenth of them (the telephoto's
	 * first frames, 4 and 7 levels, made of a lamp's what was the day's). Nothing at 4, all at 16.
	 */
	const float trust = !own ? 1 : s->mean[1] <= 4 ? 0 : s->mean[1] >= 16 ? 1 : (float)(s->mean[1] - 4) / 12;
	float share = 0.1f * trust;
	bool guessed = false;           /* before this frame, and none has said it whole */

	if (own && !isp->white) {
		/* (the first frame with something to see: at once, or the viewfinder opened green and took a second to come round) */
		share = 1;
		if (trust < 1) {
			reference_at(isp->tuning, isp->daylight > 0.3f ? 5500 : 4000, &rg, &bg);
			r = 1 / rg + (r - 1 / rg) * trust;
			b = 1 / bg + (b - 1 / bg) * trust;
			share = isp->guessed ? 0.3f : 1;
			guessed = isp->guessed;
			isp->guessed = true;
		}
	}
	if (own && isp->tuning->refs >= 2) {
		const float mired = 1e6f / line_cct(isp->tuning, 1 / r, 1 / b);

		if (!isp->white && !guessed) {
			white_begins(&isp->settled, mired);
		} else if (!white_moves(&isp->settled, 1e6f / isp_cct(isp), mired, trust)) {
			return;
		} else {
			reference_at(isp->tuning, 1e6f / isp->settled.seen, &rg, &bg);
			r = 1 / rg;
			b = 1 / bg;
		}
	}
	isp->white = isp->white || trust >= 1;
	isp->wb[0] += (r - isp->wb[0]) * share;
	isp->wb[2] += (b - isp->wb[2]) * share;
}

/* the part of the sensor's cells the picture shows: its middle, in the picture's proportions, 1/zoom of it each way */
static void
crop_middle(float zoom, const struct hakios_camera_frame *f, uint32_t width, uint32_t height, uint32_t *x0, uint32_t *y0,
    uint32_t *cw, uint32_t *ch)
{
	uint32_t w = f->width / 2, h = f->height / 2;

	if ((uint64_t)width * h > (uint64_t)height * w) {
		*cw = w;
		*ch = (uint32_t)((uint64_t)w * height / width);
	} else {
		*ch = h;
		*cw = (uint32_t)((uint64_t)h * width / height);
	}
	*cw = (uint32_t)(*cw / zoom) < 2 ? 2 : (uint32_t)(*cw / zoom);
	*ch = (uint32_t)(*ch / zoom) < 2 ? 2 : (uint32_t)(*ch / zoom);
	*x0 = (w - *cw) / 2;
	*y0 = (h - *ch) / 2;
}

static void
crop(const struct isp *isp, const struct hakios_camera_frame *f, uint32_t width, uint32_t height, uint32_t *x0, uint32_t *y0,
    uint32_t *cw, uint32_t *ch)
{
	crop_middle(isp->zoom < 1 ? 1 : isp->zoom, f, width, height, x0, y0, cw, ch);
}

/* the same for a moving picture, which may be held steady: not from a whole cell on then, and never past the sensor's edge */
static void
crop_aside(const struct isp *isp, const struct hakios_camera_frame *f, uint32_t width, uint32_t height, float *x0, float *y0,
    uint32_t *cw, uint32_t *ch)
{
	uint32_t x, y;

	crop_middle((isp->zoom < 1 ? 1 : isp->zoom) * (isp->cut < 1 ? 1 : isp->cut), f, width, height, &x, &y, cw, ch);
	const float right = (float)(f->width / 2 - *cw), down = (float)(f->height / 2 - *ch);

	*x0 = (float)x + isp->aside[0];
	*y0 = (float)y + isp->aside[1];
	*x0 = *x0 < 0 ? 0 : *x0 > right ? right : *x0;
	*y0 = *y0 < 0 ? 0 : *y0 > down ? down : *y0;
}

void
isp_set_ccm(struct isp *isp, const float m[9])
{
	for (int i = 0; i < 9; i++) {
		isp->ccm[i / 3][i % 3] = m[i];
	}
}

/*
 * The colour matrix with the white balance's and AE's gains folded in, in the gamma table's steps
 * (per 10-bit step above black): out[c] = sum over j of m[c][j] * value[j] (each value lens-shaded).
 */
struct pipe {
	float           m[3][3];        /* the colour matrix alone */
	float           wb[3];          /* the white balance's and AE's gains, in the table's steps */
	float           clip;           /* where the least-gained colour is white: every colour cut there */
	bool            identity;
};

static void
pipe_init(const struct isp *isp, struct pipe *p)
{
	float least = isp->wb[0];

	/*
	 * Highlights: a part of the picture past the sensor's white is white in every colour on the sensor,
	 * but red and blue then get the white balance's larger gains, and white came out pink (12 Nov, the
	 * S9's window). Every colour is cut, after its gain, at the white of the least-gained one.
	 */
	p->identity = true;
	for (int j = 0; j < 3; j++) {
		p->wb[j] = isp->wb[j] * isp->digital * (LUT_WHITE / (float)WHITE) / (isp->range > 1 ? isp->range : 1);
		least = isp->wb[j] < least ? isp->wb[j] : least;
	}
	p->clip = WHITE * least * isp->digital * (LUT_WHITE / (float)WHITE);
	for (int c = 0; c < 3; c++) {
		for (int j = 0; j < 3; j++) {
			p->m[c][j] = isp->ccm[c][j];
			p->identity = p->identity && (c == j ? isp->ccm[c][j] == 1 : isp->ccm[c][j] == 0);
		}
	}
}

static inline uint8_t
curve(const struct isp *isp, float v)
{
	int i = (int)(v + 0.5f);

	return isp->gamma[i < 0 ? 0 : i > 4095 ? 4095 : i];
}

static inline void
pixel(const struct isp *isp, const struct pipe *p, float r, float g, float b, uint8_t *rgb)
{
	r *= p->wb[0];
	g *= p->wb[1];
	b *= p->wb[2];
	r = r > p->clip ? p->clip : r;
	g = g > p->clip ? p->clip : g;
	b = b > p->clip ? p->clip : b;
	if (p->identity) {
		rgb[0] = curve(isp, r);
		rgb[1] = curve(isp, g);
		rgb[2] = curve(isp, b);
		return;
	}
	rgb[0] = curve(isp, p->m[0][0] * r + p->m[0][1] * g + p->m[0][2] * b);
	rgb[1] = curve(isp, p->m[1][0] * r + p->m[1][1] * g + p->m[1][2] * b);
	rgb[2] = curve(isp, p->m[2][0] * r + p->m[2][1] * g + p->m[2][2] * b);
}

/* the lens shading's gains at (u, v), 0 to 1 across the sensor */
static inline void
lsc_at(const struct isp *isp, float u, float v, float g[3])
{
	float gx = u * (LSC_W - 1), gy = v * (LSC_H - 1);
	int x = (int)gx, y = (int)gy;

	x = x < 0 ? 0 : x > LSC_W - 2 ? LSC_W - 2 : x;
	y = y < 0 ? 0 : y > LSC_H - 2 ? LSC_H - 2 : y;
	float fx = gx - x, fy = gy - y;

	for (int c = 0; c < 3; c++) {
		const float (*t)[LSC_W] = isp->lsc.gain[c];

		const float (*o)[LSC_W] = isp->local;

		g[c] = (t[y][x] * o[y][x] * (1 - fx) + t[y][x + 1] * o[y][x + 1] * fx) * (1 - fy) +
		    (t[y + 1][x] * o[y + 1][x] * (1 - fx) + t[y + 1][x + 1] * o[y + 1][x + 1] * fx) * fy;
	}
}

/* one line of the picture as 8-bit R, G, B */
static void
render_line(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t width, uint32_t height,
    uint32_t row, uint8_t *rgb)
{
	uint32_t cw, ch, cells_w = f->width / 2, cells_h = f->height / 2;
	float x0, y0;
	int r, b;
	struct pipe p;

	crop_aside(isp, f, width, height, &x0, &y0, &cw, &ch);
	cell_places(f->bayer, &r, &b);
	pipe_init(isp, &p);
	if (isp->turned) {
		row = height - 1 - row;         /* (and each line from its end, below) */
	}
	if (cw < width && ch < height) {
		/*
		 * Magnified (the zoom): each pixel between the four cells around it. The nearest cell blown up
		 * to a square of pixels showed every cell's own colour, its noise and the colours a 2x2 cell
		 * gets wrong at an edge, as coloured dots.
		 */
		float fy = y0 + (row + 0.5f) * ch / height - 0.5f, ty, v_at;
		uint32_t cy0 = fy < 0 ? 0 : (uint32_t)fy, cy1;

		cy0 = cy0 > cells_h - 1 ? cells_h - 1 : cy0;
		cy1 = cy0 + 1 > cells_h - 1 ? cells_h - 1 : cy0 + 1;
		ty = fy < (float)cy0 ? 0 : fy - cy0;
		v_at = cells_h > 1 ? (float)cy0 / (cells_h - 1) : 0;
		const uint8_t *t0 = raw + (size_t)cy0 * 2 * f->stride, *t1 = raw + (size_t)cy1 * 2 * f->stride;
		float gains[3] = { 1, 1, 1 };
		/*
		 * The cells of the two cell rows this line lies between, each unpacked once (R, the greens' mean, B), not four
		 * times for every pixel: the same sums as before, a quarter of the unpacking (12 Nov: the rear camera's preview
		 * had all seven cores at 100% with the old way). Only the columns the line reaches are taken.
		 */
		enum { MAX_CELLS = 2048 };
		float row_cells[2][MAX_CELLS][3];
		float fx_first = x0 + 0.5f * cw / width - 0.5f, fx_last = x0 + (width - 0.5f) * cw / width - 0.5f;
		uint32_t lo = fx_first < 0 ? 0 : (uint32_t)fx_first, hi = fx_last < 0 ? 0 : (uint32_t)fx_last + 1;

		lo = lo > cells_w - 1 ? cells_w - 1 : lo;
		hi = hi > cells_w - 1 ? cells_w - 1 : hi;
		if (hi - lo + 1 > MAX_CELLS) {
			hi = lo + MAX_CELLS - 1;
		}
		for (uint32_t cx = lo; cx <= hi; cx++) {
			for (int l = 0; l < 2; l++) {
				int v[4], g = 0;

				cell(l ? t1 : t0, f, cx, v);
				for (int j = 0; j < 4; j++) {
					g += j != r && j != b ? v[j] : 0;
				}
				row_cells[l][cx - lo][0] = (float)v[r];
				row_cells[l][cx - lo][1] = g * 0.5f;
				row_cells[l][cx - lo][2] = (float)v[b];
			}
		}
		for (uint32_t x = 0; x < width; x++) {
			float fx = x0 + (x + 0.5f) * cw / width - 0.5f, tx, c[3] = { 0, 0, 0 };
			uint32_t cx0 = fx < 0 ? 0 : (uint32_t)fx, cx1;

			cx0 = cx0 > cells_w - 1 ? cells_w - 1 : cx0;
			cx1 = cx0 + 1 > cells_w - 1 ? cells_w - 1 : cx0 + 1;
			tx = fx < (float)cx0 ? 0 : fx - cx0;
			cx0 = cx0 < lo ? lo : cx0 > hi ? hi : cx0;
			cx1 = cx1 < lo ? lo : cx1 > hi ? hi : cx1;
			for (int k = 0; k < 4; k++) {
				const float *v = row_cells[k & 2 ? 1 : 0][(k & 1 ? cx1 : cx0) - lo];
				float w = (k & 1 ? tx : 1 - tx) * (k & 2 ? ty : 1 - ty);

				c[0] += w * v[0];
				c[1] += w * v[1];
				c[2] += w * v[2];
			}
			if (isp->lsc.on) {
				lsc_at(isp, cells_w > 1 ? (float)cx0 / (cells_w - 1) : 0, v_at, gains);
			}
			pixel(isp, &p, c[0] * gains[0], c[1] * gains[1], c[2] * gains[2], rgb + 3 * (isp->turned ? width - 1 - x : x));
		}
		return;
	}
	uint32_t cy = (uint32_t)y0 + (uint32_t)((uint64_t)row * ch / height);
	const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
	uint64_t step = ((uint64_t)cw << 16) / width, at = (uint64_t)(uint32_t)x0 << 16;
	float v_pos = cells_h > 1 ? (float)cy / (cells_h - 1) : 0, gains[3] = { 1, 1, 1 };

	for (uint32_t x = 0; x < width; x++, at += step) {
		uint32_t cx = (uint32_t)(at >> 16);
		int v[4], g = 0;

		cell(top, f, cx, v);
		for (int j = 0; j < 4; j++) {
			g += j != r && j != b ? v[j] : 0;
		}
		if (isp->lsc.on) {
			lsc_at(isp, cells_w > 1 ? (float)cx / (cells_w - 1) : 0, v_pos, gains);
		}
		pixel(isp, &p, v[r] * gains[0], g * 0.5f * gains[1], v[b] * gains[2], rgb + 3 * (isp->turned ? width - 1 - x : x));
	}
}

/*
 * Two lines of 8-bit R, G, B as NV12 (BT.601's matrix, which CoreVideo's 420f and 420v and
 * tools/camraw.py take): each pixel's Y (y1 NULL: the second line has none, the picture's last of an
 * odd height), each 2x2's Cb and Cr from the sum of its four. The coefficients in 1/65536ths, video
 * range's scaled to its 219 steps of luma (16 to 235) and 224 of chroma (16 to 240); every value
 * rounded to the nearest step, so that the primaries come back within one step of 0 and 255 (red's and
 * blue's cannot be exact: no 8-bit Y, Cb, Cr is both).
 */
static void
nv12_pair(const uint8_t *rgb0, const uint8_t *rgb1, uint32_t width, uint8_t *y0, uint8_t *y1, uint8_t *uv, bool video_range)
{
	static const int32_t full[9] = { 19595, 38470, 7471, -11058, -21710, 32768, 32768, -27439, -5329 };
	static const int32_t video[9] = { 16829, 33039, 6416, -9714, -19070, 28784, 28784, -24103, -4681 };
	const int32_t *k = video_range ? video : full;
	int32_t oy = (video_range ? 16 << 16 : 0) + (1 << 15);

	for (int l = 0; l < 2; l++) {
		const uint8_t *p = l ? rgb1 : rgb0;
		uint8_t *out = l ? y1 : y0;

		for (uint32_t x = 0; out != NULL && x < width; x++, p += 3) {
			out[x] = (uint8_t)((k[0] * p[0] + k[1] * p[1] + k[2] * p[2] + oy) >> 16);
		}
	}
	for (uint32_t x = 0; x < width; x += 2) {
		uint32_t x1 = x + 1 < width ? x + 1 : x;
		int32_t R = rgb0[3 * x] + rgb0[3 * x1] + rgb1[3 * x] + rgb1[3 * x1];
		int32_t G = rgb0[3 * x + 1] + rgb0[3 * x1 + 1] + rgb1[3 * x + 1] + rgb1[3 * x1 + 1];
		int32_t B = rgb0[3 * x + 2] + rgb0[3 * x1 + 2] + rgb1[3 * x + 2] + rgb1[3 * x1 + 2];
		/*
		 * (the sums are four pixels': 18 bits off, with 128 added and just under half a step to round;
		 * a tie goes down, so that chroma's -127.5, a full colour's, comes out 0 as its +127.5 does 255)
		 */
		int32_t cb = (k[3] * R + k[4] * G + k[5] * B + (128 << 18) + (1 << 17) - 1) >> 18;
		int32_t cr = (k[6] * R + k[7] * G + k[8] * B + (128 << 18) + (1 << 17) - 1) >> 18;

		uv[x] = (uint8_t)(cb < 0 ? 0 : cb > 255 ? 255 : cb);
		uv[x + 1] = (uint8_t)(cr < 0 ? 0 : cr > 255 ? 255 : cr);
	}
}

/*
 * The working memory of a piece, one for each that is drawn at the same time. Until round 174 it was the thread's: the one that makes
 * the pictures ends with every start of a camera and lost its 1.4 MB each time, and the pool's kept theirs with the camera closed.
 */
#define SCRATCHES       20
static struct scratch {
	void    *memory;
	size_t  have;
	bool    taken;
} scratches[SCRATCHES];

static void
scratch_give(struct scratch *s)
{
	__atomic_store_n(&s->taken, false, __ATOMIC_RELEASE);
}

/* one of at least `bytes` (what was in it is gone), until scratch_give(); NULL: there is none */
static struct scratch *
scratch_take(size_t bytes)
{
	struct scratch *s = scratches;

	while (__atomic_exchange_n(&s->taken, true, __ATOMIC_ACQUIRE)) {
		if (++s == scratches + SCRATCHES) {
			return NULL;
		}
	}
	if (bytes > s->have) {
		free(s->memory);
		s->memory = malloc(bytes);
		s->have = s->memory != NULL ? bytes : 0;
	}
	if (s->memory == NULL) {
		scratch_give(s);
		return NULL;
	}
	return s;
}

void
isp_rest(void)
{
	for (struct scratch *s = scratches; s < scratches + SCRATCHES; s++) {
		if (!__atomic_exchange_n(&s->taken, true, __ATOMIC_ACQUIRE)) {
			free(s->memory);
			s->memory = NULL;
			s->have = 0;
			scratch_give(s);
		}
	}
}

/* where a picture's column or row lies between two cells: the first of them, and the second's weight in 1/256ths */
static inline uint32_t
between(float at, uint32_t cells, uint32_t *weight)
{
	uint32_t c0 = at < 0 ? 0 : (uint32_t)at;

	c0 = c0 > cells - 2 ? cells - 2 : c0;
	float t = at - c0;

	*weight = (uint32_t)((t < 0 ? 0 : t > 1 ? 1 : t) * 256 + 0.5f);
	return c0;
}

/* the middle of two of the picture's columns or rows (in either order; alike: that one): three cells from the first, in 1/512ths */
static inline uint32_t
between_two(float at0, float at1, uint32_t cells, uint16_t weight[3])
{
	uint32_t w0, w1;
	const uint32_t c0 = between(at0 < at1 ? at0 : at1, cells, &w0), c1 = between(at0 < at1 ? at1 : at0, cells, &w1);

	/* (the picture is larger than the cells: from one of its pixels to the next is less than a cell) */
	weight[0] = (uint16_t)(256 - w0 + (c1 == c0 ? 256 - w1 : 0));
	weight[1] = (uint16_t)(w0 + (c1 == c0 ? w1 : 256 - w1));
	weight[2] = (uint16_t)(c1 == c0 ? 0 : w1);
	return c0;
}

typedef uint8_t isp_bytes __attribute__((vector_size(16)));
typedef uint16_t isp_halves __attribute__((vector_size(16)));

/* two of the sensor's groups of five bytes (four pixels each: their high eight bits, then all the low twos) as eight numbers */
static inline void
unpack_eight(const uint8_t *p, uint16_t black, int16_t *o)
{
	const isp_halves places = { 0, 2, 4, 6, 0, 2, 4, 6 };
	const isp_bytes none = { 0 };
	isp_bytes x;

	memcpy(&x, p, sizeof(x));
	const isp_halves high = (isp_halves)__builtin_shufflevector(x, none, 0, 16, 1, 16, 2, 16, 3, 16, 5, 16, 6, 16, 7, 16, 8, 16);
	const isp_halves low = (isp_halves)__builtin_shufflevector(x, none, 4, 16, 4, 16, 4, 16, 4, 16, 9, 16, 9, 16, 9, 16, 9, 16);
	const isp_halves v = (high << 2 | (low >> places & 3)) - black;

	memcpy(o, &v, sizeof(v));
}

/* a row of cells as planes: red, blue, the green of its upper row and of its lower one, and the two together. PLACE is red's in the
 * cell, blue's is across from it (a constant: one loop for each) */
static inline __attribute__((always_inline)) void
unpack_planes(const int16_t *restrict top, const int16_t *restrict under, int place, uint32_t n, int16_t *restrict red, int16_t *restrict green,
    int16_t *restrict blue, int16_t *restrict upper, int16_t *restrict lower)
{
	for (uint32_t i = 0; i < n; i++) {
		const int16_t a = top[2 * i], b = top[2 * i + 1], c = under[2 * i], d = under[2 * i + 1];

		red[i] = place == 0 ? a : place == 1 ? b : place == 2 ? c : d;
		blue[i] = place == 0 ? d : place == 1 ? c : place == 2 ? b : a;
		upper[i] = place == 0 || place == 3 ? b : a;
		lower[i] = place == 0 || place == 3 ? c : d;
		green[i] = (int16_t)(upper[i] + lower[i]);
	}
}

/* n cells of the row cy, from the cell cx: red, twice the greens' mean and blue, above black. l: room for two lines of n * 2 + 8 */
static void
unpack_cells(const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t cy, uint32_t cx, uint32_t n, int r, int b, int16_t *l[2],
    int16_t *red, int16_t *green, int16_t *blue, int16_t *upper, int16_t *lower)
{
	const uint32_t first = cx / 2, groups = (cx + n + 1) / 2 - first;
	const int16_t black = (int16_t)f->black;

	for (int k = 0; k < 2; k++) {
		const uint8_t *p = raw + ((size_t)cy * 2 + (size_t)k) * f->stride + (size_t)first * 5;
		int16_t *o = l[k];
		uint32_t i = 0;

		for (; groups - i >= 4; i += 2, p += 10, o += 8) {      /* (sixteen bytes are read for ten) */
			unpack_eight(p, (uint16_t)black, o);
		}
		for (; i < groups; i++, p += 5, o += 4) {
			const int low = p[4];

			o[0] = (int16_t)((p[0] << 2 | (low & 3)) - black);
			o[1] = (int16_t)((p[1] << 2 | (low >> 2 & 3)) - black);
			o[2] = (int16_t)((p[2] << 2 | (low >> 4 & 3)) - black);
			o[3] = (int16_t)((p[3] << 2 | low >> 6) - black);
		}
	}
	const uint32_t off = (cx & 1) * 2;
	const int16_t *top = l[0] + off, *under = l[1] + off;

	(void)b;                /* (3 - r in all four of the sensors' orders) */
	switch (r) {
	case 0: unpack_planes(top, under, 0, n, red, green, blue, upper, lower); break;
	case 1: unpack_planes(top, under, 1, n, red, green, blue, upper, lower); break;
	case 2: unpack_planes(top, under, 2, n, red, green, blue, upper, lower); break;
	default: unpack_planes(top, under, 3, n, red, green, blue, upper, lower); break;
	}
}

/*
 * Round 151: a row of the picture out of a row of cells or of sensor's pixels, whose columns lie between two of them. Which two
 * is the same for every row, so it is worked out once: for eight of the picture's columns the first number they need, the
 * places of theirs after it, and the weights. The processor picks sixteen bytes out of thirty-two by such a list in one step;
 * looked up one by one this was half of a row's time.
 */
struct gather {
	uint32_t first;                 /* of the sixteen numbers these eight are among; ~0u: they lie wider apart, one by one */
	uint8_t  place[2][16];
	uint16_t weight[8];
};

#define GATHER_ROOM     16u             /* numbers read past the last one that is needed */

static void
gather_make(const uint32_t *col, const uint16_t *weight, uint32_t width, struct gather *g)
{
	for (uint32_t x = 0; x + 8 <= width; x += 8, g++) {
		uint32_t least = col[x], most = col[x];

		for (uint32_t i = 1; i < 8; i++) {
			least = col[x + i] < least ? col[x + i] : least;
			most = col[x + i] > most ? col[x + i] : most;
		}
		g->first = most + 1 - least < 16 ? least : ~0u;
		for (uint32_t i = 0; i < 8; i++) {
			const uint8_t at = (uint8_t)(2 * (col[x + i] - least));

			g->place[0][2 * i] = at;
			g->place[0][2 * i + 1] = (uint8_t)(at + 1);
			g->place[1][2 * i] = (uint8_t)(at + 2);
			g->place[1][2 * i + 1] = (uint8_t)(at + 3);
			g->weight[i] = weight[x + i];
		}
	}
}

/* from: the row, in 1/256ths of a step */
static void
gather_row(const uint16_t *from, const struct gather *g, const uint32_t *col, const uint16_t *weight, uint32_t width, uint8_t *restrict out)
{
	uint32_t x = 0;

#if defined(__ARM_NEON)
	for (; x + 8 <= width; x += 8, g++) {
		if (g->first == ~0u) {
			for (uint32_t i = x; i < x + 8; i++) {
				const uint16_t *m = from + col[i];

				out[i] = (uint8_t)((m[0] * (256u - weight[i]) + m[1] * (uint32_t)weight[i] + 32768) >> 16);
			}
			continue;
		}
		const uint8x16x2_t all = { { vld1q_u8((const uint8_t *)(from + g->first)), vld1q_u8((const uint8_t *)(from + g->first + 8)) } };
		const uint16x8_t one = vreinterpretq_u16_u8(vqtbl2q_u8(all, vld1q_u8(g->place[0])));
		const uint16x8_t two = vreinterpretq_u16_u8(vqtbl2q_u8(all, vld1q_u8(g->place[1])));
		const uint16x8_t b = vld1q_u16(g->weight), a = vsubq_u16(vdupq_n_u16(256), b);
		const uint32x4_t low = vmlal_u16(vmull_u16(vget_low_u16(one), vget_low_u16(a)), vget_low_u16(two), vget_low_u16(b));
		const uint32x4_t high = vmlal_u16(vmull_u16(vget_high_u16(one), vget_high_u16(a)), vget_high_u16(two), vget_high_u16(b));

		vst1_u8(out + x, vmovn_u16(vcombine_u16(vrshrn_n_u32(low, 16), vrshrn_n_u32(high, 16))));
	}
#else
	(void)g;
#endif
	for (; x < width; x++) {
		const uint16_t *m = from + col[x];

		out[x] = (uint8_t)((m[0] * (256u - weight[x]) + m[1] * (uint32_t)weight[x] + 32768) >> 16);
	}
}

/*
 * The magnified preview, fast. The picture is the cells blown up (2x2 pixels of the sensor each: 1008x756 to, say, 1572x1178).
 *
 * Its first form (12 Nov, the S9) ran the colour pipeline once per cell, 8-bit R, G, B, and blew those up with an integer
 * bilinear blend; 0526 on the S10 added the noise reduction: a cell's colour (R - G, B - G) the mean of the 3x3 cells around it,
 * the colour noise of a high gain gone, and its G drawn towards the 3x3 mean as the gain rises (none at 2x and below, half at
 * 16x and up). It took 38 ms a frame on the S10's eight cores, more than a frame lasts.
 *
 * Here (S10 port, round 144) the same sums, in an order a processor likes:
 *   - each colour a plane of its own, so that the loops work on four or eight cells at a time;
 *   - the 3x3 means from three rows' sums and then three columns', not nine reads for every cell;
 *   - Y, Cb and Cr are made once per cell, not for every pixel of the picture: BT.601's matrix is linear, so blending them is
 *     blending R, G and B, within a step's rounding. Cb and Cr are the mean of their four pixels, as they were;
 *   - a picture's row is first the blend of two rows of cells, then of its columns.
 * tests/test_camera_isp.py has it beside the plain sums.
 *
 * And (round 149) what the cells cannot show. A cell is one point of the picture and four of the sensor, so the preview was
 * 1008x756 points blown up to 1572x1178: soft, whatever the lens. Half of the sensor's pixels are green, though, and the
 * brightness is mostly green: detail_row() makes what each pixel of the sensor is above or below the cells' smooth green
 * around it, and the picture's Y gets it, as steep as the tone curve is there. Less of it as the gain rises, none at 12x (it
 * would be noise); what is smaller than the noise is left out at any gain.
 */
static inline int16_t
less_noise(int16_t d, int16_t noise)
{
	const int16_t over = (int16_t)(d - noise), under = (int16_t)(d + noise);

	return over > 0 ? over : under < 0 ? under : 0;
}

/*
 * A row of the sensor, 2 * n pixels from a cell's first, by its green ones: own, and those of the rows above and below it, which
 * are where this row has none. Each with one before and one after. green_first: its even pixels are the green ones. near, far:
 * twice the greens of this row of cells and of the one on this row's side, each with a cell before and after. room: for n + 2.
 * `edges`: 1 the first pixel, 2 the last one, has no neighbour. (Everything in 16 bits, eight at a time: twice a green is at most
 * 2 * 1023, and 16 of those are added.)
 */
static inline __attribute__((always_inline)) void
detail_pairs(const int16_t *restrict above, const int16_t *restrict own, const int16_t *restrict below, const bool green_first,
    const int16_t *restrict room, uint32_t n, int16_t noise, int16_t *restrict out)
{
	const int left = green_first ? -1 : 1;          /* the green's cell neighbour is on its side, the other pixel's on the other */
	const int16_t *restrict before = green_first ? own : own - 1, *restrict after = before + 1;

	for (uint32_t i = 0; i < n; i++) {
		const int16_t here = (int16_t)(3 * room[i + 1]), a = before[i], b = after[i], u = above[i], d = below[i];
		const int16_t across = (int16_t)(a > b ? a - b : b - a), along = (int16_t)(u > d ? u - d : d - u);
		/* red's or blue's pixel: the green between its neighbours, along the way in which they are more alike (an edge stays one) */
		const int16_t beside = (int16_t)(a + b), over = (int16_t)(u + d), all = (int16_t)((int16_t)(beside + over + 1) >> 1);
		const int16_t two = across < along ? beside : across > along ? over : all;
		const int16_t green = less_noise((int16_t)(own[i] - (int16_t)((int16_t)(here + room[(int)i + 1 + left] + 16) >> 5)), noise);
		const int16_t other = less_noise((int16_t)((int16_t)(two >> 1) - (int16_t)((int16_t)(here + room[(int)i + 1 - left] + 16) >> 5)), noise);

		out[2 * i] = green_first ? green : other;
		out[2 * i + 1] = green_first ? other : green;
	}
}

static void
detail_row(const int16_t *above, const int16_t *own, const int16_t *below, bool green_first, const int16_t *restrict near,
    const int16_t *restrict far, uint32_t n, int16_t noise, int edges, int16_t *restrict room, int16_t *restrict out)
{
	for (uint32_t i = 0; i < n + 2; i++) {
		room[i] = (int16_t)(3 * near[(int)i - 1] + far[(int)i - 1]);
	}
	if (green_first) {
		detail_pairs(above, own, below, true, room, n, noise, out);
	} else {
		detail_pairs(above, own, below, false, room, n, noise, out);
	}
	if (edges & 1) {
		out[0] = 0;
	}
	if (edges & 2) {
		out[2 * n - 1] = 0;
	}
}

/*
 * A row of the sensor as the picture's Y, in 1/16ths of a step: its brightness from the cells, three quarters its own row's and one
 * the next's on its side, across as well as down, and the detail on top, as steep as the tone curve is there. (Round 151: once a
 * row of the sensor, eight pixels at a time in 16 bits. It was once a row of the picture, out of the two rows of the sensor it
 * lies between.) own, next: a cell before and after. The detail goes in a quarter of a step at a time.
 */
static inline int16_t
fine_pixel(int16_t base, int16_t detail, uint16_t steep, int16_t low, int16_t high)
{
	/* (a detail is 1023 at the most, a steepness 1023: 32 times either is a number of 16 bits) */
	int16_t d = (int16_t)(((int32_t)(int16_t)(detail * 32) * (int16_t)(steep * 32)) >> 16);

	d = d < -1023 ? -1023 : d > 1023 ? 1023 : d;
	d = (int16_t)(base + 4 * d);
	return d < low ? low : d > high ? high : d;
}

static void
fine_row(const uint8_t *restrict own, const uint8_t *restrict next, const int16_t *restrict detail, const uint16_t *restrict steep, uint32_t n,
    int16_t low, int16_t high, int16_t *restrict line, int16_t *restrict out)
{
	for (uint32_t i = 0; i < n; i++) {
		line[i + 1] = (int16_t)(3 * own[i] + next[i]);
	}
	line[0] = line[1];
	line[n + 1] = line[n];
	for (uint32_t i = 0; i < n; i++) {
		const int16_t base = (int16_t)(3 * line[i + 1]);

		out[2 * i] = fine_pixel((int16_t)(base + line[i]), detail[2 * i], steep[i], low, high);
		out[2 * i + 1] = fine_pixel((int16_t)(base + line[i + 2]), detail[2 * i + 1], steep[i], low, high);
	}
}

/* two such rows as one, in 1/256ths */
static void
fine_blend(const int16_t *restrict one, const int16_t *restrict two, uint32_t weight, uint32_t n, uint16_t *restrict out)
{
	const uint16_t b = (uint16_t)weight, a = (uint16_t)(256 - weight);

	for (uint32_t i = 0; i < n; i++) {
		out[i] = (uint16_t)(((uint32_t)(uint16_t)one[i] * a + (uint32_t)(uint16_t)two[i] * b + 8) >> 4);
	}
}

/*
 * Round 179: the same two of ten bits, for films in HDR. A sensor's row is in 1/16ths of a step of ten bits (16368 at the most) and a
 * detail, which is counted in quarters of a step of eight, goes in sixteen times; the two rows together are in 1/64ths.
 */
static void
fine_row_ten(const uint16_t *restrict own, const uint16_t *restrict next, const int16_t *restrict detail, const uint16_t *restrict steep, uint32_t n,
    int16_t low, int16_t high, int16_t *restrict line, int16_t *restrict out)
{
	for (uint32_t i = 0; i < n; i++) {
		line[i + 1] = (int16_t)(3 * own[i] + next[i]);
	}
	line[0] = line[1];
	line[n + 1] = line[n];
	for (uint32_t i = 0; i < n; i++) {
		const int16_t base = (int16_t)(3 * line[i + 1]);

		for (int k = 0; k < 2; k++) {
			int16_t d = (int16_t)(((int32_t)(int16_t)(detail[2 * i + (uint32_t)k] * 32) * (int16_t)(steep[i] * 32)) >> 16);

			d = d < -1023 ? -1023 : d > 1023 ? 1023 : d;
			d = (int16_t)(base + line[i + (k ? 2 : 0)] + 16 * d);
			out[2 * i + (uint32_t)k] = d < low ? low : d > high ? high : d;
		}
	}
}

static void
fine_blend_ten(const int16_t *restrict one, const int16_t *restrict two, uint32_t weight, uint32_t n, uint16_t *restrict out)
{
	const uint16_t b = (uint16_t)weight, a = (uint16_t)(256 - weight);

	for (uint32_t i = 0; i < n; i++) {
		out[i] = (uint16_t)(((uint32_t)(uint16_t)one[i] * a + (uint32_t)(uint16_t)two[i] * b + 32) >> 6);
	}
}

/* gather_row() of a row in 1/64ths of a step of ten bits: each sample two bytes, the ten bits on top (P010) */
static void
gather_row_ten(const uint16_t *from, const struct gather *g, const uint32_t *col, const uint16_t *weight, uint32_t width, uint16_t *restrict out)
{
	uint32_t x = 0;

#if defined(__ARM_NEON)
	for (; x + 8 <= width; x += 8, g++) {
		if (g->first == ~0u) {
			for (uint32_t i = x; i < x + 8; i++) {
				const uint16_t *m = from + col[i];

				out[i] = (uint16_t)((m[0] * (256u - weight[i]) + m[1] * (uint32_t)weight[i] + 8192) >> 14 << 6);
			}
			continue;
		}
		const uint8x16x2_t all = { { vld1q_u8((const uint8_t *)(from + g->first)), vld1q_u8((const uint8_t *)(from + g->first + 8)) } };
		const uint16x8_t one = vreinterpretq_u16_u8(vqtbl2q_u8(all, vld1q_u8(g->place[0])));
		const uint16x8_t two = vreinterpretq_u16_u8(vqtbl2q_u8(all, vld1q_u8(g->place[1])));
		const uint16x8_t b = vld1q_u16(g->weight), a = vsubq_u16(vdupq_n_u16(256), b);
		const uint32x4_t low = vmlal_u16(vmull_u16(vget_low_u16(one), vget_low_u16(a)), vget_low_u16(two), vget_low_u16(b));
		const uint32x4_t high = vmlal_u16(vmull_u16(vget_high_u16(one), vget_high_u16(a)), vget_high_u16(two), vget_high_u16(b));

		vst1q_u16(out + x, vshlq_n_u16(vcombine_u16(vrshrn_n_u32(low, 14), vrshrn_n_u32(high, 14)), 6));
	}
#else
	(void)g;
#endif
	for (; x < width; x++) {
		const uint16_t *m = from + col[x];

		out[x] = (uint16_t)((m[0] * (256u - weight[x]) + m[1] * (uint32_t)weight[x] + 8192) >> 14 << 6);
	}
}

/* the colours' row: Cb and Cr out of theirs, each from three cells by weights in 1/512ths that are the same for both */
struct gather_three {
	uint32_t first;                 /* as above */
	uint8_t  place[3][16];
	uint16_t weight[3][8];
};

static void
gather_three_make(const uint32_t *col, const uint16_t *weight, uint32_t half, struct gather_three *g)
{
	for (uint32_t x = 0; x + 8 <= half; x += 8, g++) {
		uint32_t least = col[x], most = col[x];

		for (uint32_t i = 1; i < 8; i++) {
			least = col[x + i] < least ? col[x + i] : least;
			most = col[x + i] > most ? col[x + i] : most;
		}
		g->first = most + 2 - least < 16 ? least : ~0u;
		for (uint32_t i = 0; i < 8; i++) {
			for (uint32_t k = 0; k < 3; k++) {
				const uint8_t at = (uint8_t)(2 * (col[x + i] - least + k));

				g->place[k][2 * i] = at;
				g->place[k][2 * i + 1] = (uint8_t)(at + 1);
				g->weight[k][i] = weight[3 * (x + i) + k];
			}
		}
	}
}

#if defined(__ARM_NEON)
static inline uint8x8_t
gather_three_of(const uint16_t *from, const struct gather_three *g)
{
	const uint8x16x2_t all = { { vld1q_u8((const uint8_t *)(from + g->first)), vld1q_u8((const uint8_t *)(from + g->first + 8)) } };
	uint32x4_t low = vdupq_n_u32(0), high = vdupq_n_u32(0);

	for (int k = 0; k < 3; k++) {
		const uint16x8_t v = vreinterpretq_u16_u8(vqtbl2q_u8(all, vld1q_u8(g->place[k]))), w = vld1q_u16(g->weight[k]);

		low = vmlal_u16(low, vget_low_u16(v), vget_low_u16(w));
		high = vmlal_u16(high, vget_high_u16(v), vget_high_u16(w));
	}
	/* (65536 and seventeen places down: the rounding is this instruction's own) */
	return vmovn_u16(vcombine_u16(vmovn_u32(vrshrq_n_u32(low, 17)), vmovn_u32(vrshrq_n_u32(high, 17))));
}
#endif

static void
gather_colours(const uint16_t *cb, const uint16_t *cr, const struct gather_three *g, const uint32_t *col, const uint16_t *weight, uint32_t half,
    uint8_t *restrict out)
{
	uint32_t x = 0;

#if defined(__ARM_NEON)
	for (; x + 8 <= half && g->first != ~0u; x += 8, g++) {
		const uint8x8x2_t both = { { gather_three_of(cb, g), gather_three_of(cr, g) } };

		vst2_u8(out + 2 * x, both);
	}
#else
	(void)g;
#endif
	for (; x < half; x++) {
		const uint16_t *m = cb + col[x], *n = cr + col[x], *w = weight + 3 * (size_t)x;

		out[2 * x] = (uint8_t)(((uint32_t)m[0] * w[0] + (uint32_t)m[1] * w[1] + (uint32_t)m[2] * w[2] + 65536) >> 17);
		out[2 * x + 1] = (uint8_t)(((uint32_t)n[0] * w[0] + (uint32_t)n[1] * w[1] + (uint32_t)n[2] * w[2] + 65536) >> 17);
	}
}

/* the same of ten bits, out of 1/64ths of a step */
static void
gather_colours_ten(const uint16_t *cb, const uint16_t *cr, const uint32_t *col, const uint16_t *weight, uint32_t half, uint16_t *restrict out)
{
	for (uint32_t x = 0; x < half; x++) {
		const uint16_t *m = cb + col[x], *n = cr + col[x], *w = weight + 3 * (size_t)x;

		out[2 * x] = (uint16_t)(((uint32_t)m[0] * w[0] + (uint32_t)m[1] * w[1] + (uint32_t)m[2] * w[2] + 16384) >> 15 << 6);
		out[2 * x + 1] = (uint16_t)(((uint32_t)n[0] * w[0] + (uint32_t)n[1] * w[1] + (uint32_t)n[2] * w[2] + 16384) >> 15 << 6);
	}
}

/*
 * A row of cells made into the tone curve's steps, in whole numbers, eight cells at a time (round 154). In floats, four at a time, this
 * was half of what the viewfinder's picture costs, and the picture took more than two of the phone's eight cores (boot 164).
 *
 * A level is sixteen times the sensor's (a green is the sum of its two, so eight times that); a colour with its gains is `unit' times a
 * step of the curve, four where white leaves the room for it; the gains are 64 * unit times theirs, and the matrix 8192 / unit.
 */
struct colouring {
	int16_t smooth, clip, m[3][3];
	int32_t unit;
};
#define MEAN_OF(cells)  ((int32_t)((262144 + (cells) / 2) / (cells)))   /* of a sum: eight times the mean, in 1/32768ths */

static void
colouring_init(const struct pipe *p, float smooth, struct colouring *k)
{
	const float unit = p->clip * 4 <= 32767 ? 4 : p->clip * 2 <= 32767 ? 2 : 1, clip = p->clip * unit;

	k->unit = (int32_t)unit;
	k->smooth = (int16_t)(smooth * 32768 + 0.5f);
	k->clip = (int16_t)(clip > 32767 ? 32767 : clip + 0.5f);
	for (int c = 0; c < 3; c++) {
		for (int j = 0; j < 3; j++) {
			const float m = p->m[c][j] * 8192 / unit;

			k->m[c][j] = (int16_t)(m > 32767 ? 32767 : m < -32767 ? -32767 : m < 0 ? m - 0.5f : m + 0.5f);
		}
	}
}

/* one colour's gains along a row, from the shading's nodes: `at' is where each node's cells begin */
static void
colour_gains(const float node[LSC_W], const uint32_t at[LSC_W], const float *restrict t, int16_t *restrict out)
{
	for (int i = 0; i + 1 < LSC_W; i++) {
		const float a = (node[i] > 32767 ? 32767 : node[i]) + 0.5f, d = (node[i + 1] > 32767 ? 32767 : node[i + 1]) + 0.5f - a;

		for (uint32_t x = at[i]; x < at[i + 1]; x++) {
			out[x] = (int16_t)(int32_t)(a + d * t[x]);
		}
	}
}

static inline int32_t
in_sixteen(int32_t v)
{
	return v > 32767 ? 32767 : v < -32768 ? -32768 : v;
}

static inline void
colour_cell(const struct colouring *k, int32_t red, int32_t green, int32_t blue, int32_t own, int32_t mean, const int16_t *gain, uint32_t n,
    uint16_t *out)
{
	const int32_t mg = (green * mean + 16384) >> 15, here = 8 * own;
	const int32_t G = in_sixteen(here + ((in_sixteen(mg - here) * k->smooth + 16384) >> 15));
	const int32_t from[3] = { in_sixteen(G + in_sixteen(((2 * red * mean + 16384) >> 15) - mg)), G,
		in_sixteen(G + in_sixteen(((2 * blue * mean + 16384) >> 15) - mg)) };
	int32_t v[3];

	for (int c = 0; c < 3; c++) {
		v[c] = in_sixteen((from[c] * gain[c * (size_t)n] + 512) >> 10);
		v[c] = v[c] > k->clip ? k->clip : v[c];
	}
	for (int c = 0; c < 3; c++) {
		const int32_t s = (k->m[c][0] * v[0] + k->m[c][1] * v[1] + k->m[c][2] * v[2] + 4096) >> 13;

		out[c * (size_t)n] = (uint16_t)(s < 0 ? 0 : s > 4095 ? 4095 : s);
	}
}

#if defined(__ARM_NEON)
static inline int16x8_t
colour_gained(int16x8_t v, const int16_t *gain, int16x8_t clip)
{
	const int16x8_t g = vld1q_s16(gain);

	return vminq_s16(vcombine_s16(vqrshrn_n_s32(vmull_s16(vget_low_s16(v), vget_low_s16(g)), 10),
	    vqrshrn_n_s32(vmull_s16(vget_high_s16(v), vget_high_s16(g)), 10)), clip);
}

static inline uint16x8_t
colour_mixed(int16x8_t r, int16x8_t g, int16x8_t b, const int16_t m[3])
{
	const int32x4_t low = vmlal_n_s16(vmlal_n_s16(vmull_n_s16(vget_low_s16(r), m[0]), vget_low_s16(g), m[1]), vget_low_s16(b), m[2]);
	const int32x4_t high = vmlal_n_s16(vmlal_n_s16(vmull_n_s16(vget_high_s16(r), m[0]), vget_high_s16(g), m[1]), vget_high_s16(b), m[2]);

	return vminq_u16(vcombine_u16(vqrshrun_n_s32(low, 13), vqrshrun_n_s32(high, 13)), vdupq_n_u16(4095));
}

static inline int16x8_t
three_of(const int16_t *at)
{
	return vaddq_s16(vaddq_s16(vld1q_s16(at - 1), vld1q_s16(at)), vld1q_s16(at + 1));
}
#endif

/* `rows' of the sensor's are in the sums, three or, at its first and its last, two; `edges': 1 the first cell has none before it, 2 nor the last after it */
static void
colour_row(const struct colouring *k, const int16_t *sr, const int16_t *sg, const int16_t *sb, const int16_t *own, const int16_t *gain,
    uint32_t n, uint32_t rows, int edges, uint16_t *out)
{
	uint32_t i = 0;

#define CELL(i, across) colour_cell(k, sr[(int)(i) - 1] + sr[i] + sr[(i) + 1], sg[(int)(i) - 1] + sg[i] + sg[(i) + 1], \
	    sb[(int)(i) - 1] + sb[i] + sb[(i) + 1], own[i], MEAN_OF(rows * (across)), gain + (i), n, out + (i))
	if (edges & 1) {
		CELL(0, 2);
		i = 1;
	}
#if defined(__ARM_NEON)
	const int16x8_t clip = vdupq_n_s16(k->clip);

	for (; rows == 3 && i + 9 <= n; i += 8) {
		const int16_t ninth = (int16_t)MEAN_OF(9);
		const int16x8_t mg = vqrdmulhq_n_s16(three_of(sg + i), ninth), here = vshlq_n_s16(vld1q_s16(own + i), 3);
		const int16x8_t G = vqaddq_s16(here, vqrdmulhq_n_s16(vqsubq_s16(mg, here), k->smooth));
		const int16x8_t R = vqaddq_s16(G, vqsubq_s16(vqrdmulhq_n_s16(vshlq_n_s16(three_of(sr + i), 1), ninth), mg));
		const int16x8_t B = vqaddq_s16(G, vqsubq_s16(vqrdmulhq_n_s16(vshlq_n_s16(three_of(sb + i), 1), ninth), mg));
		const int16x8_t r = colour_gained(R, gain + i, clip), g = colour_gained(G, gain + n + i, clip);
		const int16x8_t b = colour_gained(B, gain + 2 * (size_t)n + i, clip);

		vst1q_u16(out + i, colour_mixed(r, g, b, k->m[0]));
		vst1q_u16(out + n + i, colour_mixed(r, g, b, k->m[1]));
		vst1q_u16(out + 2 * (size_t)n + i, colour_mixed(r, g, b, k->m[2]));
	}
#endif
	for (; i < n; i++) {
		CELL(i, i + 1 == n && (edges & 2) ? 2 : 3);
	}
#undef CELL
}

/* the steps looked up (a colour's byte, and over it how steep the curve is there) made into brightness and colours: BT.601 in 1/256ths */
static void
colour_bytes(const uint16_t *restrict r, const uint16_t *restrict g, const uint16_t *restrict b, uint32_t n, bool video_range,
    uint8_t *restrict y, uint8_t *restrict cb, uint8_t *restrict cr)
{
	static const uint8_t ranges[2][8] = { { 77, 150, 29, 43, 85, 128, 107, 21 }, { 66, 129, 25, 38, 74, 112, 94, 18 } };
	const uint8_t *k = ranges[video_range];
	const uint16_t oy = (uint16_t)((video_range ? 16 << 8 : 0) + 128), oc = (128 << 8) + 127;
	uint32_t i = 0;

#if defined(__ARM_NEON)
	const uint8x8_t k0 = vdup_n_u8(k[0]), k1 = vdup_n_u8(k[1]), k2 = vdup_n_u8(k[2]), k3 = vdup_n_u8(k[3]), k4 = vdup_n_u8(k[4]);
	const uint8x8_t k5 = vdup_n_u8(k[5]), k6 = vdup_n_u8(k[6]), k7 = vdup_n_u8(k[7]);
	const uint16x8_t y0 = vdupq_n_u16(oy), c0 = vdupq_n_u16(oc);

	for (; i + 8 <= n; i += 8) {
		const uint8x8_t R = vmovn_u16(vld1q_u16(r + i)), G = vmovn_u16(vld1q_u16(g + i)), B = vmovn_u16(vld1q_u16(b + i));

		vst1_u8(y + i, vshrn_n_u16(vmlal_u8(vmlal_u8(vmlal_u8(y0, R, k0), G, k1), B, k2), 8));
		vst1_u8(cb + i, vshrn_n_u16(vmlsl_u8(vmlsl_u8(vmlal_u8(c0, B, k5), R, k3), G, k4), 8));
		vst1_u8(cr + i, vshrn_n_u16(vmlsl_u8(vmlsl_u8(vmlal_u8(c0, R, k5), G, k6), B, k7), 8));
	}
#endif
	for (; i < n; i++) {
		const uint32_t R = r[i] & 255, G = g[i] & 255, B = b[i] & 255;

		y[i] = (uint8_t)((oy + k[0] * R + k[1] * G + k[2] * B) >> 8);
		cb[i] = (uint8_t)((oc + k[5] * B - k[3] * R - k[4] * G) >> 8);
		cr[i] = (uint8_t)((oc + k[5] * R - k[6] * G - k[7] * B) >> 8);
	}
}

/* colour_bytes() of ten bits: HLG's codes of twelve bits into brightness and colours, by h's weights in 1/65536ths */
static void
colour_tens(const struct isp_hlg *h, const uint16_t *restrict r, const uint16_t *restrict g, const uint16_t *restrict b, uint32_t n, uint16_t *restrict y,
    uint16_t *restrict cb, uint16_t *restrict cr)
{
	const int32_t *k = h->y, *u = h->cb, *v = h->cr, oy = h->zero * 65536 + 32768, oc = 512 * 65536 + 32768;

	for (uint32_t i = 0; i < n; i++) {
		y[i] = (uint16_t)((oy + k[0] * r[i] + k[1] * g[i] + k[2] * b[i]) >> 16);
	}
	for (uint32_t i = 0; i < n; i++) {
		const int32_t c = (oc + u[0] * r[i] + u[1] * g[i] + u[2] * b[i]) >> 16, d = (oc + v[0] * r[i] + v[1] * g[i] + v[2] * b[i]) >> 16;

		cb[i] = (uint16_t)(c > 1023 ? 1023 : c);
		cr[i] = (uint16_t)(d > 1023 ? 1023 : d);
	}
}

/*
 * How many steps of the brightness, in 1/256ths, one of the sensor's makes: the curve's slope where the brighter of red and green is
 * (towards white in any colour it is flat), and the green's gain; `per' in 1/4096ths.
 */
static void
colour_steep(const uint16_t *restrict r, const uint16_t *restrict g, const int16_t *restrict gain, uint32_t n, uint16_t per, uint16_t *restrict out)
{
	uint32_t i = 0;

#if defined(__ARM_NEON)
	for (; i + 8 <= n; i += 8) {
		const uint16x8_t R = vld1q_u16(r + i), G = vld1q_u16(g + i), by = vreinterpretq_u16_s16(vld1q_s16(gain + i));
		const uint16x8_t rise = vmovl_u8(vbsl_u8(vcgt_u8(vmovn_u16(G), vmovn_u16(R)), vshrn_n_u16(G, 8), vshrn_n_u16(R, 8)));
		const uint16x4_t low = vrshrn_n_u32(vmull_u16(vget_low_u16(rise), vget_low_u16(by)), 8);
		const uint16x4_t high = vrshrn_n_u32(vmull_u16(vget_high_u16(rise), vget_high_u16(by)), 8);

		vst1q_u16(out + i, vminq_u16(vcombine_u16(vqrshrn_n_u32(vmull_n_u16(low, per), 12), vqrshrn_n_u32(vmull_n_u16(high, per), 12)),
		    vdupq_n_u16(1023)));
	}
#endif
	for (; i < n; i++) {
		const uint32_t rise = (g[i] & 255) > (r[i] & 255) ? g[i] >> 8 : r[i] >> 8;
		const uint32_t s = ((rise * (uint16_t)gain[i] + 128) >> 8) * per;

		out[i] = (uint16_t)(s >= 1023u << 12 ? 1023 : (s + 2048) >> 12);
	}
}

/* hlg: NULL, a picture of eight bits; else one of ten (round 179): the text is one, each made of it has the other's branches left out */
static inline __attribute__((always_inline)) bool
render_magnified(const struct isp *isp, const struct isp_hlg *const hlg, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y,
    size_t y_stride, uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row,
    bool video_range)
{
	const bool ten = hlg != NULL;
	uint32_t cw, ch, weight;
	float x0, y0;
	const uint32_t cells_w = f->width / 2, cells_h = f->height / 2, half = (width + 1) / 2;
	int r, b;
	struct pipe p;
	struct colouring colours;

	crop_aside(isp, f, width, height, &x0, &y0, &cw, &ch);
	/* (one of ten bits may be smaller than its cells too: between two of them then, and a pair's colour where its middle is) */
	const bool small = !(cw < width && ch < height);

	if ((!ten && small) || cells_w < 2 || cells_h < 2) {
		return false;
	}
	first_row &= ~1u;
	end_row = end_row < height ? (end_row + 1) & ~1u : height;
	end_row = end_row < height ? end_row : height;
	if (first_row >= end_row) {
		return true;
	}
	/* the band's cells (the picture's rows go down the sensor, or up when turned), and with a cell around them */
	const float sx = (float)cw / width, sy = (float)ch / height;
	const uint32_t top = isp->turned ? height - end_row : first_row, bottom = isp->turned ? height - 1 - first_row : end_row - 1;
	const uint32_t lo = between(x0 + 0.5f * sx - 0.5f, cells_w, &weight), hi = between(x0 + (width - 0.5f) * sx - 0.5f, cells_w, &weight) + 1;
	const float gain = f->gain_unity ? (float)f->gain / f->gain_unity : 1;
	const float smooth = gain <= 2 ? 0 : gain >= 16 ? 0.5f : 0.5f * (gain - 2) / 14;
	const float detail = !small ? isp->detail * (gain <= 4 ? 1 : gain >= 12 ? 0 : (12 - gain) / 8) : 0;
	uint32_t ylo = between(y0 + (top + 0.5f) * sy - 0.5f, cells_h, &weight);
	uint32_t yhi = between(y0 + (bottom + 0.5f) * sy - 0.5f, cells_h, &weight) + 1;

	if (detail > 0) {               /* (a row of the sensor's pixels takes from the cells on both sides of its own) */
		ylo -= ylo > 0 ? 1 : 0;
		yhi += yhi + 1 < cells_h ? 1 : 0;
	}
	const uint32_t gx0 = lo > 0 ? lo - 1 : 0, gx1 = hi + 1 < cells_w ? hi + 1 : cells_w - 1;
	const uint32_t gy0 = ylo > 0 ? ylo - 1 : 0, gy1 = yhi + 1 < cells_h ? yhi + 1 : cells_h - 1;
	const uint32_t ncols = hi - lo + 1, nrows = yhi - ylo + 1, gw = gx1 - gx0 + 1, gh = gy1 - gy0 + 1;
	/* a plane's row has a zero before and after: what the sums find beyond the sensor's edge */
	const size_t wide = gw + 2, plane = wide * gh;
	const size_t line = (size_t)gw * 2 + 8, fine = 2 * (size_t)ncols;       /* a row of the sensor as it is read, and of its detail */
	const size_t gathers = width / 8 + 1;
	struct scratch *const own = scratch_take(((size_t)ncols) * sizeof(float) + gathers * (2 * sizeof(struct gather) + sizeof(struct gather_three)) + (2 * (size_t)width + half) *
	    sizeof(uint32_t) + (3 * plane + 3 * wide + 2 * line + 2 * gh * wide + 2 * nrows * fine + 2 * fine + gh * wide + 2 * ((size_t)ncols + 2) + 3 * (size_t)ncols) * sizeof(int16_t) +
	    (6 * (size_t)ncols + GATHER_ROOM + fine + GATHER_ROOM + 2 * (size_t)width + 3 * (size_t)half + (size_t)ncols * nrows) * sizeof(uint16_t) +
	    3 * (size_t)ncols * nrows * (ten ? 2 : 1) + (ten ? 2 * (size_t)ncols : sizeof(isp->gamma)) * sizeof(uint16_t));

	if (own == NULL) {
		return false;
	}
	uint8_t *at = own->memory;
#define TAKE(type, n) ((type *)(void *)(at += (n) * sizeof(type)) - (n))
	struct gather *by_cell = TAKE(struct gather, gathers), *by_pixel = TAKE(struct gather, gathers);
	struct gather_three *by_colour = TAKE(struct gather_three, gathers);
	float *restrict lens_t = TAKE(float, ncols);
	uint32_t lens_at[LSC_W];
	uint32_t *col = TAKE(uint32_t, width), *col_c = TAKE(uint32_t, half), *col_f = TAKE(uint32_t, width);
	int16_t *lines[2], *unpacked = TAKE(int16_t, 2 * line), *sensor = TAKE(int16_t, 2 * gh * wide), *fines = TAKE(int16_t, 2 * nrows * fine), *fine_room = TAKE(int16_t, 2 * fine);
	int16_t *greens = TAKE(int16_t, gh * wide), *room = TAKE(int16_t, ncols + 2), *fine_line = TAKE(int16_t, ncols + 2);
	int16_t *restrict gains = TAKE(int16_t, 3 * (size_t)ncols);
	int16_t *restrict lin = TAKE(int16_t, 3 * plane), *restrict sums = TAKE(int16_t, 3 * wide);
	uint16_t *restrict mixed = TAKE(uint16_t, 3 * (size_t)ncols + GATHER_ROOM), *col_w = TAKE(uint16_t, width), *col_cw = TAKE(uint16_t, 3 * (size_t)half);
	uint16_t *col_fw = TAKE(uint16_t, width), *steep = TAKE(uint16_t, (size_t)ncols * nrows), *restrict fine_mixed = TAKE(uint16_t, fine + GATHER_ROOM);
	uint16_t *restrict steps = TAKE(uint16_t, 3 * (size_t)ncols);
	uint16_t *restrict tone = TAKE(uint16_t, ten ? 2 * (size_t)ncols : sizeof(isp->gamma));
	uint8_t *cells = ten ? NULL : TAKE(uint8_t, 3 * (size_t)ncols * nrows);
	uint16_t *tens = ten ? TAKE(uint16_t, 3 * (size_t)ncols * nrows) : NULL;

	int16_t *const fine_made[2] = { fine_room, fine_room + fine };  /* the last two rows of the sensor made ready, which they are */
	uint32_t fine_of[2] = { ~0u, ~0u };
#undef TAKE

	cell_places(f->bayer, &r, &b);
	pipe_init(isp, &p);
	if (ten) {
		memcpy(p.m, hlg->m, sizeof(p.m));
	}
	/* the columns: each one's two cells and the weight between them; the colours' three, for each pair */
	for (uint32_t x = 0; x < width; x++) {
		const uint32_t src = isp->turned ? width - 1 - x : x;

		col[x] = between(x0 + (src + 0.5f) * sx - 0.5f, cells_w, &weight) - lo;
		col_w[x] = (uint16_t)weight;
		/* (the same place among the sensor's pixels: a cell's middle is between its two) */
		col_f[x] = between(2 * (x0 + (src + 0.5f) * sx) - 0.5f, 2 * cells_w, &weight) - 2 * lo;
		col_fw[x] = (uint16_t)weight;
		if (col_f[x] > fine - 2) {              /* (before the first cell's middle, or past the last one's) */
			col_fw[x] = col_f[x] > fine ? 0 : 256;
			col_f[x] = col_f[x] > fine ? 0 : (uint32_t)fine - 2;
		}
	}
	for (uint32_t i = 0; i < half; i++) {
		const uint32_t x1 = 2 * i + 1 < width ? 2 * i + 1 : 2 * i, src0 = isp->turned ? width - 1 - 2 * i : 2 * i;
		const uint32_t src1 = isp->turned ? width - 1 - x1 : x1;
		const float middle = x0 + ((src0 + src1) * 0.5f + 0.5f) * sx - 0.5f;

		col_c[i] = between_two(small ? middle : x0 + (src0 + 0.5f) * sx - 0.5f, small ? middle : x0 + (src1 + 0.5f) * sx - 0.5f, cells_w, col_cw + 3 * i) - lo;
	}
	/* across a row: where the lens shading's grid is, and which cells begin at each of its nodes */
	for (uint32_t i = 0, x = 0; x < LSC_W; x++) {
		lens_at[x] = i;
		for (; x < LSC_W - 1 && i < ncols; i++) {
			const float gx = (float)(lo + i) / (cells_w - 1) * (LSC_W - 1);

			if (x < LSC_W - 2 && gx >= x + 1) {
				break;
			}
			lens_t[i] = gx - x;
		}
	}
	gather_make(col, col_w, width, by_cell);
	gather_three_make(col_c, col_cw, half, by_colour);
	if (detail > 0) {
		gather_make(col_f, col_fw, width, by_pixel);
	}
	for (int v = 0; v < 4096 && !ten; v++) {        /* the tone curve, and over it how much it rises over 128 of its steps around each */
		const int rise = isp->gamma[v > 4095 - 64 ? 4095 : v + 64] - isp->gamma[v < 64 ? 0 : v - 64];

		tone[v] = (uint16_t)(isp->gamma[v] | rise << 8);
	}
	memset(mixed, 0, (3 * (size_t)ncols + GATHER_ROOM) * sizeof(*mixed));
	memset(lin, 0, 3 * plane * sizeof(*lin));
	memset(sensor, 0, 2 * plane * sizeof(*sensor));
	for (uint32_t cy = gy0; cy <= gy1; cy++) {
		int16_t *o = lin + (cy - gy0) * wide + 1;

		lines[0] = unpacked;
		lines[1] = unpacked + line;
		unpack_cells(f, raw, cy, gx0, gw, r, b, lines, o, o + plane, o + 2 * plane, sensor + 2 * (size_t)(cy - gy0) * wide + 1,
		    sensor + (2 * (size_t)(cy - gy0) + 1) * wide + 1);
	}

	/* the gains, as colour_row() takes them; with a shading they are each row's own */
	colouring_init(&p, smooth, &colours);
	for (int c = 0; c < 3 && !isp->lsc.on; c++) {
		const float g = p.wb[c] * 64 * colours.unit + 0.5f;

		for (uint32_t i = 0; i < ncols; i++) {
			gains[c * (size_t)ncols + i] = (int16_t)(g > 32767 ? 32767 : g);
		}
	}
	const float per = detail * (video_range ? 219.0f / 255 : 1) * 8 / colours.unit * 4096;
	const uint16_t steepness = (uint16_t)(per > 65535 ? 65535 : per + 0.5f);

	const bool even_green = r != 0 && b != 0;               /* the sensor's even rows begin with a green pixel */
	const int16_t noise = (int16_t)(2 + 1.5f * gain);

	for (uint32_t cy = gy0; detail > 0 && cy <= gy1; cy++) {
		int16_t *restrict o = greens + (size_t)(cy - gy0) * wide + 1;

		memcpy(o, lin + plane + (cy - gy0) * wide + 1, gw * sizeof(*o));
		o[-1] = o[0];
		o[gw] = o[gw - 1];
	}
	for (uint32_t cy = ylo; detail > 0 && cy <= yhi; cy++) {
		const int16_t *near = greens + (size_t)(cy - gy0) * wide + 1 + lo - gx0;

		for (int k = 0; k < 2; k++) {
			const int16_t *own = sensor + (2 * (size_t)(cy - gy0) + (size_t)k) * wide + 1 + (lo - gx0);
			int16_t *out = fines + (2 * (size_t)(cy - ylo) + (size_t)k) * fine;

			if (k ? cy == cells_h - 1 : cy == 0) {
				memset(out, 0, fine * sizeof(*out));    /* (the sensor's first row and its last have none beyond them) */
				continue;
			}
			detail_row(own - wide, own, own + wide, k ? !even_green : even_green, near, k ? near + wide : near - wide, ncols,
			    noise, (lo == 0 ? 1 : 0) | (hi == cells_w - 1 ? 2 : 0), room, out);
		}
	}

	for (uint32_t cy = ylo; cy <= yhi; cy++) {
		const uint32_t ya = cy > gy0 ? cy - 1 : cy, yb = cy < gy1 ? cy + 1 : cy, edge = lo - gx0 + 1;

		for (int c = 0; c < 3; c++) {
			const int16_t *a = lin + c * plane + (ya - gy0) * wide, *m = lin + c * plane + (cy - gy0) * wide;
			const int16_t *z = lin + c * plane + (yb - gy0) * wide;
			int16_t *restrict sum = sums + c * wide;

			if (yb - ya == 2) {
				for (size_t i = 0; i < wide; i++) {
					sum[i] = (int16_t)(a[i] + m[i] + z[i]);
				}
			} else {
				for (size_t i = 0; i < wide; i++) {
					sum[i] = (int16_t)(a[i] + z[i]);
				}
			}
		}
		if (isp->lsc.on) {
			const float gy = (float)cy / (cells_h - 1) * (LSC_H - 1);
			int32_t row = (int32_t)gy;

			row = row > LSC_H - 2 ? LSC_H - 2 : row;
			const float t = gy - row;

			for (int c = 0; c < 3; c++) {
				const float by = p.wb[c] * 64 * colours.unit;
				float node[LSC_W];

				for (int i = 0; i < LSC_W; i++) {
					node[i] = by * (isp->lsc.gain[c][row][i] * isp->local[row][i] * (1 - t) +
					    isp->lsc.gain[c][row + 1][i] * isp->local[row + 1][i] * t);
				}
				colour_gains(node, lens_at, lens_t, gains + c * (size_t)ncols);
			}
		}
		colour_row(&colours, sums + edge, sums + wide + edge, sums + 2 * wide + edge, lin + plane + (cy - gy0) * wide + edge, gains,
		    ncols, yb - ya + 1, (lo == 0 ? 1 : 0) | (hi == cells_w - 1 ? 2 : 0), steps);
		if (ten) {
			uint16_t *restrict o = tens + (size_t)(cy - ylo) * 3 * ncols;

			for (uint32_t i = 0; i < 2 * ncols && detail > 0; i++) {
				tone[i] = hlg->steep[steps[i]];
			}
			for (uint32_t i = 0; i < 3 * ncols; i++) {
				steps[i] = hlg->code[steps[i]];
			}
			colour_tens(hlg, steps, steps + ncols, steps + 2 * (size_t)ncols, ncols, o, o + ncols, o + 2 * (size_t)ncols);
			if (detail > 0) {
				colour_steep(tone, tone + ncols, gains + ncols, ncols, steepness, steep + (size_t)(cy - ylo) * ncols);
			}
			continue;
		}
		/* (the table by itself: a processor looks up one number at a time, and does the sums after it eight at a time) */
		for (uint32_t i = 0; i < 3 * ncols; i++) {
			steps[i] = tone[steps[i]];
		}

		uint8_t *restrict oY = cells + (size_t)(cy - ylo) * 3 * ncols;

		colour_bytes(steps, steps + ncols, steps + 2 * (size_t)ncols, ncols, video_range, oY, oY + ncols, oY + 2 * (size_t)ncols);
		if (detail > 0) {
			colour_steep(steps, steps + ncols, gains + ncols, ncols, steepness, steep + (size_t)(cy - ylo) * ncols);
		}
	}
	const int16_t low = video_range ? 16 * 16 * (ten ? 4 : 1) : 0, high = ten ? video_range ? 940 * 16 : 1023 * 16 : video_range ? 235 * 16 : 255 * 16;

	/* the picture's rows, two at a time: the brightness of each, then the colours of both */
	for (uint32_t row = first_row; row < end_row; row += 2) {
		const uint32_t second = row + 1 < height ? 1 : 0;
		const uint32_t src0 = isp->turned ? height - 1 - row : row, src1 = isp->turned ? src0 - second : src0 + second;

		for (uint32_t l = 0; l < 1 + second; l++) {
			const uint32_t c0 = between(y0 + ((l ? src1 : src0) + 0.5f) * sy - 0.5f, cells_h, &weight), other = 256 - weight;
			const uint8_t *restrict a = cells + (ten ? 0 : (size_t)(c0 - ylo) * 3 * ncols), *restrict z = a + (ten ? 0 : 3 * (size_t)ncols);
			const uint16_t *restrict at = tens + (ten ? (size_t)(c0 - ylo) * 3 * ncols : 0), *restrict zt = at + (ten ? 3 * (size_t)ncols : 0);
			uint8_t *restrict o = y + (size_t)(row + l) * y_stride;
			uint16_t *const ot = (uint16_t *)(void *)o;

			if (detail > 0) {
				/* the same row among the sensor's: the two it lies between, each made once */
				uint32_t fw;
				const uint32_t f0 = between(2 * (y0 + ((l ? src1 : src0) + 0.5f) * sy) - 0.5f, 2 * cells_h, &fw) - 2 * ylo;

				for (uint32_t k = f0; k < f0 + 2; k++) {
					const uint32_t c = k / 2, last = nrows - 1, next = k & 1 ? (c < last ? c + 1 : c) : c > 0 ? c - 1 : c;

					if (ten && fine_of[k & 1] != k) {
						fine_of[k & 1] = k;
						fine_row_ten(tens + (size_t)c * 3 * ncols, tens + (size_t)next * 3 * ncols, fines + (size_t)k * fine,
						    steep + (size_t)c * ncols, ncols, low, high, fine_line, fine_made[k & 1]);
					} else if (fine_of[k & 1] != k) {
						fine_of[k & 1] = k;
						fine_row(cells + (size_t)c * 3 * ncols, cells + (size_t)next * 3 * ncols, fines + (size_t)k * fine,
						    steep + (size_t)c * ncols, ncols, low, high, fine_line, fine_made[k & 1]);
					}
				}
				if (ten) {
					fine_blend_ten(fine_made[f0 & 1], fine_made[~f0 & 1], fw, (uint32_t)fine, fine_mixed);
					gather_row_ten(fine_mixed, by_pixel, col_f, col_fw, width, ot);
					continue;
				}
				fine_blend(fine_made[f0 & 1], fine_made[~f0 & 1], fw, (uint32_t)fine, fine_mixed);
				gather_row(fine_mixed, by_pixel, col_f, col_fw, width, o);
				continue;
			}
			if (ten) {
				for (uint32_t i = 0; i < ncols; i++) {
					mixed[i] = (uint16_t)((at[i] * other + zt[i] * weight + 2) >> 2);
				}
				gather_row_ten(mixed, by_cell, col, col_w, width, ot);
				continue;
			}
			for (uint32_t i = 0; i < ncols; i++) {
				mixed[i] = (uint16_t)(a[i] * other + z[i] * weight);
			}
			gather_row(mixed, by_cell, col, col_w, width, o);
		}

		uint16_t rows[3];
		const float middle = y0 + ((src0 + src1) * 0.5f + 0.5f) * sy - 0.5f;
		const uint32_t c0 = between_two(small ? middle : y0 + (src0 + 0.5f) * sy - 0.5f, small ? middle : y0 + (src1 + 0.5f) * sy - 0.5f, cells_h, rows);
		const uint32_t ra = rows[0], rz = rows[1], rt = rows[2];

		if (ten) {
			const uint16_t *restrict at = tens + (size_t)(c0 - ylo) * 3 * ncols + ncols, *restrict zt = at + 3 * (size_t)ncols;
			const uint16_t *restrict last = rt != 0 ? zt + 3 * (size_t)ncols : zt;

			for (uint32_t i = 0; i < 2 * ncols; i++) {
				mixed[i] = (uint16_t)((at[i] * ra + zt[i] * rz + last[i] * rt + 4) >> 3);
			}
			mixed[2 * (size_t)ncols] = 0;
			gather_colours_ten(mixed, mixed + ncols, col_c, col_cw, half, (uint16_t *)(void *)(uv + (size_t)(row / 2) * uv_stride));
			continue;
		}
		const uint8_t *restrict a = cells + (size_t)(c0 - ylo) * 3 * ncols + ncols, *restrict z = a + 3 * (size_t)ncols;
		const uint8_t *restrict third = rows[2] != 0 ? z + 3 * (size_t)ncols : z;
		uint8_t *restrict o = uv + (size_t)(row / 2) * uv_stride;

		for (uint32_t i = 0; i < 2 * ncols; i++) {
			mixed[i] = (uint16_t)((a[i] * ra + z[i] * rz + third[i] * rt + 1) >> 1);
		}
		mixed[2 * (size_t)ncols] = 0;           /* (what a pair at the end finds after it, with a weight of 0) */
		gather_colours(mixed, mixed + ncols, by_colour, col_c, col_cw, half, o);
	}
	scratch_give(own);
	return true;
}

static bool
render_nv12_magnified(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y,
    size_t y_stride, uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row,
    bool video_range)
{
	return render_magnified(isp, NULL, f, raw, y, y_stride, uv, uv_stride, width, height, first_row, end_row, video_range);
}

/* ---- films in HDR (round 179) ---- */

/*
 * The tone for HLG (BT.2100), out of the one the picture of eight bits has (isp_tone()), so that a film in HDR looks like one that is
 * not, up to the lights: what the eight bits draw together towards white goes on here. White as the eight bits have it is where HLG has
 * it, three quarters of its scale: 203 of a screen's 1000 nits (BT.2408).
 *
 * As light on the screen, 1 being that white: up to HLG_KNEE the curve of the eight bits itself; from there on, in logarithms, as steep as
 * it is there and steeper by and by, to what the sensor's white is at the knee's own brightness (the levels never drawn together), or to
 * HLG_LEAST where that is less: the sensor's white is at least a light. HLG's own screen makes the light of this a power of 1.2 of the
 * scene, by the brightness of a place; taken off each colour here instead, and made up for in the colours (HLG_COLOURS).
 */
#define HLG_WHITE       0.203f
#define HLG_KNEE        0.5f
#define HLG_LEAST       2.0f
#define HLG_COLOURS     1.2f
static float
hlg_of(float light)
{
	if (light <= 0) {
		return 0;
	}
	const float e = powf(light * HLG_WHITE, 1 / 1.2f);

	return e <= 1 / 12.0f ? sqrtf(3 * e) : 0.17883277f * logf(12 * e - 0.28466892f) + 0.55991073f;
}

static inline int32_t
nearest(float v)
{
	return (int32_t)(v < 0 ? v - 0.5f : v + 0.5f);
}

static float
light_of(float srgb)            /* 0 to 255 */
{
	const float v = srgb / 255;

	return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
}

bool
isp_hlg_make(const struct isp *isp, bool p3, bool video_range, struct isp_hlg *h)
{
	/* linear sRGB into the film's primaries, and a colour's share of the brightness there (BT.2020's own matrix, or BT.709's for P3) */
	static const float into[2][3][3] = { { { 0.6274f, 0.3293f, 0.0433f }, { 0.0691f, 0.9195f, 0.0114f }, { 0.0164f, 0.0880f, 0.8956f } },
		{ { 0.8225f, 0.1775f, 0 }, { 0.0332f, 0.9668f, 0 }, { 0.0171f, 0.0724f, 0.9105f } } };
	static const float share[2][3] = { { 0.2627f, 0.6780f, 0.0593f }, { 0.2126f, 0.7152f, 0.0722f } };
	const bool same = h->made && h->p3 == p3 && h->video_range == video_range && h->toned.power == isp->toned.power &&
	    h->toned.most == isp->toned.most && h->toned.black == isp->toned.black;
	const float *by = share[p3];
	float wide[3][3];

	for (int c = 0; c < 3; c++) {           /* the camera's colours there, and each as far from grey as HLG_COLOURS says */
		for (int j = 0; j < 3; j++) {
			wide[c][j] = into[p3][c][0] * isp->ccm[0][j] + into[p3][c][1] * isp->ccm[1][j] + into[p3][c][2] * isp->ccm[2][j];
		}
	}
	for (int j = 0; j < 3; j++) {
		const float grey = by[0] * wide[0][j] + by[1] * wide[1][j] + by[2] * wide[2][j];

		for (int c = 0; c < 3; c++) {
			h->m[c][j] = grey + HLG_COLOURS * (wide[c][j] - grey);
		}
	}
	if (same) {
		return false;
	}
	h->made = true;
	h->p3 = p3;
	h->video_range = video_range;
	h->toned = isp->toned;

	const float y = (video_range ? 876 : 1023) * 65536.0f / 4095, c = (video_range ? 896 : 1023) * 65536.0f / 4095;

	h->zero = video_range ? 64 : 0;
	for (int j = 0; j < 3; j++) {
		h->y[j] = (int32_t)(by[j] * y + 0.5f);
		h->cb[j] = nearest(((j == 2) - by[j]) / (2 * (1 - by[2])) * c);
		h->cr[j] = nearest(((j == 0) - by[j]) / (2 * (1 - by[0])) * c);
	}

	int knee = 1;

	while (knee < LUT_WHITE - 1 && light_of(isp->curve[knee]) < HLG_KNEE) {
		knee++;
	}
	const int under = knee - knee / 8 - 1;
	const float at = light_of(isp->curve[knee]), before = light_of(isp->curve[under > 0 ? under : 0]), all = logf((float)LUT_WHITE / knee);
	const float chord = at * LUT_WHITE / knee, most = chord < HLG_LEAST ? HLG_LEAST : chord > 1 / HLG_WHITE ? 1 / HLG_WHITE : chord;
	float steep = under > 0 && before > 0 ? logf(at / before) / logf((float)knee / under) : 1, last = 0;
	const float end = all > 0 ? logf(most / at) / all : 1;

	steep = steep < 0 ? 0 : steep > 2 * end ? 2 * end : steep;
	for (int v = 0; v < 4096; v++) {
		const int i = v < LUT_WHITE ? v : LUT_WHITE;
		const float u = i > knee ? logf((float)i / knee) : 0;
		const float light = i <= knee ? light_of(isp->curve[i]) : at * expf(u * (steep + (end - steep) * u / all));

		last = light > last ? light : last;
		h->code[v] = (uint16_t)(hlg_of(last) * 4095 + 0.5f);
		h->code[v] = h->code[v] > 4095 ? 4095 : h->code[v];
	}
	for (int v = 0; v < 4096; v++) {        /* as the eight bits' table has it: a byte of the brightness, and over it its rise over 128 steps */
		const int rise = (h->code[v > 4095 - 64 ? 4095 : v + 64] - h->code[v < 64 ? 0 : v - 64]) / 16;

		h->steep[v] = (uint16_t)(h->code[v] >> 4 | (rise > 255 ? 255 : rise) << 8);
	}
	return true;
}

bool
isp_render_hlg(const struct isp *isp, const struct isp_hlg *hlg, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row)
{
	return width <= 8192 && hlg != NULL &&
	    render_magnified(isp, hlg, f, raw, y, y_stride, uv, uv_stride, width, height, first_row, end_row, hlg->video_range);
}

void
isp_render_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint8_t line[2][3 * 8192];

	if (width > 8192) {
		return;
	}
	if (getenv("HAKIOS_ISP_SLOW") == NULL &&
	    render_nv12_magnified(isp, f, raw, y, y_stride, uv, uv_stride, width, height, first_row, end_row, video_range)) {
		return;
	}
	for (uint32_t row = first_row & ~1u; row < end_row && row < height; row += 2) {
		bool second = row + 1 < height;

		render_line(isp, f, raw, width, height, row, line[0]);
		render_line(isp, f, raw, width, height, second ? row + 1 : row, line[1]);
		nv12_pair(line[0], line[1], width, y + (size_t)row * y_stride, second ? y + (size_t)(row + 1) * y_stride : NULL,
		    uv + (size_t)(row / 2) * uv_stride, video_range);
	}
}

void
isp_render_bgra(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *out, size_t stride,
    uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row)
{
	uint8_t line[3 * 8192];

	if (width > 8192) {
		return;
	}
	for (uint32_t row = first_row; row < end_row && row < height; row++) {
		uint8_t *o = out + (size_t)row * stride;

		render_line(isp, f, raw, width, height, row, line);
		for (uint32_t x = 0; x < width; x++) {
			o[4 * x] = line[3 * x + 2];
			o[4 * x + 1] = line[3 * x + 1];
			o[4 * x + 2] = line[3 * x];
			o[4 * x + 3] = 255;
		}
	}
}

/* ---- every pixel: photographs --------------------------------------------------------------------------- */

/* the colour of each site of a 2x2 cell (0 R, 1 G, 2 B), position y * 2 + x */
static void
cfa(uint32_t bayer, int colour[4])
{
	int r, b;

	cell_places(bayer, &r, &b);
	for (int i = 0; i < 4; i++) {
		colour[i] = i == r ? 0 : i == b ? 2 : 1;
	}
}

/* line y of the frame as values above black (y clamped into the frame) */
static void
unpack_line(const struct hakios_camera_frame *f, const uint8_t *raw, int y, int *out)
{
	y = y < 0 ? 0 : y >= (int)f->height ? (int)f->height - 1 : y;
	const uint8_t *line = raw + (size_t)y * f->stride;

	for (uint32_t x = 0; x + 3 < f->width + 3 && x < f->width; x += 4) {
		const uint8_t *g = line + (x >> 2) * 5;

		for (int i = 0; i < 4 && x + i < f->width; i++) {
			/* signed, as cell()'s: the noise below black cancels the noise above it */
			out[x + i] = (g[i] << 2 | (g[4] >> (i * 2) & 3)) - (int)f->black;
		}
	}
}

/*
 * Electrons in one 10-bit step of a binned site, the mean of four, at the least gain; the reading's noise, in steps, there. (Round 154:
 * they were 8 and 1.3, of one site and of an old sensor's. A 1.4 um site holds some 9000 electrons for 959 steps, and boot 164's four
 * photographs were measured at a quarter of that noise or less.)
 */
#define STILL_GRAINS    32.0f
#define STILL_READ      0.25f

/*
 * The noise of a site: its square is `per' for each step of the level, and `reading' whatever the level. A frame of every pixel
 * (round 153) has a quarter of the electrons at each site for the same level, and four times the square of the reading's noise: the
 * four sites a binned one is the mean of.
 */
struct still_grain {
	float per, reading;
};

static struct still_grain
still_grain(const struct hakios_camera_frame *f)
{
	const float gain = f->gain_unity && f->gain > f->gain_unity ? (float)f->gain / f->gain_unity : 1, each = f->whole == 2 ? 4 : 1;
	const float reading = STILL_READ * (0.5f + 0.5f * gain);

	return (struct still_grain){ each * gain / STILL_GRAINS, each * reading * reading };
}
#include "camera_merge.h"
#include "camera_look.h"
#include "camera_still.h"

/*
 * What a photograph's white has to be: the sites as the picture will have them, the lens's shading and the place's own gain in; the
 * level that one in 200 is above. In the corners a frame well below the sensor's white is above it once the shading is put
 * right, and with a darker frame in it the sky is.
 */
float
isp_range(const struct isp *isp, const struct isp_merged *m)
{
	enum { STEP = 32, BINS = 256 };
	const float least = isp->wb[0] < isp->wb[2] ? (isp->wb[0] < 1 ? isp->wb[0] : 1) : isp->wb[2] < 1 ? isp->wb[2] : 1;
	uint32_t bins[BINS] = { 0 }, all = 0, above = 0;

	for (int y = STEP / 2; y + 1 < m->height; y += STEP) {
		for (int x = STEP / 2; x + 1 < m->width; x += STEP) {
			const float *up = m->mosaic + (size_t)y * m->width + x, *down = up + m->width;
			float gains[3] = { 1, 1, 1 }, v = up[0] > up[1] ? up[0] : up[1];

			v = down[0] > v ? down[0] : v;
			v = down[1] > v ? down[1] : v;
			if (isp->lsc.on) {
				lsc_at(isp, (float)x / m->width, (float)y / m->height, gains);
			}
			/* (green's: the brightest of the four in nearly every light, and white is where the least-gained colour is) */
			v = v * gains[1] / (WHITE * least) * (BINS / 8);
			bins[v < 0 ? 0 : v >= BINS ? BINS - 1 : (int)v]++;
			all++;
		}
	}
	for (int i = BINS; i-- > 0;) {
		above += bins[i];
		if (above * 200 > all) {
			const float range = (float)(i + 1) / (BINS / 8);

			return range < 1.05f ? 1 : range;
		}
	}
	return 1;
}

/*
 * A darker frame: a quarter of the light, where something is white or AE has held the picture back for it; in a room at night, where
 * what is white is a lamp and many times brighter than all the rest, an eighth (round 154). The gain goes first;
 * then the time, but under a lamp, which flickers a hundred times a second, not below one of its beats.
 */
#define DARK_TIMES      4
#define DARK_LAMP       8               /* with four times the least gain and more */
bool
isp_dark(const struct isp *isp, const struct hakios_camera_frame *f, const struct isp_stats *s, struct hakios_camera_command *c)
{
	const double gain = (double)f->gain / f->gain_unity, beat = 10e6 / (f->line_ns ? f->line_ns : 1);
	const double times = gain >= 4 ? DARK_LAMP : DARK_TIMES, less = gain < times ? gain : times;
	double lines = f->exposure_lines / (times / less);

	if (s->bright < 0.85 * WHITE && !(isp->held < 0.97 && isp->held > 0)) {
		return false;
	}
	if (f->exposure_lines >= beat && lines < beat) {
		lines = less * f->exposure_lines / beat >= 1.8 ? beat : lines;
	}
	if (lines < 8) {
		return false;
	}
	memset(c, 0, sizeof(*c));
	c->command = HAKIOS_CAMERA_EXPOSURE;
	c->a = (uint32_t)lines;
	c->b = (uint32_t)(f->gain / less);
	c->b = c->b < f->gain_unity ? f->gain_unity : c->b;
	return true;
}

/* ---- lens shading from a flat field --------------------------------------------------------------------- */

bool
isp_lsc_from_flat(struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, float *min_ratio)
{
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2, half_w = cells_w / (LSC_W - 1) / 2, half_h = cells_h / (LSC_H - 1) / 2;
	float level[3][LSC_H][LSC_W], top[3] = { 0, 0, 0 };
	uint32_t clipped = 0, seen = 0;
	int r, b;

	cell_places(f->bayer, &r, &b);
	for (int gy = 0; gy < LSC_H; gy++) {
		for (int gx = 0; gx < LSC_W; gx++) {
			int cx0 = (int)((uint64_t)gx * (cells_w - 1) / (LSC_W - 1)) - (int)half_w;
			int cy0 = (int)((uint64_t)gy * (cells_h - 1) / (LSC_H - 1)) - (int)half_h;
			double sum[3] = { 0, 0, 0 };
			uint32_t n = 0;

			for (int cy = cy0; cy <= cy0 + 2 * (int)half_h; cy += 2) {
				for (int cx = cx0; cx <= cx0 + 2 * (int)half_w; cx += 2) {
					int v[4];

					if (cx < 0 || cy < 0 || cx >= (int)cells_w || cy >= (int)cells_h) {
						continue;
					}
					cell_clamped(raw + (size_t)cy * 2 * f->stride, f, (uint32_t)cx, v);
					sum[0] += v[r];
					sum[2] += v[b];
					for (int j = 0; j < 4; j++) {
						sum[1] += j != r && j != b ? v[j] / 2.0 : 0;
						clipped += v[j] > WHITE - 30;
					}
					seen += 4;
					n++;
				}
			}
			for (int c = 0; c < 3; c++) {
				level[c][gy][gx] = n ? (float)(sum[c] / n) : 0;
				top[c] = level[c][gy][gx] > top[c] ? level[c][gy][gx] : top[c];
			}
		}
	}
	/* bright enough to tell shading from noise, and not clipped anywhere that counts */
	if (top[1] < 100 || clipped * 1000 > seen) {
		return false;
	}
	float darkest = 1;

	for (int c = 0; c < 3; c++) {
		for (int gy = 0; gy < LSC_H; gy++) {
			for (int gx = 0; gx < LSC_W; gx++) {
				float l = level[c][gy][gx] > 1 ? level[c][gy][gx] : 1;

				isp->lsc.gain[c][gy][gx] = top[c] / l;
				if (c == 1 && l / top[c] < darkest) {
					darkest = l / top[c];
				}
			}
		}
	}
	isp->lsc.on = true;
	if (min_ratio != NULL) {
		*min_ratio = darkest;
	}
	return true;
}

/* one module's part of a tuning file (tools/camtuning.py): its ranges, and where each range's values are */
static bool
tune_set(const uint8_t **p, const uint8_t *end, struct isp_tune_set *set, size_t floats)
{
	uint32_t n;

	if (end - *p < 4) {
		return false;
	}
	memcpy(&n, *p, 4);
	*p += 4;
	if (n == 0 || n > TUNE_LIGHTS) {
		return false;
	}
	set->lights = n;
	for (uint32_t i = 0; i < n; i++) {
		if (end - *p < 12) {
			return false;
		}
		memcpy(&set->light[i].lux_from, *p, 4);
		memcpy(&set->light[i].lux_to, *p + 4, 4);
		memcpy(&set->light[i].ccts, *p + 8, 4);
		*p += 12;
		if (set->light[i].ccts == 0 || set->light[i].ccts > TUNE_CCTS) {
			return false;
		}
		for (uint32_t j = 0; j < set->light[i].ccts; j++) {
			if ((size_t)(end - *p) < (2 + floats) * 4) {
				return false;
			}
			memcpy(&set->light[i].cct_from[j], *p, 4);
			memcpy(&set->light[i].cct_to[j], *p + 4, 4);
			set->light[i].v[j] = (const float *)(const void *)(*p + 8);     /* (every field is 4 bytes) */
			*p += (2 + floats) * 4;
		}
	}
	return true;
}

bool
isp_load_tuning(struct isp *isp, const char *path)
{
	struct isp_tuning *t = calloc(1, sizeof(*t));
	int fd = open(path, O_RDONLY);
	struct stat st;
	const uint8_t *p, *end;
	bool good = false;

	if (isp->tuning != NULL) {
		free(isp->tuning->file);
		free(isp->tuning);
		isp->tuning = NULL;
	}
	if (t != NULL && fd >= 0 && fstat(fd, &st) == 0 && st.st_size > 8 && st.st_size < (16 << 20) &&
	    (t->file = malloc((size_t)st.st_size)) != NULL && read(fd, t->file, (size_t)st.st_size) == st.st_size) {
		p = t->file;
		end = p + st.st_size;
		good = memcmp(p, "RWCISP02", 8) == 0;
		p += 8;
		good = good && tune_set(&p, end, &t->ccm, 9) && tune_set(&p, end, &t->lsc, 4 * LSC_W * LSC_H) && end - p >= 4;
		if (good) {
			memcpy(&t->refs, p, 4);
			p += 4;
			good = t->refs <= 16 && (size_t)(end - p) >= t->refs * 12;
		}
		if (good) {
			memcpy(t->ref, p, t->refs * 12);
		}
	}
	if (fd >= 0) {
		close(fd);
	}
	if (!good) {
		if (t != NULL) {
			free(t->file);
		}
		free(t);
		return false;
	}
	isp->tuning = t;
	return true;
}

/*
 * Where x falls among ascending ranges [from[i], to[i]]: in one (a = b), or between two (a, b and how
 * far from a's end to b's start, 0 to 1); before the first, the first; after the last, the last.
 */
/* how much of the filament lamp's matrix a light of this colour temperature takes: by its reciprocal, as DNG does */
static float
lamplight(float cct)
{
	const float share = cct > 0 ? (1 / cct - 1.0f / 6504) / (1.0f / 2856 - 1.0f / 6504) : 0;

	return share < 0 ? 0 : share > 1 ? 1 : share;
}

bool
isp_own_tuning(struct isp *isp, uint32_t sensor)
{
	/* the lights people use: CIE's daylight down to 5000 K, a black body from 4000 K on, between them some of each (x, y) */
	static const float light[12][3] = {
		{ 10000, 0.2788f, 0.2920f }, { 8000, 0.2938f, 0.3092f }, { 6504, 0.3127f, 0.3291f }, { 5500, 0.3325f, 0.3476f },
		{ 5000, 0.3457f, 0.3587f }, { 4500, 0.3614f, 0.3672f }, { 4000, 0.3805f, 0.3767f }, { 3500, 0.4053f, 0.3909f },
		{ 3200, 0.4232f, 0.3991f }, { 2856, 0.4471f, 0.4075f }, { 2600, 0.4677f, 0.4123f }, { 2300, 0.4953f, 0.4152f },
	};
	/* CIE XYZ under D50 to linear sRGB */
	static const float srgb[9] = { 3.1338561f, -1.6168667f, -0.4906146f, -0.9787684f, 1.9161415f, 0.0334540f, 0.0719453f,
		-0.2289914f, 1.4052427f };
	const struct sensor_colour *s = NULL;
	struct isp_tuning *t;
	const float was = isp->white ? isp_cct(isp) : 0;
	/*
	 * What each lens loses towards its corners, by the photographs of boots 161 and 162 (round 152): the picture's own changes from
	 * the middle outwards are as often up as down, and what is left over is the lens's. Taken with the aperture wide open; of the
	 * eight of the wide camera each left out in turn, the corner's gain came out between 3.0 and 4.3; the ultra-wide's between
	 * 5.2 and 5.7. A sixth less than that is made up for. The telephoto's and the front one's are from one photograph each and from
	 * what such lenses do.
	 */
	static const float corners[5][2] = { { 0.4f, 0 }, { 1.4f, 0.9f }, { 0.8f, 0.6f }, { 2.8f, 1.0f }, { 0.2f, 0.8f } };

	isp->corner[0] = corners[sensor < 5 ? sensor : 0][0];
	isp->corner[1] = corners[sensor < 5 ? sensor : 0][1];
	isp->iris = sensor == 1;

	for (size_t i = 0; i < sizeof(sensor_colours) / sizeof(sensor_colours[0]); i++) {
		s = sensor_colours[i].sensor == sensor ? &sensor_colours[i] : s;
	}
	t = s != NULL ? calloc(1, sizeof(*t)) : NULL;
	if (isp->tuning != NULL) {
		free(isp->tuning->file);
		free(isp->tuning);
	}
	isp->tuning = t;
	if (t == NULL) {
		return false;
	}
	t->own = true;
	t->refs = sizeof(light) / sizeof(light[0]);
	for (uint32_t i = 0; i < t->refs; i++) {
		const float lamp = lamplight(light[i][0]), xyz[3] = { light[i][1] / light[i][2], 1, (1 - light[i][1] - light[i][2]) / light[i][2] };
		float c[3] = { 0, 0, 0 };

		for (int j = 0; j < 9; j++) {
			c[j / 3] += ((1 - lamp) * s->from_xyz[0][j] + lamp * s->from_xyz[1][j]) * xyz[j % 3];
		}
		t->ref[i][0] = c[0] / c[1];
		t->ref[i][1] = c[2] / c[1];
		t->ref[i][2] = light[i][0];
	}
	/*
	 * No two modules are alike, and their makers write down what each gives for one lamp (round 158). This phone's telephoto gives a
	 * seventh less red and a tenth less blue than what is published of its sensor, its ultra-wide a sixth less blue: beside the wide camera's, the one's
	 * photographs were teal, the other's a little yellow. What that lamp is over daylight of 5000 K is known from the wide
	 * camera, whose photographs are right: 0.978 in red, 0.834 in blue.
	 */
	const float red = isp->module[0] / (t->ref[4][0] * 0.978f), blue = isp->module[1] / (t->ref[4][1] * 0.834f);

	if (red > 0.75f && red < 1.33f && blue > 0.75f && blue < 1.33f) {
		for (uint32_t i = 0; i < t->refs; i++) {
			t->ref[i][0] *= red;
			t->ref[i][1] *= blue;
		}
	}
	for (int k = 0; k < 2; k++) {
		for (int c = 0; c < 3; c++) {
			float *m = &t->to_srgb[k][3 * c], sum = 0;

			for (int j = 0; j < 3; j++) {
				for (int x = 0; x < 3; x++) {
					m[j] += srgb[3 * c + x] * s->to_xyz[k][3 * x + j] / 1024;
				}
				sum += m[j];
			}
			for (int j = 0; j < 3; j++) {
				m[j] /= sum;            /* (white is white to the last digit) */
			}
		}
	}
	/* a sixth off that line, either way, is still a grey: the lights that are not on it, and one sensor's difference from the next */
	for (int i = 0; i < 64; i++) {
		for (int j = 0; j < 64; j++) {
			const float rg = (i + 0.5f) / 32, bg = (j + 0.5f) / 32;
			uint32_t at;
			float u, dr, db;

			on_reference_line(t, rg, bg, &at, &u);
			dr = logf(rg / t->ref[at][0]) - u * logf(t->ref[at + 1][0] / t->ref[at][0]);
			db = logf(bg / t->ref[at][1]) - u * logf(t->ref[at + 1][1] / t->ref[at][1]);
			t->place[i][j] = dr * dr + db * db < 0.15f * 0.15f ? (uint8_t)((at + u) * 3) : GREY_PLACES;
		}
	}
	if (was > 0) {
		float rg, bg;

		reference_at(t, was, &rg, &bg);
		isp->wb[0] = 1 / rg;
		isp->wb[2] = 1 / bg;
	}
	return true;
}

static void
pick(const float *from, const float *to, uint32_t n, float x, uint32_t *a, uint32_t *b, float *t)
{
	*a = *b = n - 1;
	*t = 0;
	for (uint32_t i = 0; i < n; i++) {
		if (x <= to[i]) {
			*a = *b = i;
			if (i > 0 && x < from[i]) {
				*a = i - 1;
				*t = (x - to[i - 1]) / (from[i] - to[i - 1]);
			}
			return;
		}
	}
}

/* a module's values for this light and temperature: those of the ranges they fall in, or between */
static void
tune_blend(const struct isp_tune_set *set, float lux_index, float cct, size_t floats, float *out)
{
	float from[TUNE_LIGHTS], to[TUNE_LIGHTS], tl;
	uint32_t la, lb;

	for (uint32_t i = 0; i < set->lights; i++) {
		from[i] = set->light[i].lux_from;
		to[i] = set->light[i].lux_to;
	}
	pick(from, to, set->lights, lux_index, &la, &lb, &tl);
	memset(out, 0, floats * sizeof(float));
	for (int k = 0; k < 2; k++) {
		uint32_t l = k ? lb : la, ca, cb;
		float w = k ? tl : 1 - tl, tc;

		if (w == 0) {
			continue;
		}
		pick(set->light[l].cct_from, set->light[l].cct_to, set->light[l].ccts, cct, &ca, &cb, &tc);
		for (size_t i = 0; i < floats; i++) {
			out[i] += w * ((1 - tc) * set->light[l].v[ca][i] + tc * set->light[l].v[cb][i]);
		}
	}
}

void
isp_tune(struct isp *isp, float lux_index, float cct)
{
	const struct isp_tuning *t = isp->tuning;
	float m[9], g[4 * LSC_H * LSC_W];
	const int grid = LSC_H * LSC_W;

	if (t == NULL || t->own) {
		return;                 /* (isp_general()) */
	}
	tune_blend(&t->ccm, lux_index, cct, 9, m);
	isp_set_ccm(isp, m);
	tune_blend(&t->lsc, lux_index, cct, 4 * (size_t)grid, g);
	for (int gy = 0; gy < LSC_H; gy++) {
		for (int gx = 0; gx < LSC_W; gx++) {
			int at = gy * LSC_W + gx;

			isp->lsc.gain[0][gy][gx] = g[at];
			isp->lsc.gain[1][gy][gx] = (g[grid + at] + g[2 * grid + at]) / 2;
			isp->lsc.gain[2][gy][gx] = g[3 * grid + at];
		}
	}
	isp->lsc.on = true;
}
