/* SPDX-License-Identifier: MIT-0 */
/*
 * camera_transfer_check.h (S10 port): what camera_transfer.c works out without iOS: a transfer's rectangles and turn as the
 * processor's own transfer (m2m_core.h) wants them, and whether the picture somebody else's transfer left is the one
 * that was asked for. Plain C: tests/test_camera_transfer.py runs it on the computer.
 *
 * The comparison: both rectangles are cut in CT_SIDE x CT_SIDE cells and each cell's mean brightness and colour taken. A cell
 * of the destination is one cell of the source, whatever the scale, and a turn or a mirror only says which: so one table of
 * each picture answers for all eight ways a picture can lie.
 */
#ifndef CAMERA_TRANSFER_CHECK_H
#define CAMERA_TRANSFER_CHECK_H

#include <stdbool.h>
#include "m2m_core.h"

#define CT_SIDE         16
#define CT_CONTRAST     12      /* a scene flatter than this (mean distance from its mean) decides nothing */

struct ct_cells { int v[3][CT_SIDE * CT_SIDE]; };       /* brightness 0..255 (full range), Cb, Cr */

enum ct_verdict { CT_FLAT, CT_RIGHT, CT_TURNED, CT_WRONG };

/* a rectangle of whole pixels inside W x H; false when nothing of it is left */
static inline bool
ct_rect(double x, double y, double w, double h, uint32_t W, uint32_t H, uint32_t out[4])
{
	double x1 = x + w, y1 = y + h;

	if (!(x1 > 0 && y1 > 0 && x < W && y < H)) {
		return false;
	}
	x = x < 0 ? 0 : x;
	y = y < 0 ? 0 : y;
	x1 = x1 > W ? W : x1;
	y1 = y1 > H ? H : y1;
	out[0] = (uint32_t)(x + 0.5) & ~1u;     /* 4:2:0: a picture begins on an even pixel */
	out[1] = (uint32_t)(y + 0.5) & ~1u;
	out[2] = (uint32_t)(x1 + 0.5) - out[0];
	out[3] = (uint32_t)(y1 + 0.5) - out[1];
	return out[2] >= M2M_MIN_SIZE && out[3] >= M2M_MIN_SIZE && out[2] <= W && out[3] <= H;
}

/* the source rectangle, whose edges may lie between pixels, held inside the picture; false when nothing of it is left */
static inline bool
ct_source(double x, double y, double w, double h, struct m2m_job *job)
{
	double x1 = x + w, y1 = y + h;

	x = x > 0 ? x : 0;
	y = y > 0 ? y : 0;
	x1 = x1 < job->src.width ? x1 : job->src.width;
	y1 = y1 < job->src.height ? y1 : job->src.height;
	if (!(x1 - x >= M2M_MIN_SIZE && y1 - y >= M2M_MIN_SIZE)) {
		return false;
	}
	job->sx = (uint64_t)(x * 65536);
	job->sy = (uint64_t)(y * 65536);
	job->sw = (uint64_t)(x1 * 65536) - job->sx;
	job->sh = (uint64_t)(y1 * 65536) - job->sy;
	return true;
}

/* the core's bits for VideoToolbox's session properties: the mirrors come after the turn in both */
static inline uint32_t
ct_transform(int degrees, bool flip_h, bool flip_v)
{
	uint32_t t = (flip_h ? M2M_XF_FLIP_H : 0) | (flip_v ? M2M_XF_FLIP_V : 0);

	return degrees == 90 ? t ^ M2M_XF_ROTATE_90 : degrees == 180 ? t ^ (M2M_XF_FLIP_H | M2M_XF_FLIP_V) :
	       degrees == 270 ? t ^ M2M_XF_ALL : t;
}

static inline bool
ct_ten_bit(uint32_t format)
{
	return format == M2M_FMT_X420 || format == M2M_FMT_XF20;
}

/* the cells of RECT (whole pixels) of a 4:2:0 picture of two planes; false when the picture is not one or is not all there */
static inline bool
ct_cells(const struct m2m_image *im, const uint32_t rect[4], struct ct_cells *out)
{
	const bool ten = ct_ten_bit(im->format), video = im->format == M2M_FMT_420V || im->format == M2M_FMT_X420;
	const uint32_t bytes = ten ? 2 : 1, high = ten ? 1 : 0;         /* 10 bits in the high end: the upper byte is enough */

	if ((!ten && im->format != M2M_FMT_420V && im->format != M2M_FMT_420F) || rect[2] < 2 * CT_SIDE || rect[3] < 2 * CT_SIDE) {
		return false;
	}
	for (int p = 0; p < 2; p++) {
		const struct m2m_plane *pl = &im->plane[p];
		const uint32_t shift = (uint32_t)p, step = p ? 2 * bytes : bytes;
		const uint32_t right = (rect[0] + rect[2]) >> shift, bottom = (rect[1] + rect[3]) >> shift;

		if (pl->base == NULL || right > pl->width || bottom > pl->height ||
		    (uint64_t)pl->bytes_per_row * bottom > pl->size || right * step > pl->bytes_per_row) {
			return false;
		}
		for (uint32_t c = 0; c < CT_SIDE * CT_SIDE; c++) {
			const uint32_t cx = c % CT_SIDE, cy = c / CT_SIDE, w = rect[2] >> shift, h = rect[3] >> shift;
			const uint32_t x0 = (rect[0] >> shift) + w * cx / CT_SIDE, x1 = (rect[0] >> shift) + w * (cx + 1) / CT_SIDE;
			const uint32_t y0 = (rect[1] >> shift) + h * cy / CT_SIDE, y1 = (rect[1] >> shift) + h * (cy + 1) / CT_SIDE;
			const uint32_t dx = (x1 - x0 + 7) / 8, dy = (y1 - y0 + 7) / 8;  /* some 64 places a cell are plenty */
			int sum[2] = { 0, 0 }, n = 0;

			for (uint32_t y = y0; y < y1; y += dy) {
				const uint8_t *line = pl->base + (uint64_t)y * pl->bytes_per_row;
				for (uint32_t x = x0; x < x1; x += dx, n++) {
					sum[0] += line[x * step + high];
					sum[1] += p ? line[x * step + bytes + high] : 0;
				}
			}
			for (int k = 0; k <= p; k++) {
				int v = sum[k] / n;

				if (video) {
					v = p ? 128 + (v - 128) * 255 / 224 : (v - 16) * 255 / 219;
				}
				out->v[p + k][c] = v;
			}
		}
	}
	return true;
}

/* the mean distance of DST's cells from where TRANSFORM puts SRC's */
static inline int
ct_distance(const struct ct_cells *src, const struct ct_cells *dst, uint32_t transform, int k)
{
	int sum = 0;

	for (int y = 0; y < CT_SIDE; y++) {
		for (int x = 0; x < CT_SIDE; x++) {
			int u = transform & M2M_XF_FLIP_H ? CT_SIDE - 1 - x : x, v = transform & M2M_XF_FLIP_V ? CT_SIDE - 1 - y : y, d;

			if (transform & M2M_XF_ROTATE_90) {     /* clockwise: the destination's top right was the source's top left */
				int t = u;
				u = v;
				v = CT_SIDE - 1 - t;
			}
			d = dst->v[k][y * CT_SIDE + x] - src->v[k][v * CT_SIDE + u];
			sum += d < 0 ? -d : d;
		}
	}
	return sum / (CT_SIDE * CT_SIDE);
}

/*
 * Whether DST is SRC transferred. A colour conversion on the way moves every cell a little, a stale, empty or broken picture
 * moves them by as much as the scene itself varies. CT_TURNED: it is the picture, but lying another way than TRANSFORM says
 * (FOUND has which): then TRANSFORM is what is wrong, not the picture.
 */
static inline enum ct_verdict
ct_compare(const struct ct_cells *src, const struct ct_cells *dst, uint32_t transform, uint32_t *found, int distance[2])
{
	int mean = 0, contrast = 0, best = 1 << 20, colour = 0;

	for (int c = 0; c < CT_SIDE * CT_SIDE; c++) {
		mean += src->v[0][c];
	}
	mean /= CT_SIDE * CT_SIDE;
	for (int c = 0; c < CT_SIDE * CT_SIDE; c++) {
		contrast += src->v[0][c] > mean ? src->v[0][c] - mean : mean - src->v[0][c];
	}
	contrast /= CT_SIDE * CT_SIDE;
	*found = transform;
	distance[0] = ct_distance(src, dst, transform, 0);
	for (int k = 1; k < 3; k++) {
		int d = ct_distance(src, dst, transform, k);
		colour = d > colour ? d : colour;
	}
	distance[1] = colour;
	if (contrast < CT_CONTRAST) {
		return CT_FLAT;
	}
	for (uint32_t t = 0; t <= M2M_XF_ALL; t++) {
		int d = ct_distance(src, dst, t, 0);
		if (d < best) {
			best = d;
			*found = t;
		}
	}
	if (distance[0] <= 5 + contrast / 4) {
		*found = transform;
		return colour <= 24 ? CT_RIGHT : CT_WRONG;
	}
	if (best <= 5 + contrast / 4) {
		for (int k = 1; k < 3; k++) {
			if (ct_distance(src, dst, *found, k) > 24) {
				return CT_WRONG;
			}
		}
		return CT_TURNED;
	}
	return CT_WRONG;
}

/*
 * Who makes the transfers, one step at a time. Two pictures seen right and iOS's own way is kept and no longer looked at;
 * two seen wrong, or three errors in a row, and the processor makes them all from there on. A flat or dark scene decides
 * nothing, so the looking goes on, more and more seldom.
 */
struct ct_choice { unsigned right, wrong, errors, looks; bool settled, own; };

static inline bool
ct_look_due(const struct ct_choice *c, unsigned long long n)
{
	return !c->settled && (n <= 8 || (n <= 300 && n % 15 == 0) || n % 300 == 0);
}

static inline void
ct_chosen(struct ct_choice *c, int status, bool looked, enum ct_verdict v)
{
	if (c->settled) {
		return;
	}
	c->errors = status != 0 ? c->errors + 1 : 0;
	if (looked && status == 0) {
		c->looks++;
		if (v == CT_WRONG) {
			c->wrong++;
			c->right = 0;
		} else if (v != CT_FLAT) {
			c->right++;
			c->wrong = 0;
		}
	}
	c->own = c->errors >= 3 || c->wrong >= 2;
	c->settled = c->own || c->right >= 2;
}

#endif /* CAMERA_TRANSFER_CHECK_H */
