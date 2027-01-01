// SPDX-License-Identifier: MIT
/*
 * S10 port, round 143: what the eight bytes of an argument buffer mean.
 *
 * Boot 146: Weather's sky (VFX.framework, 100 of its shaders) binds everything
 * through argument buffers: the application writes an address for each buffer
 * and an identifier for each texture and sampler into a buffer of its own, and
 * the shader follows them. The Mali could follow an address, but Panfrost has
 * none to give for a texture, and neither is needed: the translator gives every
 * member the shader reads a number of its own (air_to_nir.c, argbuf_resource)
 * and says where its eight bytes are; the draw reads them there and binds what
 * they name, like any other argument.
 *
 * The eight bytes are a number of this table in the upper half and, for a
 * buffer, the offset in the lower one, so that an address plus an offset is
 * what the application expects of it (buffers here end at 256 MB). The number
 * is given at the first request and taken back when the object goes; it is
 * given again as late as possible, for an application that reads an entry it
 * no longer keeps alive to find nothing there and not a stranger.
 */
#ifndef B2L_ARGBUF_H
#define B2L_ARGBUF_H

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum b2l_handle_kind {
	B2L_HANDLE_FREE,
	B2L_HANDLE_BUFFER,
	B2L_HANDLE_TEXTURE,
	B2L_HANDLE_SAMPLER,
};

struct b2l_handles {
	pthread_mutex_t lock;
	struct b2l_handle {
		void *object;
		uint32_t kind;
	} *slots;
	uint32_t count, used, next;
};

/* `object`'s number, never 0; 0: no memory for it. */
static inline uint32_t
b2l_handle_new(struct b2l_handles *h, enum b2l_handle_kind kind, void *object)
{
	uint32_t got = 0;
	pthread_mutex_lock(&h->lock);
	if (h->used * 2 >= h->count && h->count < 1u << 24) {
		const uint32_t count = h->count != 0 ? h->count * 2 : 256;
		struct b2l_handle *slots = realloc(h->slots, count * sizeof(*slots));
		if (slots != NULL) {
			memset(slots + h->count, 0, (count - h->count) * sizeof(*slots));
			h->next = h->count;             /* the new ones first */
			h->slots = slots;
			h->count = count;
		}
	}
	for (uint32_t i = 0; i < h->count && got == 0; i++) {
		const uint32_t at = (h->next + i) % h->count;
		if (h->slots[at].kind == B2L_HANDLE_FREE) {
			h->slots[at].kind = kind;
			h->slots[at].object = object;
			h->next = (at + 1) % h->count;
			h->used++;
			got = at + 1;
		}
	}
	pthread_mutex_unlock(&h->lock);
	return got;
}

static inline void
b2l_handle_free(struct b2l_handles *h, uint32_t handle)
{
	if (handle == 0) {
		return;
	}
	pthread_mutex_lock(&h->lock);
	if (handle <= h->count && h->slots[handle - 1].kind != B2L_HANDLE_FREE) {
		h->slots[handle - 1].kind = B2L_HANDLE_FREE;
		h->slots[handle - 1].object = NULL;
		h->used--;
	}
	pthread_mutex_unlock(&h->lock);
}

/* The eight bytes for a handle (and an offset into the buffer). */
static inline uint64_t
b2l_handle_address(uint32_t handle, uint32_t offset)
{
	return handle != 0 ? (uint64_t)handle << 32 | offset : 0;
}

/* What the eight bytes name, or NULL: nothing, something gone, or something of another kind. */
static inline void *
b2l_handle_find(struct b2l_handles *h, enum b2l_handle_kind kind, uint64_t address)
{
	const uint64_t handle = address >> 32;
	void *object = NULL;
	pthread_mutex_lock(&h->lock);
	if (handle != 0 && handle <= h->count && h->slots[handle - 1].kind == (uint32_t)kind) {
		object = h->slots[handle - 1].object;
	}
	pthread_mutex_unlock(&h->lock);
	return object;
}

/* One resource of a shader that is a member of an argument buffer. */
#define B2L_ARG_STEPS 4
struct b2l_arg {
	uint8_t kind;                           /* enum b2l_handle_kind */
	uint8_t index;                          /* where the shader reads it: its own number */
	uint8_t root;                           /* Metal's [[buffer(n)]] of the outermost set */
	uint8_t steps;                          /* addresses to follow: 1 for a member of that set */
	uint32_t path[B2L_ARG_STEPS];           /* the byte of each, in what the one before it names */
	/*
	 * Round 179: one of an array of them, by a number the program keeps for each instance (air_pick.c). The number is the
	 * word at `offset' + instance * `stride' of the buffer at [[buffer(root)]], or of the one that buffer's path leads to,
	 * and scale times it goes onto the last byte of `path' above, which then has to be in [first, end).
	 */
	struct b2l_pick {
		bool used;
		uint8_t root, steps;
		uint32_t path[B2L_ARG_STEPS];
		uint32_t offset, stride, scale, first, end;
	} pick;
};

/* The bytes of `buffer` from `offset` on, as the CPU sees them now. */
typedef bool (*b2l_arg_bytes)(void *who, void *buffer, uint64_t offset, const uint8_t **bytes, uint64_t *left);

/* Behind `steps' addresses, each at its byte of what the one before it names: what the last of them is, or the bytes it names
 * (`into'). false, 0: they lead nowhere. */
static inline uint64_t
b2l_arg_follow(const uint32_t *path, unsigned steps, struct b2l_handles *h, const uint8_t **bytes, uint64_t *left, bool into,
    b2l_arg_bytes next, void *who)
{
	uint64_t address = 0;
	for (unsigned k = 0; k < steps && k < B2L_ARG_STEPS; k++) {
		if (*bytes == NULL || *left < sizeof(address) || path[k] > *left - sizeof(address)) {
			return 0;
		}
		memcpy(&address, *bytes + path[k], sizeof(address));
		if (k + 1u == steps && !into) {
			return address;
		}
		void *buffer = b2l_handle_find(h, B2L_HANDLE_BUFFER, address);
		if (buffer == NULL || !next(who, buffer, (uint32_t)address, bytes, left)) {
			return 0;
		}
	}
	return address;
}

/* The eight bytes that name the resource, from the outermost set's bytes; 0: they lead nowhere. */
static inline uint64_t
b2l_arg_address(const struct b2l_arg *a, struct b2l_handles *h, const uint8_t *bytes, uint64_t left, b2l_arg_bytes next,
    void *who)
{
	return b2l_arg_follow(a->path, a->steps, h, &bytes, &left, false, next, who);
}

/* Round 179: `a' as it is for one instance, in *one: `bytes' are those of the buffer at [[buffer(a->pick.root)]].
 * false: nothing says which of the array it is, or it is none of it. */
static inline bool
b2l_arg_pick(const struct b2l_arg *a, struct b2l_handles *h, const uint8_t *bytes, uint64_t left, uint32_t instance,
    b2l_arg_bytes next, void *who, struct b2l_arg *one)
{
	uint32_t number;
	if (a->steps == 0 || a->steps > B2L_ARG_STEPS ||
	    (a->pick.steps != 0 && b2l_arg_follow(a->pick.path, a->pick.steps, h, &bytes, &left, true, next, who) == 0)) {
		return false;
	}
	const uint64_t at = a->pick.offset + (uint64_t)instance * a->pick.stride;
	if (bytes == NULL || left < sizeof(number) || at > left - sizeof(number)) {
		return false;
	}
	memcpy(&number, bytes + at, sizeof(number));
	*one = *a;
	uint32_t *last = &one->path[a->steps - 1];
	*last += number * a->pick.scale;        /* in 32 bits, as the shader's own offset: a number below 0 is one too */
	return *last >= a->pick.first && *last < a->pick.end;
}

#endif
