/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Round 148: which job starts the same program for ever. In boot 156 launchd started seputil every ten seconds from
 * the seventh minute on, and the log had its name only: the same program belongs to several jobs, and a job is told to
 * stay off by its label. launchd gives the label to what it starts (XPC_SERVICE_NAME, beside the arguments).
 *   B2L RESPAWN: PATH: started N times in S s; label L; arguments ...
 * told at the fifth start and at each doubling, when they come thirty seconds apart or less. Pure: the clock and the
 * strings are given.
 */
#ifndef B2L_RESPAWN_H
#define B2L_RESPAWN_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#define B2L_RESPAWN_PROGRAMS    64u
#define B2L_RESPAWN_FIRST       5u
#define B2L_RESPAWN_EACH_S      30u
#define B2L_RESPAWN_TOLD        24u

struct b2l_respawn {
	struct { uint32_t name, since, last, count, tell; } of[B2L_RESPAWN_PROGRAMS];
	uint32_t told;
};

static uint32_t
b2l_respawn_name(const char *path)
{
	uint32_t h = 2166136261u;
	for (; *path != '\0'; path++) {
		h = (h ^ (uint8_t)*path) * 16777619u;
	}
	return h != 0 ? h : 1;
}

/* PATH starts at second NOW. How many times it has started in *SPAN seconds when that is worth a line, or 0. */
static uint32_t
b2l_respawn_started(struct b2l_respawn *r, const char *path, uint32_t now, uint32_t *span)
{
	const uint32_t name = b2l_respawn_name(path);
	unsigned at = 0;
	for (unsigned i = 0; i < B2L_RESPAWN_PROGRAMS; i++) {
		if (r->of[i].name == name) {
			at = i;
			break;
		}
		if (r->of[i].last < r->of[at].last) {
			at = i;                         /* the one not seen for longest makes room */
		}
	}
	if (r->of[at].name != name || now - r->of[at].last > B2L_RESPAWN_EACH_S) {
		r->of[at].name = name;
		r->of[at].since = now;
		r->of[at].count = 0;
		r->of[at].tell = B2L_RESPAWN_FIRST;
	}
	r->of[at].last = now;
	if (++r->of[at].count < r->of[at].tell || r->told == B2L_RESPAWN_TOLD) {
		return 0;
	}
	r->of[at].tell *= 2;
	r->told++;
	*span = now - r->of[at].since;
	return r->of[at].count;
}

/* The value of KEY ("NAME=") among the strings of [FROM, END), each with its 0; NULL without it. */
static const char *
b2l_respawn_value(const char *from, const char *end, const char *key)
{
	const size_t len = strlen(key);
	while (from < end) {
		const size_t left = (size_t)(end - from), n = strnlen(from, left);
		if (n == left) {
			return NULL;
		}
		if (n >= len && memcmp(from, key, len) == 0) {
			return from + len;
		}
		from += n + 1;
	}
	return NULL;
}

/* The strings of [FROM, END) but the first (the program's own name), with a space before each, cut to SIZE. */
static void
b2l_respawn_arguments(const char *from, const char *end, char *out, size_t size)
{
	size_t used = 0;
	for (unsigned k = 0; from < end; k++) {
		const size_t left = (size_t)(end - from), n = strnlen(from, left);
		if (n == left) {
			break;
		}
		for (size_t i = 0; k != 0 && i <= n && used + 1 < size; i++) {
			out[used++] = i == 0 ? ' ' : from[i - 1];
		}
		from += n + 1;
	}
	out[used] = '\0';
}
#endif
