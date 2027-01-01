#!/usr/bin/env python3
"""The Camera app's moving picture (userspace/camera27/camera_isp.c), made fast, beside the plain sums.

A made-up scene as a sensor would give it (RAW10, each of the four orders), rendered whole and in the pieces the library
renders it in, turned, zoomed, with lens shading and at a high gain, in both ranges; every byte within a step or two of what
the sums give when they are done one pixel at a time; nothing written outside the picture.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
FAKES = {
    # no file is read here, and what the picture needs of libm is a few series
    "fcntl.h": "#pragma once\n#define O_RDONLY 0\nstatic inline int open(const char *p, int f) { (void)p; (void)f; return -1; }\n",
    "unistd.h": "#pragma once\n#include <stddef.h>\nstatic inline long read(int f, void *p, size_t n) { (void)f; (void)p; (void)n; return -1; }\n"
                "static inline int close(int f) { (void)f; return 0; }\n",
    "sys/stat.h": "#pragma once\nstruct stat { long st_size; };\nstatic inline int fstat(int f, struct stat *s) { (void)f; s->st_size = 0; return -1; }\n",
    "math.h": r"""#pragma once
static inline double t_log(double x) {
 int n = 0; double y, z, t, s = 0;
 while (x > 1.5) { x /= 2; n++; }
 while (x < 0.75) { x *= 2; n--; }
 y = (x - 1) / (x + 1); z = y * y; t = y;
 for (int i = 1; i < 40; i += 2, t *= z) s += t / i;
 return 2 * s + n * 0.69314718055994531;
}
static inline double t_exp(double x) {
 int n = (int)(x / 0.69314718055994531); double t = 1, s = 1;
 x -= n * 0.69314718055994531;
 for (int i = 1; i < 24; i++) { t *= x / i; s += t; }
 for (; n > 0; n--) s *= 2;
 for (; n < 0; n++) s /= 2;
 return s;
}
#define pow(a, b) t_exp((b) * t_log(a))
#define logf(a) ((float)t_log(a))
#define expf(a) ((float)t_exp(a))
#define log(a) t_log(a)
#define log2f(a) ((float)(t_log(a) / 0.69314718055994531))
#define powf(a, b) ((float)t_exp((b) * t_log(a)))
#define cbrtf(a) ((float)t_exp(t_log(a) / 3))
#define sqrtf(a) __builtin_sqrtf(a)
#define fabsf(a) __builtin_fabsf(a)
#define INFINITY __builtin_inff()
""",
}
TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static int slow;
static char *test_getenv(const char *name) { static char one[] = "1"; assert(!strcmp(name, "HAKIOS_ISP_SLOW")); return slow ? one : NULL; }
#define getenv test_getenv
#define __thread
#include "camera_isp.c"

static uint32_t noise_state = 1;
static int noise(int most) { noise_state = noise_state * 1103515245u + 12345u; return (int)(noise_state >> 16 & 0x7fff) % (2 * most + 1) - most; }

/* a frame: slopes of colour, a bright round thing, a dark bar, and noise */
static uint8_t *scene(struct hakios_camera_frame *f, uint32_t w, uint32_t h, uint32_t bayer, uint32_t gain, int noisy) {
 uint8_t *raw; int r, b;
 memset(f, 0, sizeof *f);
 memcpy(f->magic, HAKIOS_CAMERA_MAGIC, 8);
 f->header_bytes = sizeof *f; f->width = w; f->height = h; f->stride = w / 4 * 5; f->format = 1; f->bayer = bayer; f->black = 64;
 f->gain = gain; f->gain_unity = 32; f->gain_max = 512; f->sequence = 1;
 raw = calloc(1, (size_t)f->stride * h); assert(raw != NULL);
 cell_places(bayer, &r, &b);
 for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
  int site = (int)((y & 1) * 2 + (x & 1)), cx = (int)(x / 2) - (int)w / 6, cy = (int)(y / 2) - (int)h / 5;
  int v = site == r ? 60 + (int)(x * 300 / w) : site == b ? 40 + (int)(y * 250 / h) : 90 + (int)((x + y) * 350 / (w + h));
  if (cx * cx + cy * cy < (int)(h * h / 150)) v = site == r ? 700 : site == b ? 350 : 1100;
  if (x > w * 7 / 10 && x < w * 7 / 10 + 14) v = 4;
  v += 64 + noise(noisy); v = v < 0 ? 0 : v > 1023 ? 1023 : v;
  uint8_t *g = raw + (size_t)y * f->stride + x / 4 * 5;
  g[x % 4] = (uint8_t)(v >> 2); g[4] = (uint8_t)(g[4] | (v & 3) << (2 * (x % 4)));
 }
 return raw;
}

/* the same picture the long way: cells one by one, then each pixel between four of them, nothing rounded before the end */
static double *cell_rgb;
static void plain_cells(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw) {
 int W = (int)f->width / 2, H = (int)f->height / 2, r, b; struct pipe p;
 float gain = (float)f->gain / f->gain_unity, smooth = gain <= 2 ? 0 : gain >= 16 ? 0.5f : 0.5f * (gain - 2) / 14;
 cell_rgb = malloc(sizeof(double) * 3 * (size_t)W * (size_t)H); assert(cell_rgb != NULL);
 cell_places(f->bayer, &r, &b); pipe_init(isp, &p);
 for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
  double m[3] = { 0, 0, 0 }, own = 0; int n = 0; float gains[3] = { 1, 1, 1 }; uint8_t rgb[3];
  for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
   int v[4], g = 0;
   if (x + dx < 0 || x + dx >= W || y + dy < 0 || y + dy >= H) continue;
   cell(raw + (size_t)(y + dy) * 2 * f->stride, f, (uint32_t)(x + dx), v);
   for (int j = 0; j < 4; j++) g += j != r && j != b ? v[j] : 0;
   m[0] += v[r]; m[1] += g * 0.5; m[2] += v[b]; n++;
   if (!dx && !dy) own = g * 0.5;
  }
  double G = own + smooth * (m[1] / n - own), R = G + (m[0] - m[1]) / n, B = G + (m[2] - m[1]) / n;
  if (isp->lsc.on) lsc_at(isp, (float)x / (W - 1), (float)y / (H - 1), gains);
  pixel(isp, &p, (float)R * gains[0], (float)G * gains[1], (float)B * gains[2], rgb);
  for (int c = 0; c < 3; c++) cell_rgb[(y * W + x) * 3 + c] = rgb[c];
 }
}
static double plain_at(double fx, double fy, int W, int H, int c) {
 int x = fx < 0 ? 0 : (int)fx, y = fy < 0 ? 0 : (int)fy; double tx, ty;
 x = x > W - 2 ? W - 2 : x; y = y > H - 2 ? H - 2 : y; tx = fx - x; ty = fy - y;
 tx = tx < 0 ? 0 : tx > 1 ? 1 : tx; ty = ty < 0 ? 0 : ty > 1 ? 1 : ty;
 const double *a = cell_rgb + (y * W + x) * 3 + c, *z = a + 3 * W;
 return (a[0] * (1 - tx) + a[3] * tx) * (1 - ty) + (z[0] * (1 - tx) + z[3] * tx) * ty;
}

static int worst_y, worst_c; static unsigned long beyond, looked;    /* (how many of Y are more than a step away) */
static uint32_t all_bytes = 2166136261u;                         /* what every picture was, for one way beside the other */
static void sum_up(const uint8_t *p, size_t n) { for (size_t i = 0; i < n; i++) all_bytes = (all_bytes ^ p[i]) * 16777619u; }
static void compare(const struct isp *isp, const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t w, uint32_t h, bool video) {
 const size_t ys = w + 13, cs = w + 1 + 9; const uint32_t ch = (h + 1) / 2;
 uint8_t *y = malloc(ys * h + 32), *c = malloc(cs * ch + 32), *y2 = malloc(ys * h + 32), *c2 = malloc(cs * ch + 32);
 uint32_t x0, y0, cw, chh, piece; const int W = (int)f->width / 2, H = (int)f->height / 2;
 assert(y && c && y2 && c2);
 memset(y, 0xEE, ys * h + 32); memset(c, 0xEE, cs * ch + 32); memset(y2, 0xEE, ys * h + 32); memset(c2, 0xEE, cs * ch + 32);
 crop(isp, f, w, h, &x0, &y0, &cw, &chh);
 assert(cw < w && chh < h);                                       /* what this is about: a picture larger than its cells */
 isp_render_nv12(isp, f, raw, y, ys, c, cs, w, h, 0, h, video);
 sum_up(y, ys * h); sum_up(c, cs * ch);
 /* in 32 pieces, as camera_device.c cuts it: the same bytes */
 piece = ((h / 32) + 2) & ~1u;
 for (uint32_t at = 0; at < h; at += piece) isp_render_nv12(isp, f, raw, y2, ys, c2, cs, w, h, at, at + piece, video);
 assert(!memcmp(y, y2, ys * h + 32) && !memcmp(c, c2, cs * ch + 32));
 plain_cells(isp, f, raw);
 double kr = video ? 219.0 / 255 : 1, kc = video ? 224.0 / 255 : 1, oy = video ? 16 : 0;
 for (uint32_t j = 0; j < h; j++) {
  for (uint32_t i = 0; i < w; i++) {
   double fx = x0 + ((isp->turned ? w - 1 - i : i) + 0.5) * cw / w - 0.5, fy = y0 + ((isp->turned ? h - 1 - j : j) + 0.5) * chh / h - 0.5;
   double Y = oy + kr * (0.299 * plain_at(fx, fy, W, H, 0) + 0.587 * plain_at(fx, fy, W, H, 1) + 0.114 * plain_at(fx, fy, W, H, 2));
   int d = (int)(Y + 0.5) - y[j * ys + i]; d = d < 0 ? -d : d; worst_y = d > worst_y ? d : worst_y; beyond += d > 1; looked++;
  }
  for (size_t i = w; i < ys; i++) assert(y[j * ys + i] == 0xEE);
 }
 for (uint32_t j = 0; j < ch; j++) {
  for (uint32_t i = 0; i < (w + 1) / 2; i++) {
   double s[3] = { 0, 0, 0 }, n = 0;
   for (uint32_t q = 0; q < 4; q++) {
    uint32_t px = 2 * i + (q & 1), py = 2 * j + (q >> 1);
    if (px >= w || py >= h) continue;
    double fx = x0 + ((isp->turned ? w - 1 - px : px) + 0.5) * cw / w - 0.5, fy = y0 + ((isp->turned ? h - 1 - py : py) + 0.5) * chh / h - 0.5;
    for (int k = 0; k < 3; k++) s[k] += plain_at(fx, fy, W, H, k);
    n++;
   }
   double cb = 128 + kc * (-0.168736 * s[0] - 0.331264 * s[1] + 0.5 * s[2]) / n, cr = 128 + kc * (0.5 * s[0] - 0.418688 * s[1] - 0.081312 * s[2]) / n;
   int d = (int)(cb + 0.5) - c[j * cs + 2 * i]; d = d < 0 ? -d : d; worst_c = d > worst_c ? d : worst_c;
   d = (int)(cr + 0.5) - c[j * cs + 2 * i + 1]; d = d < 0 ? -d : d; worst_c = d > worst_c ? d : worst_c;
  }
  for (size_t i = (w + 1) / 2 * 2; i < cs; i++) assert(c[j * cs + i] == 0xEE);
 }
 for (int i = 0; i < 32; i++) assert(y[ys * h + (size_t)i] == 0xEE && c[cs * ch + (size_t)i] == 0xEE);
 free(cell_rgb); free(y); free(c); free(y2); free(c2);
}

/* ---- what single pixels show: a grey sheet with fine lines on it, `period` pixels of the sensor each, down or across ---- */
static uint8_t *lines_on_grey(struct hakios_camera_frame *f, uint32_t w, uint32_t h, uint32_t bayer, uint32_t gain, int period, bool across, int swing, int noisy) {
 uint8_t *raw = scene(f, w, h, bayer, gain, 0); int r, b; cell_places(bayer, &r, &b); memset(raw, 0, (size_t)f->stride * h);
 for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
  int site = (int)((y & 1) * 2 + (x & 1)), at = (int)((across ? y : x) % (uint32_t)period), v = 400 + (at * 2 < period ? swing : -swing);
  v = v * (site == r ? 10 : site == b ? 12 : 19) / 19 + 64 + (noisy ? noise(noisy) : 0);
  uint8_t *g = raw + (size_t)y * f->stride + x / 4 * 5; g[x % 4] = (uint8_t)(v >> 2); g[4] = (uint8_t)(g[4] | (v & 3) << (2 * (x % 4)));
 }
 return raw;
}
/* the mean difference between a pixel and the one half a period of the lines away, in steps of Y */
static double contrast(const uint8_t *y, size_t ys, uint32_t w, uint32_t h, int away, bool across) {
 double s = 0; int n = 0;
 for (uint32_t j = 20; j + 20 < h; j++) for (uint32_t i = 20; i + 20 < w; i++) { int d = y[j * ys + i] - (across ? y[(j + (uint32_t)away) * ys + i] : y[j * ys + i + (uint32_t)away]); s += d < 0 ? -d : d; n++; }
 return s / n;
}
static void detail_checks(void) {
 enum { PW = 400, PH = 300, YS = 416 };
 static uint8_t y[YS * PH], u[YS * PH / 2], y2[YS * PH], u2[YS * PH / 2], y3[YS * PH];
 struct hakios_camera_frame f; struct isp isp;
 for (uint32_t bayer = 0; bayer < 4; bayer++) for (int across = 0; across < 2; across++) {
  uint8_t *raw = lines_on_grey(&f, 512, 384, bayer, 32, 4, across, 60, 0);
  isp_init(&isp); isp.wb[0] = 1.9f; isp.wb[2] = 1.6f; assert(isp.detail > 1);
  isp_render_nv12(&isp, &f, raw, y, YS, u, YS, PW, PH, 0, PH, false);
  isp.detail = 0; isp_render_nv12(&isp, &f, raw, y2, YS, u2, YS, PW, PH, 0, PH, false);
  double with = contrast(y, YS, PW, PH, 2, across), without = contrast(y2, YS, PW, PH, 2, across), sum = 0, sum2 = 0;
  for (int i = 0; i < YS * PH; i++) { sum += y[i]; sum2 += y2[i]; }
  if (!bayer) printf("lines of two pixels %s: %d.%d steps of Y between light and dark, %d.%d without the detail\n", across ? "across" : "down", (int)with, (int)(with * 10) % 10, (int)without, (int)(without * 10) % 10);
  assert(with > 1.25 * without && !memcmp(u, u2, sizeof u));      /* seen better, and no colour comes of it */
  assert(sum / sum2 > 0.98 && sum / sum2 < 1.02);                  /* nor light */
  /* finer: every other pixel. The cells have none of it (each is a light and a dark one) */
  free(raw); raw = lines_on_grey(&f, 512, 384, bayer, 32, 2, across, 60, 0);
  isp.detail = 0; isp_render_nv12(&isp, &f, raw, y2, YS, u2, YS, PW, PH, 0, PH, false); assert(contrast(y2, YS, PW, PH, 1, across) < 1);
  free(raw);
 }
 /* nothing to see: nothing added, also with the noise of a dim room; and the more gain the less, none at the top */
 for (int k = 0; k < 3; k++) {
  static const struct { uint32_t gain; int noisy, most; } dim[3] = { { 32, 0, 0 }, { 64, 3, 2 }, { 512, 30, 0 } };
  uint8_t *raw = lines_on_grey(&f, 512, 384, 1, dim[k].gain, 4, false, 0, dim[k].noisy); int most = 0;
  isp_init(&isp); isp.wb[0] = 1.9f; isp.wb[2] = 1.6f; isp_render_nv12(&isp, &f, raw, y, YS, u, YS, PW, PH, 0, PH, false);
  isp.detail = 0; isp_render_nv12(&isp, &f, raw, y2, YS, u2, YS, PW, PH, 0, PH, false);
  for (int i = 0; i < YS * PH; i++) { int d = y[i] - y2[i]; d = d < 0 ? -d : d; most = d > most ? d : most; }
  assert(most <= dim[k].most); free(raw);
 }
 /* a scene, in pieces and turned, zoomed to its edges and in the middle, in both ranges: the same bytes, inside the range */
 for (int k = 0; k < 6; k++) {
  uint8_t *raw = scene(&f, 512, 384, (uint32_t)k & 3, 32, 2); const bool video = k & 1; const uint32_t piece = 12;
  isp_init(&isp); isp.wb[0] = 1.9f; isp.wb[2] = 1.6f; isp.zoom = k < 2 ? 1 : k < 4 ? 1.7f : 9; isp.turned = false;
  memset(y, 0xEE, sizeof y); memset(y2, 0xEE, sizeof y2);
  isp_render_nv12(&isp, &f, raw, y, YS, u, YS, PW, PH, 0, PH, video);
  sum_up(y, sizeof y);
  for (uint32_t at = 0; at < PH; at += piece) isp_render_nv12(&isp, &f, raw, y2, YS, u2, YS, PW, PH, at, at + piece, video);
  assert(!memcmp(y, y2, sizeof y));
  isp.turned = true; isp_render_nv12(&isp, &f, raw, y3, YS, u2, YS, PW, PH, 0, PH, video);
  for (int j = 0; j < PH; j++) for (int i = 0; i < YS; i++) {
   if (i >= PW) { assert(y[j * YS + i] == 0xEE); continue; }
   int d = y[j * YS + i] - y3[(PH - 1 - j) * YS + PW - 1 - i]; assert(d >= -2 && d <= 2);
   assert(!video || (y[j * YS + i] >= 16 && y[j * YS + i] <= 235));
  }
  free(raw);
 }
}

int main(void) {
 struct isp isp; struct hakios_camera_frame f; uint8_t *raw;
 static const struct { uint32_t w, h, bayer, gain; int noisy; uint32_t pw, ph; float zoom; bool turned, video, lsc, ccm; } cases[] = {
  { 512, 384, 1, 32, 2, 400, 300, 1, false, false, false, false },        /* the back camera's picture, a quarter the size */
  { 512, 384, 1, 512, 25, 400, 300, 1, false, false, true, true },        /* in the dark, with a tuning */
  { 456, 342, 1, 160, 8, 400, 300, 1, true, false, true, true },          /* the front one's, turned */
  { 512, 384, 0, 64, 4, 400, 226, 1.3f, false, true, true, true },        /* a film's shape, zoomed */
  { 512, 384, 2, 32, 3, 333, 251, 1.95f, true, true, false, true },       /* odd sizes */
  { 512, 384, 3, 32, 0, 640, 480, 16, false, false, true, false },        /* as near as it goes */
 };
 for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
  isp_init(&isp);
  isp.wb[0] = 1.9f; isp.wb[2] = 1.6f; isp.digital = i & 1 ? 1.2f : 1;
  isp.zoom = cases[i].zoom; isp.turned = cases[i].turned; isp.lsc.on = cases[i].lsc;
  isp.detail = 0;                                                 /* (the cells alone; the detail has its own checks, below) */
  for (int c = 0; c < 3; c++) for (int gy = 0; gy < LSC_H; gy++) for (int gx = 0; gx < LSC_W; gx++) {
   float dx = (gx - 8) / 8.0f, dy = (gy - 6) / 6.0f;
   isp.lsc.gain[c][gy][gx] = 1 + (0.5f + 0.1f * (float)c) * (dx * dx + dy * dy);
  }
  if (cases[i].ccm) isp_set_ccm(&isp, (const float[9]){ 1.7f, -0.5f, -0.2f, -0.3f, 1.6f, -0.3f, 0, -0.6f, 1.6f });
  raw = scene(&f, cases[i].w, cases[i].h, cases[i].bayer, cases[i].gain, cases[i].noisy);
  worst_y = worst_c = 0; beyond = looked = 0;
  compare(&isp, &f, raw, cases[i].pw, cases[i].ph, cases[i].video);
  printf("case %u: Y within %d (%lu of %lu more than 1), colours within %d\n", i, worst_y, beyond, looked, worst_c);
  assert(worst_y <= 2 && beyond * 1000 < looked && worst_c <= 3);
  free(raw);
 }
 detail_checks();
 /* a picture no larger than its cells is not this way's, and a frame's own black level is the one taken off */
 isp_init(&isp); raw = scene(&f, 512, 384, 1, 32, 0);
 uint8_t *y = malloc(200 * 150), *c = malloc(200 * 75); assert(y && c);
 assert(!render_nv12_magnified(&isp, &f, raw, y, 200, c, 200, 200, 150, 0, 150, false));
 int v[4], w[4]; cell(raw, &f, 5, v); f.black = 60; cell(raw, &f, 5, w); assert(w[0] == v[0] + 4 && w[3] == v[3] + 4);
 /* the working memory is a piece's, whoever draws it, and goes when a camera closes */
 assert(scratches[0].have != 0 && !scratches[0].taken && scratches[1].memory == NULL); isp_rest();
 for (int i = 0; i < SCRATCHES; i++) assert(scratches[i].memory == NULL && scratches[i].have == 0 && !scratches[i].taken);
 free(raw); free(y); free(c);
 printf("all the bytes: %08x\n", (unsigned)all_bytes);
 puts("camera picture tests passed");
 return 0;
}
'''
# The phone's processor picks bytes by a list and sums eight products in one step; these are the few steps of it that the picture
# uses, one number at a time, so that the way the phone goes is tried on a computer that has none of them.
NEON = r"""#pragma once
#include <stdint.h>
typedef struct { uint8_t v[16]; } uint8x16_t; typedef struct { uint8_t v[8]; } uint8x8_t;
typedef struct { uint16_t v[8]; } uint16x8_t; typedef struct { uint16_t v[4]; } uint16x4_t; typedef struct { uint32_t v[4]; } uint32x4_t;
typedef struct { uint8x16_t val[2]; } uint8x16x2_t; typedef struct { uint8x8_t val[2]; } uint8x8x2_t;
#define EACH(n) for (int i = 0; i < (n); i++)
static inline uint8x16_t vld1q_u8(const uint8_t *p) { uint8x16_t r; EACH(16) r.v[i] = p[i]; return r; }
static inline uint16x8_t vld1q_u16(const uint16_t *p) { uint16x8_t r; EACH(8) r.v[i] = p[i]; return r; }
static inline void vst1_u8(uint8_t *p, uint8x8_t a) { EACH(8) p[i] = a.v[i]; }
static inline void vst2_u8(uint8_t *p, uint8x8x2_t a) { EACH(8) { p[2 * i] = a.val[0].v[i]; p[2 * i + 1] = a.val[1].v[i]; } }
static inline uint8x16_t vqtbl2q_u8(uint8x16x2_t t, uint8x16_t at) { uint8x16_t r; EACH(16) r.v[i] = at.v[i] < 32 ? t.val[at.v[i] >> 4].v[at.v[i] & 15] : 0; return r; }
static inline uint16x8_t vreinterpretq_u16_u8(uint8x16_t a) { uint16x8_t r; EACH(8) r.v[i] = (uint16_t)(a.v[2 * i] | a.v[2 * i + 1] << 8); return r; }
static inline uint16x8_t vdupq_n_u16(uint16_t a) { uint16x8_t r; EACH(8) r.v[i] = a; return r; }
static inline uint32x4_t vdupq_n_u32(uint32_t a) { uint32x4_t r; EACH(4) r.v[i] = a; return r; }
static inline uint16x8_t vsubq_u16(uint16x8_t a, uint16x8_t b) { EACH(8) a.v[i] = (uint16_t)(a.v[i] - b.v[i]); return a; }
static inline uint16x4_t vget_low_u16(uint16x8_t a) { uint16x4_t r; EACH(4) r.v[i] = a.v[i]; return r; }
static inline uint16x4_t vget_high_u16(uint16x8_t a) { uint16x4_t r; EACH(4) r.v[i] = a.v[4 + i]; return r; }
static inline uint32x4_t vmull_u16(uint16x4_t a, uint16x4_t b) { uint32x4_t r; EACH(4) r.v[i] = (uint32_t)a.v[i] * b.v[i]; return r; }
static inline uint32x4_t vmlal_u16(uint32x4_t s, uint16x4_t a, uint16x4_t b) { EACH(4) s.v[i] += (uint32_t)a.v[i] * b.v[i]; return s; }
static inline uint16x4_t vrshrn_n_u32(uint32x4_t a, int n) { uint16x4_t r; EACH(4) r.v[i] = (uint16_t)(((uint64_t)a.v[i] + (1u << (n - 1))) >> n); return r; }
static inline uint32x4_t vrshrq_n_u32(uint32x4_t a, int n) { EACH(4) a.v[i] = (uint32_t)(((uint64_t)a.v[i] + (1u << (n - 1))) >> n); return a; }
static inline uint16x4_t vmovn_u32(uint32x4_t a) { uint16x4_t r; EACH(4) r.v[i] = (uint16_t)a.v[i]; return r; }
static inline uint8x8_t vmovn_u16(uint16x8_t a) { uint8x8_t r; EACH(8) r.v[i] = (uint8_t)a.v[i]; return r; }
static inline uint16x8_t vcombine_u16(uint16x4_t a, uint16x4_t b) { uint16x8_t r; EACH(4) { r.v[i] = a.v[i]; r.v[4 + i] = b.v[i]; } return r; }
typedef struct { int16_t v[8]; } int16x8_t; typedef struct { int16_t v[4]; } int16x4_t; typedef struct { int32_t v[4]; } int32x4_t;
static inline int16_t t_s16(int64_t a) { return (int16_t)(a > 32767 ? 32767 : a < -32768 ? -32768 : a); }
static inline uint16_t t_u16(int64_t a) { return (uint16_t)(a > 65535 ? 65535 : a < 0 ? 0 : a); }
static inline int16x8_t vld1q_s16(const int16_t *p) { int16x8_t r; EACH(8) r.v[i] = p[i]; return r; }
static inline void vst1q_u16(uint16_t *p, uint16x8_t a) { EACH(8) p[i] = a.v[i]; }
static inline uint16x8_t vshlq_n_u16(uint16x8_t a, int n) { EACH(8) a.v[i] = (uint16_t)(a.v[i] << n); return a; }
static inline int16x8_t vdupq_n_s16(int16_t a) { int16x8_t r; EACH(8) r.v[i] = a; return r; }
static inline int16x8_t vaddq_s16(int16x8_t a, int16x8_t b) { EACH(8) a.v[i] = (int16_t)(a.v[i] + b.v[i]); return a; }
static inline int16x8_t vqaddq_s16(int16x8_t a, int16x8_t b) { EACH(8) a.v[i] = t_s16(a.v[i] + b.v[i]); return a; }
static inline int16x8_t vqsubq_s16(int16x8_t a, int16x8_t b) { EACH(8) a.v[i] = t_s16(a.v[i] - b.v[i]); return a; }
static inline int16x8_t vshlq_n_s16(int16x8_t a, int n) { EACH(8) a.v[i] = (int16_t)((uint16_t)a.v[i] << n); return a; }
static inline int16x8_t vqrdmulhq_n_s16(int16x8_t a, int16_t b) { EACH(8) a.v[i] = t_s16((2 * (int64_t)a.v[i] * b + 32768) >> 16); return a; }
static inline int16x8_t vminq_s16(int16x8_t a, int16x8_t b) { EACH(8) a.v[i] = a.v[i] < b.v[i] ? a.v[i] : b.v[i]; return a; }
static inline uint16x8_t vminq_u16(uint16x8_t a, uint16x8_t b) { EACH(8) a.v[i] = a.v[i] < b.v[i] ? a.v[i] : b.v[i]; return a; }
static inline int16x4_t vget_low_s16(int16x8_t a) { int16x4_t r; EACH(4) r.v[i] = a.v[i]; return r; }
static inline int16x4_t vget_high_s16(int16x8_t a) { int16x4_t r; EACH(4) r.v[i] = a.v[4 + i]; return r; }
static inline int16x8_t vcombine_s16(int16x4_t a, int16x4_t b) { int16x8_t r; EACH(4) { r.v[i] = a.v[i]; r.v[4 + i] = b.v[i]; } return r; }
static inline int32x4_t vmull_s16(int16x4_t a, int16x4_t b) { int32x4_t r; EACH(4) r.v[i] = (int32_t)a.v[i] * b.v[i]; return r; }
static inline int32x4_t vmull_n_s16(int16x4_t a, int16_t b) { int32x4_t r; EACH(4) r.v[i] = (int32_t)a.v[i] * b; return r; }
static inline int32x4_t vmlal_n_s16(int32x4_t s, int16x4_t a, int16_t b) { EACH(4) s.v[i] = (int32_t)((uint32_t)s.v[i] + (uint32_t)((int32_t)a.v[i] * b)); return s; }
static inline int16x4_t vqrshrn_n_s32(int32x4_t a, int n) { int16x4_t r; EACH(4) r.v[i] = t_s16(((int64_t)a.v[i] + (1 << (n - 1))) >> n); return r; }
static inline uint16x4_t vqrshrun_n_s32(int32x4_t a, int n) { uint16x4_t r; EACH(4) r.v[i] = t_u16(((int64_t)a.v[i] + (1 << (n - 1))) >> n); return r; }
static inline uint16x4_t vqrshrn_n_u32(uint32x4_t a, int n) { uint16x4_t r; EACH(4) r.v[i] = t_u16(((int64_t)a.v[i] + (1 << (n - 1))) >> n); return r; }
static inline uint32x4_t vmull_n_u16(uint16x4_t a, uint16_t b) { uint32x4_t r; EACH(4) r.v[i] = (uint32_t)a.v[i] * b; return r; }
static inline uint16x8_t vreinterpretq_u16_s16(int16x8_t a) { uint16x8_t r; EACH(8) r.v[i] = (uint16_t)a.v[i]; return r; }
static inline uint8x8_t vdup_n_u8(uint8_t a) { uint8x8_t r; EACH(8) r.v[i] = a; return r; }
static inline uint16x8_t vmlal_u8(uint16x8_t s, uint8x8_t a, uint8x8_t b) { EACH(8) s.v[i] = (uint16_t)(s.v[i] + a.v[i] * b.v[i]); return s; }
static inline uint16x8_t vmlsl_u8(uint16x8_t s, uint8x8_t a, uint8x8_t b) { EACH(8) s.v[i] = (uint16_t)(s.v[i] - a.v[i] * b.v[i]); return s; }
static inline uint8x8_t vshrn_n_u16(uint16x8_t a, int n) { uint8x8_t r; EACH(8) r.v[i] = (uint8_t)(a.v[i] >> n); return r; }
static inline uint16x8_t vmovl_u8(uint8x8_t a) { uint16x8_t r; EACH(8) r.v[i] = a.v[i]; return r; }
static inline uint8x8_t vcgt_u8(uint8x8_t a, uint8x8_t b) { EACH(8) a.v[i] = a.v[i] > b.v[i] ? 255 : 0; return a; }
static inline uint8x8_t vbsl_u8(uint8x8_t m, uint8x8_t a, uint8x8_t b) { EACH(8) a.v[i] = (uint8_t)((a.v[i] & m.v[i]) | (b.v[i] & ~m.v[i])); return a; }
#undef EACH
"""

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        (tmp / "neon").mkdir()
        (tmp / "neon/arm_neon.h").write_text(NEON)
        (tmp / "t.c").write_text(TEST)
        out = []
        for more in ([], ["-D__ARM_NEON=1", "-I", str(tmp / "neon")]):
            subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-macro-redefined",
                            *more, "-I", str(tmp / "fake"), "-I", str(ROOT / "userspace/camera27"), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
            out.append(subprocess.run([str(tmp / "t")], check=True, capture_output=True, text=True).stdout)
        print(out[0], end="")
        assert out[0] == out[1], out[1]
        print("the same with the phone's own steps")
