/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 179: films in HDR (ten bits a sample, HLG, 1920x1080 at 30 a second). What is told of them to the Camera app; whether the processor keeps up with them, measured on the phone itself; and the colours of a photograph taken while one is filmed.
 *
 * iOS (CMCapture, 24B156) makes an HDR graph of a device format whose pixel format is 'x420': the stream's scalers are then to give ten bits, and the
 * graph wants each output's colours told beforehand, as it will ask them of the pictures (camera_colour.c). By its own numbers of them: the scalers'
 * are 6, BT.2020 with HLG and BT.2020's matrix, where the stream says that it has such a colour space (4), else 5, P3 with HLG and BT.709's matrix;
 * a photograph's 7, P3 with HLG and BT.601's, or 3, P3 without HLG, or the scalers'.
 *
 * Who decides on a colour space (round 180, after boot 199, where no graph worked any more):
 *   1. Once, when the cameras are described: a camera has wide colour if its profile says so, which D94's does, and the stream's SupportedColorSpaces
 *      has MORE THAN ONE entry, whichever they are. Then every '420f' format of it says sRGB and P3; an 'x420' one says HLG in BT.2020's colours, and only
 *      that, whether the camera has wide colour or not.
 *   2. AVCaptureSession, in the app: unless the app chooses itself, P3 for a camera with wide colour and a format that has it.
 *   3. The source node: 0 for a camera without wide colour, and then no output's colours are compared; else 3 for P3 with '420f', 6 or 5 for HLG with 'x420'.
 * So { sRGB, HLG } turned every ordinary graph to P3, which no picture of ours is in. The stream says sRGB alone, as before round 179: 1 is then no, and
 * neither the Camera app nor anybody else can ask for P3. HDR has to get past 3 alone, where a camera without wide colour has no HDR either: there, and
 * only for a source in HLG, the answer is made for a camera that has it (films_wide()).
 */
#ifndef CAMERA_FILMS_H
#define CAMERA_FILMS_H

#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FILMS_NOTICE    "org.hakios.camera.films"       /* its state (userspace/b2l-camera-app.h): the sensors that have HDR, a bit each ... */
#define FILMS_UNASKED   (1u << 16)                      /* ... and HDR also where nobody has chosen it in Settings */
#define FILMS_HDR_FPS   40              /* an HDR stream format's most a second, by which iOS tells it from the others; a film's are 30 */

/* ---- what iOS is told of the colours ---- */

/* the streams' SupportedColorSpaces: sRGB. One entry and no more, or iOS makes all of them P3 (above) */
static const int films_spaces[] = { 0 };
/* and what the source node is told instead where the source is in HLG: with BT.2020's too */
static const int films_spaces_hlg[] = { 0, 4 };

/* Is the answer to be one for a camera with wide colour? `space': the source's, as AVCaptureColorSpace (2: HLG in BT.2020) or iOS's own 5 (HLG in P3) */
static inline bool
films_wide(bool wide, int space, bool offered)
{
	return wide || (offered && (space == 2 || space == 5));
}

/* ---- does the processor keep up? ---- */

#define GATE_FIRST      15u             /* pictures that are not counted: programs, memory and clocks wake up */
#define GATE_COUNTED    150u            /* five seconds */
#define GATE_MOST_US    28000u          /* of the 33,333 a frame lasts */
struct gate {
	unsigned        pictures;
	uint64_t        us;
};

/* One frame's pictures took `us'. 0: nothing to say; 1, once: they keep up, or 2: they do not. `mean': of those counted. */
static inline int
gate_passed(struct gate *g, uint64_t us, uint32_t *mean)
{
	if (g->pictures >= GATE_FIRST + GATE_COUNTED) {
		return 0;
	}
	if (++g->pictures <= GATE_FIRST) {
		return 0;
	}
	g->us += us;
	if (g->pictures < GATE_FIRST + GATE_COUNTED) {
		return 0;
	}
	*mean = (uint32_t)(g->us / GATE_COUNTED);
	return *mean <= GATE_MOST_US ? 1 : 2;
}

/* ---- a photograph's colours ---- */

enum { COLOURS_SRGB_601 = 1, COLOURS_P3_601 = 3, COLOURS_P3_HLG_709 = 5, COLOURS_2020_HLG, COLOURS_P3_HLG_601, COLOURS_2020_HLG_601 = 13 };
struct still_colours {
	bool            made;
	int             which;
	float           m[3][3];                /* linear sRGB to the others' */
	float           y[3], cb, cr;
	float           light[256];             /* of a byte of sRGB */
	uint16_t        code[4097];             /* of a light: 0 to 65535 */
};

/* Is a photograph to be made over to get there? (It is drawn in sRGB with BT.601's matrix.) */
static inline bool
still_colours_other(int which)
{
	return which == COLOURS_P3_601 || (which >= COLOURS_P3_HLG_709 && which <= COLOURS_P3_HLG_601) || which == COLOURS_2020_HLG_601;
}

static inline void
still_colours_make(struct still_colours *s, int which)
{
	static const float into[2][3][3] = { { { 0.6274f, 0.3293f, 0.0433f }, { 0.0691f, 0.9195f, 0.0114f }, { 0.0164f, 0.0880f, 0.8956f } },
		{ { 0.8225f, 0.1775f, 0 }, { 0.0332f, 0.9668f, 0 }, { 0.0171f, 0.0724f, 0.9105f } } };
	static const float red_blue[3][2] = { { 0.299f, 0.114f }, { 0.2126f, 0.0722f }, { 0.2627f, 0.0593f } };
	const bool p3 = which != COLOURS_2020_HLG && which != COLOURS_2020_HLG_601, hlg = which != COLOURS_P3_601;
	const float *share = red_blue[which == COLOURS_P3_HLG_709 ? 1 : which == COLOURS_2020_HLG ? 2 : 0];

	if (s->made && s->which == which) {
		return;
	}
	for (int i = 0; i < 9; i++) {
		s->m[i / 3][i % 3] = into[p3][i / 3][i % 3];
	}
	s->y[0] = share[0];
	s->y[1] = 1 - share[0] - share[1];
	s->y[2] = share[1];
	s->cb = 0.5f / (1 - share[1]);
	s->cr = 0.5f / (1 - share[0]);
	for (int i = 0; i < 256; i++) {
		const float v = i / 255.0f;

		s->light[i] = v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f);
	}
	/* (squares along the table, as the darks want it finer; a film's white is at 203 of HLG's 1000 nits: isp_hlg_make()) */
	s->code[0] = 0;
	for (int i = 1; i <= 4096; i++) {
		const float l = (i / 4096.0f) * (i / 4096.0f), e = hlg ? powf(l * 0.203f, 1 / 1.2f) : 0;
		const float v = hlg ? e <= 1 / 12.0f ? sqrtf(3 * e) : 0.17883277f * logf(12 * e - 0.28466892f) + 0.55991073f :
		    l <= 0.0031308f ? 12.92f * l : 1.055f * powf(l, 1 / 2.4f) - 0.055f;

		s->code[i] = (uint16_t)((v > 1 ? 1 : v) * 65535 + 0.5f);
	}
	s->which = which;
	s->made = true;
}

static inline uint32_t
still_part(float v, float most)
{
	return v <= 0 ? 0 : v >= most ? (uint32_t)most : (uint32_t)(v + 0.5f);
}

/*
 * Two rows of a photograph as it is drawn (y0, y1, and their colours; full range) into others, where `ten' of ten bits a sample ('xf20'), else of eight and
 * then the same rows if need be. Strides are the caller's. width: even, or its last column has its colour alone.
 */
static inline void
still_colours_rows(const struct still_colours *s, const uint8_t *y0, const uint8_t *y1, const uint8_t *uv, void *to0, void *to1, void *to_uv, uint32_t width, bool ten)
{
	const float most = ten ? 1023 : 255, zero = ten ? 512 : 128;

	for (uint32_t x = 0; x < width; x += 2) {
		const float u = uv[x] - 128.0f, v = uv[x + 1] - 128.0f, red = 1.402f * v, green = -0.344136f * u - 0.714136f * v, blue = 1.772f * u;
		float sum_u = 0, sum_v = 0;
		uint32_t out[4], n = 0;

		for (uint32_t k = 0; k < 4; k++) {
			const uint32_t at = x + (k & 1);

			if (at >= width) {
				out[k] = 0;
				continue;
			}
			const float l = (k < 2 ? y0 : y1)[at];
			const float r = s->light[still_part(l + red, 255)], g = s->light[still_part(l + green, 255)], b = s->light[still_part(l + blue, 255)];
			float c[3];

			for (int i = 0; i < 3; i++) {
				const float w = s->m[i][0] * r + s->m[i][1] * g + s->m[i][2] * b;

				c[i] = s->code[(uint32_t)(sqrtf(w > 1 ? 1 : w < 0 ? 0 : w) * 4096 + 0.5f)] / 65535.0f;
			}
			const float luma = s->y[0] * c[0] + s->y[1] * c[1] + s->y[2] * c[2];

			out[k] = still_part(luma * most, most);
			sum_u += (c[2] - luma) * s->cb;
			sum_v += (c[0] - luma) * s->cr;
			n++;
		}
		const uint32_t cu = still_part(zero + sum_u / (float)n * most, most), cv = still_part(zero + sum_v / (float)n * most, most);

		for (uint32_t k = 0; k < 4; k++) {
			const uint32_t at = x + (k & 1);

			if (at < width && ten) {
				((uint16_t *)(k < 2 ? to0 : to1))[at] = (uint16_t)(out[k] << 6);
			} else if (at < width) {
				((uint8_t *)(k < 2 ? to0 : to1))[at] = (uint8_t)out[k];
			}
		}
		if (ten) {
			((uint16_t *)to_uv)[x] = (uint16_t)(cu << 6);
			((uint16_t *)to_uv)[x + 1] = (uint16_t)(cv << 6);
		} else {
			((uint8_t *)to_uv)[x] = (uint8_t)cu;
			((uint8_t *)to_uv)[x + 1] = (uint8_t)cv;
		}
	}
}

#endif
