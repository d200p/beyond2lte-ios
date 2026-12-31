/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * S10 port, round 177: films of sixty frames a second. The kernel's driver makes the viewfinder's frames half as long when asked (HAKIOS_CAMERA_RATE,
 * bsd/dev/b2l_camera.c), for the sensors it names in kern.b2l_camera_fast. It is asked by what the frames say and not once: the sensor changes, a
 * photograph is taken in between, another program had the camera. isp_ae() shares the exposure out anew when the frame's shortest length changes.
 */
#ifndef CAMERA_SIXTY_H
#define CAMERA_SIXTY_H

#include <stdbool.h>
#include <stdint.h>
#include "hakios.camera.h"

#define SIXTY_NOTICE    "org.hakios.camera.sixty"       /* its state: the sensors, a bit each (userspace/b2l-camera-app.h) */
#define SIXTY_TRIES     5u              /* asked so many times without an effect: it stays as it is */
#define SIXTY_WAITS     12u             /* frames between two of them */
#define SIXTY_COUNTED   300u

struct sixty {
	bool            wants;
	unsigned        asked, waited;
	uint64_t        time, sequence;         /* the first of those counted */
	unsigned        counted;
};

/* is it a frame of a viewfinder with sixty a second? */
static inline bool
sixty_is(const struct hakios_camera_frame *f)
{
	return f->whole != 2 && (uint64_t)f->frame_lines_min * f->line_ns < 22000000;
}

/* What the kernel is to be told as of this frame: 60, 30, or 0, nothing. `most': the most a second that iOS wants now; `can': the sensors that can. */
static inline uint32_t
sixty_ask(struct sixty *q, double most, uint32_t can, const struct hakios_camera_frame *f)
{
	const bool wants = most > 45 && f->sensor < 32 && (can >> f->sensor & 1) != 0;

	if (wants != q->wants) {
		*q = (struct sixty){ .wants = wants };
	}
	if (can == 0 || f->whole == 2) {
		return 0;
	}
	if (wants == sixty_is(f)) {
		q->asked = q->waited = 0;
		return 0;
	}
	q->counted = 0;
	if (q->asked >= SIXTY_TRIES || (q->asked != 0 && ++q->waited < SIXTY_WAITS)) {
		return 0;
	}
	q->asked++;
	q->waited = 0;
	return wants ? 60 : 30;
}

/* true once for each film: SIXTY_COUNTED frames have come; how many a second the sensor gave, and how many of those were not taken */
static inline bool
sixty_counts(struct sixty *q, const struct hakios_camera_frame *f, double ns_a_tick, double *a_second, unsigned *missed)
{
	if (!q->wants || !sixty_is(f) || q->counted > SIXTY_COUNTED) {
		return false;
	}
	if (q->counted++ == 0 || f->sequence <= q->sequence || f->time <= q->time) {
		q->time = f->time;
		q->sequence = f->sequence;
		q->counted = 1;
		return false;
	}
	if (q->counted <= SIXTY_COUNTED) {
		return false;
	}
	*a_second = (double)(f->sequence - q->sequence) * 1e9 / ((double)(f->time - q->time) * ns_a_tick);
	*missed = (unsigned)(f->sequence - q->sequence) - SIXTY_COUNTED;
	return true;
}

#endif
