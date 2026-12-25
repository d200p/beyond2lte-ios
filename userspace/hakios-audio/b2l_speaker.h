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
 * The samples never exceed B2L_SPEAKER_TOP.
 *
 * Round 130 (boot 130: "it sounds as if many frequencies were missing"). The
 * two channels iOS gives this device are not left and right. Its graph for the
 * route (speaker_general, in the tunings of the acoustic id the device tree
 * names: read on the phone) ends in one channel for the speaker at the bottom
 * and one for the speaker at the top, each with its own filters, after a
 * stage that makes the two cancel each other's sound at the far ear. Until now
 * their half sum was played, as the kernel had done with what it took for left
 * and right: what was made to cancel in the air cancelled in the sum. There is
 * one speaker playing, the bottom one, and it now gets the channel made for
 * it, as on an iPhone; the top's is played by nobody until the earpiece plays.
 *
 * Later in round 130 the earpiece plays (the owner: "can both speakers of the
 * phone really be used?", "for the amplifiers use Samsung's limits"; the
 * kernel's side is in B2LAudio.h, A6). So:
 *
 * - each channel goes to its speaker: the first out is the bottom speaker's,
 *   the second the top one's, and the kernel no longer adds them;
 * - the 3 dB are gone. They stood in for a gain the amplifier did not have;
 *   it now has Android's, with the boost converter, and what is added here
 *   would be more than Android plays;
 * - the top speaker is a smaller one, and nothing here knows how far its
 *   membrane moves (on Android the amplifier's firmware does): its lows are
 *   taken away from 300 Hz. That figure is this port's, not Samsung's, whose
 *   own is inside the firmware's tuning.
 * The limiter stays, each speaker its own: without the 3 dB it only catches
 * what the filter's own ringing puts above full scale.
 *
 * Round 151: a speaker whose amplifier runs the vendor's protection program
 * (b2l_amp_guard.h, the kernel) gets its channel as iOS made it. That program
 * knows the speaker: which lows it can play and how loud, and it takes away
 * what it cannot; to take them away here first would only be a worse sound.
 *
 * What came is measured too, since nothing in a log said it: the squares of
 * either channel, of their half sum and of their half difference, to be read
 * and reset by whoever reports them (b2l_speaker_report() below). Two channels
 * that are the same sound have no difference and a sum as strong as they are;
 * channels made to cancel have a sum weaker than either.
 */
#ifndef B2L_SPEAKER_H
#define B2L_SPEAKER_H
#include <stdint.h>
#include <stddef.h>

#define B2L_SPEAKER_TOP      31128.0f   /* -0.45 dB of full scale */
#define B2L_SPEAKER_RELEASE  0.00026f   /* of the missing gain given back a frame: 80 ms at 48 kHz */

/* One speaker's own: its high-pass and its limiter. */
struct b2l_speaker_way {
	float z1, z2;       /* the high-pass (transposed direct form II) */
	float gain;         /* the limiter's, at most 1; 0 at the start means 1 */
};

struct b2l_speaker {
	struct b2l_speaker_way bottom, top;
	uint32_t guarded;   /* bit 0 the bottom one, bit 1 the top one: left as it came, its amplifier looks after it */
	/* since the last report: frames, and the squares of the bottom's channel, the top's, their half sum and
	 * their half difference (a sample squared is under 2^30: years of full scale fit) */
	uint64_t frames, bottom2, top2, sum2, difference2;
};

/* The mean of squares as tenths of a dB under full scale, without libm: 3.0103 dB for every halving, and a
 * straight line inside each (a quarter of a dB over at most). 999: silence. */
static inline unsigned
b2l_speaker_tenths_under(uint64_t squares, uint64_t frames)
{
	unsigned tenths = 0;
	uint64_t mean;

	if (frames == 0 || (mean = squares / frames) == 0) {
		return 999;
	}
	while (mean < (1ull << 30)) {       /* full scale squared is 2^30 */
		mean <<= 1;
		tenths += 30103;            /* in 1/10000 dB */
	}
	/* mean is now in [2^30, 2^31): the part above 2^30 takes away up to 3.0103 dB */
	tenths -= (unsigned)(((mean - (1ull << 30)) * 30103) >> 30);
	return (tenths + 500) / 1000;
}

/* A second-order high-pass, Butterworth, at 48 kHz: b0, b1, b2, a1, a2. */
static const float b2l_speaker_180hz[5] = { 0.98347718f, -1.96695436f, 0.98347718f, -1.96668136f, 0.96722742f };
static const float b2l_speaker_300hz[5] = { 0.97261390f, -1.94522780f, 0.97261390f, -1.94447766f, 0.94597794f };

/* `frames` samples of one speaker as they are. */
static inline void
b2l_speaker_way_plain(struct b2l_speaker_way *w, const int16_t *from, int16_t *to, uint32_t frames)
{
	for (uint32_t i = 0; i < frames; i++) {
		to[2 * i] = from[2 * i];
	}
	w->z1 = w->z2 = w->gain = 0;
}

/* `frames` samples of one speaker, every second one of `from` into every second one of `to`. */
static inline void
b2l_speaker_way_process(struct b2l_speaker_way *w, const float *c, const int16_t *from, int16_t *to, uint32_t frames)
{
	float z1 = w->z1, z2 = w->z2, gain = w->gain > 0 ? w->gain : 1.0f;

	for (uint32_t i = 0; i < frames; i++) {
		const float x = (float)from[2 * i];
		const float y = c[0] * x + z1;
		float v = y, size;

		z1 = c[1] * x - c[3] * y + z2;
		z2 = c[2] * x - c[4] * y;
		size = v < 0 ? -v : v;
		gain += (1.0f - gain) * B2L_SPEAKER_RELEASE;
		if (size * gain > B2L_SPEAKER_TOP) {
			gain = B2L_SPEAKER_TOP / size;
		}
		v *= gain;
		to[2 * i] = (int16_t)(v < 0 ? v - 0.5f : v + 0.5f);
	}
	/* silence: nothing that rounds to a sample is left to ring on (and no denormals) */
	if (z1 < 0.01f && z1 > -0.01f && z2 < 0.01f && z2 > -0.01f) {
		z1 = z2 = 0;
	}
	w->z1 = z1;
	w->z2 = z2;
	w->gain = gain;
}

static inline void
b2l_speaker_process(struct b2l_speaker *s, const int16_t *from, int16_t *to, uint32_t frames)
{
	uint64_t bottom2 = 0, top2 = 0, sum2 = 0, difference2 = 0;

	for (uint32_t i = 0; i < frames; i++) {
		const int32_t bottom = from[2 * i], top = from[2 * i + 1];

		bottom2 += (uint64_t)((int64_t)bottom * bottom);
		top2 += (uint64_t)((int64_t)top * top);
		sum2 += (uint64_t)((int64_t)(bottom + top) * (bottom + top)) >> 2;
		difference2 += (uint64_t)((int64_t)(bottom - top) * (bottom - top)) >> 2;
	}
	s->frames += frames;
	s->bottom2 += bottom2;
	s->top2 += top2;
	s->sum2 += sum2;
	s->difference2 += difference2;
	if ((s->guarded & 1) != 0) {
		b2l_speaker_way_plain(&s->bottom, from, to, frames);
	} else {
		b2l_speaker_way_process(&s->bottom, b2l_speaker_180hz, from, to, frames);
	}
	if ((s->guarded & 2) != 0) {
		b2l_speaker_way_plain(&s->top, from + 1, to + 1, frames);
	} else {
		b2l_speaker_way_process(&s->top, b2l_speaker_300hz, from + 1, to + 1, frames);
	}
}
#endif
