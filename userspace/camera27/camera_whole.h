// SPDX-License-Identifier: BSD-2-Clause
/*
 * S10 port, round 153: photographs of every pixel the sensor has.
 *
 * The viewfinder's frames are one pixel for four: 3 of the wide camera's 12 million, and until this round a photograph was made of
 * them and blown up. The kernel changes a sensor that is on to its other mode, all of its pixels thirty times a second, and back,
 * in a twentieth of a second each (bsd/dev/b2l_camera.c, mode_to()). So for a photograph:
 *
 *   1. whole_take(): the sensor is asked for every pixel; four to six frames are read, and one with less light when something is
 *      white; it is asked for the viewfinder's again. A quarter of a second, in which the viewfinder stands still;
 *   2. what came is compared with the viewfinder's last frame: it has to be the same scene, and says how the levels of the two
 *      modes go together. If anything is not as it should be, the photograph is made the old way, and so are that sensor's next ones;
 *   3. struct photos: the frames are made one picture on a thread of its own, one photograph after the other, with the viewfinder
 *      running on.
 *
 * Part of camera_device.c.
 */
#ifndef CAMERA_WHOLE_H
#define CAMERA_WHOLE_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "camera_pool.h"
#include "camera_night.h"
#include "camera_live.h"

/*
 * With more gain than this: the old way. (Round 154: it was 12, and every photograph of a room at night was of one pixel for four, with
 * at most a third of the fine detail. Six frames of all the pixels have the same light in them; what their noise hides is less than
 * what the larger pixels never see. The sensors go to 16.)
 */
#define WHOLE_GAIN      64
#define WHOLE_ACROSS    16
#define WHOLE_DOWN      12
#define WHOLE_WAITING   2               /* photographs whose frames are kept, besides the one being made */

struct whole {
	uint8_t         *frame[ISP_MERGE_MOST];         /* each its header and its bytes, the one taken first first */
	unsigned        frames;
	uint8_t         *dark;                          /* one with less light, or NULL */
	unsigned        early;                          /* frames that were said to be that one and were as bright as the others */
	float           level;                          /* the viewfinder's levels are so many times these */
	float           apart;                          /* what they differ in when that is put right: 0 nothing, 1 all */
	const char      *why;                           /* what was wrong */
};

struct photo {
	struct photo    *next;
	struct whole    whole;
	struct isp      isp;            /* as the viewfinder's last frame found it */
	const void      *metadata;      /* (let go of by who makes it) */
	uint64_t        asked_us;
	bool            night;          /* its frames are longer than the viewfinder's (camera_night.h) */
	bool            raw;            /* the sensor's own values with it (camera_raw.h) */
};

static void
whole_drop(struct whole *o)
{
	while (o->frames != 0) {
		free(o->frame[--o->frames]);
	}
	free(o->dark);
	o->dark = NULL;
}

/* the frame's mean levels above black, in 16 x 12 parts */
static void
whole_levels(const struct hakios_camera_frame *f, const uint8_t *raw, float level[WHOLE_DOWN][WHOLE_ACROSS])
{
	enum { ROWS = 6, GROUPS = 8 };

	for (uint32_t v = 0; v < WHOLE_DOWN; v++) {
		for (uint32_t h = 0; h < WHOLE_ACROSS; h++) {
			uint32_t sum = 0;

			for (uint32_t j = 0; j < ROWS; j++) {
				const uint32_t y = (2 * (v * ROWS + j) + 1) * (f->height / 2) / (2 * WHOLE_DOWN * ROWS) * 2;

				for (uint32_t i = 0; i < GROUPS; i++) {
					const uint32_t x = (2 * (h * GROUPS + i) + 1) * (f->width / 4) / (2 * WHOLE_ACROSS * GROUPS);
					const uint8_t *a = raw + (size_t)y * f->stride + 5 * (size_t)x, *b = a + f->stride;

					for (int k = 0; k < 4; k++) {
						sum += (uint32_t)a[k] + b[k];
					}
				}
			}
			level[v][h] = (float)sum * 4 / (ROWS * GROUPS * 8) + 1.5f - (float)f->black;
		}
	}
}

/* is this the viewfinder's scene, and how do the levels go together? */
static bool
whole_like(struct whole *o, const struct hakios_camera_frame *f, const uint8_t *raw)
{
	const struct hakios_camera_frame *a = (const void *)o->frame[0];
	float had[WHOLE_DOWN][WHOLE_ACROSS], has[WHOLE_DOWN][WHOLE_ACROSS], one = 0, other = 0, off = 0;
	int parts = 0;

	whole_levels(f, raw, had);
	whole_levels(a, o->frame[0] + sizeof(*a), has);
	for (int i = 0; i < WHOLE_DOWN * WHOLE_ACROSS; i++) {
		if (had[0][i] < 850 && has[0][i] < 850) {       /* (white is white in both) */
			one += had[0][i];
			other += has[0][i];
			parts++;
		}
	}
	o->level = 1;
	o->apart = 0;
	if (parts < 24 || one < 3 * (float)parts) {
		return true;                    /* all white, or black: there is nothing to tell by */
	}
	o->level = other > 0 ? one / other : 99;
	for (int i = 0; i < WHOLE_DOWN * WHOLE_ACROSS; i++) {
		if (had[0][i] < 850 && has[0][i] < 850) {
			const float d = had[0][i] - o->level * has[0][i];

			off += d < 0 ? -d : d;
		}
	}
	o->apart = off / one;
	return o->level > 0.4f && o->level < 6 && o->apart < 0.6f;
}

static double
whole_light(const struct hakios_camera_frame *f)
{
	return (double)f->exposure_lines * f->line_ns * f->gain;
}

/*
 * The frames of a photograph from the sensor whose frame `f' is, `most' of them, and one with the exposure `dark' (in that frame's
 * lines; NULL: none). `night': of so long each (NULL: as the viewfinder's are); the first that comes is as long as those, says whether it is
 * the scene, and is not one of them. Whatever comes of it, the sensor has been asked for the viewfinder's frames again.
 */
static bool
whole_take(int device, const struct hakios_camera_frame *f, const uint8_t *raw, const struct hakios_camera_command *dark, unsigned most,
    const struct night_plan *night, struct whole *o)
{
	struct hakios_camera_command c = { .command = HAKIOS_CAMERA_SENSOR, .a = f->sensor, .b = 1 };
	const uint32_t width = 2 * f->width, height = 2 * f->height, stride = width / 4 * 5;
	const size_t bytes = sizeof(*f) + (size_t)stride * height;
	bool asked = false;
	uint8_t *place = NULL, *usual = NULL;
	uint32_t longer = 0;

	memset(o, 0, sizeof(*o));
	most = most > ISP_MERGE_MOST ? ISP_MERGE_MOST : most;
	if (write(device, &c, sizeof(c)) != (ssize_t)sizeof(c)) {
		o->why = "it cannot be asked for";
		return false;
	}
	/* (one that is not whole, another's or none: a few times each) */
	for (unsigned left = most + 5 + (night != NULL ? 5 : 0); left != 0 && (o->frames < most || (asked && o->dark == NULL)); left--) {
		const struct hakios_camera_frame *n;

		if (place == NULL && (place = malloc(bytes)) == NULL) {
			o->why = "no memory";
			break;
		}
		n = (const void *)place;

		const ssize_t got = read(device, place, bytes);

		if (got < 0 && errno == EAGAIN) {
			continue;
		}
		if (got < (ssize_t)sizeof(*n) || n->header_bytes != sizeof(*n) || n->sensor != f->sensor) {
			o->why = "no frame";
			break;
		}
		if (n->whole != 2) {
			o->why = "the kernel gives the viewfinder's";
			break;
		}
		if (n->width != width || n->height != height || n->stride != stride || n->bayer != f->bayer || n->black != f->black) {
			o->why = "not twice the viewfinder's each way";
			break;
		}
		if (got != (ssize_t)bytes) {
			continue;
		}
		if (night != NULL && usual == NULL) {
			o->frame[0] = usual = place;
			place = NULL;
			n = (const void *)usual;
			if (!whole_like(o, f, raw)) {
				o->why = "it is not the viewfinder's scene";
				break;
			}
			longer = (uint32_t)(night->ms * 1e6 / (n->line_ns != 0 ? n->line_ns : 1));
			c = (struct hakios_camera_command){ .command = HAKIOS_CAMERA_EXPOSURE, .a = longer, .b = (uint32_t)(night->gain * n->gain_unity) };
			if (longer < 4 || write(device, &c, sizeof(c)) != (ssize_t)sizeof(c)) {
				o->why = "it does not take a longer frame";
				break;
			}
			continue;
		}
		if (night != NULL && o->frames == 0) {
			/* (by what it says, and where it should be lighter by what is in it) */
			const struct hakios_camera_frame *was = (const void *)usual;
			const double said = whole_light(n) / whole_light(was);
			bool sure;
			const float seen = said > 1.6 ? isp_lighter(n, place + sizeof(*n), was, usual + sizeof(*was), &sure) : 0;

			if (n->exposure_lines < longer - longer / 4 || (seen > 0 && (double)seen * seen < said)) {
				o->early += n->exposure_lines >= longer - longer / 4;
				continue;
			}
		}
		if (asked && whole_light(n) < 0.75 * whole_light((const void *)o->frame[0])) {
			const struct hakios_camera_frame *first = (const void *)o->frame[0];
			bool sure;
			const float seen = isp_lighter(first, o->frame[0] + sizeof(*first), n, place + sizeof(*n), &sure);

			/* (when a sensor does as it is told is reckoned: the picture says whether it has, and else the next one is it) */
			if (seen > 0 && (double)seen * seen < whole_light(first) / whole_light(n)) {
				o->early++;
				continue;
			}
			o->dark = place;
			place = NULL;
			break;                  /* (what is after it is as dark) */
		}
		if (o->frames == most) {
			continue;               /* the dark one is on its way */
		}
		o->frame[o->frames++] = place;
		place = NULL;
		if (night == NULL && o->frames == 1 && !whole_like(o, f, raw)) {
			o->why = "it is not the viewfinder's scene";
			break;
		}
		/* what the sensor is told shows two frames later: the last of the others comes between */
		if (dark != NULL && !asked && o->frames + 1 >= most) {
			const struct hakios_camera_frame *first = (const void *)o->frame[0];

			c = *dark;
			c.a = (uint32_t)((uint64_t)dark->a * f->line_ns / (first->line_ns != 0 ? first->line_ns : 1));
			c.c = 0;
			asked = c.a >= 4 && write(device, &c, sizeof(c)) == (ssize_t)sizeof(c);
		}
	}
	free(usual);
	free(place);
	c = (struct hakios_camera_command){ .command = HAKIOS_CAMERA_SENSOR, .a = f->sensor, .b = ~0u };
	(void)write(device, &c, sizeof(c));
	if (o->why == NULL && o->frames == 0) {
		o->why = "none came";
	}
	if (o->frames == 0 || (o->why != NULL && o->frames < 2)) {
		whole_drop(o);
		return false;
	}
	return true;                            /* (two of them and then no more: a photograph of two) */
}

/*
 * Round 177: the photograph's frames once more, as the viewfinder's would have been (camera_live.h): for the film of a Live Photo, which has
 * nothing else of that half second.
 */
struct whole_half {
	uint8_t         *frame[ISP_MERGE_MOST];         /* each its header and its bytes, the one taken first first */
	float           level[ISP_MERGE_MOST];          /* the viewfinder's levels are so many times its */
	unsigned        frames;
	const struct whole *of;
	const struct hakios_camera_frame *like;
};
#define WHOLE_HALF_PIECES 8u                    /* of a frame, each on a processor */

static void
whole_half_piece(void *context, size_t i)
{
	struct whole_half *h = context;
	const struct hakios_camera_frame *f = h->like, *n = (const void *)h->of->frame[i / WHOLE_HALF_PIECES];
	const uint32_t piece = (uint32_t)(i % WHOLE_HALF_PIECES), rows = f->height;

	live_half(h->frame[i / WHOLE_HALF_PIECES] + sizeof(*f), f->stride, (const uint8_t *)n + sizeof(*n), n->stride, f->width / 4,
	    rows * piece / WHOLE_HALF_PIECES, rows * (piece + 1) / WHOLE_HALF_PIECES);
}

static void
whole_half_drop(struct whole_half *h)
{
	while (h->frames != 0) {
		free(h->frame[--h->frames]);
	}
}

/* as many of `o' as there is memory for, like the viewfinder's frame `f' */
static void
whole_half(struct whole_half *h, const struct whole *o, const struct hakios_camera_frame *f, isp_apply *run)
{
	memset(h, 0, sizeof(*h));
	h->of = o;
	h->like = f;
	while (h->frames < o->frames) {
		const struct hakios_camera_frame *n = (const void *)o->frame[h->frames];
		struct hakios_camera_frame *made = malloc(sizeof(*f) + (size_t)f->stride * f->height);

		if (made == NULL) {
			break;
		}
		*made = *f;
		made->sequence = n->sequence;
		made->time = n->time;
		made->gain = n->gain;
		made->exposure_lines = (uint32_t)((uint64_t)n->exposure_lines * n->line_ns / (f->line_ns != 0 ? f->line_ns : 1));
		h->level[h->frames] = (float)(o->level * whole_light((const void *)o->frame[0]) / whole_light(n));
		h->frame[h->frames++] = (uint8_t *)made;
	}
	if (h->frames != 0) {
		run((size_t)h->frames * WHOLE_HALF_PIECES, h, whole_half_piece);
	}
}

/* ---- made one after the other, beside the viewfinder ----------------------------------------------------------- */

struct photos {
	pthread_t       thread;
	pthread_mutex_t lock;
	pthread_cond_t  turn;
	struct photo    *first;
	unsigned        left;           /* the one being made too */
	bool            there, ends;
	void            (*make)(void *context, struct photo *p);
	void            *context;
};

static void
photos_made(struct photos *q, struct photo *p)
{
	q->make(q->context, p);
	whole_drop(&p->whole);
	free(p);
}

static void *
photos_thread(void *photos)
{
	struct photos *q = photos;

	pthread_setname_np("hakios-camera-photographs");
	camera_thread_place(CAMERA_PHOTOGRAPH_PLACE);
	pthread_mutex_lock(&q->lock);
	for (;;) {
		struct photo *p;

		while (q->first == NULL && !q->ends) {
			pthread_cond_wait(&q->turn, &q->lock);
		}
		if ((p = q->first) == NULL) {
			break;
		}
		q->first = p->next;
		pthread_mutex_unlock(&q->lock);
		photos_made(q, p);
		pthread_mutex_lock(&q->lock);
		q->left--;
		pthread_cond_broadcast(&q->turn);
	}
	pthread_mutex_unlock(&q->lock);
	return NULL;
}

static void
photos_begin(struct photos *q, void (*make)(void *context, struct photo *p), void *context)
{
	*q = (struct photos){ .make = make, .context = context };
	pthread_mutex_init(&q->lock, NULL);
	pthread_cond_init(&q->turn, NULL);
}

/* until no more than `most' are left */
static void
photos_wait(struct photos *q, unsigned most)
{
	pthread_mutex_lock(&q->lock);
	while (q->left > most) {
		pthread_cond_wait(&q->turn, &q->lock);
	}
	pthread_mutex_unlock(&q->lock);
}

static unsigned
photos_left(struct photos *q)
{
	pthread_mutex_lock(&q->lock);
	const unsigned left = q->left;
	pthread_mutex_unlock(&q->lock);
	return left;
}

/* (from one thread, the frames'; it is made at once where there is no thread for it) */
static void
photos_give(struct photos *q, struct photo *p)
{
	struct photo **last;

	p->next = NULL;
	if (!q->there) {
		q->ends = false;
		q->there = pthread_create(&q->thread, NULL, photos_thread, q) == 0;
	}
	if (!q->there) {
		photos_made(q, p);
		return;
	}
	pthread_mutex_lock(&q->lock);
	for (last = &q->first; *last != NULL; last = &(*last)->next) {
	}
	*last = p;
	q->left++;
	pthread_cond_broadcast(&q->turn);
	pthread_mutex_unlock(&q->lock);
}

/* what was given is made, and the thread gone; more may be given after */
static void
photos_end(struct photos *q)
{
	if (q->there) {
		pthread_mutex_lock(&q->lock);
		q->ends = true;
		pthread_cond_broadcast(&q->turn);
		pthread_mutex_unlock(&q->lock);
		pthread_join(q->thread, NULL);
		q->there = false;
	}
}
#endif
