#!/usr/bin/env python3
"""The gyroscope's readings for iOS (round 165): degrees a second, and in the accelerometer's axes.

A phone is turned by a hand in a program: the ground's direction in its axes, a hub that writes both sensors' samples. What
bsd/dev/ssp/b2l_shub_model.h makes of them has to fit together as CoreMotion puts it together: what the accelerometer reads of the ground turns by
-(rate x reading). Which of its two turn rates the hub sends was told by the phone (docs/sensors-bringup.md, round 179).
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
/* a phone in a hand for 20 s, both sensors 100 times a second: how much of the reading's movement the turn rates do not explain */
static double hand(double fast)
{
	double u[3] = { 0.1, -0.7, -0.7 }, w[3] = { 0, 0, 0 }, to[3] = { 0, 0, 0 }, was[3] = { 0, 0, 0 }, moved = 0, left = 0;
	const double n = root(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
	for (int i = 0; i < 3; i++) { u[i] /= n; }
	for (uint64_t us = 0; us < 20000000; us += 500) {
		if (us % 400000 == 0) { for (int i = 0; i < 3; i++) { to[i] = noise() * fast; } }
		for (int i = 0; i < 3; i++) { w[i] += (to[i] - w[i]) * 0.005; }                 /* rad/s */
		const double d[3] = { -(w[1] * u[2] - w[2] * u[1]), -(w[2] * u[0] - w[0] * u[2]), -(w[0] * u[1] - w[1] * u[0]) };
		for (int i = 0; i < 3; i++) { u[i] += d[i] * 0.0005; }
		const double l = root(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
		for (int i = 0; i < 3; i++) { u[i] /= l; }
		if (us % 10000 != 0) { continue; }
		uint8_t b[12] = { 0 }; int32_t g[3], a[3]; double r[3], now[3];
		for (int i = 0; i < 3; i++) { shub_put32(b + 4 * i, (uint32_t)(int32_t)((w[i] * 57.29578 + 0.15 * noise()) / 35e-6)); }
		if (!b2l_shub_event(B2L_SENSOR_GYRO, b, 8, g)) { return 9; }
		memset(b, 0, sizeof(b));
		for (int i = 0; i < 3; i++) {
			const int32_t c = (int32_t)(-4096 * (u[i] + 0.0005 * noise()));         /* Android's sign */
			b[2 * i] = (uint8_t)c; b[2 * i + 1] = (uint8_t)(c >> 8);
		}
		if (!b2l_shub_event(B2L_SENSOR_ACCEL, b, 8, a)) { return 9; }
		for (int i = 0; i < 3; i++) { r[i] = g[i] / 65536.0 / 57.29578; now[i] = a[i] / 65536.0; }
		for (int i = 0; i < 3 && us > 0; i++) {
			const int j = (i + 1) % 3, k = (i + 2) % 3;
			const double step = now[i] - was[i], rest = step + (r[j] * was[k] - r[k] * was[j]) * 0.01;
			moved += step * step; left += rest * rest;
		}
		memcpy(was, now, sizeof(was));
	}
	return left / moved;
}
int main(void)
{
	uint8_t one[12]; int32_t v[3];
	/* a quarter of a turn a second is 90, not 1.57: 90 / 35e-6 counts */
	shub_put32(one, 2571429); shub_put32(one + 4, (uint32_t)-2571429); shub_put32(one + 8, 0);
	NEED(b2l_shub_event(B2L_SENSOR_GYRO, one, 8, v) && v[0] / 65536 == 90 && v[1] / 65536 == -90 && v[2] == 0);
	for (unsigned k = 0; k < 40; k++) { seed = 77 + k * 13; NEED(hand(1.5 + k % 4) < 0.1); }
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
    ("half a turn about the length", "v[i] = (int32_t)((int64_t)raw[i] *", "v[i] = (i == 1 ? 1 : -1) * (int32_t)((int64_t)raw[i] *"),
]:
    assert whole.count(old) == 1, what
    assert run(whole.replace(old, new)).returncode != 0, "not noticed: " + what
assert "python3 tests/test_gyro_frame.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip().splitlines()[-1])
