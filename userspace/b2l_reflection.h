/* SPDX-License-Identifier: BSD-2-Clause
 *
 * What Metal's compiler wrote about a function's arguments, out of a .metallib (round 152).
 *
 * A pipeline answers -reflection: VFX, which draws Weather, binds everything by the names it finds there, and asks at every draw.
 * This device answered nothing, 2300 times a second in boot 162, and the particles were drawn with nothing bound. Apple's
 * compiler service makes the reflection when it compiles for a GPU; there is none here, but the same table is in the library
 * already, for every function: the field RFLT of its entry in the list is an offset in the section that the list's own fields call
 * RLST, where a length, "RBUF", another length and a FlatBuffer ("AIRR") are. Metal.framework reads it
 * (-[MTLRenderPipelineReflectionInternal initWithVertexData:...]).
 *
 * That table knows every argument a function can have. Those a function constant leaves out of a pipeline are not in the one the
 * compiler service would give, and two that exclude each other may have the same index: b2l_reflection_without().
 */
#ifndef B2L_REFLECTION_H
#define B2L_REFLECTION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct b2l_reflection {
	const uint8_t *bytes;           /* NULL: none */
	size_t length;
};

static inline uint64_t
b2l_reflection_number(const uint8_t *p, unsigned bytes)
{
	uint64_t v = 0;

	for (unsigned i = bytes; i-- > 0;) {
		v = v << 8 | p[i];
	}
	return v;
}

/* the value of a field in [at, end), which "ENDT" may end earlier; NULL: not there, or the list is damaged */
static inline const uint8_t *
b2l_reflection_field(const uint8_t *at, const uint8_t *end, const char *tag, size_t *length)
{
	while (end - at >= 6 && memcmp(at, "ENDT", 4) != 0) {
		const size_t l = (size_t)b2l_reflection_number(at + 4, 2);

		if ((size_t)(end - at) - 6 < l) {
			return NULL;
		}
		if (memcmp(at, tag, 4) == 0) {
			*length = l;
			return at + 6;
		}
		at += 6 + l;
	}
	return NULL;
}

/* A function's table in a thin library. */
static inline struct b2l_reflection
b2l_reflection_find(const uint8_t *library, size_t size, const char *name)
{
	const struct b2l_reflection none = { NULL, 0 };
	const size_t named = strlen(name);
	const uint8_t *value;
	uint64_t mine = UINT64_MAX, list, section, bytes;
	size_t length = 0;

	if (library == NULL || size < 0x58 || memcmp(library, "MTLB", 4) != 0) {
		return none;
	}
	list = b2l_reflection_number(library + 0x18, 8);
	if (list > size - 4) {
		return none;
	}
	const uint32_t count = (uint32_t)b2l_reflection_number(library + list, 4);
	const uint8_t *at = library + list + 4, *const end = library + size;
	for (uint32_t i = 0; i < count; i++) {
		const size_t entry = end - at >= 4 ? (size_t)b2l_reflection_number(at, 4) : 0;

		if (entry < 4 || entry > (size_t)(end - at)) {
			return none;
		}
		value = mine == UINT64_MAX ? b2l_reflection_field(at + 4, at + entry, "NAME", &length) : NULL;
		if (value != NULL && length > named && memcmp(value, name, named) == 0 && value[named] == 0) {
			value = b2l_reflection_field(at + 4, at + entry, "RFLT", &length);
			if (value == NULL || length != 8) {
				return none;
			}
			mine = b2l_reflection_number(value, 8);
		}
		at += entry;
	}
	value = mine != UINT64_MAX ? b2l_reflection_field(at, end, "RLST", &length) : NULL;
	if (value == NULL || length != 16) {
		return none;
	}
	section = b2l_reflection_number(value, 8);
	bytes = b2l_reflection_number(value + 8, 8);
	if (section > size || bytes > size - section || bytes < 12 || mine > bytes - 12) {
		return none;
	}
	at = library + section + mine;                          /* its length, "RBUF", the length of what follows */
	const uint64_t left = bytes - mine - 12, held = b2l_reflection_number(at + 8, 4);
	/* (the table itself begins at the next 16 bytes of the file) */
	const uint64_t skip = -(section + mine + 12) & 15;
	if (memcmp(at + 4, "RBUF", 4) != 0 || held > left || held < skip + 8 || memcmp(at + 12 + skip + 4, "AIRR", 4) != 0) {
		return none;
	}
	return (struct b2l_reflection){ at + 12 + skip, (size_t)(held - skip) };
}

/* Where a field of a FlatBuffer's table is; 0: not there. `*good' is false once something points outside. */
static inline size_t
b2l_reflection_at(const uint8_t *b, size_t n, size_t table, unsigned field, bool *good)
{
	if (!*good || table > n - 4) {
		*good = false;
		return 0;
	}
	const int64_t vtable = (int64_t)table - (int32_t)b2l_reflection_number(b + table, 4);
	if (vtable < 0 || vtable > (int64_t)n - 4) {
		*good = false;
		return 0;
	}
	const size_t length = (size_t)b2l_reflection_number(b + vtable, 2), slot = 4 + 2 * (size_t)field;
	if ((size_t)vtable + length > n) {
		*good = false;
		return 0;
	}
	const size_t offset = slot + 2 <= length ? (size_t)b2l_reflection_number(b + vtable + slot, 2) : 0;
	if (offset != 0 && table + offset > n - 4) {
		*good = false;
		return 0;
	}
	return offset != 0 ? table + offset : 0;
}

/* What an offset in the table points to. */
static inline size_t
b2l_reflection_to(const uint8_t *b, size_t n, size_t at, bool *good)
{
	const size_t to = *good && at != 0 ? at + (size_t)b2l_reflection_number(b + at, 4) : 0;

	*good = *good && at != 0 && to <= n - 4;
	return *good ? to : 0;
}

/*
 * The table without the arguments whose bit is set (of `count', in the order of the function's metadata, which is this one's too).
 * The nodes stay; the function's list of them gets shorter. False, and nothing changed, when it is not a table with that many.
 */
static inline bool
b2l_reflection_without(uint8_t *b, size_t n, const uint32_t *off, uint32_t count)
{
	bool good = n >= 8 && n <= UINT32_MAX;
	const size_t root = good ? (size_t)b2l_reflection_number(b, 4) : 0;
	/* the root's field 1: the nodes; the first is the function; its field 1: what it is; that one's field 2: the arguments */
	const size_t nodes = b2l_reflection_to(b, n, b2l_reflection_at(b, n, root, 1, &good), &good);
	const size_t function = b2l_reflection_to(b, n, good && nodes <= n - 8 ? nodes + 4 : 0, &good);
	const size_t entry = b2l_reflection_to(b, n, b2l_reflection_at(b, n, function, 1, &good), &good);
	const size_t arguments = b2l_reflection_to(b, n, b2l_reflection_at(b, n, entry, 2, &good), &good);
	uint32_t kept = 0;

	if (!good || b2l_reflection_number(b + arguments, 4) != count || count > (n - arguments - 4) / 4) {
		return false;
	}
	for (uint32_t i = 0; i < count; i++) {
		if ((off[i / 32] >> (i % 32) & 1) == 0) {
			memmove(b + arguments + 4 + 4 * (size_t)kept++, b + arguments + 4 + 4 * (size_t)i, 4);
		}
	}
	for (unsigned i = 0; i < 4; i++) {
		b[arguments + i] = (uint8_t)(kept >> (8 * i));
	}
	return true;
}

/*
 * What Metal.framework wants before a table (its _MTLNewReflectionBlock): a mark, then where four things are and how long: an old
 * kind of table, the table, the table when a device is emulated, and what the GPU's own compiler plug-in has to add. The table is
 * told twice, as Metal tells it; the others are not there. Without this the table would be read as the plug-in's too.
 */
#define B2L_REFLECTION_HEAD     80u

static inline void
b2l_reflection_head(uint8_t head[B2L_REFLECTION_HEAD], size_t length)
{
	static const uint8_t mark[16] = { 0x10, 0xc7, 0x13, 0xef, 0x08, 0, 0, 0, 0x12, 0xb1, 0x34, 0x01, 0, 0, 0, 0 };

	memset(head, 0, B2L_REFLECTION_HEAD);
	memcpy(head, mark, sizeof(mark));
	for (unsigned at = 0x20; at <= 0x30; at += 0x10) {
		head[at] = B2L_REFLECTION_HEAD;
		for (unsigned i = 0; i < 8; i++) {
			head[at + 8 + i] = (uint8_t)((uint64_t)length >> (8 * i));
		}
	}
}

#endif
