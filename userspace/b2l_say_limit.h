/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Which messages are worth another line in the kernel's log.
 *
 * Boot 123: a texture format that was refused, and asked for again without
 * end, made 325,000 lines. They pushed everything else out of the log, and each
 * one was a call into the kernel. A message is now said 16 times, then when its
 * count is a power of two. Two messages are the same when only their numbers
 * and addresses differ.
 */
#ifndef B2L_SAY_LIMIT_H
#define B2L_SAY_LIMIT_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_SAID_SLOTS 128u             /* a power of two */
#define B2L_SAID_ALWAYS 16u

struct b2l_said {
	uint32_t hash[B2L_SAID_SLOTS];  /* 0: free */
	uint32_t count[B2L_SAID_SLOTS];
};

static inline bool
b2l_said_hex(char c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static inline uint32_t
b2l_said_hash(const char *text)
{
	uint32_t h = 2166136261u;
	for (const char *p = text; *p != 0; p++) {
		if (p[0] == '0' && p[1] == 'x') {
			for (p += 2; b2l_said_hex(*p); p++) {
			}
			p--;
			continue;
		}
		if (*p >= '0' && *p <= '9') {
			continue;
		}
		h = (h ^ (uint8_t)*p) * 16777619u;
	}
	return h != 0 ? h : 1;
}

/* How many times this message has been asked for now, or 0 when it is not to be
 * said. Not locked: the caller is. A full table says everything. */
static inline uint32_t
b2l_said(struct b2l_said *s, const char *text)
{
	const uint32_t hash = b2l_said_hash(text);
	for (uint32_t i = 0; i < B2L_SAID_SLOTS; i++) {
		const uint32_t at = (hash + i) & (B2L_SAID_SLOTS - 1);
		if (s->hash[at] == 0) {
			s->hash[at] = hash;
		}
		if (s->hash[at] == hash) {
			const uint32_t n = s->count[at] == UINT32_MAX ? UINT32_MAX : ++s->count[at];
			return n <= B2L_SAID_ALWAYS || (n & (n - 1)) == 0 ? n : 0;
		}
	}
	return 1;
}

#endif
