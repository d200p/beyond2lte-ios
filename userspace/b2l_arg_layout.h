/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Where the members of a Metal argument buffer are (round 143).
 *
 * An argument buffer is a struct in a buffer: numbers as they are, and eight bytes for each buffer, texture and
 * sampler (scripts/mesa/b2l-target/b2l_argbuf.h says which eight). A program fills it through an
 * MTLArgumentEncoder, by [[id(n)]], and the shader reads it by byte; this is the table from one to the other. It is
 * built from Metal's description of the struct (b2l-metal.c) or from the shader's own (function_argument_buffer).
 */
#ifndef B2L_ARG_LAYOUT_H
#define B2L_ARG_LAYOUT_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "b2l_mtl.h"

#define B2L_ARG_LAYOUT_MAX 65536u       /* members; a struct that has more is not described */

struct b2l_arg_layout {
	struct b2l_mtl_argument_member *member;
	uint32_t count, room;
	uint32_t size, align;
	bool failed;
};

static inline void
b2l_arg_layout_free(struct b2l_arg_layout *l)
{
	free(l->member);
	*l = (struct b2l_arg_layout){ 0 };
}

/* `count` members in a row, from [[id(id)]] and byte `offset`, each `size` bytes and `stride` after the one before. */
static inline bool
b2l_arg_layout_add(struct b2l_arg_layout *l, uint32_t kind, uint32_t id, uint32_t count, uint64_t offset,
    uint64_t stride, uint32_t size, uint32_t align)
{
	count = count != 0 ? count : 1;
	stride = stride != 0 ? stride : size;
	const uint64_t end = offset + stride * (count - 1) + size;
	if (l->failed || l->count >= B2L_ARG_LAYOUT_MAX || stride > UINT32_MAX || end > UINT32_MAX / 2 ||
	    id > UINT32_MAX - count) {
		l->failed = true;
		return false;
	}
	if (l->count == l->room) {
		const uint32_t room = l->room != 0 ? l->room * 2 : 16;
		struct b2l_mtl_argument_member *more = realloc(l->member, room * sizeof(*more));
		if (more == NULL) {
			l->failed = true;
			return false;
		}
		l->member = more;
		l->room = room;
	}
	/* In the order of the ids: nearly always at the end already. */
	uint32_t at = l->count;
	while (at > 0 && l->member[at - 1].id > id) {
		l->member[at] = l->member[at - 1];
		at--;
	}
	l->member[at] = (struct b2l_mtl_argument_member){
		.id = id, .count = count, .offset = (uint32_t)offset, .stride = (uint32_t)stride, .size = size,
		.kind = kind,
	};
	l->count++;
	l->size = end > l->size ? (uint32_t)end : l->size;
	l->align = align > l->align ? align : l->align;
	return true;
}

/* The member [[id(id)]] and the byte it is at; NULL when the set has none. */
static inline const struct b2l_mtl_argument_member *
b2l_arg_layout_find(const struct b2l_arg_layout *l, uint64_t id, uint64_t *offset)
{
	uint32_t low = 0, high = l->count;
	while (low < high) {
		const uint32_t middle = low + (high - low) / 2;
		if (l->member[middle].id <= id) {
			low = middle + 1;
		} else {
			high = middle;
		}
	}
	if (low == 0) {
		return NULL;
	}
	const struct b2l_mtl_argument_member *m = &l->member[low - 1];
	if (id - m->id >= m->count) {
		return NULL;
	}
	*offset = m->offset + (id - m->id) * m->stride;
	return m;
}

/* What a set needs to start at: at least eight, for the eight bytes a resource is. */
static inline uint32_t
b2l_arg_layout_alignment(const struct b2l_arg_layout *l)
{
	return l->align > 8 ? l->align : 8;
}

/* -encodedLength: the struct's size, so that another may follow it. */
static inline uint64_t
b2l_arg_layout_length(const struct b2l_arg_layout *l)
{
	const uint64_t align = b2l_arg_layout_alignment(l), size = l->size != 0 ? l->size : 1;
	return (size + align - 1) / align * align;
}

/* The bytes of an MTLDataType, and what it is aligned to; 0 for what has no size of its own (a struct, an array). */
static inline uint32_t
b2l_data_type_size(unsigned long type, uint32_t *align)
{
	static const struct {
		uint8_t first, last;            /* one to four of them, in a row */
		uint8_t bytes;
	} vectors[] = {
		{ 3, 6, 4 }, { 16, 19, 2 }, { 29, 32, 4 }, { 33, 36, 4 }, { 37, 40, 2 }, { 41, 44, 2 }, { 45, 48, 1 },
		{ 49, 52, 1 }, { 53, 56, 1 }, { 81, 84, 8 }, { 85, 88, 8 }, { 121, 124, 2 },
	};
	static const struct {
		uint8_t first, bytes;           /* nine: 2x2, 2x3, 2x4, 3x2 ... 4x4, columns by rows */
	} matrices[] = {
		{ 7, 4 }, { 20, 2 }, { 125, 2 },
	};
	static const struct {
		uint8_t type, bytes, align;
	} others[] = {
		{ 62, 1, 1 }, { 63, 1, 1 }, { 64, 2, 2 }, { 65, 2, 2 }, { 66, 2, 1 }, { 67, 2, 1 }, { 68, 4, 2 }, { 69, 4, 2 },
		{ 70, 4, 1 }, { 71, 4, 1 }, { 72, 4, 1 }, { 73, 8, 2 }, { 74, 8, 2 }, { 75, 4, 4 }, { 76, 4, 4 }, { 77, 4, 4 },
		/* a texture, a sampler, a pointer, pipelines, a command buffer, function tables, acceleration structures, a
		 * depth and stencil state, a tensor: what stands for them */
		{ 57, 8, 8 }, { 58, 8, 8 }, { 59, 8, 8 }, { 60, 8, 8 }, { 78, 8, 8 }, { 79, 8, 8 }, { 80, 8, 8 },
		{ 115, 8, 8 }, { 116, 8, 8 }, { 117, 8, 8 }, { 118, 8, 8 }, { 139, 8, 8 }, { 140, 8, 8 },
	};
	uint32_t size = 0, to = 1;
	for (unsigned i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
		if (type >= vectors[i].first && type <= vectors[i].last) {
			const uint32_t n = (uint32_t)type - vectors[i].first + 1;
			size = to = vectors[i].bytes * (n == 3 ? 4 : n);
		}
	}
	for (unsigned i = 0; i < sizeof(matrices) / sizeof(matrices[0]); i++) {
		if (type >= matrices[i].first && type < matrices[i].first + 9ul) {
			const uint32_t k = (uint32_t)type - matrices[i].first, columns = 2 + k / 3, rows = 2 + k % 3;
			to = matrices[i].bytes * (rows == 3 ? 4 : rows);
			size = columns * to;
		}
	}
	for (unsigned i = 0; i < sizeof(others) / sizeof(others[0]); i++) {
		if (type == others[i].type) {
			size = others[i].bytes;
			to = others[i].align;
		}
	}
	*align = to;
	return size;
}

#endif
