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
#include <pthread.h>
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

/* the levels isp_tone() goes by: above and below the middle, and what hardly anything is darker than */
static void levels(struct isp_stats *s, double above, double below, float low) {
 memset(s, 0, sizeof *s); s->low = low; s->key = (float)((log(above) + log(below)) / 2);
 for (int y = 0; y < LSC_H; y++) for (int x = 0; x < LSC_W; x++) s->around[y][x] = (float)log(y < LSC_H / 2 ? above : below);
}
/* a sky over a ground, both grey under daylight, through a lens that loses light towards its corners as the ultra-wide does */
static uint8_t *outdoors(struct hakios_camera_frame *f, int sky, int ground) {
 uint8_t *raw = frame(f, 1, 1, false, 0); int r, b; cell_places(1, &r, &b);
 for (uint32_t y = 0; y < f->height; y++) for (uint32_t x = 0; x < f->width; x++) {
  const int s = (int)((y & 1) * 2 + (x & 1)); const double dx = 2.0 * x / f->width - 1, dy = 2.0 * y / f->height - 1, r2 = 0.64 * dx * dx + 0.36 * dy * dy;
  const double v = (y < f->height / 2 ? sky : ground) / (1 + 2.8 * r2 + r2 * r2) * (s == r ? 0.5 : s == b ? 0.6 : 1); const int q = (int)(v + 64.5);
  uint8_t *g = raw + (size_t)y * f->stride + x / 4 * 5; g[x % 4] = (uint8_t)(q >> 2); g[4] = (uint8_t)((g[4] & ~(3 << (2 * (x % 4)))) | (q & 3) << (2 * (x % 4))); }
 return raw;
}
/* by eight at once, as on the phone: who has which rows is another matter every time */
struct several { size_t next, n; void *context; void (*work)(void *, size_t); };
static void *one_of(void *p) { struct several *s = p; for (size_t i; (i = __atomic_fetch_add(&s->next, 1, __ATOMIC_RELAXED)) < s->n;) s->work(s->context, i); return NULL; }
static void eight_at_once(size_t n, void *context, void (*work)(void *, size_t)) {
 pthread_t t[8]; struct several s = { 0, n, context, work };
 for (int i = 0; i < 8; i++) assert(pthread_create(&t[i], NULL, one_of, &s) == 0);
 for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
}
/* (the third has them all, the others come too late, or never: no thread to spare) */
static void only_the_third(size_t n, void *context, void (*work)(void *, size_t)) { for (size_t i = 2; i < n; i++) work(context, i); }
static uint32_t sum_of(void) { uint32_t s = 0; for (size_t i = 0; i < sizeof Y; i++) s = s * 31 + Y[i]; for (size_t i = 0; i < sizeof C; i++) s = s * 31 + C[i]; return s; }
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
  for (int way = 0; way < 4; way++) {
   memset(Y2, 0xEE, sizeof Y2); memset(C2, 0xEE, sizeof C2);
   isp_render_still(&isp, &f, raw, Y2, PW + 11, C2, PW + 6, PW, PH, false, way < 3 ? eight_at_once : only_the_third);
   assert(!memcmp(Y, Y2, sizeof Y) && !memcmp(C, C2, sizeof C));
  }
  printf("  the bytes: %d\n", (int)sum_of());
  /* turned */
  isp.turned = true;
  isp_render_still_nv12(&isp, &f, raw, Y2, PW + 11, C2, PW + 6, PW, PH, 0, PH, false);
  isp.turned = false;
  { static uint8_t Y3[sizeof Y], C3[sizeof C]; memset(Y3, 0xEE, sizeof Y3); memset(C3, 0xEE, sizeof C3);
   isp.turned = true; isp_render_still(&isp, &f, raw, Y3, PW + 11, C3, PW + 6, PW, PH, false, eight_at_once); isp.turned = false;
   for (int y = 0; y < PH; y++) assert(!memcmp(Y2 + y * (PW + 11), Y3 + y * (PW + 11), PW)); for (int y = 0; y < PH / 2; y++) assert(!memcmp(C2 + y * (PW + 6), C3 + y * (PW + 6), PW)); }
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
  assert(Y[h * (w + 3)] == 0xEE && C[(h + 1) / 2 * (cw + 4)] == 0xEE); printf("  the bytes: %d\n", (int)sum_of());
  memset(Y2, 0xEE, sizeof Y2); memset(C2, 0xEE, sizeof C2); isp_render_still(&isp, &f, raw, Y2, w + 3, C2, cw + 4, w, h, true, eight_at_once); assert(!memcmp(Y, Y2, sizeof Y) && !memcmp(C, C2, sizeof C));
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
 struct isp_stats st; uint8_t plain[4096];
 isp_init(&isp); levels(&st, 0.2, 0.2, 0); isp_tone(&isp, &st, 1, 100); memcpy(plain, isp.gamma, 4096);
 assert(isp.tone.power == 1 && isp.local[3][3] == 1);             /* well lit already: as it is */
 assert(plain[0] == 0 && plain[LUT_WHITE] == 255 && plain[4095] == 255 && plain[821] >= 125 && plain[821] <= 130);
 /* a dark ground: raised, in one go for the first picture; what is bright a little, white not at all, always rising */
 isp_init(&isp); levels(&st, 0.03, 0.03, 0); isp_tone(&isp, &st, 1, 100);
 for (int i = 0; i < 4096; i++) assert(isp.gamma[i] >= plain[i] && (i == 0 || isp.gamma[i] >= isp.gamma[i - 1]) && isp.curve[i + 1] >= isp.curve[i] && isp.curve[i] - isp.gamma[i] <= 0.51 && isp.gamma[i] - isp.curve[i] <= 0.51);
 printf("a dark ground: %d, plain %d; the lights %d, plain %d\n", isp.gamma[115], plain[115], isp.gamma[3700], plain[3700]);
 assert(isp.gamma[0] == 0 && isp.gamma[LUT_WHITE] == 255 && isp.curve[4096] == 255 && isp.gamma[115] >= plain[115] + 38 && isp.gamma[3700] <= plain[3700] + 8);
 assert(isp.gamma[115] >= 85 && isp.gamma[115] <= 125);                                                     /* (the ground itself: near the middle) */
 /* nothing by more than so much: near black there is only noise to raise; and less of it at a high gain */
 { float least = isp.curve[8]; assert(isp.tone.most > 4 && least < 5 * plain[8] + 5); isp_init(&isp); isp_tone(&isp, &st, 16, 100); assert(isp.tone.most < 2.3f && isp.curve[8] < least); }
 /* at night it stays night, and with twice the light asked for (the levels have it already) the picture is brighter for it */
 isp_init(&isp); isp_tone(&isp, &st, 1, 100); { float day = isp.curve[115]; isp_init(&isp); isp_tone(&isp, &st, 8, 430); printf("by day %d, at night %d\n", (int)day, (int)isp.curve[115]); assert(isp.curve[115] < day - 10);
  isp_init(&isp); isp.bias = 2; levels(&st, 0.06, 0.06, 0); isp_tone(&isp, &st, 1, 100); printf("a stop more: %d\n", (int)isp.curve[230]); assert(isp.curve[230] > day + 25 && isp.curve[230] < 200); }
 /* the sky over the ground: the ground gets more than the sky, by no more than two and a half times; the sky nothing */
 isp_init(&isp); levels(&st, 0.7, 0.01, 0); isp_tone(&isp, &st, 1, 100);
 assert(isp.local[0][8] < 1.02f && isp.local[LSC_H - 1][8] > 2 && isp.local[LSC_H - 1][8] <= 2.51f && isp.tone.power < 1);
 for (int y = 1; y < LSC_H; y++) assert(isp.local[y][8] >= isp.local[y - 1][8] && isp.local[y][8] < isp.local[y - 1][8] * 1.75f);
 /* haze: what hardly anything is darker than is black, up to a limit */
 isp_init(&isp); levels(&st, 0.1, 0.1, 0.2f); isp_tone(&isp, &st, 1, 100); assert(isp.tone.black == TONE_BLACK && isp.gamma[40] == 0 && isp.gamma[200] > 30);
 /* what is tapped is what is to look right: a bright thing tapped, and the dark around it is not raised */
 isp_init(&isp); levels(&st, 0.03, 0.03, 0); st.spot_cells = 100; st.spot_key = logf(0.15f); isp_tone(&isp, &st, 1, 100); { float tapped = isp.tone.power; isp_init(&isp); st.spot_cells = 0; isp_tone(&isp, &st, 1, 100); assert(tapped > isp.tone.power + 0.15f); }
 /* bit by bit, and there after a second or two; not at all while the exposure is locked */
 isp_init(&isp); levels(&st, 0.2, 0.2, 0); isp_tone(&isp, &st, 1, 100); levels(&st, 0.03, 0.03, 0);
 for (int i = 0, was; i < 60; i++) { was = isp.gamma[115]; isp_tone(&isp, &st, 1, 100); assert(isp.gamma[115] >= was && isp.gamma[115] <= was + 12); }
 assert(isp.gamma[115] >= 85);
 isp.ae_locked = true; memcpy(plain, isp.gamma, 4096); levels(&st, 0.2, 0.2, 0); for (int i = 0; i < 60; i++) isp_tone(&isp, &st, 1, 100); assert(!memcmp(plain, isp.gamma, 4096));
 /* the colours: as much stronger as the levels are drawn together, greys grey */
 isp_init(&isp); assert(isp_own_tuning(&isp, 1)); isp_general(&isp, 1); { float red = isp.ccm[0][0]; isp.tone.power = 0.6f; isp_general(&isp, 1); assert(isp.ccm[0][0] > red + 0.2f);
  for (int i = 0; i < 3; i++) { float s = isp.ccm[i][0] + isp.ccm[i][1] + isp.ccm[i][2]; assert(s > 0.999f && s < 1.001f); } }
 /* each lens's corners; a sensor that is not known has the least */
 { const float want[5] = { 1.4f, 3.3f, 2.4f, 4.8f, 2.0f }; for (uint32_t i = 0; i < 5; i++) { isp_init(&isp); isp_own_tuning(&isp, i); isp_general(&isp, 1); assert(fabsf(isp.lsc.gain[1][0][0] - want[i]) < 0.01f && isp.lsc.gain[1][LSC_H / 2][LSC_W / 2] == 1); } }
 /* against the light: a bright sky, a ground forty times darker (plain, its level would be 38 of 255), a lens that loses its corners. From the frame itself */
 /* the wide lens at f/2.4 loses less; the others have no iris */
 for (uint32_t i = 1; i < 3; i++) { isp_init(&isp); isp_own_tuning(&isp, i); isp.aperture = 24; isp_general(&isp, 1); assert(fabsf(isp.lsc.gain[1][0][0] - (i == 1 ? 2.61f : 2.4f)) < 0.01f); }
 isp_init(&isp); assert(isp_own_tuning(&isp, 3)); isp_general(&isp, 1); raw = outdoors(&f, 700, 18);
 isp_measure(&isp, &f, raw, &st); assert(st.key > logf(0.01f) && st.key < logf(0.2f) && st.around[1][8] > st.around[LSC_H - 2][8] + 2.5f && fabsf(st.around[1][8] - st.around[1][0]) < 0.35f);
 for (int i = 0; i < 60; i++) { isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st); }
 isp_tone(&isp, &st, 1, 60); isp_general(&isp, 1); printf("power %d of 1000, local %d and %d of 100, wb %d %d\n", (int)(isp.tone.power * 1000), (int)(isp.local[1][8] * 100), (int)(isp.local[LSC_H - 2][8] * 100), (int)(isp.wb[0] * 100), (int)(isp.wb[2] * 100)); isp_render_still_nv12(&isp, &f, raw, Y, PW + 11, C, PW + 6, PW, PH, 0, PH, false);
 { int ground = Y[PH * 5 / 6 * (PW + 11) + PW / 2], corner = Y[(PH - 9) * (PW + 11) + 9], sky = Y[PH / 6 * (PW + 11) + PW / 2];
   printf("out of doors: the sky %d, the ground %d, its corner %d\n", sky, ground, corner); assert(ground >= 55 && ground <= 130 && corner > ground - 18 && corner < ground + 18 && sky >= 225 && sky < 255); }
 /* zoomed, the light is measured where the picture is */
 { struct isp_stats all = st; isp.zoom = 4; isp_measure(&isp, &f, raw, &st); assert(st.cells == all.cells && st.neutral_cells == all.neutral_cells && fabsf((float)(st.mean[1] - all.mean[1])) > 5); isp.zoom = 1; }
 free(raw);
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
        said = subprocess.run([str(tmp / "t")], check=True, capture_output=True, text=True).stdout
        print(said, end="")
        # the lines that are kept are enough: with four times as many of each plane, and fewer steps at a time, the same bytes
        header = (ROOT / "userspace/camera27/camera_still.h").read_text(encoding="utf-8")
        for old, new in (("STILL_AT_ONCE   8 ", "STILL_AT_ONCE   2 "), ("STILL_SHORT     16 ", "STILL_SHORT     64 "), ("STILL_LONG      32 ", "STILL_LONG      128 ")):
            assert header.count(old) == 1, old
            header = header.replace(old, new)
        (tmp / "more").mkdir()
        (tmp / "more/camera_still.h").write_text(header, encoding="utf-8")
        for name in ("camera_isp.c", "camera_isp.h", "camera_merge.h"):
            (tmp / "more" / name).write_text((ROOT / "userspace/camera27" / name).read_text(encoding="utf-8"), encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-w", "-I", str(tmp / "fake"), "-I", str(tmp / "more"), "-I", str(ROOT / "userspace/camera27"),
                        str(tmp / "t.c"), "-o", str(tmp / "more/t")], check=True)
        again = subprocess.run([str(tmp / "more/t")], check=True, capture_output=True, text=True).stdout
        assert "the bytes" in said and again == said, "lines are read that are not there any more"
