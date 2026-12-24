#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""A photograph out of one frame of a sensor (userspace/camera27/camera_still.h), beside the scene it was taken of.

The scene is made up and known at every point: slopes, edges in every direction, thin lines, coloured fields. A sensor's
frame of it (RAW10, with the noise light has, and a few broken sites) is made into a photograph twice as large, which is
compared with the scene itself; so is what the library did before (the mean of the neighbours, straight lines). In good light
and in the dark, in each of the four orders of the colours. Then what must hold always: any way of cutting it into pieces the same
bytes, turned is the same picture turned, a grey field grey to the corners, nothing written outside. And the tone curve and
the colours of a sensor without a tuning.
"""
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FAKES = runpy.run_path(str(ROOT / 'tests/test_camera_isp.py'))['FAKES']
TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *test_getenv(const char *n) { (void)n; return NULL; }
#define getenv test_getenv
#define __thread
#include "camera_isp.c"
#define W 512
#define H 384
#define PW 1024
#define PH 768

static uint32_t noise_state = 1;
static double even(void) { noise_state = noise_state * 1103515245u + 12345u; return ((noise_state >> 16 & 0x7fff) + 0.5) / 32768; }
static double bell(void) { double s = 0; for (int i = 0; i < 12; i++) s += even(); return s - 6; }

/* the scene at a point of the sensor, linear light, 0 to 1 */
static void scene(double x, double y, double c[3]) {
 double grey = 0.1 + 0.25 * x / W, u = x - 170, v = y - 130;
 c[0] = c[1] = c[2] = grey;
 if (u * u + v * v < 70 * 70) { c[0] = 0.45; c[1] = 0.2; c[2] = 0.12; }                  /* a round red field */
 if (x + 0.7 * y > 470) { c[0] = 0.08; c[1] = 0.22; c[2] = 0.4; }                        /* a slanted blue one */
 if (y > 260 && x < 230) { double s = (int)((x + 0.25 * y) / 5) & 1 ? 0.5 : 0.06; c[0] = c[1] = c[2] = s; }  /* stripes, 5 sites wide */
 if (y > 260 && x > 250 && x < 330) { c[0] = 0.05; c[1] = 0.05; c[2] = 0.05; if (((int)y % 24) < 4) c[0] = c[1] = c[2] = 0.45; }
 if (x > 330 && y < 100) { c[0] = 0.35; c[1] = 0.33; c[2] = 0.05; }
}
static void scene_at(double x, double y, double c[3]) {   /* seen through a lens: a mean over a site */
 double a[3]; c[0] = c[1] = c[2] = 0;
 for (int i = 0; i < 4; i++) for (int j = 0; j < 4; j++) { scene(x + (i - 1.5) / 4, y + (j - 1.5) / 4, a); for (int k = 0; k < 3; k++) c[k] += a[k] / 16; }
}

static const float gains[3] = { 1.9f, 1, 1.6f };
static uint8_t *frame(struct hakios_camera_frame *f, uint32_t bayer, uint32_t gain, bool noisy, unsigned broken) {
 uint8_t *raw; int r, b;
 memset(f, 0, sizeof *f); memcpy(f->magic, HAKIOS_CAMERA_MAGIC, 8);
 f->header_bytes = sizeof *f; f->width = W; f->height = H; f->stride = W / 4 * 5; f->format = 1; f->bayer = bayer; f->black = 64;
 f->gain = gain * 32; f->gain_unity = 32; f->gain_max = 512; f->sequence = 1;
 raw = calloc(1, (size_t)f->stride * H); assert(raw != NULL);
 cell_places(bayer, &r, &b);
 for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
  const int site = (int)((y & 1) * 2 + (x & 1)), k = site == r ? 0 : site == b ? 2 : 1; double c[3], v;
  scene_at(x, y, c); v = c[k] / gains[k] * WHITE;
  if (noisy) { double n = v * gain / STILL_GRAINS + STILL_READ * STILL_READ * (0.5 + 0.5 * gain) * (0.5 + 0.5 * gain); v += bell() / t_exp(-0.5 * t_log(n)); }
  if (broken != 0 && (y * W + x) % broken == broken / 2) v = 900;
  int q = (int)(v + 64.5); q = q < 0 ? 0 : q > 1023 ? 1023 : q;
  uint8_t *g = raw + (size_t)y * f->stride + x / 4 * 5;
  g[x % 4] = (uint8_t)(q >> 2); g[4] = (uint8_t)(g[4] | (q & 3) << (2 * (x % 4)));
 }
 return raw;
}

/* before round 148: each colour the mean of its sites in the 3x3, then straight lines between pixels, as 8-bit R, G, B */
static void before(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint8_t *rgb) {
 static int line[H][W]; static uint8_t small[H][W][3]; int colour[4]; struct pipe p;
 cfa(f->bayer, colour); pipe_init(isp, &p);
 for (int y = 0; y < H; y++) unpack_line(f, raw, y, line[y]);
 for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
  float sum[3] = { 0, 0, 0 }; int n[3] = { 0, 0, 0 }, own = colour[(y & 1) * 2 + (x & 1)];
  for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
   int yy = y + dy < 0 ? 0 : y + dy >= H ? H - 1 : y + dy, xx = x + dx < 0 ? 0 : x + dx >= W ? W - 1 : x + dx, c = colour[(yy & 1) * 2 + (xx & 1)];
   sum[c] += (float)line[yy][xx]; n[c]++;
  }
  sum[own] = (float)line[y][x]; n[own] = 1;
  pixel(isp, &p, sum[0] / n[0], sum[1] / n[1], sum[2] / n[2], small[y][x]);
 }
 for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) {
  float sx = (x + 0.5f) / 2 - 0.5f, sy = (y + 0.5f) / 2 - 0.5f; int a = sx < 0 ? 0 : (int)sx, b = sy < 0 ? 0 : (int)sy; float s = sx < 0 ? 0 : sx - a, t = sy < 0 ? 0 : sy - b;
  int a1 = a + 1 < W ? a + 1 : a, b1 = b + 1 < H ? b + 1 : b;
  for (int c = 0; c < 3; c++) rgb[(y * PW + x) * 3 + c] = (uint8_t)((small[b][a][c] * (1 - s) + small[b][a1][c] * s) * (1 - t) + (small[b1][a][c] * (1 - s) + small[b1][a1][c] * s) * t + 0.5f);
 }
}
static uint8_t Y[PH * (PW + 11) + 64], C[PH / 2 * (PW + 6) + 64], Y2[sizeof Y], C2[sizeof C], old_rgb[PW * PH * 3];
/* mean square errors of brightness and of the two colours, against the scene, in 8-bit steps */
static void errors(const struct isp *isp, const uint8_t *rgb, double e[2]) {
 e[0] = e[1] = 0;
 for (int y = 8; y < PH - 8; y++) for (int x = 8; x < PW - 8; x++) {
  double c[3], t[3], l, got[3];
  scene_at((x + 0.5) / 2 - 0.5, (y + 0.5) / 2 - 0.5, c);
  for (int k = 0; k < 3; k++) t[k] = isp->gamma[(int)(c[k] * LUT_WHITE + 0.5)];
  l = 0.299 * t[0] + 0.587 * t[1] + 0.114 * t[2];
  if (rgb) { const uint8_t *p = rgb + (y * PW + x) * 3; got[0] = 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2]; got[1] = -0.168736 * p[0] - 0.331264 * p[1] + 0.5 * p[2]; got[2] = 0.5 * p[0] - 0.418688 * p[1] - 0.081312 * p[2]; }
  else { const uint8_t *p = C + y / 2 * (PW + 6) + x / 2 * 2; got[0] = Y[y * (PW + 11) + x]; got[1] = p[0] - 128; got[2] = p[1] - 128; }
  double d = got[0] - l, cb = got[1] - (-0.168736 * t[0] - 0.331264 * t[1] + 0.5 * t[2]), cr = got[2] - (0.5 * t[0] - 0.418688 * t[1] - 0.081312 * t[2]);
  e[0] += d * d; e[1] += (cb * cb + cr * cr) / 2;
 }
 e[0] /= (PW - 16.0) * (PH - 16); e[1] /= (PW - 16.0) * (PH - 16);
}

int main(void) {
 static struct isp isp; struct hakios_camera_frame f; uint8_t *raw; double was[2], is[2];
 static const struct { uint32_t bayer, gain; bool noisy; unsigned broken; double y, c; } cases[] = {
  { 1, 1, false, 0, 0.6, 0.25 }, { 0, 1, false, 0, 0.6, 0.25 }, { 2, 1, false, 0, 0.6, 0.25 }, { 3, 1, false, 0, 0.6, 0.25 },
  { 1, 1, true, 997, 0.6, 0.2 }, { 1, 4, true, 997, 0.75, 0.2 }, { 1, 16, true, 997, 0.9, 0.2 },
 };
 isp_init(&isp);
 for (int i = 0; i < 3; i++) isp.wb[i] = gains[i];
 for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
  raw = frame(&f, cases[i].bayer, cases[i].gain, cases[i].noisy, cases[i].broken);
  memset(Y, 0xEE, sizeof Y); memset(C, 0xEE, sizeof C);
  isp_render_still_nv12(&isp, &f, raw, Y, PW + 11, C, PW + 6, PW, PH, 0, PH, false);
  for (int y = 0; y < PH; y++) for (int x = PW; x < PW + 11; x++) assert(Y[y * (PW + 11) + x] == 0xEE);
  for (int y = 0; y < PH / 2; y++) for (int x = PW; x < PW + 6; x++) assert(C[y * (PW + 6) + x] == 0xEE);
  before(&isp, &f, raw, old_rgb); errors(&isp, old_rgb, was); errors(&isp, NULL, is);
  /* (of what the error was before, in hundredths) */
  printf("order %u, gain %2u%s: brightness's error %d, was %d (%d%%); the colours' %d, was %d (%d%%)\n", cases[i].bayer, cases[i].gain,
      cases[i].noisy ? ", noise" : "", (int)is[0], (int)was[0], (int)(100 * is[0] / was[0]), (int)is[1], (int)was[1], (int)(100 * is[1] / was[1]));
  assert(is[0] < was[0] * cases[i].y && is[1] < was[1] * cases[i].c);
  /* in pieces */
  for (unsigned pieces = 5; pieces <= 12; pieces += 7) {
   uint32_t rows = (PH + pieces - 1) / pieces;
   memset(Y2, 0xEE, sizeof Y2); memset(C2, 0xEE, sizeof C2);
   for (unsigned k = 0; k < pieces; k++) isp_render_still_nv12(&isp, &f, raw, Y2, PW + 11, C2, PW + 6, PW, PH, k * rows & ~1u, k + 1 == pieces ? PH : (k + 1) * rows & ~1u, false);
   assert(!memcmp(Y, Y2, sizeof Y) && !memcmp(C, C2, sizeof C));
  }
  /* turned */
  isp.turned = true;
  isp_render_still_nv12(&isp, &f, raw, Y2, PW + 11, C2, PW + 6, PW, PH, 0, PH, false);
  isp.turned = false;
  for (int y = 0; y < PH; y++) for (int x = 0; x < PW; x++) { int d = Y[y * (PW + 11) + x] - Y2[(PH - 1 - y) * (PW + 11) + PW - 1 - x]; assert(d >= -1 && d <= 1); }
  free(raw);
 }
 /* zoomed, odd shapes, the video range: within its own ends, and nothing outside */
 raw = frame(&f, 1, 2, true, 0);
 static const struct { uint32_t w, h; float zoom; } shapes[] = { { 1024, 768, 2 }, { 1024, 576, 5 }, { 333, 251, 1 }, { 1024, 768, 16 }, { 96, 72, 1 } };
 for (unsigned i = 0; i < 5; i++) {
  uint32_t w = shapes[i].w, h = shapes[i].h, cw = (w + 1) / 2 * 2; isp.zoom = shapes[i].zoom; isp.turned = i & 1;
  memset(Y, 0xEE, sizeof Y); memset(C, 0xEE, sizeof C);
  isp_render_still_nv12(&isp, &f, raw, Y, w + 3, C, cw + 4, w, h, 0, h, true);
  for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w + 3; x++) assert(x < w ? Y[y * (w + 3) + x] >= 16 && Y[y * (w + 3) + x] <= 235 : Y[y * (w + 3) + x] == 0xEE);
  for (uint32_t y = 0; y < (h + 1) / 2; y++) for (uint32_t x = cw; x < cw + 4; x++) assert(C[y * (cw + 4) + x] == 0xEE);
  assert(Y[h * (w + 3)] == 0xEE && C[(h + 1) / 2 * (cw + 4)] == 0xEE);
 }
 free(raw); isp.zoom = 1; isp.turned = false;
 /* a grey field, with a sensor's typical colours and lens shading: grey, and brighter outwards by the shading alone */
 raw = frame(&f, 1, 1, false, 0);
 { int r, b; cell_places(1, &r, &b);
   for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) { int s = (int)((y & 1) * 2 + (x & 1)), k = s == r ? 0 : s == b ? 2 : 1, q = (int)(200 / gains[k] + 64.5);
    uint8_t *g = raw + (size_t)y * f.stride + x / 4 * 5; g[x % 4] = (uint8_t)(q >> 2); g[4] = (uint8_t)((g[4] & ~(3 << (2 * (x % 4)))) | (q & 3) << (2 * (x % 4))); } }
 isp_general(&isp, 1);
 isp_render_still_nv12(&isp, &f, raw, Y, PW + 11, C, PW + 6, PW, PH, 0, PH, false);
 for (int i = 0; i < PH / 2 * (PW + 6); i++) if (i % (PW + 6) < PW) assert(C[i] >= 126 && C[i] <= 130);
 { int mid = Y[PH / 2 * (PW + 11) + PW / 2], corner = Y[0], side = Y[PH / 2 * (PW + 11)];
   printf("a grey field: %d in the middle, %d at the side, %d in the corner\n", mid, side, corner);
   assert(mid < side && side < corner && corner < mid + 30); }
 free(raw);
 /* the typical colours: white is white at any gain, a red field is redder than the sensor saw it */
 for (float g = 1; g < 40; g *= 2) { isp_general(&isp, g); for (int i = 0; i < 3; i++) { float s = isp.ccm[i][0] + isp.ccm[i][1] + isp.ccm[i][2]; assert(s > 0.999f && s < 1.001f && isp.ccm[i][i] > 1); } }
 /* the tone curve: rising, black black, white white; held-back exposure raises the darks, not the lights; goes there bit by bit */
 isp_init(&isp); isp.held = 1; isp_tone(&isp);
 uint8_t plain[4096]; memcpy(plain, isp.gamma, 4096);
 assert(plain[0] == 0 && plain[LUT_WHITE] == 255 && plain[4095] == 255 && plain[821] >= 125 && plain[821] <= 130);
 isp.held = 0.6; for (int i = 0; i < 100; i++) isp_tone(&isp);
 for (int i = 0; i < 4096; i++) assert(isp.gamma[i] >= plain[i] && (i == 0 || isp.gamma[i] >= isp.gamma[i - 1]));
 assert(isp.gamma[0] == 0 && isp.gamma[LUT_WHITE] == 255 && isp.gamma[300] >= plain[300] + 15 && isp.gamma[3700] <= plain[3700] + 4);
 isp.held = 1; memcpy(plain, isp.gamma, 4096); isp_tone(&isp);
 for (int i = 0; i < 4096; i++) assert(isp.gamma[i] >= plain[i] - 4 && isp.gamma[i] <= plain[i]);
 puts("camera photograph tests passed");
 return 0;
}
'''
if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        (tmp / "t.c").write_text(TEST)
        subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(tmp / "fake"),
                        "-I", str(ROOT / "userspace/camera27"), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        subprocess.run([str(tmp / "t")], check=True)
