/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 127: what the loudspeaker is given, for a speaker with no
 * protection firmware and an amplifier that runs from the battery.
 *
 * Boot 127: "the sound is there, but of low quality". Music reaches the plug-in
 * at full scale (peaks of 0.95 and more), and the amplifier cannot put out more
 * than the battery's voltage: the tops were cut flat. The kernel now sets an
 * analog gain at which full scale fits (B2L_AUD_GAIN in B2LAudio.h); here the
 * rest is done that the amplifier's own DSP does on Android:
 *
 * - the lows below 180 Hz, which a speaker of this size cannot play and which
 *   only move its membrane and eat the voltage, are taken away (Butterworth,
 *   second order);
 * - 3 dB more for the quiet parts, so that the lower gain is not simply less
 *   loud, and a limiter which turns the peaks down before they reach the top
 *   (down at once, up again in about 80 ms) instead of cutting them.
 *
 * There is one speaker: left and right are mixed first, as the kernel did, and
 * both channels carry the result. The samples never exceed B2L_SPEAKER_TOP.
 */
#ifndef B2L_SPEAKER_H
#define B2L_SPEAKER_H
#include <stdint.h>
#include <stddef.h>

#define B2L_SPEAKER_MAKEUP   1.4125f    /* +3 dB */
#define B2L_SPEAKER_TOP      31128.0f   /* -0.45 dB of full scale */
#define B2L_SPEAKER_RELEASE  0.00026f   /* of the missing gain given back a frame: 80 ms at 48 kHz */

struct b2l_speaker {
	float z1, z2;       /* the high-pass (transposed direct form II) */
	float gain;         /* the limiter's, at most 1; 0 at the start means 1 */
};

static inline void
b2l_speaker_process(struct b2l_speaker *s, const int16_t *from, int16_t *to, uint32_t frames)
{
	/* 180 Hz at 48 kHz, Q 0.7071 */
	const float b0 = 0.98347718f, b1 = -1.96695436f, b2 = 0.98347718f, a1 = -1.96668136f, a2 = 0.96722742f;
	float z1 = s->z1, z2 = s->z2, gain = s->gain > 0 ? s->gain : 1.0f;

	for (uint32_t i = 0; i < frames; i++) {
		const float x = ((float)from[2 * i] + (float)from[2 * i + 1]) * 0.5f;
		const float y = b0 * x + z1;
		float v = y * B2L_SPEAKER_MAKEUP, size;

		z1 = b1 * x - a1 * y + z2;
		z2 = b2 * x - a2 * y;
		size = v < 0 ? -v : v;
		gain += (1.0f - gain) * B2L_SPEAKER_RELEASE;
		if (size * gain > B2L_SPEAKER_TOP) {
			gain = B2L_SPEAKER_TOP / size;
		}
		v *= gain;
		to[2 * i] = to[2 * i + 1] = (int16_t)(v < 0 ? v - 0.5f : v + 0.5f);
	}
	/* silence: nothing that rounds to a sample is left to ring on (and no denormals) */
	if (z1 < 0.01f && z1 > -0.01f && z2 < 0.01f && z2 > -0.01f) {
		z1 = z2 = 0;
	}
	s->z1 = z1;
	s->z2 = z2;
	s->gain = gain;
}
#endif
