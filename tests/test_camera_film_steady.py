#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Films held steady by the picture itself (userspace/camera27/camera_steady.h, and the part of a frame that camera_isp.c draws).

A made-up scene filmed by a made-up hand, as the sensor would give it: how far each frame went is found to a fraction of a cell, in the dark, with
the light changing and with somebody walking through a quarter of the picture; what is shown shakes a small part of what the hand did; a slow turn is
followed; the shown part never leaves the frame; with nothing to hold on to it goes back to the middle; and the drawn picture stands still, while a
photograph of the same frame is the whole of it.
"""
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
FAKES = runpy.run_path(str(ROOT / "tests/test_camera_isp.py"))["FAKES"]
HEADER = (CAMERA / "camera_steady.h").read_text(encoding="utf-8")
TEST = r'''
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *test_getenv(const char *n) { (void)n; return NULL; }
#define getenv test_getenv
#include "camera_isp.c"
static int lives, no_memory_at = -1, mallocs;
static void *test_calloc(size_t n, size_t m) { if (mallocs++ == no_memory_at) return NULL; lives++; return calloc(n, m); }
static void test_free(void *p) { if (p != NULL) { lives--; free(p); } }
#define calloc test_calloc
#define free test_free
#include HEADER
#undef calloc
#undef free
/* (its own: any host's sums are the same) */
static int below(float v) { const int i = (int)v; return (float)i > v ? i - 1 : i; }
static double wave(double a) { a -= 6.283185307179586 * (double)(long)(a / 6.283185307179586); a = a > 3.141592653589793 ? a - 6.283185307179586 : a < -3.141592653589793 ? a + 6.283185307179586 : a; double term = a, sum = a; for (int i = 1; i < 14; i++) { term *= -a * a / ((2 * i) * (2 * i + 1)); sum += term; } return sum; }
static double size_of(double v) { return v < 0 ? -v : v; }
#define root __builtin_sqrt
enum { W = 1344, H = 1008, STRIDE = W / 4 * 5, T = 1024 };
static float texture[T * T]; static uint32_t seed = 1; static float some(void) { seed = seed * 1664525u + 1013904223u; return (float)(seed >> 8) / 16777216.0f; }
static float at_texture(float x, float y) { const int ix = below(x), iy = below(y); const float tx = x - ix, ty = y - iy; const int a = ix & (T - 1), b = (ix + 1) & (T - 1), c = (iy & (T - 1)) * T, d = ((iy + 1) & (T - 1)) * T;
	return (texture[c + a] * (1 - tx) + texture[c + b] * tx) * (1 - ty) + (texture[d + a] * (1 - tx) + texture[d + b] * tx) * ty; }
/* spots of all sizes */
static void scene(void) { for (int size = 128; size >= 4; size /= 2) for (int y = 0; y < T; y += size) for (int x = 0; x < T; x += size) { const float v = (some() - 0.5f) * (size > 16 ? 160 : 90); for (int j = 0; j < size; j++) for (int i = 0; i < size; i++) texture[(y + j) * T + x + i] += v; }
	static float soft[T * T]; for (int turn = 0; turn < 2; turn++) { for (int y = 0; y < T; y++) for (int x = 0; x < T; x++) { float s = 0; for (int j = -1; j < 2; j++) for (int i = -1; i < 2; i++) s += texture[((y + j) & (T - 1)) * T + ((x + i) & (T - 1))]; soft[y * T + x] = s / 9; } memcpy(texture, soft, sizeof texture); } }
static struct { float level, noise, walker, flat, blinks; } how;
static uint8_t room[2][sizeof(struct hakios_camera_frame) + STRIDE * H];
/* the scene has gone (sx, sy) of the sensor's pixels to the right and down, and is turned by `roll' about the middle */
static struct hakios_camera_frame *film(int into, double sx, double sy, double roll, int n) {
	struct hakios_camera_frame *f = (void *)room[into]; uint8_t *raw = (uint8_t *)(f + 1); memset(f, 0, sizeof *f); f->header_bytes = sizeof *f; f->width = W; f->height = H; f->stride = STRIDE; f->format = 1; f->bayer = 1; f->black = 64; f->sensor = 1; f->whole = 1;
	f->line_ns = 1318; f->exposure_lines = (uint32_t)(4000 * how.level); f->gain = 64; f->gain_unity = 32; f->gain_max = 512; const float c = (float)wave(roll + 1.5707963267948966), s = (float)wave(roll);
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x += 4) { uint8_t *g = raw + y * STRIDE + x / 4 * 5; unsigned low = 0; for (int k = 0; k < 4; k++) { const float px = (float)(x + k - W / 2 - sx), py = (float)(y - H / 2 - sy); float v;
		if (how.walker != 0 && x > W * 3 / 8 && x < W * 5 / 8 && y > H / 8) v = at_texture((float)(x + k) * 0.7f + how.walker * (float)n + 300, (float)y * 0.7f + 77); else v = at_texture((c * px + s * py) * 0.6f + 500, (c * py - s * px) * 0.6f + 400);
		v = (how.flat != 0 ? 200 : 300 + v * 2) * how.level * ((x + k + y) % 2 ? 0.6f : 1) + (some() + some() + some() + some() - 2) * 1.7f * how.noise + 64; const unsigned q = v < 0 ? 0 : v > 1023 ? 1023 : (unsigned)v; g[k] = (uint8_t)(q >> 2); low |= (q & 3) << 2 * k; } g[4] = (uint8_t)low; }
	return f; }
static double hand(int n, double t) { return n == 0 ? 12 * wave(t * 1.3 * 6.283) + 6 * wave(t * 4.1 * 6.283 + 1) + 2 * wave(t * 8.7 * 6.283 + 2) : n == 1 ? 10 * wave(t * 1.1 * 6.283 + 2) + 7 * wave(t * 3.7 * 6.283) + 2 * wave(t * 9.3 * 6.283) : 0.03 * wave(t * 1.4 * 6.283); }
struct found { double wrong, shook, left, furthest; uint32_t unknown; float x, y; };
static struct found filmed(int frames, double pan, double shakes) {
	struct steady m = { 0 }; struct found r = { 0 }; double had[2] = { 0 }, shown[3][2] = { { 0 } }, was[3][2] = { { 0 } }; int count = 0;
	for (int n = 0; n < frames; n++) { const double t = n / 30.0, now[2] = { shakes * hand(0, t) + pan * n, shakes * hand(1, t) }; how.level = how.blinks == 0 ? how.level : n % 2 ? 1 : how.blinks; const struct hakios_camera_frame *f = film(0, now[0], now[1], shakes * hand(2, t), n);
		steady_frame(&m, f, (const uint8_t *)(f + 1), 40, 30); assert(m.x <= 40 && m.x >= -40 && m.y <= 30 && m.y >= -30);
		if (n > 0) { const double ex = m.moved_x - (now[0] - had[0]) / 2, ey = m.moved_y - (now[1] - had[1]) / 2; r.wrong += ex * ex + ey * ey; count++; }
		for (int i = 0; i < 2; i++) { shown[2][i] = shown[1][i]; shown[1][i] = shown[0][i]; shown[0][i] = now[i] / 2 - (i ? m.y : m.x); was[2][i] = was[1][i]; was[1][i] = was[0][i]; was[0][i] = now[i] / 2; had[i] = now[i];
			if (n > 30) { const double a = shown[0][i] - 2 * shown[1][i] + shown[2][i], b = was[0][i] - 2 * was[1][i] + was[2][i]; r.left += a * a; r.shook += b * b; } } 
		if (size_of(m.x) > r.furthest) r.furthest = size_of(m.x); }
	r.wrong = root(r.wrong / (count > 0 ? count : 1)); r.left = root(r.left); r.shook = root(r.shook); r.unknown = m.unknown; r.x = m.x; r.y = m.y; steady_end(&m); assert(lives == 0); return r; }
static int milli(double v) { return (int)(v * 1000 + 0.5); }
static double apart(const uint8_t *a, const uint8_t *b, int n) { double s = 0; for (int i = 0; i < n; i++) s += size_of(a[i] - b[i]); return s / n; }
int main(void) {
	scene(); how.level = 1; how.noise = 3; struct found r = filmed(90, 0, 1);
	printf("a hand: %d thousandths of a cell wrong, %d of 1000 parts of the shaking left, unknown %u\n", milli(r.wrong), milli(r.left / r.shook), r.unknown); assert(r.wrong < 0.12 && r.left < r.shook * 0.12 && r.unknown == 0);
	how.level = 0.15f; how.noise = 9; r = filmed(60, 0, 1); printf("in the dark: %d wrong, %d left, unknown %u\n", milli(r.wrong), milli(r.left / r.shook), r.unknown); assert(r.wrong < 0.25 && r.left < r.shook * 0.2 && r.unknown < 3);
	how.level = 1; how.noise = 3; how.walker = 5; r = filmed(60, 0, 1); printf("somebody walks by: %d wrong, %d left, unknown %u\n", milli(r.wrong), milli(r.left / r.shook), r.unknown); assert(r.wrong < 0.15 && r.left < r.shook * 0.15 && r.unknown == 0); how.walker = 0;
	how.blinks = 0.55f; r = filmed(60, 0, 2.2); printf("the light on and off: %d wrong, unknown %u\n", milli(r.wrong), r.unknown); assert(r.wrong < 0.3 && r.unknown == 0); how.blinks = 0; how.level = 1;
	/* the phone stands still: so does the picture. And it is turned slowly: followed, and back in the middle afterwards */
	r = filmed(30, 0, 0); assert(r.wrong < 0.02 && r.furthest < 0.1); r = filmed(60, 8, 0); printf("a turn: %d wrong, furthest %d\n", milli(r.wrong), milli(r.furthest)); assert(r.wrong < 0.15 && r.furthest > 15 && r.furthest < 39);
	r = filmed(40, 56, 0); printf("a quick one: %d wrong, at %d\n", milli(r.wrong), milli(r.x)); assert(r.wrong < 0.3 && r.furthest <= 40 && steady_path(39, 28, true, 40) > 25 && steady_path(-39, -28, true, 40) < -25);
	{ struct steady m = { 0 }; double gone = 0; for (int n = 0; n < 120; n++) { gone += n < 40 ? 8 : 0; const struct hakios_camera_frame *f = film(0, gone, 0, 0, n); steady_frame(&m, f, (const uint8_t *)(f + 1), 40, 30); if (n == 39) assert(m.x > 15); } assert(m.x < 6 && m.x > 0); assert(m.frames == 119 && m.unknown == 0);
		/* the light goes to half as much, and to a tenth: what is known goes on, or there is nothing known, and no jump */
		how.level = 0.6f; const struct hakios_camera_frame *f = film(0, gone + 6, 0, 0, 0); steady_frame(&m, f, (const uint8_t *)(f + 1), 40, 30); assert(m.moved_x > 2.8f && m.moved_x < 3.2f); const float x = m.x; how.level = 0.06f; f = film(0, gone + 6, 0, 0, 0); steady_frame(&m, f, (const uint8_t *)(f + 1), 40, 30); assert(m.unknown == 1 && m.moved_x == 0 && m.x > 0 && m.x < x); how.level = 1;
		/* a wall: nothing to hold on to, back to the middle */
		how.flat = 1; for (int n = 0; n < 60; n++) { f = film(0, 30 * n, 0, 0, n); steady_frame(&m, f, (const uint8_t *)(f + 1), 40, 30); if (n > 0) assert(m.moved_x == 0 && m.moved_y == 0); } assert(m.x < 0.2f && m.unknown > 50); how.flat = 0;
		/* another lens begins anew, and no room is no room */
		film(0, 0, 0, 0, 0)->sensor = 3; steady_frame(&m, f, (const uint8_t *)(f + 1), 40, 30); assert(m.sensor == 3 && m.x == 0 && m.frames == 0 && m.before); film(0, 8, 0, 0, 0)->sensor = 3; steady_frame(&m, f, (const uint8_t *)(f + 1), 0, 0); assert(m.x == 0 && m.y == 0 && m.moved_x > 3.9f && m.moved_x < 4.1f); steady_end(&m); assert(lives == 0); }
	for (int at = 0; at < 7; at++) { struct steady m = { 0 }; mallocs = 0; no_memory_at = at; const struct hakios_camera_frame *f = (void *)room[0]; steady_frame(&m, f, (const uint8_t *)(f + 1), 40, 30); assert((m.w != 0) == (at == 6) && (at == 6 || lives == 0)); steady_end(&m); assert(lives == 0); } no_memory_at = -1;
	/* drawn: the picture that is held is the same one, and the photograph is all of the frame, held or not */
	enum { PW = 1280, PH = 720 }; static uint8_t picture[4][PW * PH * 3 / 2]; static struct isp isp; isp_init(&isp); how.noise = 0; struct steady m = { 0 }; const struct hakios_camera_frame *a = film(0, 0, 0, 0, 0), *b = film(1, 17, -9, 0, 1);
	isp.cut = STEADY_CROP; steady_frame(&m, a, (const uint8_t *)(a + 1), 30, 30); isp.aside[0] = m.x; isp.aside[1] = m.y; isp_render_nv12(&isp, a, (const uint8_t *)(a + 1), picture[0], PW, picture[0] + PW * PH, PW, PW, PH, 0, PH, false);
	isp_render_nv12(&isp, b, (const uint8_t *)(b + 1), picture[1], PW, picture[1] + PW * PH, PW, PW, PH, 0, PH, false); steady_frame(&m, b, (const uint8_t *)(b + 1), 30, 30); isp.aside[0] = m.x; isp.aside[1] = m.y; isp_render_nv12(&isp, b, (const uint8_t *)(b + 1), picture[2], PW, picture[2] + PW * PH, PW, PW, PH, 0, PH, false);
	const double shaken = apart(picture[0], picture[1], PW * PH), held = apart(picture[0], picture[2], PW * PH); printf("drawn: %d thousandths of a step apart, held %d\n", milli(shaken), milli(held)); assert(held < shaken / 5);
	/* the furthest out there is, and past it: within the frame (the picture's last column is the frame's) */
	isp.aside[0] = 1e6f; isp.aside[1] = -1e6f; isp_render_nv12(&isp, a, (const uint8_t *)(a + 1), picture[3], PW, picture[3] + PW * PH, PW, PW, PH, 0, PH, false);
	{ uint32_t x0, y0, cw, ch; float fx, fy; crop(&isp, a, 4032, 3024, &x0, &y0, &cw, &ch); assert(x0 == 0 && y0 == 0 && cw == W / 2 && ch == H / 2); crop_aside(&isp, a, PW, PH, &fx, &fy, &cw, &ch); assert(fx + cw == W / 2 && fy == 0 && cw == (uint32_t)(W / 2 / STEADY_CROP)); }
	steady_end(&m); puts("camera film steady tests passed"); return 0;
}
'''
BROKEN = [
    ("the other way", "at += known ? moved : 0;", "at -= known ? moved : 0;"),
    ("no way back", "return at - at * back;", "return at;"),
    ("the edge left behind", "at = at > room ? room : at < -room ? -room : at;", ""),
    ("only the rough place", "at[0] += sx > 2 ? 2 : sx < -2 ? -2 : sx;", "at[0] += 0;"),
    ("the walker has his say", "if (ex * ex + ey * ey > room * room) {", "if (false) {"),
    ("the light not minded", "const double times = light > 0 && m->light > 0 ? m->light / light : 1;", "const double times = 1;"),
    ("nothing believed", "if (count < 8 || sum < 0.4f * all) {", "if (count < 80 || sum < 0.4f * all) {"),
    ("the roll taken for a shift", "*roll = square > 0 ? round / square : 0;", "*roll = 0;"),
    ("another lens's frame laid over this one's", "m->sensor != f->sensor || ", ""),
    ("the memory kept", "free(m->small[i / STEADY_LEVELS][i % STEADY_LEVELS]);", ";"),
]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        flags = ["-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-Wno-unused-parameter", "-I", str(tmp / "fake"), "-I", str(CAMERA)]

        def made(name, text, *more):
            (tmp / f"{name}.h").write_text(text, encoding="utf-8")
            (tmp / f"{name}.c").write_text(TEST.replace("#include HEADER", f'#include "{name}.h"'), encoding="utf-8")
            subprocess.run(["cc", *flags, *more, "-I", str(tmp), str(tmp / f"{name}.c"), "-o", str(tmp / name), "-lm"], check=True)
            return tmp / name

        subprocess.run([str(made("t", HEADER))], check=True)
        for i, (what, old, new) in enumerate(BROKEN):
            assert HEADER.count(old) == 1, (what, HEADER.count(old))
            try:
                code = subprocess.run([str(made(f"b{i}", HEADER.replace(old, new), "-Wno-error", "-w"))], capture_output=True, timeout=120).returncode
            except subprocess.TimeoutExpired:
                code = -1
            assert code != 0, f"not noticed: {what}"
        print(f"{len(BROKEN)} ways to hold it wrong noticed")
