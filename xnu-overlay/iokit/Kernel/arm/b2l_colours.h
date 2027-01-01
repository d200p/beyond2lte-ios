/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * Night Shift, True Tone, the colour filters and "reduce white point" (round 171): one 3x3 matrix in linear light, applied by the
 * display controller to what it reads, for nothing.
 *
 * iOS's window server gives the matrix to the display (IOMobileFramebufferSetMatrix, method 55; for the filters of the accessibility
 * settings method 69) and draws nothing itself. This port refused both, so the switches were there and nothing changed: in 172 boots of
 * 172 the log has the refusal. The controller has a block for it behind each channel that fetches a picture; channel 0, ours, has it at
 * 0x191C1000: a curve that makes the light of a value, the matrix, a curve back.
 *
 *   +0x000 what of it is on: 1 all, 0x20 and 0x80 the two curves, 0x40 the matrix; 0: the picture as it comes
 *   +0x004 64 places of the first curve, two a word, in 1/256 of a value; +0x084 the light there, 16384 the most
 *   +0x184 the matrix, nine numbers of 16 bits with a sign, two a word, 0x4000 one, row by row (red, green, blue that come out)
 *   +0x198 30 places of the second curve and the values there, two a word, in 1/4096
 *   +0x210 0x100: no mapping of brighter pictures
 * and bit 11 of the channel's own first register (0x19021000) says which of its two blocks is asked. What is written counts from the
 * controller's next refresh on, with everything else that waits for it.
 *
 * The curves are sRGB's, worked out from its formula; the block makes ten bits of eight by repeating the upper two and lets the lower
 * four of twelve fall away behind the second curve, so four are added there: every one of the 256 values then comes back as itself
 * (tests/test_colours.py goes through them). Registers and their meaning: Samsung's published driver (GPL: facts only).
 *
 * Round 179: a part of the light is asked for beside the matrices, and that was still refused. "Reduce White Point" is that and nothing
 * else (24B156, the accessibility bundle of backboardd, 0x22cdf5b08): the matrix it hands over is the one as it comes, and how far to
 * go is a number of its own, method 68's third setting, in 65536ths: 0.05 + 0.95 x (1 - what the slider says). Method 50 has the same
 * number for the whole display; each of the 1417 in our logs was 1. Both are one factor on the matrix.
 *
 * Nothing but C's own types here.
 */
#ifndef B2L_COLOURS_H
#define B2L_COLOURS_H

#include <stdbool.h>
#include <stdint.h>

#define B2L_CM_BASE             0x191C1000ull
#define B2L_CM_CHANNEL_BASE     0x19021000ull   /* bit 11: the block at B2L_CM_BASE is the one asked */
#define B2L_CM_CHANNEL_PICK     (1u << 11)
#define B2L_CM_ON               0x000
#define B2L_CM_ON_ALL           0xe1u
#define B2L_CM_LIGHT            0x004
#define B2L_CM_MATRIX           0x184
#define B2L_CM_VALUE            0x198
#define B2L_CM_BRIGHTER         0x210
#define B2L_CM_BRIGHTER_NOT     0x100u
#define B2L_CM_ONE              0x4000

/* iOS's numbers: 32 bits behind the point */
#define B2L_COLOUR_ONE          (1ll << 32)
#define B2L_COLOUR_BYTES        72u             /* method 55: nine of them */
#define B2L_COLOUR_WHERE        9u              /* and where in its own hardware: the one place it uses */
#define B2L_COLOUR_SWAP_BYTES   136u            /* method 69: none (1 byte), three to add before, nine, three to add behind, where, 0 */
#define B2L_COLOUR_PART         3u              /* method 68: which of its settings is the part of the light */
#define B2L_COLOUR_ALL          65536u          /* of the light: all of it */
#define B2L_COLOUR_LEAST        3276u           /* iOS's own least, 0.05: below it nobody finds the switch again */

static const uint16_t b2l_cm_light_at[64] = {
	8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 20, 22, 24, 26, 28,
	32, 34, 35, 36, 37, 38, 40, 44, 46, 48, 49, 50, 52, 54, 56, 60,
	64, 68, 72, 76, 80, 84, 88, 92, 96, 100, 104, 108, 112, 116, 120, 128,
	136, 144, 152, 160, 168, 176, 184, 192, 200, 208, 216, 224, 232, 240, 248, 256,
};
static const uint16_t b2l_cm_light[64] = {
	40, 45, 50, 55, 60, 66, 72, 78, 85, 91, 99, 114, 131, 149, 168, 189,
	235, 261, 274, 288, 302, 316, 346, 410, 445, 482, 500, 520, 560, 601, 644, 736,
	835, 942, 1055, 1177, 1306, 1444, 1589, 1743, 1905, 2075, 2254, 2442, 2638, 2843, 3058, 3514,
	4008, 4540, 5111, 5722, 6374, 7067, 7802, 8580, 9401, 10266, 11176, 12132, 13134, 14182, 15277, 16420,
};
static const uint16_t b2l_cm_value_at[30] = {
	1, 2, 4, 8, 16, 24, 32, 48, 64, 96, 128, 136, 144, 160, 192, 256,
	320, 384, 512, 640, 768, 896, 1024, 1152, 1280, 1536, 2048, 2560, 3072, 4096,
};
static const uint16_t b2l_cm_value[30] = {
	17, 30, 56, 107, 207, 286, 351, 456, 543, 683, 798, 824, 850, 898, 986, 1140,
	1272, 1390, 1596, 1773, 1930, 2073, 2204, 2326, 2440, 2650, 3016, 3327, 3608, 4096,
};

/* What iOS asked for: the light's own colour (Night Shift, True Tone), and what somebody needs to see (accessibility). */
struct b2l_colours {
	int64_t light[9], need[9];
	bool    has_light, has_need;    /* not "as it comes" */
	uint32_t light_less, need_less; /* how much of the light is kept back, in 65536ths: 0, all of it is shown */
};

/* Something is asked for that the picture has not by itself */
static inline bool
b2l_colours_any(const struct b2l_colours *c)
{
	return c->has_light || c->has_need || c->light_less != 0 || c->need_less != 0;
}

/* A part of the light as iOS says it. False: more than all of it, or so little that the screen could not be read. */
static inline bool
b2l_colour_part(uint64_t part, uint32_t *less)
{
	if (part > B2L_COLOUR_ALL || part < B2L_COLOUR_LEAST) {
		return false;
	}
	*less = B2L_COLOUR_ALL - (uint32_t)part;
	return true;
}

/* 1: nothing to do. Only numbers a screen can mean: between -8 and 8. */
static inline bool
b2l_colour_sane(const int64_t m[9])
{
	for (unsigned i = 0; i < 9; i++) {
		if (m[i] > 8 * B2L_COLOUR_ONE || m[i] < -8 * B2L_COLOUR_ONE) {
			return false;
		}
	}
	return true;
}

static inline bool
b2l_colour_same(const int64_t m[9])
{
	for (unsigned i = 0; i < 9; i++) {
		const int64_t off = m[i] - (i % 4 == 0 ? B2L_COLOUR_ONE : 0);
		if (off > B2L_COLOUR_ONE / 16384 || off < -(B2L_COLOUR_ONE / 16384)) {
			return false;
		}
	}
	return true;
}

/* Method 69's record. False: it is not one that this block can do (something added, numbers without sense). `m' all as it comes when
 * the record takes the matrix away. */
static inline bool
b2l_colour_swap(const uint8_t in[B2L_COLOUR_SWAP_BYTES], int64_t m[9])
{
	int64_t words[15];

	for (unsigned i = 0; i < 15; i++) {
		uint64_t v = 0;
		for (unsigned b = 0; b < 8; b++) {
			v |= (uint64_t)in[8 + 8 * i + b] << (8 * b);
		}
		words[i] = (int64_t)v;
	}
	for (unsigned i = 0; i < 9; i++) {
		m[i] = (in[0] & 1) ? (i % 4 == 0 ? B2L_COLOUR_ONE : 0) : words[3 + i];
	}
	if (in[0] & 1) {
		return true;
	}
	for (unsigned i = 0; i < 3; i++) {
		if (words[i] / (B2L_COLOUR_ONE / 1024) != 0 || words[12 + i] / (B2L_COLOUR_ONE / 1024) != 0) {
			return false;
		}
	}
	return b2l_colour_sane(m);
}

/* The two as one, the need first (it speaks of the picture; the light of the room is the last thing that happens to it), as the block
 * wants it. */
static inline void
b2l_colour_words(const struct b2l_colours *c, uint32_t out[5])
{
	uint16_t n[10] = { 0 };

	for (unsigned r = 0; r < 3; r++) {
		for (unsigned k = 0; k < 3; k++) {
			int64_t v = 0;          /* 28 bits behind the point: both factors with 14 */
			for (unsigned i = 0; i < 3; i++) {
				const int64_t a = c->has_light ? c->light[3 * r + i] : i == r ? B2L_COLOUR_ONE : 0;
				const int64_t b = c->has_need ? c->need[3 * i + k] : i == k ? B2L_COLOUR_ONE : 0;
				v += (a >> 14) * (b >> 14) / 256;
			}
			v = v * (int64_t)(B2L_COLOUR_ALL - c->need_less) / B2L_COLOUR_ALL;
			v = v * (int64_t)(B2L_COLOUR_ALL - c->light_less) / B2L_COLOUR_ALL;
			v = (v + (1 << 13)) >> 14;
			n[3 * r + k] = (uint16_t)(int16_t)(v > 0x7fff ? 0x7fff : v < -0x8000 ? -0x8000 : v);
		}
	}
	for (unsigned i = 0; i < 5; i++) {
		out[i] = n[2 * i] | (uint32_t)n[2 * i + 1] << 16;
	}
}

struct b2l_cm_io {
	void    *owner;
	uint32_t (*get)(void *owner, bool channel, uint32_t at);
	void    (*put)(void *owner, bool channel, uint32_t at, uint32_t value);
};

/*
 * The block as `c' wants it; the caller then has the controller take it. The curves are written when they are not there (the first time,
 * and after the controller lost its supply), with the block off. 1: something was written, 0: it is so already, -1: it does not take it.
 */
static inline int
b2l_colours_put(const struct b2l_colours *c, const struct b2l_cm_io *io)
{
	const uint32_t want = b2l_colours_any(c) ? B2L_CM_ON_ALL : 0, on = io->get(io->owner, false, B2L_CM_ON);
	const uint32_t last = b2l_cm_value[28] | (uint32_t)b2l_cm_value[29] << 16;
	uint32_t m[5];
	bool wrote = false;

	if (on == UINT32_MAX) {
		return -1;
	}
	if (!want) {
		if (on == 0) {
			return 0;
		}
		io->put(io->owner, false, B2L_CM_ON, 0);
		return 1;
	}
	if (io->get(io->owner, false, B2L_CM_VALUE + 4 * 29) != last || io->get(io->owner, false, B2L_CM_BRIGHTER) != B2L_CM_BRIGHTER_NOT) {
		io->put(io->owner, false, B2L_CM_ON, 0);
		io->put(io->owner, false, B2L_CM_BRIGHTER, B2L_CM_BRIGHTER_NOT);
		for (unsigned i = 0; i < 32; i++) {
			io->put(io->owner, false, B2L_CM_LIGHT + 4 * i, b2l_cm_light_at[2 * i] | (uint32_t)b2l_cm_light_at[2 * i + 1] << 16);
		}
		for (unsigned i = 0; i < 64; i++) {
			io->put(io->owner, false, B2L_CM_LIGHT + 0x80 + 4 * i, b2l_cm_light[i]);
		}
		for (unsigned i = 0; i < 15; i++) {
			io->put(io->owner, false, B2L_CM_VALUE + 4 * i, b2l_cm_value_at[2 * i] | (uint32_t)b2l_cm_value_at[2 * i + 1] << 16);
			io->put(io->owner, false, B2L_CM_VALUE + 60 + 4 * i, b2l_cm_value[2 * i] | (uint32_t)b2l_cm_value[2 * i + 1] << 16);
		}
		if (io->get(io->owner, false, B2L_CM_VALUE + 4 * 29) != last) {
			return -1;              /* nobody there: the picture stays as it comes */
		}
		wrote = true;
	}
	b2l_colour_words(c, m);
	for (unsigned i = 0; i < 5; i++) {
		if (io->get(io->owner, false, B2L_CM_MATRIX + 4 * i) != m[i]) {
			io->put(io->owner, false, B2L_CM_MATRIX + 4 * i, m[i]);
			wrote = true;
		}
	}
	const uint32_t channel = io->get(io->owner, true, 0);
	if (!(channel & B2L_CM_CHANNEL_PICK)) {
		io->put(io->owner, true, 0, channel | B2L_CM_CHANNEL_PICK);
		wrote = true;
	}
	if (io->get(io->owner, false, B2L_CM_ON) != want) {
		io->put(io->owner, false, B2L_CM_ON, want);
		wrote = true;
	}
	return wrote;
}

#endif /* B2L_COLOURS_H */
