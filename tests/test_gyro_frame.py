#!/usr/bin/env python3
"""The gyroscope's readings for iOS (round 165): degrees a second, and its axes checked against the accelerometer's.

A phone is turned by a hand in a program: the ground's direction in its axes, a chip that says its turn rates in the phone's axes or
half a turn about its length away, noise, a hand that shakes. bsd/dev/ssp/b2l_shub_model.h has to find out which, or say it cannot.
"""
from pathlib import Path
import subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
SSP = ROOT / "xnu-overlay/bsd/dev/ssp"

SRC = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_shub_model.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
static uint32_t seed = 1;
static double noise(void) { seed = seed * 1664525u + 1013904223u; return (double)(seed >> 8) / 8388608.0 - 1.0; }
static double root(double x) { double r = 1; for (int i = 0; i < 6; i++) { r = (r + x / r) / 2; } return r; }

struct way { double hz_a, hz_g, fast, shake, grain, scale; bool turned, still, about_y; };
static struct b2l_twist t;
static unsigned said;
static double off;              /* the worst difference between the truth and what iOS is given, once there is an answer; degrees a second */
/* a phone in a hand for `seconds` */
static void hand(struct way y, double seconds)
{
	double u[3] = { 0.1, -0.7, -0.7 }, w[3] = { 0, 0, 0 }, to[3] = { 0, 0, 0 };
	uint64_t next_a = 0, next_g = 0;
	const double n = root(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
	for (int i = 0; i < 3; i++) { u[i] /= n; }
	off = 0;
	for (uint64_t us = 0; us < (uint64_t)(seconds * 1e6); us += 500) {
		if (us % 400000 == 0) { for (int i = 0; i < 3; i++) { to[i] = y.still || (y.about_y && i != 1) ? 0 : noise() * y.fast; } }
		for (int i = 0; i < 3; i++) { w[i] += (to[i] - w[i]) * 0.005; }                 /* rad/s */
		const double d[3] = { -(w[1] * u[2] - w[2] * u[1]), -(w[2] * u[0] - w[0] * u[2]), -(w[0] * u[1] - w[1] * u[0]) };
		for (int i = 0; i < 3; i++) { u[i] += d[i] * 0.0005; }
		const double l = root(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
		for (int i = 0; i < 3; i++) { u[i] /= l; }
		if (us >= next_g) {
			uint8_t b[12]; int32_t v[3];
			next_g += (uint64_t)(1e6 / y.hz_g);
			for (int i = 0; i < 3; i++) {
				const double say = (y.turned && i != 1 ? -w[i] : w[i]) * 57.29578 * y.scale + 0.15 * noise();
				shub_put32(b + 4 * i, (uint32_t)(int32_t)(say / 35e-6));
			}
			if (!b2l_shub_event(B2L_SENSOR_GYRO, b, 8, v)) { said = 999; }
			b2l_twist_gyro(&t, v, us * 1000 + 7000000);
			for (int i = 0; i < 3 && t.answer != B2L_TWIST_ASKED; i++) {
				const double e = v[i] / 65536.0 - w[i] * 57.29578;
				off = e > off ? e : -e > off ? -e : off;
			}
		}
		if (us >= next_a) {
			uint8_t b[8] = { 0 }; int32_t v[3];
			next_a += (uint64_t)(1e6 / y.hz_a);
			for (int i = 0; i < 3; i++) {
				const int32_t c = (int32_t)(-4096 * (u[i] + y.shake * noise() + y.grain * noise()));   /* Android's sign */
				b[2 * i] = (uint8_t)c; b[2 * i + 1] = (uint8_t)(c >> 8);
			}
			(void)b2l_shub_event(B2L_SENSOR_ACCEL, b, 8, v);
			if (b2l_twist_accel(&t, v, us * 1000 + 7000000)) { said++; b2l_twist_again(&t); }
		}
	}
}
int main(void)
{
	uint8_t one[12]; int32_t v[3];
	/* a quarter of a turn a second is 90, not 1.57: 90 / 35e-6 counts */
	shub_put32(one, 2571429); shub_put32(one + 4, (uint32_t)-2571429); shub_put32(one + 8, 0);
	NEED(b2l_shub_event(B2L_SENSOR_GYRO, one, 8, v) && v[0] / 65536 == 90 && v[1] / 65536 == -90 && v[2] == 0);

	static const double rates[4][2] = { { 100, 100 }, { 50, 50 }, { 100, 20 }, { 16.6, 100 } };
	unsigned known = 0;
	for (unsigned r = 0; r < 4; r++) {
		for (unsigned k = 0; k < 40; k++) {
			for (int turned = 0; turned < 2; turned++) {
				seed = 77 + k * 13 + r; memset(&t, 0, sizeof(t)); said = 0;
				hand((struct way){ .hz_a = rates[r][0], .hz_g = rates[r][1], .fast = 1.5 + k % 4, .shake = k % 3 * 0.002, .grain = 0.002, .scale = 1, .turned = turned }, 20);
				NEED(t.answer != (turned ? B2L_TWIST_AS_SENT : B2L_TWIST_TURNED));      /* never the wrong one */
				known += t.answer != B2L_TWIST_ASKED;
				if (t.answer != B2L_TWIST_ASKED) { NEED(off < 0.3); }
			}
		}
	}
	printf("%u of 320 known within 20 s\n", known);
	NEED(known >= 300);
	/* once known it is not asked again */
	const unsigned before = said; hand((struct way){ .hz_a = 100, .hz_g = 100, .fast = 3, .grain = 0.002, .scale = 1, .turned = true }, 20); NEED(said == before);
	/* on a table; turned about its length alone; in degrees that are none (until round 165); nothing is told, or that it is not clear */
	for (unsigned k = 0; k < 40; k++) {
		seed = 5 + k; memset(&t, 0, sizeof(t)); said = 0;
		hand((struct way){ .hz_a = 100, .hz_g = 100, .still = true, .grain = 0.002, .scale = 1 }, 20); NEED(t.answer == B2L_TWIST_ASKED && !said);
		hand((struct way){ .hz_a = 100, .hz_g = 100, .fast = 3, .about_y = true, .grain = 0.002, .scale = 1 }, 20); NEED(t.answer == B2L_TWIST_ASKED && !said);
		hand((struct way){ .hz_a = 100, .hz_g = 100, .fast = 3, .grain = 0.002, .scale = 1 / 57.29578 }, 20); NEED(t.answer == B2L_TWIST_ASKED);
		hand((struct way){ .hz_a = 100, .hz_g = 100, .fast = 3, .grain = 0.002, .scale = 3 }, 20); NEED(t.answer == B2L_TWIST_ASKED);
	}
	puts("gyro frame: ok");
	return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        for h in SSP.glob("*.h"):
            (d / h.name).write_text(h.read_text())
        (d / "b2l_shub_model.h").write_text(text)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-const-variable",
                        "-fsanitize=address,undefined", "-I", str(d), "-I", str(SSP.parent), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=100)


whole = (SSP / "b2l_shub_model.h").read_text()
r = run(whole)
assert r.returncode == 0, r.stdout + r.stderr
for what, old, new in [
    ("radians again", "(int64_t)raw[i] * 229376 / 100000", "(int64_t)raw[i] * 40034 / 1000000"),
    ("the turn's sign", "w[j] * was[l] - w[l] * was[j]", "w[l] * was[j] - w[j] * was[l]"),
    ("both ways the same", "const int64_t s = k == 0 ? 1 : -1", "const int64_t s = k == 0 ? 1 : 1"),
    ("not corrected", "\t\tv[0] = -v[0];\n\t\tv[2] = -v[2];\n", ""),
    ("noise believed", "if (differ < B2L_TWIST_APART) {", "if (differ < 0) {"),
    ("wrong scale believed", "t->sent * 4 < t->turned && t->sent * 3 < t->moved", "t->sent < t->turned"),
]:
    assert whole.count(old) == 1, what
    assert run(whole.replace(old, new)).returncode != 0, "not noticed: " + what
driver = (SSP.parent / "b2l_shub.c").read_text()
assert driver.index("b2l_twist_gyro(&twist, v, s->time)") < driver.index("b2l_hid_sensor((int)sensor, when_taken(sensor, s->time), v)")
assert "python3 tests/test_gyro_frame.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip().splitlines()[-1])
