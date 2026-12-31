/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: RAW photographs for the programs that ask for one (AVCapturePhotoOutput's Bayer formats; a DNG file in the end).
 *
 * iOS makes the file: what it wants of a camera is the sensor's own values beside the photograph, fourteen bits each in two bytes, what black is in them, the
 * white balance, and how the sensor sees colour under two lights. The sensors give ten bits: four steps are one step here, sixteen, and nothing is made up
 * between them. It is the first frame of the photograph, of every pixel, not merged with the others: that is what a RAW is asked for. The front
 * sensor lies the other way up (sensor_turned()): its values are given from the last to the first, and the order of the colours with them.
 *
 * Every size here is said before a photograph is taken, so there is none of the viewfinder's frames: without every pixel there is no RAW, and
 * the program is told so.
 */
#ifndef CAMERA_RAW_H
#define CAMERA_RAW_H

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include "camera_isp.h"
#include "camera_sensors.h"
#include "hakios.camera.h"

#define RAW_WHITE       16383
#define RAW_STEPS       16              /* of these are one of the sensor's */

/* all the pixels of the kernel's sensors 1 to 4 (bsd/dev/camera/b2l_cam_model.h) */
static const uint16_t raw_sizes[5][2] = { { 0, 0 }, { 4032, 3024 }, { 3648, 2736 }, { 4608, 3456 }, { 4032, 3024 } };

/* CoreVideo's name for fourteen bits in the order `bayer' (hakios.camera.h's), or in that of the picture turned half round */
static inline uint32_t
raw_format(uint32_t bayer, bool turned)
{
	static const char names[4][5] = { "rgg4", "grb4", "gbr4", "bgg4" };
	const char *n = names[turned ? 3 - (bayer & 3) : bayer & 3];

	return (uint32_t)n[0] << 24 | (uint32_t)n[1] << 16 | (uint32_t)n[2] << 8 | (uint32_t)n[3];
}

/* is this frame what was promised for its sensor? */
static inline bool
raw_fits(const struct hakios_camera_frame *f)
{
	return f->sensor < 5 && raw_sizes[f->sensor][0] != 0 && f->width == raw_sizes[f->sensor][0] && f->height == raw_sizes[f->sensor][1] &&
	    f->stride >= f->width / 4 * 5 && f->format == 1;
}

/* the rows `from' to before `until' of what is given, `stride' bytes from one to the next */
static inline void
raw_rows(const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *to, size_t stride, bool turned, uint32_t from, uint32_t until)
{
	const uint32_t groups = f->width / 4;

	for (uint32_t y = from; y < until; y++) {
		const uint8_t *g = raw + (size_t)(turned ? f->height - 1 - y : y) * f->stride;
		uint16_t *o = (uint16_t *)(void *)(to + y * stride);

		if (!turned) {
			for (uint32_t x = 0; x < groups; x++, g += 5, o += 4) {
				const unsigned low = g[4];

				o[0] = (uint16_t)((g[0] << 2 | (low & 3)) * RAW_STEPS);
				o[1] = (uint16_t)((g[1] << 2 | (low >> 2 & 3)) * RAW_STEPS);
				o[2] = (uint16_t)((g[2] << 2 | (low >> 4 & 3)) * RAW_STEPS);
				o[3] = (uint16_t)((g[3] << 2 | (low >> 6 & 3)) * RAW_STEPS);
			}
		} else {
			o += (size_t)groups * 4;
			for (uint32_t x = 0; x < groups; x++, g += 5) {
				const unsigned low = g[4];

				*--o = (uint16_t)((g[0] << 2 | (low & 3)) * RAW_STEPS);
				*--o = (uint16_t)((g[1] << 2 | (low >> 2 & 3)) * RAW_STEPS);
				*--o = (uint16_t)((g[2] << 2 | (low >> 4 & 3)) * RAW_STEPS);
				*--o = (uint16_t)((g[3] << 2 | (low >> 6 & 3)) * RAW_STEPS);
			}
		}
	}
}

/* what the file has to say of the values (DNG 1.4's tags) */
struct raw_facts {
	const char      *name;                  /* a program that knows the iPhone's sensors is not to take it for one of them */
	uint32_t        width, height;
	int             black;
	float           neutral[3];             /* what is grey in this light: the brightest of the three 1 */
	float           from_xyz[2][9];         /* how the sensor sees colour under a filament lamp (A), and in daylight (D65) */
	float           exposure;               /* the photograph beside it is so many stops lighter */
	float           vignette[7];            /* what the lens loses to the corners: 1 + k0 r^2 + k1 r^4 ..., r 1 in the corner; the middle's place */
};

static inline bool
raw_facts(struct raw_facts *r, const struct hakios_camera_frame *f, const struct isp *isp)
{
	static const char *const names[5] = { NULL, "Samsung Galaxy S10 wide camera", "Samsung Galaxy S10 front camera",
		"Samsung Galaxy S10 ultra wide camera", "Samsung Galaxy S10 telephoto camera" };
	const struct sensor_colour *s = NULL;
	float least = isp->wb[0];

	for (size_t i = 0; i < sizeof(sensor_colours) / sizeof(sensor_colours[0]); i++) {
		s = sensor_colours[i].sensor == f->sensor ? &sensor_colours[i] : s;
	}
	for (int c = 1; c < 3; c++) {
		least = isp->wb[c] < least ? isp->wb[c] : least;
	}
	if (s == NULL || f->sensor > 4 || !(least > 0) || !(isp->digital > 0)) {
		return false;
	}
	*r = (struct raw_facts){ .name = names[f->sensor], .width = f->width, .height = f->height, .black = (int)f->black * RAW_STEPS,
		.exposure = log2f(isp->digital) };
	for (int c = 0; c < 3; c++) {
		r->neutral[c] = least / isp->wb[c];
	}
	for (int j = 0; j < 9; j++) {
		r->from_xyz[0][j] = (float)s->from_xyz[1][j] / 1024;
		r->from_xyz[1][j] = (float)s->from_xyz[0][j] / 1024;
	}
	/* (as isp_general() has it for the photograph) */
	const float closed = isp->iris && isp->aperture == 24 ? 0.7f : 1;

	r->vignette[0] = isp->corner[0] * closed;
	r->vignette[1] = isp->corner[1] * closed;
	r->vignette[5] = r->vignette[6] = 0.5f;
	return true;
}

/* photographs asked for, the first one first: a bit each, whether with a RAW. `n' of them wait */
static inline uint32_t
raw_asked(uint32_t which, unsigned n, bool raw)
{
	return raw && n < 32 ? which | 1u << n : which;
}

#endif
