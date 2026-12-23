/* SPDX-License-Identifier: MIT-0 */
/*
 * What a microphone's samples say of it, in a few numbers and one word, without keeping a sample: for the kernel's
 * "B2L MIC:" lines (B2LMic.h). Whole numbers only, no kernel headers; tests/test_mic.py runs it.
 *
 * From Scion-Project/scion-kernel (drivers/audio/hakios.mic_level.h at c6d7c0fd5, MIT-0), MODIFIED on 23 December 2026:
 * it compiles as C++ too, and the lines are shorter. The rule is theirs: a digital microphone's own noise is about one
 * step of a 16-bit sample, and rounded Gaussian noise of a given RMS has a known share of samples that are exactly 0
 * (0.399 / RMS). So a live microphone in a silent room ("floor") is told apart from a path that gives nothing, from one
 * that lost bits, and from a stuck one. On a Galaxy S9, the same codec and the same kind of microphone, a silent room
 * read RMS 2.2, peak 9, 18 % zeroes; the codec's own tone through the same path read RMS 23170.
 */
#ifndef B2L_MIC_LEVEL_H
#define B2L_MIC_LEVEL_H
#include <stdbool.h>
#include <stdint.h>

#define B2L_MIC_FLOOR_RMS       8       /* under this, of 32768: no sound to speak of */
#define B2L_MIC_FULL            32760   /* a sample this far out counts as clipped */

struct b2l_mic_level {
	uint64_t frames, squares, diffs;
	uint64_t zeroes, clipped;
	uint32_t peak;
	int32_t last;
};

static inline void
b2l_mic_level_add(struct b2l_mic_level *l, int32_t v)
{
	const uint32_t a = (uint32_t)(v < 0 ? -v : v);

	if (l->frames != 0) {
		const int64_t d = (int64_t)v - l->last;
		l->diffs += (uint64_t)(d * d);
	}
	l->frames++;
	l->squares += (uint64_t)((int64_t)v * v);
	l->zeroes += v == 0;
	l->clipped += a >= B2L_MIC_FULL;
	l->peak = a > l->peak ? a : l->peak;
	l->last = v;
}

static inline uint32_t
b2l_mic_isqrt(uint64_t v)
{
	uint64_t r = 0, bit = 1ull << 62;

	while (bit > v) {
		bit >>= 2;
	}
	while (bit != 0) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return (uint32_t)r;
}

/* the RMS in tenths (of 32768.0) */
static inline uint32_t
b2l_mic_rms10(const struct b2l_mic_level *l)
{
	return l->frames != 0 ? b2l_mic_isqrt(l->squares * 100 / l->frames) : 0;
}

/* samples that are exactly 0, of 1000 */
static inline uint32_t
b2l_mic_zeroes(const struct b2l_mic_level *l)
{
	return l->frames != 0 ? (uint32_t)(l->zeroes * 1000 / l->frames) : 0;
}

/* the same for Gaussian noise of this RMS (in tenths): the bell's height at 0, less its bend across one step */
static inline uint32_t
b2l_mic_noise_zeroes(uint32_t rms10)
{
	uint32_t flat;

	if (rms10 < 3) {
		return 1000;
	}
	flat = 3989 / rms10;
	flat -= flat * 100 / (24 * rms10 * rms10);
	return flat > 1000 ? 1000 : flat;
}

/* one word for it */
static inline const char *
b2l_mic_verdict(const struct b2l_mic_level *l)
{
	const uint32_t rms10 = b2l_mic_rms10(l), zeroes = b2l_mic_zeroes(l), noise = b2l_mic_noise_zeroes(rms10);

	if (l->frames == 0) {
		return "NOTHING came";
	}
	if (l->peak == 0) {
		return "ZEROES only: the path gives nothing";
	}
	if (l->clipped * 1000 > l->frames) {
		return "CLIPS: the gain is too high";
	}
	if (rms10 >= B2L_MIC_FLOOR_RMS * 10) {
		return "sound";
	}
	/* noise-like: about the zeroes noise of this RMS has, a peak 3 to 8 times the RMS, not all at the bottom of the band */
	if (rms10 >= 5 && zeroes * 100 >= noise * 65 && zeroes * 100 <= noise * 135 && l->peak * 10 >= 3 * rms10 &&
	    l->peak * 10 <= 8 * rms10 && l->diffs * 1000 / l->squares >= 200) {
		return "floor: a live microphone in a silent room";
	}
	return "FAINT and not noise: a hum, an idle pattern or a stuck bit";
}
#endif
