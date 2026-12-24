/*
 * The cameras' frames made into pictures by the processor (see camera_isp.h): one pixel per 2x2
 * cell, the nearest cell for each pixel of the picture (previews), or every pixel by bilinear
 * demosaic (stills); per pixel, in this order: the black level off, lens shading (a grid of gains per
 * colour, when there is one), the white balance's and AE's gains, the colour matrix (identity until
 * one is set), sRGB's curve. Grey-world white balance; no noise reduction yet. The colour matrix and
 * the lens shading can come from the camera's own tuning (isp_load_tuning(), isp_tune()).
 */
#include <fcntl.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include "camera_isp.h"

#define WHITE           959             /* 1023 less the black level of 64 */
#define LUT_WHITE       3836            /* WHITE in the gamma table's steps */

void
isp_init(struct isp *isp)
{
	memset(isp, 0, sizeof(*isp));
	isp->wb[0] = isp->wb[1] = isp->wb[2] = 1;
	isp->digital = 1;
	isp->zoom = 1;
	for (int i = 0; i < 3; i++) {
		isp->ccm[i][i] = 1;
	}
	for (int i = 0; i < 4096; i++) {
		double v = i >= LUT_WHITE ? 1 : (double)i / LUT_WHITE;

		v = v <= 0.0031308 ? 12.92 * v : 1.055 * pow(v, 1 / 2.4) - 0.055;
		isp->gamma[i] = (uint8_t)(v * 255 + 0.5);
	}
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
isp_sharpness(const struct hakios_camera_frame *f, const uint8_t *raw, float x0, float y0, float x1, float y1, float *level)
{
	enum { BLOCK = 4, MAX_BLOCKS = 512 };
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
	 * Green's mean over blocks of 4x4 cells, and the squares of the steps between neighbouring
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

static inline void lsc_at(const struct isp *isp, float u, float v, float g[3]);

void
isp_measure(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, struct isp_stats *s)
{
	uint32_t cells_w = f->width / 2, cells_h = f->height / 2;
	double sum[3] = { 0, 0, 0 }, grey[2] = { 0, 0 }, neutral[2] = { 0, 0 };
	float gains[3] = { 1, 1, 1 };
	int r, b;
	uint32_t from_x = 0, from_y = 0, to_x = 0, to_y = 0;    /* AE's window in cells, when it is a small one */
	double spot = 0;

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
		float v_pos = cells_h > 1 ? (float)cy / (cells_h - 1) : 0;

		for (uint32_t cx = 0; cx < cells_w; cx += 4) {
			int v[4], g = 0, top_v = 0;

			cell(top, f, cx, v);
			for (int i = 0; i < 4; i++) {
				g += i != r && i != b ? v[i] : 0;
				top_v = v[i] > top_v ? v[i] : top_v;
			}
			g /= 2;
			sum[0] += v[r];
			sum[1] += g;
			sum[2] += v[b];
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
				if (isp != NULL && isp->lsc.on) {
					lsc_at(isp, cells_w > 1 ? (float)cx / (cells_w - 1) : 0, v_pos, gains);
					cr *= gains[0];
					cg *= gains[1];
					cb *= gains[2];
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

					if (wr > 0.75f && wr < 1.33f && wb > 0.75f && wb < 1.33f) {
						neutral[0] += cr / cg;
						neutral[1] += cb / cg;
						s->neutral_cells++;
					}
				}
			}
			s->hist[g < 0 ? 0 : g >> 4 > 63 ? 63 : g >> 4]++;
			s->cells++;
		}
	}
	for (int c = 0; c < 3; c++) {
		s->mean[c] = s->cells ? sum[c] / s->cells : 0;
	}
	s->spot = s->spot_cells ? spot / s->spot_cells : 0;
	for (int c = 0; c < 2; c++) {
		s->grey[c] = s->grey_cells ? grey[c] / s->grey_cells : 0;
		s->neutral[c] = s->neutral_cells ? neutral[c] / s->neutral_cells : 0;
	}
	for (int i = 63, above = 0; i >= 0; i--) {
		above += s->hist[i];
		if (above * 100 >= (int)s->cells) {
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
	uint32_t lines, gain, frame_lines = 0;
	double digital = 1;
	bool same;

	if (want <= fast) {
		lines = want < 4 ? 4 : (uint32_t)want;
		gain = f->gain_unity;
	} else if (want <= (double)fast * 16) {
		lines = fast;
		gain = (uint32_t)(want / fast * f->gain_unity);
		/*
		 * (held to the sensor's most: a sensor whose most is under 16x -- 15.5x on two of them -- is held there by the
		 * kernel, and the frames' gain would never again be what was asked: the exposure would stop for good)
		 */
		gain = gain > f->gain_max ? f->gain_max : gain;
	} else {
		lines = (uint32_t)(want / 16);
		lines = lines > longest - f->margin ? longest - f->margin : lines < fast ? fast : lines;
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

float
isp_cct(const struct isp *isp)
{
	const struct isp_tuning *t = isp->tuning;
	uint32_t i;
	float u;

	if (t == NULL || t->refs < 2 || isp->wb[0] <= 0 || isp->wb[2] <= 0) {
		return 0;
	}
	on_reference_line(t, 1 / isp->wb[0], 1 / isp->wb[2], &i, &u);
	return t->ref[i][2] + u * (t->ref[i + 1][2] - t->ref[i][2]);
}

void
isp_awb(struct isp *isp, const struct isp_stats *s)
{
	/*
	 * The nearly grey cells, when there are enough of them (1 in 32); else every cell neither near
	 * white nor near black, when there are enough of those (1 in 16); else every cell's light.
	 */
	float r, b;

	if (s->neutral_cells * 32 >= s->cells && s->neutral[0] > 0.01 && s->neutral[1] > 0.01) {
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
	r = r < 0.5f ? 0.5f : r > 4 ? 4 : r;
	b = b < 0.5f ? 0.5f : b > 4 ? 4 : b;
	isp->wb[0] = isp->wb[0] * 0.9f + r * 0.1f;
	isp->wb[2] = isp->wb[2] * 0.9f + b * 0.1f;
}

/* the part of the sensor's cells the picture shows: its middle, in the picture's proportions, 1/zoom of it each way */
static void
crop(const struct isp *isp, const struct hakios_camera_frame *f, uint32_t width, uint32_t height, uint32_t *x0, uint32_t *y0,
    uint32_t *cw, uint32_t *ch)
{
	uint32_t w = f->width / 2, h = f->height / 2;
	float zoom = isp->zoom < 1 ? 1 : isp->zoom;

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
		p->wb[j] = isp->wb[j] * isp->digital * (LUT_WHITE / (float)WHITE);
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

		g[c] = (t[y][x] * (1 - fx) + t[y][x + 1] * fx) * (1 - fy) + (t[y + 1][x] * (1 - fx) + t[y + 1][x + 1] * fx) * fy;
	}
}

/* one line of the picture as 8-bit R, G, B */
static void
render_line(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t width, uint32_t height,
    uint32_t row, uint8_t *rgb)
{
	uint32_t x0, y0, cw, ch, cells_w = f->width / 2, cells_h = f->height / 2;
	int r, b;
	struct pipe p;

	crop(isp, f, width, height, &x0, &y0, &cw, &ch);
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
	uint32_t cy = y0 + (uint32_t)((uint64_t)row * ch / height);
	const uint8_t *top = raw + (size_t)cy * 2 * f->stride;
	uint64_t step = ((uint64_t)cw << 16) / width, at = (uint64_t)x0 << 16;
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

/* this thread's working memory, grown to `bytes` (what was in it is gone); NULL: there is none */
static void *
scratch(size_t bytes)
{
	static __thread void *memory;
	static __thread size_t have;

	if (bytes > have) {
		free(memory);
		memory = malloc(bytes);
		have = memory != NULL ? bytes : 0;
	}
	return memory;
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

/* n cells of the row cy, from the cell cx: red, the greens' mean and blue, above black. l: room for two lines of n * 2 + 8 */
static void
unpack_cells(const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t cy, uint32_t cx, uint32_t n, int r, int b, int16_t *l[2],
    float *red, float *green, float *blue)
{
	const uint32_t first = cx / 2, groups = (cx + n + 1) / 2 - first;
	const int16_t black = (int16_t)f->black;
	const int g0 = r == 0 || b == 0 ? 1 : 0, g1 = 3 - g0;           /* the greens are the other diagonal */

	for (int k = 0; k < 2; k++) {
		const uint8_t *p = raw + ((size_t)cy * 2 + (size_t)k) * f->stride + (size_t)first * 5;
		int16_t *o = l[k];

		for (uint32_t i = 0; i < groups; i++, p += 5, o += 4) {
			const int low = p[4];

			o[0] = (int16_t)((p[0] << 2 | (low & 3)) - black);
			o[1] = (int16_t)((p[1] << 2 | (low >> 2 & 3)) - black);
			o[2] = (int16_t)((p[2] << 2 | (low >> 4 & 3)) - black);
			o[3] = (int16_t)((p[3] << 2 | low >> 6) - black);
		}
	}
	const uint32_t off = (cx & 1) * 2;
	const int16_t *pr = l[r >> 1] + off + (r & 1), *pb = l[b >> 1] + off + (b & 1), *pg = l[g0 >> 1] + off + (g0 & 1),
	    *ph = l[g1 >> 1] + off + (g1 & 1);

	for (uint32_t i = 0; i < n; i++) {
		red[i] = pr[2 * i];
		green[i] = (float)(pg[2 * i] + ph[2 * i]) * 0.5f;
		blue[i] = pb[2 * i];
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
 */
static bool
render_nv12_magnified(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y,
    size_t y_stride, uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row,
    bool video_range)
{
	static const int32_t full[9] = { 19595, 38470, 7471, -11058, -21710, 32768, 32768, -27439, -5329 };
	static const int32_t video[9] = { 16829, 33039, 6416, -9714, -19070, 28784, 28784, -24103, -4681 };     /* (nv12_pair()'s) */
	const int32_t *k = video_range ? video : full, oy = (video_range ? 16 << 16 : 0) + (1 << 15), oc = (128 << 16) + (1 << 15) - 1;
	uint32_t x0, y0, cw, ch, weight;
	const uint32_t cells_w = f->width / 2, cells_h = f->height / 2, half = (width + 1) / 2;
	int r, b;
	struct pipe p;

	crop(isp, f, width, height, &x0, &y0, &cw, &ch);
	if (!(cw < width && ch < height) || cells_w < 2 || cells_h < 2) {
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
	const uint32_t ylo = between(y0 + (top + 0.5f) * sy - 0.5f, cells_h, &weight);
	const uint32_t yhi = between(y0 + (bottom + 0.5f) * sy - 0.5f, cells_h, &weight) + 1;
	const uint32_t gx0 = lo > 0 ? lo - 1 : 0, gx1 = hi + 1 < cells_w ? hi + 1 : cells_w - 1;
	const uint32_t gy0 = ylo > 0 ? ylo - 1 : 0, gy1 = yhi + 1 < cells_h ? yhi + 1 : cells_h - 1;
	const uint32_t ncols = hi - lo + 1, nrows = yhi - ylo + 1, gw = gx1 - gx0 + 1, gh = gy1 - gy0 + 1;
	/* a plane's row has a zero before and after: what the sums find beyond the sensor's edge */
	const size_t wide = gw + 2, plane = wide * gh;
	uint8_t *at = scratch((3 * plane + 3 * wide + 5 * (size_t)ncols) * sizeof(float) + (6 * (size_t)ncols + width + half) * sizeof(uint32_t) +
	    2 * ((size_t)gw * 2 + 8) * sizeof(int16_t) + (3 * (size_t)ncols + 1 + width + 3 * (size_t)half) * sizeof(uint16_t) + 3 * (size_t)ncols * nrows);

	if (at == NULL) {
		return false;
	}
#define TAKE(type, n) ((type *)(void *)(at += (n) * sizeof(type)) - (n))
	float *restrict lin = TAKE(float, 3 * plane), *restrict sums = TAKE(float, 3 * wide), *restrict share = TAKE(float, ncols);
	float *restrict lens = TAKE(float, 3 * (size_t)ncols), *restrict lens_t = TAKE(float, ncols);
	int32_t *restrict steps = TAKE(int32_t, 3 * (size_t)ncols), *restrict lens_x = TAKE(int32_t, 3 * (size_t)ncols);
	uint32_t *col = TAKE(uint32_t, width), *col_c = TAKE(uint32_t, half);
	int16_t *lines[2];

	lines[0] = TAKE(int16_t, (size_t)gw * 2 + 8);
	lines[1] = TAKE(int16_t, (size_t)gw * 2 + 8);
	uint16_t *restrict mixed = TAKE(uint16_t, 3 * (size_t)ncols + 1), *col_w = TAKE(uint16_t, width), *col_cw = TAKE(uint16_t, 3 * (size_t)half);
	uint8_t *cells = TAKE(uint8_t, 3 * (size_t)ncols * nrows);
#undef TAKE

	cell_places(f->bayer, &r, &b);
	pipe_init(isp, &p);
	/* the columns: each one's two cells and the weight between them; the colours' three, for each pair */
	for (uint32_t x = 0; x < width; x++) {
		const uint32_t src = isp->turned ? width - 1 - x : x;

		col[x] = between(x0 + (src + 0.5f) * sx - 0.5f, cells_w, &weight) - lo;
		col_w[x] = (uint16_t)weight;
	}
	for (uint32_t i = 0; i < half; i++) {
		const uint32_t x1 = 2 * i + 1 < width ? 2 * i + 1 : 2 * i, src0 = isp->turned ? width - 1 - 2 * i : 2 * i;
		const uint32_t src1 = isp->turned ? width - 1 - x1 : x1;

		col_c[i] = between_two(x0 + (src0 + 0.5f) * sx - 0.5f, x0 + (src1 + 0.5f) * sx - 0.5f, cells_w, col_cw + 3 * i) - lo;
	}
	/* across a row: how many cells a 3x3 has (fewer at the sensor's edge), and where the lens shading's grid is */
	for (uint32_t i = 0; i < ncols; i++) {
		const uint32_t cx = lo + i, n = 1 + (cx > 0) + (cx + 1 < cells_w);
		const float gx = (float)cx / (cells_w - 1) * (LSC_W - 1);
		int32_t x = (int32_t)gx;

		x = x > LSC_W - 2 ? LSC_W - 2 : x;
		share[i] = 1.0f / n;
		lens_x[i] = x;
		lens_t[i] = gx - x;
		lens[i] = lens[ncols + i] = lens[2 * ncols + i] = 1;
	}
	memset(lin, 0, 3 * plane * sizeof(float));
	for (uint32_t cy = gy0; cy <= gy1; cy++) {
		float *o = lin + (cy - gy0) * wide + 1;

		unpack_cells(f, raw, cy, gx0, gw, r, b, lines, o, o + plane, o + 2 * plane);
	}

	const float gain = f->gain_unity ? (float)f->gain / f->gain_unity : 1;
	const float smooth = gain <= 2 ? 0 : gain >= 16 ? 0.5f : 0.5f * (gain - 2) / 14;

	for (uint32_t cy = ylo; cy <= yhi; cy++) {
		const uint32_t ya = cy > gy0 ? cy - 1 : cy, yb = cy < gy1 ? cy + 1 : cy, edge = lo - gx0 + 1;
		const float rows = 1.0f / (yb - ya + 1);

		for (int c = 0; c < 3; c++) {
			const float *a = lin + c * plane + (ya - gy0) * wide, *m = lin + c * plane + (cy - gy0) * wide;
			const float *z = lin + c * plane + (yb - gy0) * wide;
			float *restrict sum = sums + c * wide;

			if (yb - ya == 2) {
				for (size_t i = 0; i < wide; i++) {
					sum[i] = a[i] + m[i] + z[i];
				}
			} else {
				for (size_t i = 0; i < wide; i++) {
					sum[i] = a[i] + z[i];
				}
			}
		}
		if (isp->lsc.on) {
			const float gy = (float)cy / (cells_h - 1) * (LSC_H - 1);
			int32_t row = (int32_t)gy;

			row = row > LSC_H - 2 ? LSC_H - 2 : row;
			const float t = gy - row;

			for (int c = 0; c < 3; c++) {
				float node[LSC_W], *restrict g = lens + c * ncols;

				for (int i = 0; i < LSC_W; i++) {
					node[i] = isp->lsc.gain[c][row][i] * (1 - t) + isp->lsc.gain[c][row + 1][i] * t;
				}
				for (uint32_t i = 0; i < ncols; i++) {
					g[i] = node[lens_x[i]] + (node[lens_x[i] + 1] - node[lens_x[i]]) * lens_t[i];
				}
			}
		}
		const float *restrict sr = sums + edge, *restrict sg = sr + wide, *restrict sb = sg + wide;
		const float *restrict own = lin + plane + (cy - gy0) * wide + edge;
		const float *restrict lr = lens, *restrict lg = lens + ncols, *restrict lb = lens + 2 * (size_t)ncols;
		int32_t *restrict ir = steps, *restrict ig = steps + ncols, *restrict ib = steps + 2 * (size_t)ncols;
		const struct pipe q = p;

		for (uint32_t i = 0; i < ncols; i++) {
			const float n = share[i] * rows, mg = (sg[(int)i - 1] + sg[i] + sg[i + 1]) * n;
			const float G = own[i] + smooth * (mg - own[i]);
			float red = (G + (sr[(int)i - 1] + sr[i] + sr[i + 1]) * n - mg) * lr[i] * q.wb[0];
			float green = G * lg[i] * q.wb[1];
			float blue = (G + (sb[(int)i - 1] + sb[i] + sb[i + 1]) * n - mg) * lb[i] * q.wb[2];

			red = red > q.clip ? q.clip : red;
			green = green > q.clip ? q.clip : green;
			blue = blue > q.clip ? q.clip : blue;
			float R = q.m[0][0] * red + q.m[0][1] * green + q.m[0][2] * blue + 0.5f;
			float g = q.m[1][0] * red + q.m[1][1] * green + q.m[1][2] * blue + 0.5f;
			float B = q.m[2][0] * red + q.m[2][1] * green + q.m[2][2] * blue + 0.5f;

			ir[i] = (int32_t)(R < 0 ? 0 : R > 4095 ? 4095 : R);
			ig[i] = (int32_t)(g < 0 ? 0 : g > 4095 ? 4095 : g);
			ib[i] = (int32_t)(B < 0 ? 0 : B > 4095 ? 4095 : B);
		}
		uint8_t *restrict oY = cells + (size_t)(cy - ylo) * 3 * ncols, *restrict oB = oY + ncols, *restrict oR = oB + ncols;

		for (uint32_t i = 0; i < ncols; i++) {
			const int32_t R = isp->gamma[ir[i]], G = isp->gamma[ig[i]], B = isp->gamma[ib[i]];
			const int32_t cb = (k[3] * R + k[4] * G + k[5] * B + oc) >> 16, cr = (k[6] * R + k[7] * G + k[8] * B + oc) >> 16;

			oY[i] = (uint8_t)((k[0] * R + k[1] * G + k[2] * B + oy) >> 16);
			oB[i] = (uint8_t)(cb < 0 ? 0 : cb > 255 ? 255 : cb);
			oR[i] = (uint8_t)(cr < 0 ? 0 : cr > 255 ? 255 : cr);
		}
	}
	/* the picture's rows, two at a time: the brightness of each, then the colours of both */
	for (uint32_t row = first_row; row < end_row; row += 2) {
		const uint32_t second = row + 1 < height ? 1 : 0;
		const uint32_t src0 = isp->turned ? height - 1 - row : row, src1 = isp->turned ? src0 - second : src0 + second;

		for (uint32_t l = 0; l < 1 + second; l++) {
			const uint32_t c0 = between(y0 + ((l ? src1 : src0) + 0.5f) * sy - 0.5f, cells_h, &weight), other = 256 - weight;
			const uint8_t *restrict a = cells + (size_t)(c0 - ylo) * 3 * ncols, *restrict z = a + 3 * (size_t)ncols;
			uint8_t *restrict o = y + (size_t)(row + l) * y_stride;

			for (uint32_t i = 0; i < ncols; i++) {
				mixed[i] = (uint16_t)(a[i] * other + z[i] * weight);
			}
			for (uint32_t x = 0; x < width; x++) {
				const uint16_t *m = mixed + col[x];
				const uint32_t w = col_w[x];

				o[x] = (uint8_t)((m[0] * (256 - w) + m[1] * w + 32768) >> 16);
			}
		}

		uint16_t rows[3];
		const uint32_t c0 = between_two(y0 + (src0 + 0.5f) * sy - 0.5f, y0 + (src1 + 0.5f) * sy - 0.5f, cells_h, rows);
		const uint8_t *restrict a = cells + (size_t)(c0 - ylo) * 3 * ncols + ncols, *restrict z = a + 3 * (size_t)ncols;
		const uint8_t *restrict third = rows[2] != 0 ? z + 3 * (size_t)ncols : z;
		const uint32_t ra = rows[0], rz = rows[1], rt = rows[2];
		uint8_t *restrict o = uv + (size_t)(row / 2) * uv_stride;

		for (uint32_t i = 0; i < 2 * ncols; i++) {
			mixed[i] = (uint16_t)((a[i] * ra + z[i] * rz + third[i] * rt + 1) >> 1);
		}
		mixed[2 * (size_t)ncols] = 0;           /* (what a pair at the end finds after it, with a weight of 0) */
		for (uint32_t i = 0; i < half; i++) {
			const uint16_t *m = mixed + col_c[i], *n = m + ncols, *w = col_cw + 3 * (size_t)i;

			o[2 * i] = (uint8_t)(((uint32_t)m[0] * w[0] + (uint32_t)m[1] * w[1] + (uint32_t)m[2] * w[2] + 65536) >> 17);
			o[2 * i + 1] = (uint8_t)(((uint32_t)n[0] * w[0] + (uint32_t)n[1] * w[1] + (uint32_t)n[2] * w[2] + 65536) >> 17);
		}
	}
	return true;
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

/* ---- every pixel: bilinear demosaic -------------------------------------------------------------------- */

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

/* one line (y) at full size as 8-bit R, G, B, from the lines y - 1, y, y + 1 (l[0..2]) */
static void
full_line(const struct isp *isp, const struct hakios_camera_frame *f, const int *const l[3], uint32_t y, const int colour[4],
    const struct pipe *p, uint8_t *rgb)
{
	int w = (int)f->width;
	float v_pos = f->height > 1 ? (float)y / (f->height - 1) : 0, gains[3] = { 1, 1, 1 };

	for (int x = 0; x < w; x++) {
		float sum[3] = { 0, 0, 0 };
		int n[3] = { 0, 0, 0 };

		/* each colour: its own value where the site has it, else the mean of its sites in the 3x3 around */
		for (int dy = -1; dy <= 1; dy++) {
			const int *line = l[dy + 1];
			int yy = (int)y + dy;

			yy = yy < 0 ? 0 : yy >= (int)f->height ? (int)f->height - 1 : yy;
			for (int dx = -1; dx <= 1; dx++) {
				int xx = x + dx < 0 ? 0 : x + dx >= w ? w - 1 : x + dx;
				int c = colour[(yy & 1) * 2 + (xx & 1)];

				if (dx == 0 && dy == 0) {
					sum[c] = (float)line[xx] * 64;          /* (its own value wins over the neighbours') */
					n[c] = 64;
				} else if (n[c] < 64) {
					sum[c] += (float)line[xx];
					n[c]++;
				}
			}
		}
		if (isp->lsc.on) {
			lsc_at(isp, w > 1 ? (float)x / (w - 1) : 0, v_pos, gains);
		}
		pixel(isp, p, sum[0] / (n[0] ? n[0] : 1) * gains[0], sum[1] / (n[1] ? n[1] : 1) * gains[1],
		    sum[2] / (n[2] ? n[2] : 1) * gains[2], rgb + 3 * x);
	}
}

void
isp_render_full_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint32_t width = f->width;
	int colour[4];
	struct pipe p;
	static __thread int *lines[4];
	static __thread uint8_t *rgb[2];
	static __thread uint32_t have;

	if (width > have) {
		for (int i = 0; i < 4; i++) {
			free(lines[i]);
			lines[i] = malloc(sizeof(int) * width);
		}
		for (int i = 0; i < 2; i++) {
			free(rgb[i]);
			rgb[i] = malloc(3 * (size_t)width);
		}
		have = width;
	}
	cfa(f->bayer, colour);
	pipe_init(isp, &p);
	for (uint32_t row = first_row & ~1u; row < end_row && row < f->height; row += 2) {
		for (int i = 0; i < 4; i++) {
			unpack_line(f, raw, (int)row - 1 + i, lines[i]);
		}
		const int *const above[3] = { lines[0], lines[1], lines[2] }, *const below[3] = { lines[1], lines[2], lines[3] };

		bool second = row + 1 < f->height;

		full_line(isp, f, above, row, colour, &p, rgb[0]);
		full_line(isp, f, below, second ? row + 1 : row, colour, &p, rgb[1]);
		nv12_pair(rgb[0], rgb[1], width, y + (size_t)row * y_stride, second ? y + (size_t)(row + 1) * y_stride : NULL,
		    uv + (size_t)(row / 2) * uv_stride, video_range);
	}
}

/* one line (y) of the sensor demosaiced, as 8-bit R, G, B (the unpacked lines around it in this thread's l) */
static void
demosaic_row(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t row, const int colour[4],
    const struct pipe *p, int *const l[3], uint8_t *rgb)
{
	for (int i = 0; i < 3; i++) {
		unpack_line(f, raw, (int)row - 1 + i, l[i]);
	}
	full_line(isp, f, (const int *const *)l, row, colour, p, rgb);
}

void
isp_render_still_nv12(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *y, size_t y_stride,
    uint8_t *uv, size_t uv_stride, uint32_t width, uint32_t height, uint32_t first_row, uint32_t end_row, bool video_range)
{
	uint32_t x0, y0, cw, ch, fw = f->width;
	int colour[4];
	struct pipe p;
	static __thread int *lines[3];
	static __thread uint8_t *rows[2], *out[2];
	static __thread uint32_t have_fw, have_width;
	int32_t cached[2] = { -1, -1 };

	if (fw > have_fw) {
		for (int i = 0; i < 3; i++) {
			free(lines[i]);
			lines[i] = malloc(sizeof(int) * fw);
		}
		for (int i = 0; i < 2; i++) {
			free(rows[i]);
			rows[i] = malloc(3 * (size_t)fw);
		}
		have_fw = fw;
	}
	if (width > have_width) {
		for (int i = 0; i < 2; i++) {
			free(out[i]);
			out[i] = malloc(3 * (size_t)width);
		}
		have_width = width;
	}
	if (lines[2] == NULL || rows[1] == NULL || out[1] == NULL) {
		return;
	}
	crop(isp, f, width, height, &x0, &y0, &cw, &ch);
	cfa(f->bayer, colour);
	pipe_init(isp, &p);
	float sx_step = 2.0f * cw / width, sy_step = 2.0f * ch / height;

	for (uint32_t row = first_row & ~1u; row < end_row && row < height; row += 2) {
		for (int k = 0; k < 2; k++) {
			uint32_t r = row + k < height ? row + k : row, at = isp->turned ? height - 1 - r : r;
			float sy = 2.0f * y0 + (at + 0.5f) * sy_step - 0.5f, ty;
			uint32_t sy0 = sy < 0 ? 0 : (uint32_t)sy, sy1, slot[2];

			sy0 = sy0 > f->height - 1 ? f->height - 1 : sy0;
			sy1 = sy0 + 1 > f->height - 1 ? f->height - 1 : sy0 + 1;
			ty = sy < (float)sy0 ? 0 : sy - sy0;
			/* the two lines of the sensor it is between, demosaiced (kept from the line before where they are the same) */
			for (int n = 0; n < 2; n++) {
				uint32_t want = n ? sy1 : sy0;

				if (cached[0] == (int32_t)want || cached[1] == (int32_t)want) {
					slot[n] = cached[0] == (int32_t)want ? 0 : 1;
					continue;
				}
				/* (into the slot the other line does not need: sy0's for sy1, and sy1's kept for sy0) */
				slot[n] = n == 1 ? slot[0] ^ 1 : cached[0] == (int32_t)sy1 ? 1 : 0;
				demosaic_row(isp, f, raw, want, colour, &p, lines, rows[slot[n]]);
				cached[slot[n]] = (int32_t)want;
			}
			const uint8_t *a = rows[slot[0]], *b = rows[slot[1]];
			uint8_t *o = out[k];

			for (uint32_t x = 0; x < width; x++) {
				float sx = 2.0f * x0 + (x + 0.5f) * sx_step - 0.5f, tx;
				uint32_t sx0 = sx < 0 ? 0 : (uint32_t)sx, sx1;

				sx0 = sx0 > fw - 1 ? fw - 1 : sx0;
				sx1 = sx0 + 1 > fw - 1 ? fw - 1 : sx0 + 1;
				tx = sx < (float)sx0 ? 0 : sx - sx0;
				uint8_t *px = o + 3 * (isp->turned ? width - 1 - x : x);

				for (int c = 0; c < 3; c++) {
					float top = a[3 * sx0 + c] + tx * (a[3 * sx1 + c] - a[3 * sx0 + c]);
					float bottom = b[3 * sx0 + c] + tx * (b[3 * sx1 + c] - b[3 * sx0 + c]);

					px[c] = (uint8_t)(top + ty * (bottom - top) + 0.5f);
				}
			}
		}
		bool second = row + 1 < height;

		nv12_pair(out[0], out[1], width, y + (size_t)row * y_stride, second ? y + (size_t)(row + 1) * y_stride : NULL,
		    uv + (size_t)(row / 2) * uv_stride, video_range);
	}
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

	if (t == NULL) {
		return;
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
