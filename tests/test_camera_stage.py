#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The camera's pictures on a thread of their own (userspace/camera27/camera_stage.h).

Every frame's pictures are made, once, in order, of what was given and not of what came after; what was given last is still made
when the camera stops; without a thread it is the same, only slower.

And the pieces of one, on threads of ours (camera_pool.h): each done once and all of them when the caller goes on, for several callers
at once, with no threads at all, and more of them at a time than one.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#define pthread_setname_np(name) ((void)0)
#define CAMERA_POOL_BODY
#include "camera_stage.h"
struct given { int frame; int made[400]; int count; volatile int inside; };
static void work(void *context) {
	struct given *g = context; const int frame = g->frame; volatile unsigned long spin = 0;
	assert(!g->inside); g->inside = 1;
	for (int i = 0; i < 1000 * (frame % 7) * 20; i++) spin += i;
	assert(g->frame == frame); g->made[g->count++] = frame; g->inside = 0;
}
static struct pool pool;
struct pieces { int done[64]; const void *whose; };
static int inside, most_inside;
static void piece(void *context, size_t i) {
	struct pieces *p = context; volatile unsigned long spin = 0; const int now = __atomic_add_fetch(&inside, 1, __ATOMIC_SEQ_CST);
	for (int most = __atomic_load_n(&most_inside, __ATOMIC_SEQ_CST); now > most && !__atomic_compare_exchange_n(&most_inside, &most, now, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);) { }
	assert(p->whose == p); for (int k = 0; k < 20000 + 7000 * (int)(i % 5); k++) spin += k;
	__atomic_add_fetch(&p->done[i], 1, __ATOMIC_SEQ_CST); __atomic_sub_fetch(&inside, 1, __ATOMIC_SEQ_CST);
}
static void *caller(void *seed) {
	for (int round = 0; round < 400; round++) {
		const size_t n = (size_t)(round * 7 + *(int *)seed) % 33; struct pieces p = { .whose = &p };
		pool_apply(&pool, n, &p, piece); for (size_t i = 0; i < 64; i++) assert(p.done[i] == (i < n));
		p.whose = NULL;                 /* (who comes late to it is caught) */
	}
	return NULL;
}
static void pools(unsigned helpers) {
	pthread_t t[3]; static int seed[4] = { 0, 1, 16, 5 };
	pool = (struct pool){ 0 }; most_inside = 0; pool_begin(&pool, helpers); assert(pool.helpers == helpers);
	for (int i = 0; i < 3; i++) assert(pthread_create(&t[i], NULL, caller, &seed[i]) == 0);
	caller(&seed[3]); for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
	assert(pool.first == NULL && inside == 0 && (helpers == 0 || most_inside > 1));
}
int main(void) {
	static struct pool none; none = (struct pool){ 0 }; pool = none; pools(0); pools(7);
	for (int thread = 0; thread < 2; thread++) for (int most = 0; most < 400; most += 57) {
		static struct given g; struct stage stage; g = (struct given){ 0 };
		stage_begin(&stage, work, &g, thread); assert(stage.there == (thread != 0));
		for (int i = 0; i < most; i++) { stage_wait(&stage); assert(g.count == i && !g.inside); g.frame = i; stage_give(&stage); if (i % 50 == 49) { stage_wait(&stage); assert(g.count == i + 1); } }
		stage_end(&stage); assert(g.count == most); for (int i = 0; i < most; i++) assert(g.made[i] == i);
	}
	puts("camera stage tests passed");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-sign-compare", "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(tmp / "t"), "-lpthread"], check=True)
    subprocess.run([str(tmp / "t")], check=True, timeout=60)
