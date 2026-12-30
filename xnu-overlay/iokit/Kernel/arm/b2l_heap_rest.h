/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 176: the tiler heap of a program that does not draw.
 *
 * Panfrost makes one heap for each program that opens the GPU, and B2L_MALI_BO_HEAP_RESIDENT (32 MB) of it are wired for as long as the
 * program lives. Ten such programs are there on a home screen, and one or two of them draw: 320 MB held for that. What a heap holds
 * matters from a pass's geometry to its pixels and never after, so between two passes the memory can be anybody's.
 *
 * Linux begins with nothing and gives 2 MB at each fault of the GPU's. Here nothing is left to a fault: a heap keeps its
 * addresses and loses its memory when its program has drawn nothing for B2L_HEAP_REST_NS and none of its chains is left, and a
 * chain gets into the queue only with the memory back behind it. One such piece is kept ready for whoever draws next.
 * The display's own process is never asked: it is the one that has to answer a finger at once.
 *
 * Everything here under the queue's lock; the memory itself under runtimeLock, which is taken first. tests/test_heap_rest.py.
 */
#ifndef B2L_HEAP_REST_H
#define B2L_HEAP_REST_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_HEAPS               64u
#define B2L_HEAP_REST_NS        4000000000ull

struct b2l_heap {
	const void *client;             /* NULL: free */
	uint32_t handle;                /* its object's */
	int32_t pid;
	uint64_t used_ns, seq;          /* its client's last chain: queued when, and its number */
	bool asleep;                    /* no memory behind it */
};

/* A new heap, with its memory. No place left: it is not known here, and keeps its memory for good. */
static inline bool
b2l_heap_add(struct b2l_heap *h, const void *client, uint32_t handle, int32_t pid, uint64_t now)
{
	for (unsigned i = 0; i < B2L_HEAPS; i++) {
		if (h[i].client == NULL) {
			h[i].client = client;
			h[i].handle = handle;
			h[i].pid = pid;
			h[i].used_ns = now;
			h[i].seq = 0;
			h[i].asleep = false;
			return true;
		}
	}
	return false;
}

static inline void
b2l_heap_gone(struct b2l_heap *h, uint32_t handle)
{
	for (unsigned i = 0; i < B2L_HEAPS; i++) {
		if (h[i].client != NULL && h[i].handle == handle) {
			h[i].client = NULL;
		}
	}
}

/* One of this client's that has no memory: its index, or -1. */
static inline int
b2l_heap_asleep(const struct b2l_heap *h, const void *client)
{
	for (unsigned i = 0; i < B2L_HEAPS; i++) {
		if (h[i].client == client && h[i].asleep) {
			return (int)i;
		}
	}
	return -1;
}

/* A chain of this client's is about to be queued as `seq`. False: not yet, one of its heaps has no memory. */
static inline bool
b2l_heap_use(struct b2l_heap *h, const void *client, uint64_t seq, uint64_t now)
{
	if (b2l_heap_asleep(h, client) >= 0) {
		return false;
	}
	for (unsigned i = 0; i < B2L_HEAPS; i++) {
		if (h[i].client == client) {
			h[i].seq = seq;
			h[i].used_ns = now;
		}
	}
	return true;
}

/* Could this one ever be asked for its memory? */
static inline bool
b2l_heap_asked(const struct b2l_heap *h, int32_t display)
{
	return h->client != NULL && !h->asleep && h->pid != display;
}

/* One that gives its memory back now (marked so), or -1. `done`: every chain up to that one is over. */
static inline int
b2l_heap_due(struct b2l_heap *h, int32_t display, uint64_t done, uint64_t now)
{
	for (unsigned i = 0; i < B2L_HEAPS; i++) {
		if (b2l_heap_asked(&h[i], display) && h[i].seq <= done && now >= h[i].used_ns && now - h[i].used_ns >= B2L_HEAP_REST_NS) {
			h[i].asleep = true;
			return (int)i;
		}
	}
	return -1;
}

/* Is there one to come back for? When there is none, the next chain asks again. */
static inline bool
b2l_heap_more(const struct b2l_heap *h, int32_t display)
{
	for (unsigned i = 0; i < B2L_HEAPS; i++) {
		if (b2l_heap_asked(&h[i], display)) {
			return true;
		}
	}
	return false;
}
#endif
