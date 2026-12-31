/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 177: userspace/b2l_video_facts.h (tests/test_video_facts.py): a film's pictures a second out of their times, and
 * what an HEVC stream says of its light. */
#include <stdio.h>
#include <stdlib.h>
#include "b2l_video_facts.h"
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); exit(1); } } while (0)

/* `count` pictures of `fps`, decoded in the order of `order` (a group of `n`), asked for every `each` microseconds; what it says last */
static uint64_t clock_us = 5000000;
static uint32_t
play(struct video_pace *p, double fps, const int *order, int n, int count, uint64_t each, int64_t from)
{
	uint32_t got = 0;
	for (int i = 0; i < count; i++) {
		clock_us += each;
		got = video_pace_next(p, true, from + (int64_t)((i / n * n + order[i % n]) * 1000000.0 / fps), clock_us);
	}
	return got;
}

static size_t
unit_of(uint8_t *out, const uint8_t *raw, size_t n, int kind)
{
	size_t at = 0, zeros = 0;
	out[at++] = (uint8_t)(kind << 1); out[at++] = 1;
	for (size_t i = 0; i < n; i++) {
		if (zeros >= 2 && raw[i] <= 3) { out[at++] = 3; zeros = 0; }
		zeros = raw[i] == 0 ? zeros + 1 : 0;
		out[at++] = raw[i];
	}
	return at;
}

int
main(void)
{
	static const int straight[] = { 0 }, pyramid[] = { 0, 8, 4, 2, 1, 3, 6, 5, 7 };
	static const struct { double fps; uint32_t want; } films[] = { { 23.976, 25 }, { 24, 25 }, { 25, 25 }, { 29.97, 30 }, { 30, 30 }, { 50, 50 }, { 59.94, 60 },
		{ 60, 60 }, { 120, 120 }, { 240, 240 }, { 15, 25 }, { 48, 50 }, { 90, 120 } };
	struct video_pace p;

	for (unsigned i = 0; i < sizeof(films) / sizeof(films[0]); i++) {
		const uint64_t each = (uint64_t)(1000000 / films[i].fps);
		memset(&p, 0, sizeof(p)); CHECK(play(&p, films[i].fps, straight, 1, 7, each, 0) == 0);         /* not known at once */
		memset(&p, 0, sizeof(p)); CHECK(play(&p, films[i].fps, straight, 1, 200, each, 0) == films[i].want);
		memset(&p, 0, sizeof(p)); CHECK(play(&p, films[i].fps, pyramid, 9, 200, each, 90000000) == films[i].want);
	}
	/* a player's first pictures come all at once: more for a moment, and the film's own again after it; a seek changes nothing */
	memset(&p, 0, sizeof(p));
	CHECK(play(&p, 30, pyramid, 9, 40, 2000, 0) == 240 && play(&p, 30, pyramid, 9, 80, 33333, 2000000) == 30);
	CHECK(play(&p, 30, pyramid, 9, 9, 33333, 700000000) == 30 && play(&p, 30, pyramid, 9, 90, 33333, 500000000) == 30);
	/* uneven asking, a third quicker for a while: the film's own; twice as quick (a film at twice its speed): that */
	CHECK(play(&p, 30, straight, 1, 100, 25000, 900000000) == 30 && play(&p, 30, straight, 1, 100, 16667, 990000000) == 60);
	/* asked for at half its speed: the film's own all the same */
	memset(&p, 0, sizeof(p)); CHECK(play(&p, 30, pyramid, 9, 200, 66666, 0) == 30);
	/* for one picture's sake it never goes down, and it does not go up and down */
	memset(&p, 0, sizeof(p)); (void)play(&p, 60, straight, 1, 100, 16667, 0);
	uint32_t changes = 0, last = p.fps;
	for (int i = 0; i < 40; i++) { (void)play(&p, i & 1 ? 60 : 30, straight, 1, 10, i & 1 ? 16667 : 33333, i * 10000000ll); changes += p.fps != last; last = p.fps; }
	CHECK(changes == 0 && last == 60);
	/* no times: by the asking; and two pictures of one time, or a millisecond apart, are no 1000 a second */
	memset(&p, 0, sizeof(p));
	for (int i = 0; i < 60; i++) { clock_us += 40000; last = video_pace_next(&p, false, 0, clock_us); }
	CHECK(last == 25);
	memset(&p, 0, sizeof(p));
	for (int i = 0; i < 100; i++) { clock_us += 20000; last = video_pace_next(&p, true, (i / 2) * 40000 + (i & 1) * 1000, clock_us); }
	CHECK(last == 50 || last == 30 || last == 25);

	/* the messages: an HDR10 film's three, with zeros that need the bytes put in, one message it does not know, and a long one */
	uint8_t raw[1000], unit[1500];
	struct video_light l;
	size_t n = 0;
	static const uint8_t mastering[24] = { 0x33, 0xC2, 0x86, 0xC4, 0x1D, 0x4C, 0x0B, 0xB8, 0x84, 0xD0, 0x3E, 0x80, 0x3D, 0x13, 0x40, 0x42, 0x00, 0x98, 0x96, 0x80, 0x00, 0x00, 0x00, 0x01 },
	    content[4] = { 0x03, 0xE8, 0x00, 0x00 }, ambient[8] = { 0x00, 0x00, 0x00, 0x02, 0x3D, 0x13, 0x40, 0x42 };
	raw[n++] = 137; raw[n++] = 24; memcpy(raw + n, mastering, 24); n += 24;
	raw[n++] = 5; raw[n++] = 3; raw[n++] = 1; raw[n++] = 2; raw[n++] = 3;
	raw[n++] = 144; raw[n++] = 4; memcpy(raw + n, content, 4); n += 4;
	raw[n++] = 148; raw[n++] = 8; memcpy(raw + n, ambient, 8); n += 8;
	raw[n++] = 0x80;
	memset(&l, 0, sizeof(l));
	size_t bytes = unit_of(unit, raw, n, 39);
	CHECK(bytes > n + 2 && video_light_read(&l, unit, bytes) == 7 && l.has == 7);
	CHECK(!memcmp(l.mastering, mastering, 24) && !memcmp(l.content, content, 4) && !memcmp(l.ambient, ambient, 8));
	/* a suffix message, a slice: not looked at; any cut of it, any byte of it changed: nothing read past its end (the sanitizer's) */
	memset(&l, 0, sizeof(l));
	bytes = unit_of(unit, raw, n, 40); CHECK(video_light_read(&l, unit, bytes) == 0);
	bytes = unit_of(unit, raw, n, 39);
	for (size_t cut = 0; cut <= bytes; cut++) {
		uint8_t *exact = malloc(cut + 1);
		memcpy(exact, unit, cut);
		memset(&l, 0, sizeof(l));
		const uint32_t found = video_light_read(&l, exact, cut);
		CHECK(cut < 28 ? found == 0 : (found & 1) || cut < 31);
		for (size_t i = 2; i < cut; i++) { const uint8_t was = exact[i]; exact[i] = 0xFF; (void)video_light_read(&l, exact, cut); exact[i] = 0; (void)video_light_read(&l, exact, cut); exact[i] = was; }
		free(exact);
	}
	/* a message of another length is not one of ours */
	raw[0] = 144; raw[1] = 6; memset(raw + 2, 9, 6); raw[8] = 0x80;
	memset(&l, 0, sizeof(l)); CHECK(video_light_read(&l, unit, unit_of(unit, raw, 9, 39)) == 0 && l.has == 0);
	/* behind one of 300 bytes, which is more than is looked at: not found, and no fault; behind one of 150: found */
	for (int big = 150; big <= 300; big += 150) {
		n = 0; raw[n++] = 4; if (big > 254) { raw[n++] = 255; } raw[n++] = (uint8_t)(big > 254 ? big - 255 : big);
		memset(raw + n, 7, (size_t)big); n += (size_t)big; raw[n++] = 144; raw[n++] = 4; memcpy(raw + n, content, 4); n += 4; raw[n++] = 0x80;
		memset(&l, 0, sizeof(l)); CHECK(video_light_read(&l, unit, unit_of(unit, raw, n, 39)) == (big == 150 ? 2u : 0u));
	}
	printf("a film's pace and its light: all right\n");
	return 0;
}
