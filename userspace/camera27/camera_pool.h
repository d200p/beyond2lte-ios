// SPDX-License-Identifier: BSD-2-Clause
/*
 * The viewfinder's work on all the processors, in its right place in the queue (round 154).
 *
 * An iPhone's sensor picture is developed by a block of its own; here it is some 70 ms of processor time thirty times a second, cut in
 * pieces. They went to dispatch_apply() as an interface's work, whose place is 46, but cameracaptured is a daemon, and to a daemon
 * iOS gives no more than 37 for it; and the threads that asked for them, made without a word, were at 31, as anything iOS starts.
 * With the processors free that is enough. In the first minute of a start, all eight of them busy, everything that began then went
 * before the picture or beside it, and it took 35 ms for 15 (boot 164: 718 of the first 917 frames late).
 *
 * iOS's own threads for the camera have a place given by hand, and so have these: that of the application the picture is for (47), and
 * as the application's they lose it by degrees when they take too much.
 *
 * camera_pool_apply() is dispatch_apply_f(): all pieces are done when it returns, its caller does some of them. Several callers at once
 * are served one after the other, and each goes on by itself meanwhile. The body is in camera_device.c alone (CAMERA_POOL_BODY).
 */
#ifndef CAMERA_POOL_H
#define CAMERA_POOL_H

#include <pthread.h>
#if defined(__APPLE__)
#include <sched.h>
#endif
#include <stdbool.h>
#include <stddef.h>

#define CAMERA_THREAD_PLACE     47
#define CAMERA_PHOTOGRAPH_PLACE 37              /* a photograph, beside the viewfinder: as its pieces, dispatch's */

/* the thread that calls takes that place */
static inline void
camera_thread_place(int at)
{
#if defined(__APPLE__)
	const struct sched_param place = { .sched_priority = at };

	(void)pthread_setschedparam(pthread_self(), SCHED_OTHER, &place);
#else
	(void)at;
#endif
}

void hakios_camera_at_once(size_t n, void *context, void (*work)(void *context, size_t i));

#if defined(CAMERA_POOL_BODY)
#define CAMERA_POOL_MOST        15

struct pool_job {
	void            (*work)(void *context, size_t i);
	void            *context;
	size_t          pieces, next, left;
	struct pool_job *after;
};

struct pool {
	pthread_mutex_t lock;
	pthread_cond_t  given, done;
	struct pool_job *first;         /* those with a piece nobody has taken yet */
	unsigned        helpers;
};

/* a piece of `job' taken, the lock held: the last one takes the job off the list */
static size_t
pool_take(struct pool *p, struct pool_job *job)
{
	const size_t i = job->next++;

	if (job->next == job->pieces) {
		struct pool_job **at = &p->first;

		while (*at != job) {
			at = &(*at)->after;
		}
		*at = job->after;
	}
	return i;
}

static void *
pool_helper(void *pool)
{
	struct pool *p = pool;

#if defined(__APPLE__)
	pthread_setname_np("hakios-camera-pieces");
#endif
	camera_thread_place(CAMERA_THREAD_PLACE);
	pthread_mutex_lock(&p->lock);
	for (;;) {
		struct pool_job *job = p->first;

		if (job == NULL) {
			pthread_cond_wait(&p->given, &p->lock);
			continue;
		}
		const size_t i = pool_take(p, job);

		pthread_mutex_unlock(&p->lock);
		job->work(job->context, i);
		pthread_mutex_lock(&p->lock);
		if (--job->left == 0) {         /* (from here on it is its caller's, and may be gone) */
			pthread_cond_broadcast(&p->done);
		}
	}
	return NULL;
}

/* as many as can be made; with none the caller does all of it */
static void
pool_begin(struct pool *p, unsigned helpers)
{
	pthread_mutex_init(&p->lock, NULL);
	pthread_cond_init(&p->given, NULL);
	pthread_cond_init(&p->done, NULL);
	p->first = NULL;
	p->helpers = 0;
	helpers = helpers > CAMERA_POOL_MOST ? CAMERA_POOL_MOST : helpers;
	while (p->helpers < helpers) {
		pthread_t thread;

		if (pthread_create(&thread, NULL, pool_helper, p) != 0) {
			break;
		}
		(void)pthread_detach(thread);
		p->helpers++;
	}
}

static void
pool_apply(struct pool *p, size_t n, void *context, void (*work)(void *context, size_t i))
{
	struct pool_job job = { .work = work, .context = context, .pieces = n, .left = n }, **last;

	if (n == 0) {
		return;
	}
	pthread_mutex_lock(&p->lock);
	for (last = &p->first; *last != NULL; last = &(*last)->after) {
	}
	*last = &job;
	if (n > p->helpers) {
		pthread_cond_broadcast(&p->given);
	} else {
		for (size_t i = 1; i < n; i++) {
			pthread_cond_signal(&p->given);
		}
	}
	while (job.next < job.pieces) {
		const size_t i = pool_take(p, &job);

		pthread_mutex_unlock(&p->lock);
		work(context, i);
		pthread_mutex_lock(&p->lock);
		job.left--;
	}
	while (job.left != 0) {
		pthread_cond_wait(&p->done, &p->lock);
	}
	pthread_mutex_unlock(&p->lock);
}
#endif
#endif
