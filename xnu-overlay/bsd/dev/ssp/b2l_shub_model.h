/* SPDX-License-Identifier: BSD-2-Clause
 * S10 port, round 136: the sensor hub's rules, plain C (tests/test_shub.py): what of the hub is switched on and how
 * often, a sample as iOS's event, which way up the phone is, and the mark on the disk. bsd/dev/b2l_shub.c has the
 * hardware. The orientation's rule (the axis that holds more than 0.75 g, kept for 300 ms) and the events' units are
 * Scion's (tools/ios27/sensors/orientation.c and the fork's SweetHIDSensors.cpp, MIT-0), here in whole numbers.
 */
#ifndef B2L_SHUB_MODEL_H
#define B2L_SHUB_MODEL_H
#include <stdbool.h>
#include <stdint.h>
#include "hakios.bcm_shub.h"
#include "hakios.ssp_motion.h"
#include "hakios.ssp_mag.h"
#include "hakios.ssp_baro.h"
#include "hakios.ssp_light.h"
#include "hakios.ssp_prox.h"

/* the sensors iOS is given, in the order of iokit/Kernel/arm/hid/B2LHIDSensors.h's table */
enum { B2L_SENSOR_ACCEL, B2L_SENSOR_GYRO, B2L_SENSOR_COMPASS, B2L_SENSOR_PRESSURE, B2L_SENSOR_LIGHT, B2L_SENSOR_PROXIMITY, B2L_SENSOR_STEPS, B2L_SENSORS };
#define B2L_SENSORS_DEFAULT     0x7fu           /* b2l_shub_hid=: all; the light sensor too since round 149, the steps since 159 */
#define B2L_SENSORS_MOTION      0x0fu           /* accelerometer, gyroscope, magnetometer, barometer */

#define B2L_SSP_STEPS           18u             /* the hub's number for its step counter, as in Samsung's sensor_list.h */

static const uint8_t b2l_sensor_ssp[B2L_SENSORS] = { SSP_ACCEL, SSP_GYRO, SSP_MAG, SSP_PRESSURE, SSP_LIGHT, SSP_PROXIMITY, B2L_SSP_STEPS };

/* the shortest period in ms each sensor is asked for, whatever iOS wants */
static const uint16_t b2l_sensor_least_ms[B2L_SENSORS] = { 10, 10, 20, 200, 200, 200, 200 };

#define B2L_SHUB_TURN_MS        60u             /* the accelerometer, for the orientation alone */
#define B2L_SHUB_LIGHT_MS       100u            /* the light sensor */
#define B2L_SHUB_DARK_MS        200u            /* the accelerometer with the screen dark, if iOS listens to it */
#define B2L_SHUB_MOST_MS        1000u
#define B2L_SHUB_IDLE_MS        250u            /* between two looks at a hub with every sensor off */
#define B2L_SHUB_REST_MS        15000u          /* and in the dark, when its line has shown that it wakes the phone (round 177) */
#define B2L_SHUB_LATE_MS        25u             /* while iOS waits for the light's first reading */

/*
 * The period in ms a sensor is to run at; 0: off. `interval_us` is what iOS last asked for (0: nobody listens), `given`
 * the sensors iOS has, `dark` the screen off.
 * The proximity sensor is a lamp under the panel: it runs only while iOS wants it active (a call), the screen dark or not.
 * The steps are counted always, as on an iPhone: a phone in a pocket is dark.
 */
static inline uint32_t
b2l_shub_period(unsigned sensor, uint32_t interval_us, uint32_t given, bool dark)
{
	uint32_t ms = interval_us / 1000u;

	if (sensor >= B2L_SENSORS) {
		return 0;
	}
	if (interval_us != 0 && ms < b2l_sensor_least_ms[sensor]) {
		ms = b2l_sensor_least_ms[sensor];
	}
	if (ms > B2L_SHUB_MOST_MS) {
		ms = B2L_SHUB_MOST_MS;
	}
	if ((given & (1u << sensor)) == 0) {
		ms = 0;
	}
	switch (sensor) {
	case B2L_SENSOR_ACCEL:
		if (dark) {
			return ms == 0 ? 0 : ms > B2L_SHUB_DARK_MS ? ms : B2L_SHUB_DARK_MS;
		}
		return ms != 0 && ms < B2L_SHUB_TURN_MS ? ms : B2L_SHUB_TURN_MS;
	case B2L_SENSOR_LIGHT:
		/* CoreBrightness asks for 99 ms when the display is on, some time after it is (round 172: it got the 200 of a sensor
		 * nobody asks for). The same from the start: a change of the period would only delay the first reading. */
		return dark || !(given & (1u << sensor)) ? 0 : B2L_SHUB_LIGHT_MS;
	case B2L_SENSOR_PROXIMITY:
		return ms != 0 ? B2L_SHUB_DARK_MS : 0;
	case B2L_SENSOR_STEPS:
		return (given & (1u << sensor)) != 0 ? B2L_SHUB_DARK_MS : 0;
	default:
		return dark ? 0 : ms;
	}
}

/*
 * Round 149: the light sensor lies under the panel, and the panel's own light only adds to what comes from outside: by up
 * to 8 lux, moving with the picture. In a dim room that is the greater part, and a brightness that followed it would
 * breathe with every page turned. So below B2L_LUX_DIM the lowest of the last 1.6 s counts: the
 * moment with least of the panel in it. Above, the last one: boot 157 read up to 711 lux by day, where 8 are nothing.
 * Round 172: more than the panel can add is a lamp switched on, and counts at once; it had to wait those 1.6 s.
 */
#define B2L_LUX_KEPT            16u
#define B2L_LUX_PANEL           24u
#define B2L_LUX_DIM             60u
#define B2L_LUX_APART_MS        1000u           /* readings further apart than this: the screen was dark between them */
struct b2l_lux {
	uint32_t of[B2L_LUX_KEPT];
	uint32_t have, at;
	uint64_t last_ms;
};

static inline uint32_t
b2l_lux_outside(struct b2l_lux *l, uint32_t lux, uint64_t now_ms)
{
	uint32_t least = lux;

	if (now_ms - l->last_ms > B2L_LUX_APART_MS) {
		l->have = l->at = 0;
	}
	l->last_ms = now_ms;
	l->of[l->at] = lux;
	l->at = (l->at + 1) % B2L_LUX_KEPT;
	if (l->have < B2L_LUX_KEPT) {
		l->have++;
	}
	for (uint32_t i = 0; i < l->have; i++) {
		if (l->of[i] < least) {
			least = l->of[i];
		}
	}
	if (lux > least + B2L_LUX_PANEL) {
		l->of[0] = least = lux;
		l->have = l->at = 1;
	}
	return least < B2L_LUX_DIM ? least : lux;
}

/* how long the hub's thread sleeps between two looks at the hub's line, in ms: a quarter of the fastest sensor's period.
 * The step counter has none: it speaks when there were steps, and nobody waits for it. Round 171: with the display off half a
 * period, 0.1 s: forty looks a second, all night, were for the four or five readings a second somebody asks for then. */
static inline uint32_t
b2l_shub_look_ms(const uint32_t period[B2L_SENSORS], bool dark)
{
	uint32_t least = 0;

	for (unsigned i = 0; i < B2L_SENSORS; i++) {
		if (i != B2L_SENSOR_STEPS && period[i] != 0 && (least == 0 || period[i] < least)) {
			least = period[i];
		}
	}
	if (least == 0) {
		return B2L_SHUB_IDLE_MS;
	}
	least /= dark ? 2 : 4;
	return least < 3 ? 3 : least > (dark ? 100u : 25u) ? (dark ? 100u : 25u) : least;
}

/*
 * A sample as iOS's event: v[0..2] in 16.16 for motion, field and pressure (kPa in v[0]), lux and colour temperature
 * for light, the detection mask for proximity. False: not a reading, nothing is sent.
 */
static inline bool
b2l_shub_event(unsigned sensor, const uint8_t *data, int32_t range_g, int32_t v[3])
{
	int32_t raw[4] = { 0, 0, 0, 0 };
	uint32_t n = 0;

	v[0] = v[1] = v[2] = 0;
	switch (sensor) {
	case B2L_SENSOR_ACCEL:
		/* counts * range / 32768 g; Android's sign turned into iOS's (at rest -1 g on the axis that points up) */
		ssp_accel_sample(data, raw);
		for (int i = 0; i < 3; i++) {
			v[i] = -2 * range_g * raw[i];
		}
		return true;
	case B2L_SENSOR_GYRO:
		/*
		 * A count is 35e-6 degrees a second, 2.29376 in 16.16, and degrees a second is what iOS wants: CoreMotion turns what
		 * comes into radians itself, in both of its filters and in CMGyroData's rotationRate (read in 24B156). Until round 165 it
		 * was given radians: every turn 57 times too slow, so that a level followed the accelerometer alone, seconds late.
		 */
		ssp_gyro_sample(data, raw);
		for (int i = 0; i < 3; i++) {
			v[i] = (int32_t)((int64_t)raw[i] * 229376 / 100000);
		}
		return true;
	case B2L_SENSOR_COMPASS:
		ssp_mag_sample(data, raw);
		return shub_hid_mag(raw, v, &n);
	case B2L_SENSOR_PRESSURE:
		ssp_baro_sample(data, raw);
		return shub_hid_pressure(raw[0], &v[0]);
	case B2L_SENSOR_LIGHT:
		ssp_light_sample(data, raw);
		if (!shub_hid_lux(raw[0], &n)) {
			return false;
		}
		v[0] = (int32_t)n;
		v[1] = (int32_t)shub_hid_cct(raw[1]);
		return true;
	case B2L_SENSOR_PROXIMITY:
		ssp_prox_sample(data, raw);
		if (!shub_hid_proximity(raw[0], &n)) {
			return false;
		}
		v[0] = (int32_t)n;
		return true;
	default:
		return false;
	}
}

/*
 * When a sample was taken, in our clock's ns. The hub puts its own time on each, and its clock is set from ours at the
 * start and once a minute; the thread reads a sample up to a look later, and several in one go after a busy moment. A
 * filter that turns degrees a second into an angle wants the first time and not the second. It is believed when it is
 * of the last half second and after the sample before; else the time is that of the reading, as until round 143. So no
 * time goes back and none is of the future, whatever the hub's clock does when it is set.
 */
#define B2L_SHUB_TAKEN_NS       500000000ull

static inline uint64_t
b2l_shub_taken(uint64_t now_ns, uint64_t hub_ns, uint64_t last_ns)
{
	return hub_ns > last_ns && hub_ns <= now_ns && now_ns - hub_ns <= B2L_SHUB_TAKEN_NS ? hub_ns : now_ns;
}

/*
 * Do the gyroscope's axes lie as the accelerometer's (round 165)? The hub says its own turn rates twice, and the two differ by
 * half a turn about the phone's length (x and z the other way round): one is the chip's, one the phone's, and nothing at rest
 * tells which one is sent. A turn does: what the accelerometer reads of the ground turns by -(rate x reading) in a moment. So
 * while an app has both running, what is left of each step after either turn is added up, over the steps where the two differ by
 * more than the noise; the one that leaves next to nothing is right. It holds for the boot and is not worked out again.
 */
enum b2l_twist_answer { B2L_TWIST_ASKED, B2L_TWIST_AS_SENT, B2L_TWIST_TURNED };
#define B2L_TWIST_STEPS         64u
#define B2L_TWIST_APART         1100            /* 8 mg, squared, at 4096 a g */

struct b2l_twist {
	uint8_t  answer;
	bool     have_a, have_w;
	int32_t  a[3], w[3];            /* 4096 a g; 256 a degree a second */
	uint64_t a_ns, w_ns;
	uint32_t steps, unclear;
	uint64_t moved, sent, turned;   /* what the reading moved by, and what either way of turning leaves of it; squares */
};

/* the gyroscope's reading as b2l_shub_event() made it; corrected if it is known to be the other way round */
static inline void
b2l_twist_gyro(struct b2l_twist *t, int32_t v[3], uint64_t ns)
{
	for (int i = 0; i < 3; i++) {
		t->w[i] = v[i] / 256;
	}
	t->w_ns = ns;
	t->have_w = true;
	if (t->answer == B2L_TWIST_TURNED) {
		v[0] = -v[0];
		v[2] = -v[2];
	}
}

/* the accelerometer's; true when there is something to say: an answer, or that this lot of steps gave none */
static inline bool
b2l_twist_accel(struct b2l_twist *t, const int32_t v[3], uint64_t ns)
{
	const uint64_t dt = (ns - t->a_ns) / 1000;
	const uint64_t apart = ns > t->w_ns ? ns - t->w_ns : t->w_ns - ns;
	int32_t was[3], step[3], left[2][3];
	int64_t square = 0, differ = 0;
	const bool usable = t->have_a && t->have_w && ns > t->a_ns && dt >= 5000 && dt <= 120000 && apart <= 60000000ull;

	if (t->answer != B2L_TWIST_ASKED) {
		return false;
	}
	for (int i = 0; i < 3; i++) {
		was[i] = t->a[i];
		t->a[i] = v[i] / 16;
		step[i] = t->a[i] - was[i];
		square += (int64_t)t->a[i] * t->a[i];
	}
	t->a_ns = ns;
	t->have_a = true;
	/* the ground and next to nothing else: within a tenth of 1 g */
	if (!usable || square < 13589544 || square > 20300431) {
		return false;
	}
	for (int k = 0; k < 2; k++) {
		const int64_t s = k == 0 ? 1 : -1, w[3] = { s * t->w[0], t->w[1], s * t->w[2] };

		for (int i = 0; i < 3; i++) {
			const int j = (i + 1) % 3, l = (i + 2) % 3;
			const int64_t cross = w[j] * was[l] - w[l] * was[j];

			/* degrees to radians, us to s, 256 a degree: pi / 180 / 1e6 / 256 */
			left[k][i] = (int32_t)(step[i] + cross / 256 * (int64_t)dt * 17453 / 1000000000000ll);
		}
	}
	for (int i = 0; i < 3; i++) {
		differ += (int64_t)(left[0][i] - left[1][i]) * (left[0][i] - left[1][i]);
	}
	if (differ < B2L_TWIST_APART) {
		return false;
	}
	for (int i = 0; i < 3; i++) {
		t->moved += (uint64_t)((int64_t)step[i] * step[i]);
		t->sent += (uint64_t)((int64_t)left[0][i] * left[0][i]);
		t->turned += (uint64_t)((int64_t)left[1][i] * left[1][i]);
	}
	if (++t->steps < B2L_TWIST_STEPS) {
		return false;
	}
	if (t->sent * 4 < t->turned && t->sent * 3 < t->moved) {
		t->answer = B2L_TWIST_AS_SENT;
	} else if (t->turned * 4 < t->sent && t->turned * 3 < t->moved) {
		t->answer = B2L_TWIST_TURNED;
	} else {
		t->unclear++;
	}
	return true;
}

/* after b2l_twist_accel() said true and it was told: the next lot of steps */
static inline void
b2l_twist_again(struct b2l_twist *t)
{
	t->steps = 0;
	t->moved = t->sent = t->turned = 0;
}

/* the strength of a field in uT, from its axes in 16.16 uT: the earth's is 25 to 65, about 46 in Italy */
static inline uint32_t
b2l_shub_strength(const int32_t v[3])
{
	uint64_t sum = 0;
	uint32_t root = 0;

	for (int i = 0; i < 3; i++) {
		const int64_t tenth = (int64_t)v[i] * 10 / 65536;      /* 0.1 uT */

		sum += (uint64_t)(tenth * tenth);
	}
	while (root < 100000 && (uint64_t)(root + 1) * (root + 1) <= sum) {
		root++;
	}
	return (root + 5) / 10;
}

/*
 * Which way up the phone is, UIDeviceOrientation's numbers, from the accelerometer in iOS's sign (16.16 g):
 *   1 portrait (y -1 g), 2 upside down (y +1), 3 landscape with the top of the phone to the left (x -1), 4 with the top to
 *   the right (x +1), 5 face up (z -1), 6 face down (z +1). A new one counts once it has held for 300 ms.
 * 3 and 4 are Apple's: 3 turns the interface so that its top is the phone's right edge. Scion's library has the two the
 * other way round since 18 November; `swap` (b2l_shub_turn=1) is that way. It hides a picture that is stored upside down
 * (scripts/mesa/b2l-target/b2l_turn.h, corrected in round 139) and leaves the touches the wrong way round.
 */
#define B2L_TURN_LEAST          49152           /* 0.75 g */
#define B2L_TURN_HOLD_MS        300u

struct b2l_turn {
	bool    primed;
	int32_t f[3];                   /* the filtered axes */
	int     now;                    /* the orientation told; 0: none yet */
	int     candidate;
	uint64_t since_ms;
};

/* one sample; true when `now` changed */
static inline bool
b2l_turn_step(struct b2l_turn *t, const int32_t v[3], uint64_t ms, bool swap)
{
	int32_t a[3];
	int o = 0;

	for (int i = 0; i < 3; i++) {
		t->f[i] = t->primed ? t->f[i] + (v[i] - t->f[i]) / 2 : v[i];
		a[i] = t->f[i] < 0 ? -t->f[i] : t->f[i];
	}
	t->primed = true;
	if (a[1] >= a[0] && a[1] >= a[2] && a[1] > B2L_TURN_LEAST) {
		o = t->f[1] < 0 ? 1 : 2;
	} else if (a[0] >= a[1] && a[0] >= a[2] && a[0] > B2L_TURN_LEAST) {
		o = (t->f[0] < 0) != swap ? 3 : 4;
	} else if (a[2] > B2L_TURN_LEAST) {
		o = t->f[2] < 0 ? 5 : 6;
	}
	if (o == 0) {
		return false;           /* held at an angle: what was true stays true */
	}
	if (o != t->candidate) {
		t->candidate = o;
		t->since_ms = ms;
		return false;
	}
	if (o == t->now || ms - t->since_ms < B2L_TURN_HOLD_MS) {
		return false;
	}
	t->now = o;
	return true;
}

/*
 * The mark on the disk, as the video block's (mfc/b2l_mfc_mark.h) with one more letter: a kernel's first try is written
 * 'S', its second 'T'. A boot that finds this kernel's 'T' leaves the hub alone: two tries that never ended are a phone
 * that goes down with it, one may be a phone somebody switched off.
 */
#define B2L_SHUB_MARK_PATH      "/usr/local/lib/.b2l-shub-start"
#define B2L_MOTION_MARK_PATH    "/usr/local/lib/.b2l-motion-start"      /* the same, for locationd told of the sensors */
#define B2L_EARLY_MARK_PATH     "/usr/local/lib/.b2l-motion-early"      /* and for one told at its first start (round 177) */
#define B2L_SHUB_MARK_FIRST     'S'
#define B2L_SHUB_MARK_SECOND    'T'
#define B2L_SHUB_MARK_DONE      'D'
#define B2L_SHUB_MARK_NEVER     'X'             /* tried, and not well: not with this kernel again */

/* the letter to write before a try, given the one this kernel left ('\0': none); '\0': no try */
static inline char
b2l_shub_mark_next(char left)
{
	return left == B2L_SHUB_MARK_SECOND ? '\0' : left == B2L_SHUB_MARK_FIRST ? B2L_SHUB_MARK_SECOND : B2L_SHUB_MARK_FIRST;
}
#endif
