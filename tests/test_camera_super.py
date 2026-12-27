#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 170: what the other frames' sites saw, in place of guesses (userspace/camera27/camera_super.h, and merge_fine() of camera_merge.h).

A made-up scene with what a guess gets wrong -- letters, hairs, a weave, coloured stripes -- through a made-up lens, taken several
times by a hand that shakes by parts of a site, with the noise light has. The photograph with this step has to be nearer to the scene than without
it, in each order of the colours, under a lens's shade, with frames of other exposures; and where nothing can be learnt (a tripod, a bare
wall, something that walks, a lamp) no worse. Then the headers broken on purpose.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
merge = runpy.run_path(str(ROOT / 'tests/test_camera_merge.py'))
FAKES = runpy.run_path(str(ROOT / 'tests/test_camera_still.py'))['FAKES']
TEST = merge['TEST'][:merge['TEST'].index('int main(void) {\n unpacked();')] + r"""
enum { F = 4, RIM = 16, FW = (W + 2 * RIM) * F, FH = (H + 2 * RIM) * F };
static float world[3][FH][FW], soft[FH][FW];
static uint32_t dice(void) { static uint32_t n = 5; n = n * 1103515245u + 12345u; return n >> 16 & 0x7fff; }
static double wave(double v) { v -= (int)v; v = v < 0 ? v + 1 : v; return v < 0.5 ? 16 * v * (0.5 - v) : -16 * (v - 0.5) * (1 - v); }
static void paint(void) {
 static bool ink[4][7][600]; static float hair[24][3];
 for (int r = 0; r < 4; r++) for (int y = 0; y < 7; y++) for (int x = 0; x < 600; x++) ink[r][y][x] = x % 6 != 5 && (dice() & 1);
 for (int i = 0; i < 24; i++) { double a = 1 - 2.0 * dice() / 32768, b = 1 - 2.0 * dice() / 32768, n = t_exp(-0.5 * t_log(a * a + b * b + 0.01)); hair[i][0] = (float)(a * n); hair[i][1] = (float)(b * n); hair[i][2] = (float)(hair[i][0] * (20 + dice() % 200) + hair[i][1] * (200 + dice() % 160)); }
 for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) { const double u = (x + 0.5) / F - RIM - 0.5, v = (y + 0.5) / F - RIM - 0.5; double c[3] = { 0.3, 0.3, 0.3 };
  if (v < 100) { const int r = (int)((v + 16) / 29); const double q = r == 0 ? 2 : r == 1 ? 1.5 : 1.2; const int i = (int)((v + 16 - r * 29) / q), j = (int)((u + 20) / q); const bool on = r < 4 && i < 7 && j < 600 && j >= 0 && ink[r][i][j];
   for (int k = 0; k < 3; k++) c[k] = r == 3 ? (on ? 0.7 : k == 2 ? 0.4 : 0.08) : on ? 0.04 : 0.65; }
  else if (v < 190 && u < 250) { const double a = wave((u + 0.4 * v) / 4.7), b = wave((0.3 * u - v) / 4.4); c[0] = 0.3 + 0.12 * a; c[1] = 0.25 + 0.1 * a + 0.08 * b; c[2] = 0.2 + 0.08 * b; }
  else if (v > 190 && u < 250) { c[0] = 0.5; c[1] = 0.45; c[2] = 0.4; for (int i = 0; i < 24; i++) { const double d = hair[i][0] * u + hair[i][1] * v - hair[i][2]; if (d > -0.3 && d < 0.3) c[0] = c[1] = c[2] = 0.05; } }
  else if (v > 290 && u > 260 && u < 380) { c[0] = 0.2 + 0.1 * wave(u / 5.3); c[1] = 0.4; c[2] = 0.12 + 0.05 * wave(v / 4.7); }
  for (int k = 0; k < 3; k++) world[k][y][x] = (float)c[k]; }
 /* the lens, a bell of 0.6 sites, and the site itself, a square */
 float bell_[9], all = 0, w[24] = { 0 }; for (int i = 0; i < 9; i++) { bell_[i] = (float)t_exp(-0.5 * i * i / (0.36 * F * F)); all += (i ? 2 : 1) * bell_[i]; }
 for (int i = -8; i <= 8; i++) for (int d = 0; d < F; d++) w[i + 8 + d] += bell_[i < 0 ? -i : i] / all / F;
 for (int k = 0; k < 3; k++) {
  for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) { float v = 0; for (int i = 0; i < 20; i++) { int q = x + i - 9; q = q < 0 ? 0 : q >= FW ? FW - 1 : q; v += w[i] * world[k][y][q]; } soft[y][x] = v; }
  for (int y = 0; y < FH; y++) for (int x = 0; x < FW; x++) { float v = 0; for (int i = 0; i < 20; i++) { int q = y + i - 9; q = q < 0 ? 0 : q >= FH ? FH - 1 : q; v += w[i] * soft[q][x]; } world[k][y][x] = v; } }
}
static bool walks, lamp; static double shade_by;
static void seen(double x, double y, int n, double c[3]) {
 const double u = F * (x + RIM) + 1, v = F * (y + RIM) + 1; const int i = (int)u, j = (int)v; const float s = (float)(u - i), t = (float)(v - j);
 for (int k = 0; k < 3; k++) { const float *p = &world[k][j][i]; c[k] = (p[0] * (1 - s) + p[1] * s) * (1 - t) + (p[FW] * (1 - s) + p[FW + 1] * s) * t; }
 if (walks) { double a = x - (262 + 26 * n); if (a > 0 && a < 30 && y > 110 && y < 280) c[0] = c[1] = c[2] = 0.02; a = y - (100 + 17 * n); if (x > 400 && x < 470 && a > 0 && a < 60) { c[0] = 0.42; c[1] = 0.24; c[2] = 0.42; } }
 if (lamp) { const double a = x - 330, b = y - 200; if (a * a + b * b < 40 * 40) c[0] = c[1] = c[2] = 3; }
}
static double shaded(double x, double y) { const double a = x / W - 0.5, b = y / H - 0.5; return 1 / (1 + shade_by * (a * a + b * b)); }
static uint8_t *take(struct hakios_camera_frame *g, int n, struct hand h, uint32_t order, float gain, double light, int broken) {
 int r, b; cell_places(order, &r, &b); memset(g, 0, sizeof *g); memcpy(g->magic, HAKIOS_CAMERA_MAGIC, 8); g->header_bytes = sizeof *g; g->width = W; g->height = H - 4; g->stride = W / 4 * 5; g->format = 1; g->bayer = order; g->black = 64;
 g->gain = (uint32_t)(32 * gain); g->gain_unity = 32; g->gain_max = 512; g->sensor = 1; g->exposure_lines = (uint32_t)(1000 * light); g->whole = 2; uint8_t *of = calloc(1, (size_t)g->stride * H); const struct still_grain q = still_grain(g);
 for (int y = 0; y < H - 4; y++) for (int x = 0; x < W; x++) { const int site = (y & 1) * 2 + (x & 1), c = site == r ? 0 : site == b ? 2 : 1; double v[3];
  seen(x + h.x - h.turn * (y - H / 2.0), y + h.y + h.turn * (x - W / 2.0), n, v); double z = v[c] / gains[c] * WHITE * light * shaded(x, y); z += bell() / t_exp(-0.5 * t_log(z * q.per + q.reading));
  int d = (int)(z + 64.5); d = d < 0 ? 0 : d > 1023 ? 1023 : d; if (broken && (y * W + x) % broken == broken / 2) d = 750; uint8_t *o = of + (size_t)y * g->stride + x / 4 * 5; o[x % 4] = (uint8_t)(d >> 2); o[4] = (uint8_t)(o[4] | (d & 3) << (2 * (x % 4))); }
 return of; }
static uint8_t la[H * W], ca[H / 2 * W], lb[H * W], cb[H / 2 * W];
/* a place's square error in brightness and in colour */
static void off_by(const uint8_t *l, const uint8_t *c, struct hand h, int n, const int a[4], double e[2]) {
 int m = 0; e[0] = e[1] = 0;
 for (int y = a[1]; y < a[3]; y += 2) for (int x = a[0]; x < a[2]; x += 2) { double t[3] = { 0, 0, 0 };
  for (int s = 0; s < 4; s++) { double v[3], p[3]; const int i = x + (s & 1), j = y + (s >> 1); seen(i + h.x, j + h.y, n, v); for (int k = 0; k < 3; k++) { const float at = (float)(v[k] * LUT_WHITE); const int q = at > 4094 ? 4094 : (int)at; p[k] = isp.curve[q] + (isp.curve[q + 1] - isp.curve[q]) * (at > 4095 ? 1 : at - (float)q); }
   const double is = 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2], d = l[j * W + i] - is; e[0] += d * d / 4; t[0] += is / 4; t[1] += (p[2] - is) * 0.564 / 4; t[2] += (p[0] - is) * 0.713 / 4; }
  const double u = c[y / 2 * W + x] - 128 - t[1], v = c[y / 2 * W + x + 1] - 128 - t[2]; e[1] += (u * u + v * v) / 2; m++; }
 e[0] /= m; e[1] /= m; }
static void draw(unsigned first, uint8_t *l, uint8_t *c, isp_apply *run) { isp_render_still(&isp, &f[first], raw[first], l, W, c, W, W, H - 4, false, run); }
static double board(const int a[4]) { /* the worst block whose sites are raised and lowered in turn */
 double worst = 0; for (int y = a[1]; y < a[3]; y += 8) for (int x = a[0]; x < a[2]; x += 8) { double s = 0; for (int i = 0; i < 64; i++) s += ((i ^ i >> 3) & 1 ? -1 : 1) * (lb[(y + i / 8) * W + x + i % 8] - la[(y + i / 8) * W + x + i % 8]); s = s < 0 ? -s : s; worst = s / 64 > worst ? s / 64 : worst; } return worst; }
static const int whole_[4] = { 16, 16, W - 16, H - 24 }, wall[4] = { 392, 112, 496, 272 }, path[4] = { 296, 112, 392, 272 }, detail[4] = { 16, 16, 248, 352 };
struct photo_of { const char *what; unsigned frames; float gain; struct hand by; uint32_t order; double light; int broken; int brightness, colour; };
static void one(const struct photo_of *p) {
 static const double way[6][2] = { { 0, 0 }, { 0.68, -1.3 }, { -1.85, 0.59 }, { 2.27, 1.92 }, { -0.32, -2.21 }, { 3.06, 0.13 } }; struct hand h[6]; const struct hakios_camera_frame *q[6]; const uint8_t *of[6]; unsigned first; double a[2], b[2], c[2], d[2];
 for (unsigned i = 0; i < p->frames; i++) { h[i] = (struct hand){ way[i][0] * p->by.x, way[i][1] * p->by.y, i * p->by.turn }; raw[i] = take(&f[i], (int)i, h[i], p->order, p->gain, i != 0 ? p->light : 1, p->broken); q[i] = &f[i]; of[i] = raw[i]; }
 struct isp_merged *m = isp_merge(q, of, p->frames, NULL, NULL, eight_at_once, &first); assert(m != NULL && m->parts == p->frames && m->part[0].f == &f[first] && m->part[0].moved == NULL);
 /* where each is, to a part of a site */
 int near_ = 0, all = 0; for (unsigned k = 1; k < m->parts; k++) { const int n = (int)(m->part[k].f - f); for (int y = 32; y < 330; y += 8) for (int x = 24; x < 240; x += 8) { float to[2]; super_moved(m, &m->part[k], x, y, to);
   const double wx = x + 3.5 + h[first].x - h[first].turn * (y + 3.5 - H / 2.0), wy = y + 3.5 + h[first].y + h[first].turn * (x + 3.5 - W / 2.0); double X = wx, Z = wy; for (int r = 0; r < 4; r++) { X = wx - h[n].x + h[n].turn * (Z - H / 2.0); Z = wy - h[n].y - h[n].turn * (X - W / 2.0); }
   X -= x + 3.5 + to[0]; Z -= y + 3.5 + to[1]; near_ += X * X + Z * Z < 0.04; all++; } }
 isp.merged = m; const unsigned parts = m->parts; m->parts = 0; draw(first, la, ca, eight_at_once); m->parts = parts; draw(first, lb, cb, one_by_one); static uint8_t l2[sizeof lb], c2[sizeof cb]; draw(first, l2, c2, eight_at_once); assert(!memcmp(l2, lb, sizeof lb) && !memcmp(c2, cb, sizeof cb));
 for (uint32_t y = 0, n = 26; y < H - 4; y += n, n = n * 5 % 58 + 2 & ~1u) isp_render_still_nv12(&isp, &f[first], raw[first], l2, W, c2, W, W, H - 4, y, y + n, false); assert(!memcmp(l2, lb, sizeof lb) && !memcmp(c2, cb, sizeof cb));
 assert(m->tally[0] >= m->tally[1] && m->tally[1] > 500); isp.merged = NULL;
 /* and as if the others had seen what the first saw: what is won is won by the hand's moving, and not by what else is different (the last sharpening is half as much) */
 static uint8_t l3[sizeof lb], c3[sizeof cb]; struct isp_merged alone = *m; alone.parts = 3; alone.part[1] = alone.part[2] = alone.part[0]; isp.merged = &alone; draw(first, l3, c3, eight_at_once); isp.merged = NULL; double s[2]; off_by(l3, c3, h[first], (int)first, detail, s);
 off_by(la, ca, h[first], (int)first, detail, a); off_by(lb, cb, h[first], (int)first, detail, b); off_by(la, ca, h[first], (int)first, wall, c); off_by(lb, cb, h[first], (int)first, wall, d);
 printf("%s: brightness off by %d, without %d, by the first alone %d (%d%%); the colours %d, %d, %d (%d%%); a wall %d, %d; laid to a fifth of a site %d%%; blocks that look like a chessboard: %d hundredths\n", p->what, (int)(100 * b[0]), (int)(100 * a[0]), (int)(100 * s[0]), (int)(100 * b[0] / s[0]), (int)(100 * b[1]), (int)(100 * a[1]), (int)(100 * s[1]), (int)(100 * b[1] / s[1]),
  (int)(100 * d[0]), (int)(100 * c[0]), 100 * near_ / all, (int)(100 * board(whole_)));
 assert(b[0] < (p->gain > 20 ? 0.75 : 0.5) * a[0] && b[1] < (p->gain > 20 ? 0.88 : 0.8) * a[1] && 100 * b[0] < p->brightness * s[0] && 100 * b[1] < p->colour * s[1]);
 if (!walks) assert(d[0] < 1.05 * c[0] + 0.02 && d[1] < 1.05 * c[1] + 0.02 && 100 * near_ > 60 * all);
 /* the first frame's broken sites, which the first answer has mended, do not come back */
 if (p->broken) { int worst = 0, n = 0; for (int y = 16; y < H - 24; y++) for (int x = 16; x < W - 16; x++) if ((y * W + x) % p->broken == p->broken / 2) { const int d = lb[y * W + x] - la[y * W + x]; worst = d > worst ? d : worst; n += d > 16; } printf("  a broken site is brighter by %d at most, %d by more than 16\n", worst, n); assert(n <= 9 && worst < 60); }
 if (walks) { double e[2], g[2]; off_by(la, ca, h[first], (int)first, path, e); off_by(lb, cb, h[first], (int)first, path, g); printf("  where somebody went by: %d, without %d; the colours %d, %d; beside the red one %d, %d; %d, %d\n", (int)(100 * g[0]), (int)(100 * e[0]), (int)(100 * g[1]), (int)(100 * e[1]), (int)(100 * d[0]), (int)(100 * c[0]), (int)(100 * d[1]), (int)(100 * c[1]));
  assert(g[0] < 1.05 * e[0] + 0.02 && g[1] < 1.1 * e[1] + 0.02 && d[0] < 1.05 * c[0] && d[1] < 1.1 * c[1] && board(whole_) < 2.5); }
 if (lamp) { const int l[4] = { 280, 150, 380, 250 }; double e[2], g[2]; off_by(la, ca, h[first], (int)first, l, e); off_by(lb, cb, h[first], (int)first, l, g); printf("  about a lamp: %d, without %d; the colours %d, %d\n", (int)(100 * g[0]), (int)(100 * e[0]), (int)(100 * g[1]), (int)(100 * e[1])); assert(g[0] < 1.05 * e[0] && g[1] < 1.1 * e[1]); }
 isp_merged_free(m); for (unsigned i = 0; i < p->frames; i++) free(raw[i]);
}
int main(void) {
 paint(); isp_init(&isp); for (int i = 0; i < 3; i++) isp.wb[i] = gains[i];
 CASES
 /* a lens whose corners get less light, and the table that makes up for it */
 shade_by = 1.6; isp.lsc.on = true; for (int c = 0; c < 3; c++) for (int j = 0; j < LSC_H; j++) for (int i = 0; i < LSC_W; i++) { isp.lsc.gain[c][j][i] = (float)(1 / shaded((double)i / (LSC_W - 1) * (W - 2), (double)j / (LSC_H - 1) * (H - 6))); isp.local[j][i] = 1; }
 one(&(struct photo_of){ "under a lens's shade", 4, 1, { 5, 5, 0.0008 }, 1, 1, 0, SHADE }); shade_by = 0; isp.lsc.on = false;
 walks = true; one(&(struct photo_of){ "somebody walks", 6, 2, { 1, 1, 0 }, 1, 1, 0, 71, 79 }); walks = false;
 lamp = true; one(&(struct photo_of){ "a lamp", 4, 1, { 1, 1, 0 }, 1, 1, 0, 85, 93 }); lamp = false;
 puts("the other frames' sites in place of guesses: passed"); return 0;
}
"""
# (its brightness and its colours, in hundredths of what the first frame alone is off by)
CASES = [("a hand, light", 4, 1, "1, 1, 0.0004", 1, 1, 0, 85, 92), ("a hand, the second order", 4, 1, "1, 1, 0", 0, 1, 0, 86, 88), ("a hand, the third", 4, 1, "-1, 1, 0", 2, 1, 0, 84, 90),
         ("a hand, the fourth", 4, 1, "1, -1, 0", 3, 1, 0, 85, 90), ("a hand, a room", 6, 4, "1.3, 0.9, -0.0004", 1, 1, 0, 68, 80), ("a hand, dark", 6, 32, "1, 1, 0.0003", 1, 1, 0, 80, 88),
         ("another exposure", 4, 1, "1, 1, 0", 1, 1.2, 0, 85, 93), ("broken sites", 4, 1, "1, 1, 0", 1, 1, 2003, 85, 93), ("on a tripod", 4, 1, "0, 0, 0", 1, 1, 0, 102, 102)]
TEST = TEST.replace("CASES", "\n ".join('one(&(struct photo_of){ "%s", %d, %d, { %s }, %d, %s, %d, %d, %d });' % c for c in CASES)).replace("SHADE", "97, 94")
# memory as it comes is not empty, nor what the last photograph left there: who reads what was never written is found out
assert TEST.count('#include "camera_isp.c"') == 1
TEST = TEST.replace('#include "camera_isp.c"', """#include <stdlib.h>
#include <string.h>
static void *junk(size_t n) { void *p = malloc(n); if (p != NULL) memset(p, 0x4b, n); return p; }
#define malloc junk
#include "camera_isp.c"
#undef malloc""")
BROKEN = [
    ("laid by whole sites", "camera_super.h", "ax = moved[0] - (float)ix, ay = moved[1] - (float)iy;", "ax = 0, ay = 0;"),
    ("the part of a site the other way", "camera_super.h", "ax = moved[0] - (float)ix, ay = moved[1] - (float)iy;", "ax = (float)ix - moved[0], ay = (float)iy - moved[1];"),
    ("red and blue taken from beside", "camera_super.h", "(float)(k0 - 1 - column) * 0.5f - 0.5f * ax + 2", "(float)(k0 - 1 - column) * 0.5f - 0.5f * ax + 1"),
    ("green given to the wrong places", "camera_super.h", "((l ^ odd ^ green) & 1) != 0 ? step : ~step", "((l ^ odd ^ green) & 1) == 0 ? step : ~step"),
    ("the shares of the other places", "camera_super.h", "const bool in = ((e ^ odd) & 1) == green;", "const bool in = ((e ^ odd) & 1) != green;"),
    ("red's places those of the others", "camera_super.h", "u_[n] = ((ix ^ n) & 1) != 0 ?", "u_[n] = ((ix ^ n) & 1) == 0 ?"),
    ("the lens's shade forgotten", "camera_super.h", "if (!isp->lsc.on) {", "if (true) {"),
    ("another exposure's sites as they are", "camera_super.h", "const float times = a->times * s->p.wb[c];", "const float times = s->p.wb[c];"),
    ("who walks has a say", "camera_super.h", "says = 1 / (1 + strange * strange);", "says = 1 / (1 + 0 * strange);"),
    ("another colour as bright not seen", "camera_super.h", " + means / tint)", " + 0 * means / tint)"),
    ("noise taken for what was seen", "camera_super.h", "#define SUPER_NOISE     6.0f", "#define SUPER_NOISE     0.0f"),
    ("a lamp's sites believed", "camera_super.h", "(int)(0.9f * WHITE)", "(int)(9 * WHITE)"),
    ("a broken site believed", "camera_super.h", "f.most = 4 * ", "f.most = 1000 + 4 * "),
    ("red not held against the new green", "camera_super.h", "(u * u + n2 + 1e-6f) - v;", "(u * u + n2 + 1e-6f);"),
    ("begun too late for its blocks", "camera_still.h", "s->super ? STILL_PAD - 2 : STILL_PAD - 10", "s->super ? STILL_PAD - 10 : STILL_PAD - 10"),
    ("a block before its cells are there", "camera_still.h", "(2 * s->green_to - 4) & ~(SUPER_SIDE - 1)", "(2 * s->green_to + 4) & ~(SUPER_SIDE - 1)"),
    ("led the wrong way", "camera_merge.h", "dx -= right;", "dx += right;"),
    ("not led at all", "camera_merge.h", "round < 3 && good; round++", "round < 0 && good; round++"),
    ("a wall that knows better than the picture", "camera_merge.h", "x = little * to[0];", "x = 0 * to[0];"),
]

if __name__ == "__main__":
    CAMERA = ROOT / "userspace/camera27"
    HEADERS = {n: (CAMERA / n).read_text(encoding="utf-8") for n in ("camera_isp.c", "camera_isp.h", "camera_still.h", "camera_super.h", "camera_merge.h")}
    flags = ["-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable"]
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        (tmp / "t.c").write_text(TEST)
        subprocess.run(["cc", *flags, "-I", str(tmp / "fake"), "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        subprocess.run([str(tmp / "t")], check=True)
        assert "cam_super" in (CAMERA / "camera_device.c").read_text(encoding="utf-8")

        def broken(i):
            what, name, old, new = BROKEN[i]
            assert HEADERS[name].count(old) == 1, (what, HEADERS[name].count(old))
            at = tmp / f"b{i}"
            at.mkdir()
            for n, text in HEADERS.items():
                (at / n).write_text(text.replace(old, new) if n == name else text, encoding="utf-8")
            subprocess.run(["cc", *flags, "-w", "-I", str(tmp / "fake"), "-I", str(at), "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(at / "t")], check=True)
            return what, subprocess.run([str(at / "t")], capture_output=True, timeout=100).returncode

        with ThreadPoolExecutor(5) as pool:
            missed = [what for what, code in pool.map(broken, range(len(BROKEN))) if code == 0]
        assert not missed, f"not noticed: {missed}"
        print(f"{len(BROKEN)} headers broken on purpose noticed")
