// SPDX-License-Identifier: BSD-2-Clause
/*
 * The second half of a frame's work on a thread of its own (round 152): while the pictures of one frame are drawn, the next is
 * read from the kernel and measured. One after the other they took up to 40 ms, and of thirty frames a second a third came to
 * nobody (boot 162: 1185 of 2757).
 *
 * One frame at a time, in order, and none left out: who gives waits until the last one is done. Without a thread the work is
 * done at once, by who gives it.
 */
#ifndef CAMERA_STAGE_H
#define CAMERA_STAGE_H

#include <pthread.h>
#include <stdbool.h>
#include "camera_pool.h"

struct stage {
	pthread_t       thread;
	pthread_mutex_t lock;
	pthread_cond_t  turn;
	void            (*work)(void *context);
	void            *context;
	bool            there, busy, ends;
};

static void *
stage_thread(void *stage)
{
	struct stage *g = stage;

	pthread_setname_np("hakios-camera-pictures");
	camera_thread_place(CAMERA_THREAD_PLACE);
	pthread_mutex_lock(&g->lock);
	for (;;) {
		while (!g->busy && !g->ends) {
			pthread_cond_wait(&g->turn, &g->lock);
		}
		if (!g->busy) {
			break;
		}
		pthread_mutex_unlock(&g->lock);
		g->work(g->context);
		pthread_mutex_lock(&g->lock);
		g->busy = false;
		pthread_cond_broadcast(&g->turn);
	}
	pthread_mutex_unlock(&g->lock);
	return NULL;
}

static void
stage_begin(struct stage *g, void (*work)(void *context), void *context, bool thread)
{
	*g = (struct stage){ .work = work, .context = context };
	pthread_mutex_init(&g->lock, NULL);
	pthread_cond_init(&g->turn, NULL);
	g->there = thread && pthread_create(&g->thread, NULL, stage_thread, g) == 0;
}

/* until what was given is done: what it used is its giver's again */
static void
stage_wait(struct stage *g)
{
	if (!g->there) {
		return;
	}
	pthread_mutex_lock(&g->lock);
	while (g->busy) {
		pthread_cond_wait(&g->turn, &g->lock);
	}
	pthread_mutex_unlock(&g->lock);
}

/* after stage_wait(), and with the context filled for it */
static void
stage_give(struct stage *g)
{
	if (!g->there) {
		g->work(g->context);
		return;
	}
	pthread_mutex_lock(&g->lock);
	g->busy = true;
	pthread_cond_broadcast(&g->turn);
	pthread_mutex_unlock(&g->lock);
}

static void
stage_end(struct stage *g)
{
	if (g->there) {
		pthread_mutex_lock(&g->lock);
		g->ends = true;
		pthread_cond_broadcast(&g->turn);
		pthread_mutex_unlock(&g->lock);
		pthread_join(g->thread, NULL);
	}
	pthread_mutex_destroy(&g->lock);
	pthread_cond_destroy(&g->turn);
}
#endif
