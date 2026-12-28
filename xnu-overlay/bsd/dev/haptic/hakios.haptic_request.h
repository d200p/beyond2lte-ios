/* SPDX-License-Identifier: MIT-0 */
/*
 * What iOS asks of a vibration motor, and what a motor is asked in turn: the part that is the same whatever drives the
 * motor, in plain C with no kernel. iOS 27 plays haptics as sound on an "Actuator" device; HakiosAudio.driver
 * (userland/src/audio_plugin.c) writes the waveform, 16-bit samples of one channel, to /dev/hakios-haptic. These
 * functions turn those writes into requests: run at a strength, or be still. A chip's codec has its own struct
 * haptic_limits and carries the requests out:
 *   drivers/haptic/max77705/hakios.max77705_haptic.h     the Galaxy S9: a PWM into the MAX77705
 *   drivers/haptic/cs40l27/hakios.cs40l27.h              the Pixel 10: a wave of the CS40L27's own, by I2C
 *
 * The rules:
 *   - a write whose loudest sample is over `silent_below` keeps the motor going for `active_us`;
 *   - strength is 0 to HAPTIC_FULL, in proportion to the loudest sample, at least the floor a tap is felt at, at most the
 *     cap. What HAPTIC_FULL is in volts or duty is the chip's; it is never more than the motor's maker allows;
 *   - a run (iOS playing without a pause) is cut at run_ms, and the motor then rests for as long, whatever iOS plays: it
 *     is never driven for more than half of any stretch of time once a run is cut.
 *
 * On a computer: tools/haptic-request-test.sh.
 *
 * S10 port, round 136: from Scion-Project/scion-kernel (drivers/haptic, MIT-0), unchanged but for this paragraph and, since round 171, the rest
 * after a cut: a quarter of the run, not as long again.
 */
#ifndef HAKIOS_HAPTIC_REQUEST_H
#define HAKIOS_HAPTIC_REQUEST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define HAPTIC_FULL     10000u          /* the scale of a strength */
#define HAPTIC_SAMPLE   32768u          /* the loudest a 16-bit sample can be */

struct haptic_limits {
	uint32_t floor;                 /* the least strength a tap is felt at (never above the cap) */
	uint32_t cap_default;           /* the cap when none is asked for; an asked-for cap is at most HAPTIC_FULL */
	uint32_t active_us;             /* how long a write that is not silence keeps the motor going */
	uint32_t silent_below;          /* a waveform whose loudest sample is no louder is silence */
	uint32_t run_ms_default;        /* a run is cut here when nothing else is asked for */
	uint32_t run_ms_hard;           /* ... and never later, whatever is asked for */
	uint32_t run_ms_least;
};

/* a boot argument's cap as a driver keeps it: 0 (not given) the default, else at most HAPTIC_FULL */
static inline uint32_t
haptic_cap(const struct haptic_limits *l, uint32_t asked)
{
	return asked == 0 ? l->cap_default : asked > HAPTIC_FULL ? HAPTIC_FULL : asked;
}

/* a boot argument's run cut as a driver keeps it */
static inline uint32_t
haptic_run_ms(const struct haptic_limits *l, uint32_t asked)
{
	if (asked == 0) {
		return l->run_ms_default;
	}
	return asked > l->run_ms_hard ? l->run_ms_hard : asked < l->run_ms_least ? l->run_ms_least : asked;
}

/* the strength for a waveform whose loudest sample is `peak`: in proportion, at least the floor, at most the cap */
static inline uint32_t
haptic_strength(const struct haptic_limits *l, uint32_t peak, uint32_t cap)
{
	uint32_t s, floor;

	cap = cap > HAPTIC_FULL ? HAPTIC_FULL : cap;
	floor = l->floor < cap ? l->floor : cap;
	peak = peak > HAPTIC_SAMPLE ? HAPTIC_SAMPLE : peak;
	s = (uint32_t)((uint64_t)peak * HAPTIC_FULL / HAPTIC_SAMPLE);
	return s < floor ? floor : s > cap ? cap : s;
}

/* the loudest sample of a waveform */
static inline uint32_t
haptic_peak(const int16_t *samples, size_t n)
{
	uint32_t peak = 0;

	for (size_t i = 0; i < n; i++) {
		uint32_t v = samples[i] < 0 ? (uint32_t)(-(int32_t)samples[i]) : (uint32_t)samples[i];

		peak = v > peak ? v : peak;
	}
	return peak;
}

struct haptic_run {
	uint32_t cap, run_ms;           /* as asked for: haptic_cap() and haptic_run_ms() are applied here */
	bool on;
	uint64_t on_since_us;           /* when this run started */
	uint64_t rest_until_us;         /* after a cut: still until then */
	uint32_t runs, cuts;            /* for the log */
};

enum {
	HAPTIC_STILL = 0,
	HAPTIC_GO,
};

/*
 * What the motor does at `now_us`, given the last time iOS played something that was not silence (`heard_us`, 0 for never)
 * and how loud (`peak`): GO with *strength, or STILL. Called on every change and every few milliseconds while the motor
 * runs. A time that goes backwards is taken as silence.
 */
static inline int
haptic_step(const struct haptic_limits *l, struct haptic_run *s, uint64_t now_us, uint64_t heard_us, uint32_t peak,
    uint32_t *strength)
{
	bool wanted = heard_us != 0 && heard_us <= now_us && now_us - heard_us < l->active_us &&
	    now_us >= s->rest_until_us && peak > l->silent_below;
	uint64_t run_us = (uint64_t)haptic_run_ms(l, s->run_ms) * 1000u;

	if (s->on && now_us >= s->on_since_us && now_us - s->on_since_us >= run_us) {
		s->on = false;
		s->cuts++;
		s->rest_until_us = now_us + run_us / 4;
		return HAPTIC_STILL;
	}
	if (!wanted) {
		s->on = false;
		return HAPTIC_STILL;
	}
	if (!s->on) {
		s->on = true;
		s->on_since_us = now_us;
		s->runs++;
	}
	*strength = haptic_strength(l, peak, haptic_cap(l, s->cap));
	return HAPTIC_GO;
}

/* ---- the three effects a driver plays by itself, to be felt with no iOS running -------------------------------- */

struct haptic_effect {
	const char *name;
	uint32_t strength, ms;          /* asked for: a driver's cap and run cut still apply */
};

static const struct haptic_effect haptic_effects[] = {
	{ "tap",   3000, 30 },
	{ "click", 6000, 30 },
	{ "buzz",  4000, 300 },
};
#define HAPTIC_NEFFECTS (sizeof(haptic_effects) / sizeof(haptic_effects[0]))

/* an effect within a driver's limits */
static inline struct haptic_effect
haptic_effect_limited(const struct haptic_limits *l, const struct haptic_effect *e, uint32_t cap, uint32_t run_ms)
{
	struct haptic_effect out = *e;

	cap = haptic_cap(l, cap);
	run_ms = haptic_run_ms(l, run_ms);
	out.strength = out.strength > cap ? cap : out.strength;
	out.ms = out.ms > run_ms ? run_ms : out.ms;
	return out;
}

#endif /* HAKIOS_HAPTIC_REQUEST_H */
