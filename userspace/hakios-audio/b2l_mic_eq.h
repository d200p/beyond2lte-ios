/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * The S10's microphones made to sound like the ones iOS expects. Round 148.
 *
 * iOS's chain for the built-in microphones begins with a filter for each ('built_in_mic_hardware' in the product's
 * tunings), which takes back what the iPhone's own case does to the sound: behind their small holes its microphones are
 * far too loud between 6 and 12 kHz. This phone's are not, and the same filter took from the bottom one 3.6 dB at 4 kHz,
 * 8.6 at 6 and 15 at 8: every recording as if through a cloth (boots before this one; the numbers are what the file on the
 * phone gives). So each channel gets that filter's contrary first, and iOS's then leaves the S10's microphone as it is. The
 * few chains that do without that filter (the assistant's) get what an iPhone would give them too.
 *
 * Nothing of Apple's is in here: the plug-in reads the filter where iOS does, on the phone, and the contrary is worked out
 * from it. A filter's own all-pole model, by Levinson's recursion on its autocorrelation, has a denominator that is the
 * contrary wanted: a short filter that is always stable, whatever was read. 32 taps come within 0.3 dB of it from 0 to 22 kHz.
 *
 * No system header here but the usual ones: tests/test_mic_eq.py runs it.
 */
#ifndef B2L_MIC_EQ_H
#define B2L_MIC_EQ_H
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define B2L_MIC_EQ_TAPS         32u
#define B2L_MIC_EQ_READ_MOST    256u    /* taps of a filter that is read; the phone's have 15 */
#define B2L_MIC_EQ_CHANNELS     4u      /* iOS's: bottom, back, front, the second bottom one */
#define B2L_MIC_EQ_MICS         2u      /* ours: the bottom one, the top one */
#define B2L_MIC_EQ_FRAMES       512u    /* in one go */

/* Whose microphone stands for each of the iPhone's: its back and front ones are both at the top of the phone */
static const uint8_t b2l_mic_eq_from[B2L_MIC_EQ_CHANNELS] = { 0, 1, 1, 0 };

struct b2l_mic_eq {
	float taps[B2L_MIC_EQ_CHANNELS][B2L_MIC_EQ_TAPS];
	float line[B2L_MIC_EQ_MICS][B2L_MIC_EQ_TAPS - 1 + B2L_MIC_EQ_FRAMES];   /* what came before, then what comes */
	uint64_t clipped;
};

/* nothing changed: what every channel starts with, and keeps when its filter cannot be read */
static void
b2l_mic_eq_flat(struct b2l_mic_eq *q)
{
	memset(q, 0, sizeof(*q));
	for (unsigned c = 0; c < B2L_MIC_EQ_CHANNELS; c++) {
		q->taps[c][0] = 1;
	}
}

/* a new recording begins: nothing of the last one */
static void
b2l_mic_eq_begin(struct b2l_mic_eq *q)
{
	memset(q->line, 0, sizeof(q->line));
	q->clipped = 0;
}

/* The contrary of the filter h of n taps. False, and out untouched, when h is none that makes sense for a microphone. */
static bool
b2l_mic_eq_contrary(const float *h, size_t n, float out[B2L_MIC_EQ_TAPS])
{
	double r[B2L_MIC_EQ_TAPS], a[B2L_MIC_EQ_TAPS] = { 1 }, sum = 0, most = 0;

	if (n < 1 || n > B2L_MIC_EQ_READ_MOST) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		if (!isfinite(h[i]) || fabsf(h[i]) > 8) {
			return false;
		}
		sum += h[i];
	}
	if (fabs(sum) < 0.5 || fabs(sum) > 2) {         /* it leaves the low notes about as they are, or it is another thing */
		return false;
	}
	for (size_t k = 0; k < B2L_MIC_EQ_TAPS; k++) {
		r[k] = 0;
		for (size_t i = 0; i + k < n; i++) {
			r[k] += (double)h[i] * h[i + k];
		}
	}
	r[0] *= 1.003;                                  /* a hole deeper than some 25 dB is not filled up to the brim */
	double left = r[0];
	for (size_t m = 1; m < B2L_MIC_EQ_TAPS; m++) {
		double k = 0, b[B2L_MIC_EQ_TAPS];

		for (size_t i = 0; i < m; i++) {
			k -= a[i] * r[m - i];
		}
		k /= left;
		memcpy(b, a, sizeof(b));
		for (size_t i = 1; i <= m; i++) {
			a[i] = b[i] + k * b[m - i];
		}
		left *= 1 - k * k;
		if (!(left > 0)) {
			return false;
		}
	}
	for (size_t i = 0; i < B2L_MIC_EQ_TAPS; i++) {
		a[i] /= sqrt(left);
		most += fabs(a[i]);
	}
	if (!(most < 64)) {
		return false;
	}
	for (size_t i = 0; i < B2L_MIC_EQ_TAPS; i++) {
		out[i] = (float)a[i];
	}
	return true;
}

/* pair: n frames of the two microphones, side by side; out: n frames of iOS's four channels. n <= B2L_MIC_EQ_FRAMES */
static void
b2l_mic_eq_run(struct b2l_mic_eq *q, const int16_t *pair, int16_t *out, unsigned n)
{
	const unsigned before = B2L_MIC_EQ_TAPS - 1;
	float y[B2L_MIC_EQ_FRAMES];

	for (unsigned m = 0; m < B2L_MIC_EQ_MICS; m++) {
		for (unsigned i = 0; i < n; i++) {
			q->line[m][before + i] = pair[B2L_MIC_EQ_MICS * i + m];
		}
	}
	for (unsigned c = 0; c < B2L_MIC_EQ_CHANNELS; c++) {
		const float *x = q->line[b2l_mic_eq_from[c]] + before;

		memset(y, 0, n * sizeof(y[0]));
		for (unsigned k = 0; k < B2L_MIC_EQ_TAPS; k++) {
			const float tap = q->taps[c][k];

#pragma clang loop vectorize(enable)
			for (unsigned i = 0; i < n; i++) {
				y[i] += tap * (x - k)[i];
			}
		}
		for (unsigned i = 0; i < n; i++) {
			const float v = y[i];

			q->clipped += v > 32767.f || v < -32768.f;
			out[B2L_MIC_EQ_CHANNELS * i + c] = (int16_t)lrintf(v > 32767.f ? 32767.f : v < -32768.f ? -32768.f : v);
		}
	}
	for (unsigned m = 0; m < B2L_MIC_EQ_MICS; m++) {
		memmove(q->line[m], q->line[m] + n, before * sizeof(q->line[m][0]));
	}
}
#endif
