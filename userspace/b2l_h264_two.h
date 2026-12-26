/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * b2l_h264.h on two threads (round 162): the one that asks reads the stream and predicts, the other follows it some rows behind,
 * smooths the edges and writes the picture as eight bits where it will be shown. A quarter of a second's sixty pictures of
 * 2880 by 720 would fill one of this phone's cores otherwise. tests/test_h264.py compares what comes out with one thread's.
 */
#pragma once
#include <pthread.h>
#include "b2l_h264.h"

struct h264_two {
	struct h264_dec *d;
	pthread_t thread;
	pthread_mutex_t lock;
	pthread_cond_t more, done;
	int told, did, written;         /* rows of macroblocks asked for and done; rows of the picture written */
	bool here, end;
	uint8_t *y, *uv;
	size_t yrow, uvrow;
};

static void *
h264_two_thread(void *arg)
{
	struct h264_two *t = arg;

	pthread_mutex_lock(&t->lock);
	for (;;) {
		int rows, last;

		while (!t->end && t->told == t->did) {
			pthread_cond_wait(&t->more, &t->lock);
		}
		if (t->end) {
			break;
		}
		rows = t->told;
		pthread_mutex_unlock(&t->lock);
		h264_filter_rows(t->d, rows);
		/* (the edge below still changes three rows of what is above it) */
		last = rows == t->d->mbh ? t->d->height : (rows * 16 - 4 - t->d->crop[2]) & ~1;
		last = last > t->d->height ? t->d->height : last;
		if (last > t->written) {
			h264_nv12_rows(t->d, t->y, t->yrow, t->uv, t->uvrow, t->written, last);
			t->written = last;
		}
		pthread_mutex_lock(&t->lock);
		t->did = rows;
		pthread_cond_signal(&t->done);
	}
	pthread_mutex_unlock(&t->lock);
	return NULL;
}

/* what the decoder calls (h264_filter_to) */
static void
h264_two_rows(void *arg, int rows)
{
	struct h264_two *t = arg;

	if (rows >= 0 && rows != t->d->mbh && (rows & 3)) {
		return;                         /* (four rows at a time: a thread that wakes costs, too) */
	}
	pthread_mutex_lock(&t->lock);
	if (rows > t->told) {
		t->told = rows;
		pthread_cond_signal(&t->more);
	}
	while ((rows < 0 || rows == t->d->mbh) && t->did != t->told) {
		pthread_cond_wait(&t->done, &t->lock);
	}
	pthread_mutex_unlock(&t->lock);
}

/* D's pictures on two threads from here on. false: no thread to be had, and it goes on alone. ATTRIBUTES: the thread's */
static bool
h264_two_begin(struct h264_two *t, struct h264_dec *d, const pthread_attr_t *attributes)
{
	memset(t, 0, sizeof(*t));
	t->d = d;
	pthread_mutex_init(&t->lock, NULL);
	pthread_cond_init(&t->more, NULL);
	pthread_cond_init(&t->done, NULL);
	t->here = pthread_create(&t->thread, attributes, h264_two_thread, t) == 0;
	if (t->here) {
		d->rows = h264_two_rows;
		d->rows_of = t;
	}
	return t->here;
}

static void
h264_two_end(struct h264_two *t)
{
	if (t->d == NULL) {
		return;
	}
	if (t->here) {
		pthread_mutex_lock(&t->lock);
		t->end = true;
		pthread_cond_signal(&t->more);
		pthread_mutex_unlock(&t->lock);
		pthread_join(t->thread, NULL);
		t->d->rows = NULL;
	}
	pthread_cond_destroy(&t->done);
	pthread_cond_destroy(&t->more);
	pthread_mutex_destroy(&t->lock);
	t->d = NULL;
}

/* h264_decode(), and the picture (when there is one) as eight bits into Y and UV */
static int
h264_two_decode(struct h264_two *t, const uint8_t *p, size_t bytes, int length, uint8_t *y, size_t yrow, uint8_t *uv, size_t uvrow)
{
	int shown;

	t->told = t->did = t->written = 0;      /* (the other thread sleeps: all that was asked is done) */
	t->y = y;
	t->uv = uv;
	t->yrow = yrow;
	t->uvrow = uvrow;
	shown = h264_decode(t->d, p, bytes, length);
	if (shown == 1 && !t->here) {
		h264_to_nv12(t->d, y, yrow, uv, uvrow);
	}
	h264_release(t->d);
	return shown;
}
