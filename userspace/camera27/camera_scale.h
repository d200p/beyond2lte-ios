/* SPDX-License-Identifier: MIT-0 */
/*
 * camera_scale.h (S10 port, round 148): a photograph cut and scaled by the processor, where VideoToolbox cannot: what
 * camera_scale.c does without iOS. Plain C over m2m_core.h: tests/test_camera_scale.py runs it on the computer.
 *
 * A 4:2:0 picture of two planes goes into another one, or into BGRA (the preview the Camera app asks for): BGRA by way of a
 * 4:2:0 picture of the final size. The core goes down 16 times at most; a smaller picture (a file's 160 x 120 thumbnail out
 * of 4032) is reached by steps of 8.
 */
#ifndef CAMERA_SCALE_H
#define CAMERA_SCALE_H

#include "camera_transfer_check.h"

#define CS_FMT_BGRA     M2M_FOURCC('B', 'G', 'R', 'A')
#define CS_PARTS        4
#define CS_ENOMEM       100             /* beside the core's own reasons */

enum cs_matrix { CS_601, CS_709, CS_2020 };

/* one after the other here, dispatch_apply_f on the phone */
typedef void (*cs_each)(size_t parts, void *context, void (*part)(void *, size_t));

struct cs_part { struct m2m_job job; };

static void
cs_part_run(void *context, size_t part)
{
	struct m2m_job j = ((struct cs_part *)context)->job;

	j.part = (uint32_t)part;
	m2m_run(&j);
}

static int
cs_core(struct m2m_job *job, cs_each each)
{
	struct cs_part p;
	const int r = m2m_check(job);

	if (r != M2M_OK) {
		return r;
	}
	job->parts = CS_PARTS;
	p.job = *job;
	each(CS_PARTS, &p, cs_part_run);
	return M2M_OK;
}

/* a 4:2:0 picture of 8 bits, full range, in one piece of memory */
static uint8_t *
cs_picture(uint32_t width, uint32_t height, struct m2m_image *im)
{
	const uint32_t row = (width + 1) & ~1u, rows = (height + 1) / 2;
	uint8_t *memory = (uint8_t *)malloc((size_t)row * height + (size_t)row * rows);

	memset(im, 0, sizeof(*im));
	if (memory != NULL) {
		im->format = M2M_FMT_420F;
		im->width = width;
		im->height = height;
		im->plane[0] = (struct m2m_plane){ memory, (uint64_t)row * height, row, width, height };
		im->plane[1] = (struct m2m_plane){ memory + (size_t)row * height, (uint64_t)row * rows, row, (width + 1) / 2, rows };
	}
	return memory;
}

static inline uint8_t
cs_byte(int32_t v)
{
	v = (v + 32768) >> 16;
	return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

struct cs_colour {
	const struct m2m_image *from, *to;
	uint32_t x, y;
	int32_t rv, gu, gv, bu;
};

/* one part of the rows of FROM (full range) as BGRA at X, Y of TO */
static void
cs_colour_run(void *context, size_t part)
{
	const struct cs_colour *c = (const struct cs_colour *)context;
	const uint32_t h = c->from->height, k0 = (uint32_t)(h * part / CS_PARTS), k1 = (uint32_t)(h * (part + 1) / CS_PARTS);

	for (uint32_t k = k0; k < k1; k++) {
		const uint8_t *luma = c->from->plane[0].base + (size_t)k * c->from->plane[0].bytes_per_row;
		const uint8_t *chroma = c->from->plane[1].base + (size_t)(k / 2) * c->from->plane[1].bytes_per_row;
		uint8_t *out = c->to->plane[0].base + (size_t)(c->y + k) * c->to->plane[0].bytes_per_row + (size_t)c->x * 4;

		for (uint32_t i = 0; i < c->from->width; i++, out += 4) {
			const int32_t y = (int32_t)luma[i] << 16, u = chroma[i & ~1u] - 128, v = chroma[i | 1u] - 128;

			out[0] = cs_byte(y + c->bu * u);
			out[1] = cs_byte(y - c->gu * u - c->gv * v);
			out[2] = cs_byte(y + c->rv * v);
			out[3] = 255;
		}
	}
}

/* VideoToolbox's two scaling modes that keep the picture's proportions: the whole of SR in the middle of DR, */
static void
cs_letterbox(const double sr[4], double dr[4])
{
	const double by = sr[2] * dr[3] < sr[3] * dr[2] ? dr[3] / sr[3] : dr[2] / sr[2], w = sr[2] * by, h = sr[3] * by;

	dr[0] += (dr[2] - w) / 2;
	dr[1] += (dr[3] - h) / 2;
	dr[2] = w;
	dr[3] = h;
}

/* or the middle of SR over the whole of DR */
static void
cs_trim(double sr[4], const double dr[4])
{
	const double by = sr[2] * dr[3] < sr[3] * dr[2] ? sr[2] / dr[2] : sr[3] / dr[3], w = dr[2] * by, h = dr[3] * by;

	sr[0] += (sr[2] - w) / 2;
	sr[1] += (sr[3] - h) / 2;
	sr[2] = w;
	sr[3] = h;
}

/*
 * Round 150: is SR a part of a picture of W x H? A little over its edge is (iOS rounds); the whole of it somewhere else, or
 * four thousand times as large, is a mistake of whoever asked, and must not cost the photograph.
 */
static bool
cs_inside(const double sr[4], double w, double h)
{
	return sr[0] >= -2 && sr[1] >= -2 && sr[2] > 0 && sr[3] > 0 && sr[0] + sr[2] <= w + 2 && sr[1] + sr[3] <= h + 2;
}

/*
 * SR of SRC (its edges may lie between pixels) into DR of DST; BLACK: what lies outside DR is made black, otherwise left.
 * 0, or the reason nothing was written.
 */
static int
cs_transfer(const struct m2m_image *src, const double sr[4], const struct m2m_image *dst, const double dr[4], bool black,
    enum cs_matrix matrix, cs_each each)
{
	static const int32_t coefficients[3][4] = {     /* R of V, G of U, G of V, B of U, full range, 16.16 */
		{ 91881, 22554, 46802, 116130 }, { 103206, 12276, 30679, 121609 }, { 96639, 10784, 37444, 123299 },
	};
	struct m2m_job job = { .src = *src };
	struct m2m_image between = { 0 }, last = { 0 };
	uint8_t *step = NULL, *end = NULL;
	uint32_t to[4];
	int r = M2M_OK;

	if (!ct_rect(dr[0], dr[1], dr[2], dr[3], dst->width, dst->height, to) || !ct_source(sr[0], sr[1], sr[2], sr[3], &job)) {
		return M2M_ERECT;
	}
	while (r == M2M_OK && (job.sw > ((uint64_t)to[2] << 16) * M2M_MAX_DOWNSCALE ||
	    job.sh > ((uint64_t)to[3] << 16) * M2M_MAX_DOWNSCALE)) {
		const uint32_t w = (uint32_t)((job.sw >> 19) + 1) & ~1u, h = (uint32_t)((job.sh >> 19) + 1) & ~1u;
		uint8_t *made = w < to[2] || h < to[3] ? NULL : cs_picture(w, h, &between);

		if (made == NULL) {
			r = w < to[2] || h < to[3] ? M2M_ESCALE : CS_ENOMEM;    /* a long thin one: not a photograph */
			break;
		}
		job.dst = between;
		job.dx = job.dy = 0;
		job.dw = w;
		job.dh = h;
		r = cs_core(&job, each);
		free(step);
		step = made;
		job = (struct m2m_job){ .src = between };
		job.sw = (uint64_t)w << 16;
		job.sh = (uint64_t)h << 16;
	}
	if (r == M2M_OK && dst->format == CS_FMT_BGRA) {
		const struct m2m_plane *p = &dst->plane[0];

		if (p->base == NULL || p->bytes_per_row < (uint64_t)dst->width * 4 ||
		    (uint64_t)p->bytes_per_row * dst->height > p->size) {
			r = M2M_EPLANE;
		} else if ((end = cs_picture(to[2], to[3], &last)) == NULL) {
			r = CS_ENOMEM;
		} else {
			job.dst = last;
			job.dw = to[2];
			job.dh = to[3];
			r = cs_core(&job, each);
		}
		if (r == M2M_OK) {
			struct cs_colour c = { &last, dst, to[0], to[1], coefficients[matrix][0], coefficients[matrix][1],
				coefficients[matrix][2], coefficients[matrix][3] };

			for (uint32_t k = 0; black && k < dst->height; k++) {
				uint8_t *line = p->base + (size_t)k * p->bytes_per_row;

				for (uint32_t i = 0; i < dst->width; i++) {
					if (k < to[1] || k >= to[1] + to[3] || i < to[0] || i >= to[0] + to[2]) {
						memcpy(line + (size_t)i * 4, (const uint8_t[4]){ 0, 0, 0, 255 }, 4);
					}
				}
			}
			each(CS_PARTS, &c, cs_colour_run);
		}
	} else if (r == M2M_OK) {
		job.dst = *dst;
		job.dx = to[0];
		job.dy = to[1];
		job.dw = to[2];
		job.dh = to[3];
		job.options = black ? M2M_OPT_ZERO_FILL : 0;
		r = cs_core(&job, each);
	}
	free(step);
	free(end);
	return r;
}

#endif /* CAMERA_SCALE_H */
