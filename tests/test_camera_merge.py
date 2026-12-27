#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""A photograph out of several frames (userspace/camera27/camera_merge.h), beside the scene and beside one frame's.

The made-up scene of tests/test_camera_still.py, six times with other noise, moved by a hand (parts of a site, whole ones, a
little turned) and now and then with somebody walking through or another exposure. The photograph of them all has to be nearer
to the scene than one frame's; where nothing goes together it has to be as good as one frame's; and nothing leaves a ghost.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
still = runpy.run_path(str(ROOT / 'tests/test_camera_still.py'))
TEST = still['TEST'][:still['TEST'].index('int main(void) {')] + r"""
static void one_by_one(size_t n, void *context, void (*work)(void *, size_t)) { for (size_t i = n; i-- > 0;) work(context, i); }

struct hand { double x, y, turn; };
static bool every;             /* round 153: every pixel of the sensor, each with a quarter of the light */
static int walker_w = 40, walker = -1000;      /* a dark post, 40 wide: where it stands in this frame */
/* a frame of the scene as the hand holds the phone; light: the exposure's times */
static uint8_t *shot(struct hakios_camera_frame *f, uint32_t gain, double light, struct hand at, double grains) {
 uint8_t *raw; int r, b;
 memset(f, 0, sizeof *f); memcpy(f->magic, HAKIOS_CAMERA_MAGIC, 8);
 f->header_bytes = sizeof *f; f->width = W; f->height = H; f->stride = W / 4 * 5; f->format = 1; f->bayer = 1; f->black = 64;
 f->gain = gain * 32; f->gain_unity = 32; f->gain_max = 512; f->sequence = 1; f->sensor = 1; f->exposure_lines = (uint32_t)(1000 * light + 0.5); f->whole = every ? 2 : 0;
 raw = calloc(1, (size_t)f->stride * H); assert(raw != NULL);
 cell_places(1, &r, &b);
 for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
  const int site = (int)((y & 1) * 2 + (x & 1)), k = site == r ? 0 : site == b ? 2 : 1; double c[3], v;
  const double u = x + at.x - at.turn * (y - H / 2.0), w = y + at.y + at.turn * (x - W / 2.0);
  scene_at(u, w, c); if (u > walker && u < walker + walker_w) c[0] = c[1] = c[2] = 0.03;
  v = c[k] / gains[k] * WHITE * light;
  { double n = v * gain / grains + STILL_READ * STILL_READ * (0.5 + 0.5 * gain) * (0.5 + 0.5 * gain); n *= every ? 4 : 1; v += bell() / t_exp(-0.5 * t_log(n)); }
  int q = (int)(v + 64.5); q = q < 0 ? 0 : q > 1023 ? 1023 : q;
  uint8_t *g = raw + (size_t)y * f->stride + x / 4 * 5;
  g[x % 4] = (uint8_t)(q >> 2); g[4] = (uint8_t)(g[4] | (q & 3) << (2 * (x % 4)));
 }
 return raw;
}
static struct hakios_camera_frame f[6]; static uint8_t *raw[6]; static struct isp isp;
static void photograph(unsigned first, const struct isp_merged *merged) {
 isp.merged = merged; memset(Y, 0xEE, sizeof Y); memset(C, 0xEE, sizeof C);
 isp_render_still_nv12(&isp, &f[first], raw[first], Y, PW + 11, C, PW + 6, PW, PH, 0, PH, false);
 isp.merged = NULL;
 for (int y = 0; y < PH; y++) for (int x = PW; x < PW + 11; x++) assert(Y[y * (PW + 11) + x] == 0xEE);
}
/* (one after the other, by eight at once, by one that comes late: the same bytes, whoever makes which rows) */
static struct isp_merged *merge_with(unsigned frames, const struct hakios_camera_frame *dark, const uint8_t *dark_raw, unsigned *first) {
 const struct hakios_camera_frame *p[6]; const uint8_t *q[6];
 for (unsigned i = 0; i < 6; i++) { p[i] = &f[i]; q[i] = raw[i]; }
 struct isp_merged *m = isp_merge(p, q, frames, dark, dark_raw, one_by_one, first);
 for (int way = 0; m != NULL && way < 3; way++) { unsigned one; struct isp_merged *o = isp_merge(p, q, frames, dark, dark_raw, eight_at_once, &one);
  assert(o != NULL && one == *first && o->mean == m->mean && o->noise == m->noise && o->per == m->per && o->reading == m->reading && o->moved == m->moved && o->times == m->times);
  assert(!memcmp(o->mosaic, m->mosaic, sizeof(float) * W * H) && !memcmp(o->less, m->less, sizeof(float) * (size_t)m->tiles_w * m->tiles_h)); isp_merged_free(o); }
 return m;
}
static struct isp_merged *merge_of(unsigned frames, unsigned *first) { return merge_with(frames, NULL, NULL, first); }
/* the mean square error of brightness in a field without edges, and in the stripes, five sites wide */
static void places(double e[2]) {
 static const int at[2][4] = { { 200, 90, 310, 240 }, { 20, 280, 210, 370 } }; static const double part[3] = { 0.299, 0.587, 0.114 };
 for (int k = 0; k < 2; k++) { int n = 0; e[k] = 0;
  for (int y = 2 * at[k][1]; y < 2 * at[k][3]; y++) for (int x = 2 * at[k][0]; x < 2 * at[k][2]; x++) { double c[3], l = 0; scene_at((x + 0.5) / 2 - 0.5, (y + 0.5) / 2 - 0.5, c);
   for (int i = 0; i < 3; i++) l += part[i] * isp.gamma[(int)(c[i] * LUT_WHITE + 0.5)]; l -= Y[y * (PW + 11) + x]; e[k] += l * l; n++; }
  e[k] /= n; }
}
/* round 152: five times the light, white in half of the scene, and one more frame with a quarter of it */
static struct hakios_camera_frame fd; static uint8_t *rawd;
static struct isp_merged *lit_merge(void) {
 const struct hakios_camera_frame *p[6]; const uint8_t *q[6]; unsigned first;
 for (unsigned i = 0; i < 6; i++) { p[i] = &f[i]; q[i] = raw[i]; }
 struct isp_merged *m = merge_with(6, &fd, rawd, &first); assert(m != NULL && first == 0); return m;
}
/* what the mosaic is off by, in hundredths of what is there: [0] above the sensor's white, [1] below; [2] the scene's part above */
static void lit_errors(const struct isp_merged *m, double light, int from, int to, double e[3]) {
 int r, b, n[2] = { 0, 0 }; cell_places(1, &r, &b); e[0] = e[1] = 0;
 for (int y = 24; y < H - 24; y++) for (int x = from; x < to; x++) {
  const int site = (y & 1) * 2 + (x & 1), k = site == r ? 0 : site == b ? 2 : 1; double c[3]; scene_at(x, y, c);
  double is = c[k] / gains[k] * WHITE * light, top = 0; for (int i = 0; i < 3; i++) top = c[i] / gains[i] > top ? c[i] / gains[i] : top;
  const int over = top * light > 1; double d = (m->mosaic[y * W + x] - is) / (is + 40); e[over ? 0 : 1] += d < 0 ? -d : d; n[!over]++; }
 for (int k = 0; k < 2; k++) e[k] = n[k] ? 100 * e[k] / n[k] : 0; e[2] = 100.0 * n[0] / (n[0] + n[1]);
}
static double luma_at(int x, int y) { double s = 0; for (int j = -4; j < 5; j++) for (int i = -4; i < 5; i++) s += Y[(2 * y + j) * (PW + 11) + 2 * x + i]; return s / 81; }
static void chroma_at(int x, int y, double c[2]) { c[0] = c[1] = 0; for (int j = -3; j < 4; j++) for (int i = -3; i < 4; i++) { const uint8_t *p = C + (y + j) * (PW + 6) + 2 * (x + i); c[0] += (p[0] - 128) / 49.0; c[1] += (p[1] - 128) / 49.0; } }
static double rail_at(double x) { double v = 0; for (int s = 0; s < 8; s++) { const double u = x + (s - 3.5) / 8; v += (u < W / 3.0 ? 0.12 : u - 40 * (int)(u / 40) < 7 ? 0.06 : 1) / 8; } return v; }
/* rails before the sky, thinner than what is laid over: whatever is white there is of the sky's colour, not half of it the rail's */
static void rails(void) {
 int r, b; static const double sky[3] = { 0.75, 0.9, 1 }; cell_places(1, &r, &b); const double shown = 1.9 * WHITE; struct hakios_camera_frame g[7]; uint8_t *of[7];
 const struct hakios_camera_frame *p[6]; const uint8_t *q[6]; unsigned first;
 for (int k = 0; k < 7; k++) { g[k] = f[0]; g[k].gain = 32; g[k].exposure_lines = k == 6 ? 250 : 1000; of[k] = calloc(1, (size_t)g[k].stride * H);
  const double light = k == 6 ? 0.25 : 1, by = k == 6 ? 1.3 : 0;
  for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const int site = (y & 1) * 2 + (x & 1), c = site == r ? 0 : site == b ? 2 : 1; double v = rail_at(x + by) * sky[c] / gains[c] * shown * light; const double n = v / STILL_GRAINS + STILL_READ * STILL_READ; int z = (int)(v + 64.5 + bell() / t_exp(-0.5 * t_log(n))); z = z < 0 ? 0 : z > 1023 ? 1023 : z;
   uint8_t *t = of[k] + (size_t)y * g[k].stride + x / 4 * 5; t[x % 4] = (uint8_t)(z >> 2); t[4] = (uint8_t)(t[4] | (z & 3) << (2 * (x % 4))); }
  if (k < 6) { p[k] = &g[k]; q[k] = of[k]; } }
 struct isp_merged *m = isp_merge(p, q, 6, &g[6], of[6], one_by_one, &first); assert(m != NULL); printf("  rails: %d hundredths darker\n", (int)(100 * m->times)); assert(m->times > 3.7f && m->times < 4.3f);
 int cells = 0, cyan = 0, red = 0; double level = 0; int sure = 0;
 for (int y = 24; y < H - 24; y += 2) for (int x = W / 3 / 2 * 2 + 40; x < W - 24; x += 2) { double v[3] = { 0, 0, 0 }, is[3] = { 0, 0, 0 };
  for (int s = 0; s < 4; s++) { const int c = s == r ? 0 : s == b ? 2 : 1; v[c] += m->mosaic[(y + (s >> 1)) * W + x + (s & 1)]; is[c] += rail_at(x + (s & 1)) * sky[c] / gains[c] * shown; }
  /* (each against what is there: a rail's edge within a cell is another for each of its sites) */
  const double gr = v[1] / is[1], re = v[0] / is[0]; if (is[1] < 0.25 * 1.8 * shown) continue;
  cells++; cyan += gr > 1.35 * re; red += re > 1.35 * gr; if (x % 40 > 14 && x % 40 < 34) { level += gr; sure++; } }
 printf("  rails before the sky: of %d bright cells %d are green or blue by a third, %d red; the sky between them at %d%%\n", cells, cyan, red, (int)(100 * level / sure));
 assert(cells > 5000 && cyan * 100 < cells && red * 100 < cells && level / sure > 0.97 && level / sure < 1.03);
 isp_merged_free(m); for (int k = 0; k < 7; k++) free(of[k]);
}
static void lights(void) {
 double e[3], none[3]; const double light = 5; struct hakios_camera_command c; struct isp_stats st;
 for (unsigned i = 0; i < 6; i++) raw[i] = shot(&f[i], 2, light, (struct hand){ 0.9 * i, -0.6 * i, 0.0003 * i }, STILL_GRAINS);
 rawd = shot(&fd, 1, light / 2, (struct hand){ -2.6, 1.7, -0.0004 }, STILL_GRAINS); free(rawd);
 rawd = shot(&fd, 2, light / 4, (struct hand){ -2.6, 1.7, -0.0004 }, STILL_GRAINS);
 struct isp_merged *without = merge_of(6, &(unsigned){ 0 }), *m = lit_merge();
 assert(without->times == 1 && m->times > 3.99f && m->times < 4.01f && m->frames == 6);
 lit_errors(without, light, 24, W - 24, none); lit_errors(m, light, 24, W - 24, e);
 printf("the lights: %d%% of the scene over the sensor's white, off by %d%% there (%d%% without the darker frame), by %d%% below it (%d%%)\n", (int)e[2], (int)e[0], (int)none[0], (int)e[1], (int)none[1]);
 assert(e[2] > 30 && e[2] < 80 && e[0] < 4 && none[0] > 3 * e[0] && e[1] < none[1] + 2);
 /* and in the photograph: told apart, not pink, and what is not bright is what it was */
 const float range = isp_range(&isp, m); double pale[2];
 printf("  a white of %d hundredths of the sensor's; without %d\n", (int)(100 * range), (int)(100 * isp_range(&isp, without)));
 assert(range > 2 && range < 3.2f && isp_range(&isp, without) <= 1.1f);
 isp.tone = (struct isp_toned){ 0.8f, 2, 0.004f }; isp_tone_range(&isp, 1); photograph(0, without); double was[4] = { luma_at(20, 120), luma_at(300, 200), luma_at(290, 320), luma_at(40, 60) };
 isp_tone_range(&isp, range); photograph(0, m); double is[4] = { luma_at(20, 120), luma_at(300, 200), luma_at(290, 320), luma_at(40, 60) };
 chroma_at(300, 200, pale);
 printf("  a wall in the shade %d (%d), one in the light %d (%d), a dark field %d (%d); its colour %d %d\n", (int)is[0], (int)was[0], (int)is[1], (int)was[1], (int)is[2], (int)was[2], (int)pale[0], (int)pale[1]);
 assert(was[1] > 250 && is[1] < 249 && is[1] > 200 && is[1] > is[0] + 20 && is[2] > was[2] - 4 && is[2] < was[2] + 4 && __builtin_fabs(pale[0]) < 5 && __builtin_fabs(pale[1]) < 5);
 isp_tone_range(&isp, 1); isp.range = 0; isp_merged_free(m); isp_merged_free(without);
 /* somebody before the light in the darker frame alone, and gone from it alone: no ghost of theirs */
 free(rawd); walker = 240; walker_w = 220; rawd = shot(&fd, 2, light / 4, (struct hand){ 0, 0, 0 }, STILL_GRAINS); m = lit_merge(); isp_tone_range(&isp, isp_range(&isp, m)); photograph(0, m); isp_tone_range(&isp, 1); isp.range = 0;
 printf("  who stood there only in the darker one: %d, beside it %d\n", (int)luma_at(340, 150), (int)luma_at(200, 230)); chroma_at(340, 150, pale);
 assert(luma_at(340, 150) > luma_at(200, 230) - 6 && __builtin_fabs(pale[0]) < 5 && __builtin_fabs(pale[1]) < 5); isp_merged_free(m);
 walker = 330; walker_w = 40; for (unsigned i = 0; i < 6; i++) { free(raw[i]); raw[i] = shot(&f[i], 2, light, (struct hand){ 0, 0, 0 }, STILL_GRAINS); }
 free(rawd); walker = -1000; rawd = shot(&fd, 2, light / 4, (struct hand){ 0, 0, 0 }, STILL_GRAINS); m = lit_merge(); isp_tone_range(&isp, isp_range(&isp, m)); photograph(0, m); isp_tone_range(&isp, 1); isp.range = 0;
 printf("  who had left when it came: %d\n", (int)luma_at(350, 200)); assert(luma_at(350, 200) > 110 && luma_at(350, 200) < 135); isp_merged_free(m);
 /* round 170: one said to be darker that is not (as boot 182's), is by another number, or is dark and says nothing of itself */
 { const uint8_t *said = rawd; uint8_t *as_bright = shot(&fd, 2, light, (struct hand){ -2.6, 1.7, -0.0004 }, STILL_GRAINS); fd.exposure_lines = f[0].exposure_lines / 4;
   bool sure; float is = isp_lighter(&f[0], raw[0], &fd, as_bright, &sure); assert(sure && __builtin_fabsf(is - 1) < 0.03f); is = isp_lighter(&f[0], raw[0], &fd, said, &sure); assert(sure && __builtin_fabsf(is - 4) < 0.12f);
   rawd = as_bright; m = lit_merge(); assert(m->times == 1); isp_merged_free(m); free(as_bright);
   rawd = shot(&fd, 2, light / 3, (struct hand){ 0, 0, 0 }, STILL_GRAINS); fd.exposure_lines = f[0].exposure_lines / 4; m = lit_merge(); printf("  said to have a quarter of the light, and has a third: %d hundredths\n", (int)(100 * m->times));
   assert(m->times > 2.9f && m->times < 3.1f); isp_merged_free(m); free(rawd);
   rawd = calloc(1, (size_t)fd.stride * H); assert(isp_lighter(&f[0], rawd, &fd, rawd, &sure) == 0 && !sure); free(rawd); rawd = (uint8_t *)said; fd.exposure_lines = f[0].exposure_lines / 4; }
 rails();
 /* one that does not go with them: another aperture's, as light as they are, another sensor's */
 fd.aperture = 24; m = lit_merge(); assert(m->times == 1); isp_merged_free(m); fd.aperture = 0; fd.sensor = 2; m = lit_merge(); assert(m->times == 1); isp_merged_free(m);
 fd.sensor = 1; fd.exposure_lines = 5000; m = lit_merge(); assert(m->times == 1); isp_merged_free(m);
 /* the exposure asked for it */
 memset(&st, 0, sizeof st); f[0].line_ns = 10000; f[0].exposure_lines = 1000; f[0].gain = 32 * 16; st.bright = 900;
 assert(isp_dark(&isp, &f[0], &st, &c) && c.command == HAKIOS_CAMERA_EXPOSURE && c.a == 1000 && c.b == 64);       /* (a room at night: an eighth) */
 f[0].gain = 32 * 6; assert(isp_dark(&isp, &f[0], &st, &c) && c.a == 1000 && c.b == 32);
 f[0].gain = 32 * 3; assert(isp_dark(&isp, &f[0], &st, &c) && c.a == 1000 && c.b == 32);
 f[0].gain = 32 * 2; assert(isp_dark(&isp, &f[0], &st, &c) && c.a == 1000 && c.b == 32);          /* (a lamp's beat kept: half the light) */
 f[0].gain = 32; assert(isp_dark(&isp, &f[0], &st, &c) && c.a == 250 && c.b == 32);
 f[0].exposure_lines = 100; assert(isp_dark(&isp, &f[0], &st, &c) && c.a == 25); f[0].exposure_lines = 20; assert(!isp_dark(&isp, &f[0], &st, &c));
 f[0].exposure_lines = 1000; st.bright = 500; isp.held = 1; assert(!isp_dark(&isp, &f[0], &st, &c)); isp.held = 0.7f; assert(isp_dark(&isp, &f[0], &st, &c)); isp.held = 0;
 for (unsigned i = 0; i < 6; i++) free(raw[i]); free(rawd);
}
/* sixteen sites at once, as one by one */
static void unpacked(void) {
 uint8_t g[25]; uint32_t n = 77;
 for (int round = 0; round < 400; round++) for (int third = 0; third < 2; third++) {
  for (int i = 0; i < 25; i++) { n = n * 1103515245u + 12345u; g[i] = (uint8_t)(n >> 16); }
  const merge_sites v = merge_unpack(g, third != 0);
  for (int k = 0; k < 16; k++) { const int at = k + 2 * third; const uint8_t *p = g + at / 4 * 5; assert(v[k] == (p[at % 4] << 2 | (p[4] >> 2 * (at % 4) & 3))); }
 }
}
int main(void) {
 unpacked();
 /* (hundredths of a frame's own error that may be left, in brightness, in the colours, and where there are no edges) */
 static const struct { const char *what; uint32_t gain; struct hand per; double light, grains; int walks; int y, c, field; } cases[] = {
  { "still, light", 1, { 0, 0, 0 }, 1, STILL_GRAINS, 0, LIMIT_0 },
  { "still, dark", 16, { 0, 0, 0 }, 1, STILL_GRAINS, 0, LIMIT_1 },
  { "a hand, light", 1, { 1.7, -0.9, 0.0008 }, 1, STILL_GRAINS, 0, LIMIT_2 },
  { "a hand, a room", 4, { -2.3, 1.4, -0.001 }, 1, STILL_GRAINS, 0, LIMIT_3 },
  { "a hand, dark", 16, { 3.1, 2.2, 0.0012 }, 1, STILL_GRAINS, 0, LIMIT_4 },
  { "a large move, dark", 16, { 9, -7, 0 }, 1, STILL_GRAINS, 0, LIMIT_5 },
  { "somebody walks, a room", 4, { 0.6, 0.3, 0 }, 1, STILL_GRAINS, 31, LIMIT_6 },
  { "other exposures", 4, { 1.1, 0.4, 0 }, 1.12, STILL_GRAINS, 0, LIMIT_7 },
  { "three times the noise reckoned", 8, { 1.3, 0.8, 0 }, 1, STILL_GRAINS / 3, 0, LIMIT_8 },
 };
 double one[2], all[2], where[2], what[2]; unsigned first; int bad = 0;
 isp_init(&isp);
 for (int i = 0; i < 3; i++) isp.wb[i] = gains[i];
 for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
  double light = 1;
  for (unsigned i = 0; i < 6; i++) {
   walker = cases[k].walks ? 150 + cases[k].walks * (int)i : -1000;
   raw[i] = shot(&f[i], cases[k].gain, light, (struct hand){ cases[k].per.x * i, cases[k].per.y * i, cases[k].per.turn * i }, cases[k].grains);
   light = i & 1 ? 1 : cases[k].light;
  }
  photograph(0, NULL); errors(&isp, NULL, one); memcpy(Y2, Y, sizeof Y); places(where);
  struct isp_merged *m = merge_of(6, &first); assert(m != NULL && m->frames == 6);
  /* (the scene is where the first frame saw it: only that one is compared) */
  if (first != 0) { free(m); f[1].sensor = f[2].sensor = 1; for (unsigned i = 1; i < 3; i++) f[i].exposure_lines++; m = merge_of(6, &first); assert(m != NULL && first == 0); }
  photograph(0, m); errors(&isp, NULL, all); places(what);
  const int py = (int)(100 * all[0] / one[0]), pc = (int)(100 * all[1] / one[1]);
  printf("%s: brightness's error %d, one frame's %d (%d%%); the colours' %d, %d (%d%%); left of the noise %d%%, measured %d%% of the reckoned, moved %d; a field %d, was %d; stripes %d, was %d\n", cases[k].what, (int)(100 * all[0]), (int)(100 * one[0]), py,
      (int)(100 * all[1]), (int)(100 * one[1]), pc, (int)(100 * m->mean), (int)(100 * m->noise), m->moved, (int)(100 * what[0]), (int)(100 * where[0]), (int)(100 * what[1]), (int)(100 * where[1]));
  if (py > cases[k].y || pc > cases[k].c) { printf("  MORE THAN %d%% and %d%%\n", cases[k].y, cases[k].c); bad++; }
  if (100 * what[0] > cases[k].field * where[0]) { printf("  A FIELD WITH MORE THAN %d%% OF ONE FRAME'S NOISE\n", cases[k].field); bad++; }
  /* nobody left a ghost: beside the post, where it was in the others and is not in this one */
  if (cases[k].walks) {
   /* (above the bars; there, where each edge is made anew from what six frames saw, nearer to the scene than one frame is) */
   double worst = 0, ours = 0, theirs = 0; static const double part[3] = { 0.299, 0.587, 0.114 };
   for (int y = 40; y < PH - 40; y++) { double d = 0, e = 0; for (int x = 2 * (150 + 60); x < 2 * (150 + 180); x++) { double c[3], l = 0; d += Y[y * (PW + 11) + x] - Y2[y * (PW + 11) + x];
     if (y >= 520) { scene_at((x + 0.5) / 2 - 0.5, (y + 0.5) / 2 - 0.5, c); for (int i = 0; i < 3; i++) l += part[i] * isp.gamma[(int)(c[i] * LUT_WHITE + 0.5)]; e += Y[y * (PW + 11) + x] - l; } }
    d /= 240; e /= 240; if (y < 510) worst = d > worst ? d : -d > worst ? -d : worst; else if (y >= 520) { ours += e < 0 ? -e : e; theirs += e - d < 0 ? d - e : e - d; } }
   printf("  where somebody was: a line's mean is off by %d hundredths of a step at most; across the bars by %d in all, one frame's by %d\n", (int)(100 * worst), (int)ours, (int)theirs); assert(worst < 1.2 && ours < theirs);
  }
  isp_merged_free(m);
  for (unsigned i = 0; i < 6; i++) free(raw[i]);
 }
 /* a frame of every pixel is as noisy as it is taken to be, and its photograph calmer than one frame's */
 for (unsigned gain = 1; gain < 9; gain *= 4) {
  every = true; walker = -1000; for (unsigned i = 0; i < 6; i++) raw[i] = shot(&f[i], gain, 1, (struct hand){ 1.2 * i, -0.7 * i, 0 }, STILL_GRAINS); every = false;
  photograph(0, NULL); places(where); struct isp_merged *m = merge_of(6, &first); assert(m != NULL && m->frames == 6); photograph(first, m); places(what);
  printf("every pixel, %ux: measured %d%% of the reckoned, left of it %d%%; a field %d, was %d\n", gain, (int)(100 * m->noise), (int)(100 * m->mean), (int)(100 * what[0]), (int)(100 * where[0]));
  assert(m->noise > 0.85f && m->noise < 1.15f && (first != 0 || what[0] < 0.4 * where[0])); isp_merged_free(m); for (unsigned i = 0; i < 6; i++) free(raw[i]);
 }
 /* what does not go together, or is alone: one frame's photograph */
 walker = -1000;
 for (unsigned i = 0; i < 6; i++) raw[i] = shot(&f[i], 1, i == 0 ? 1 : 3, (struct hand){ 0, 0, 0 }, STILL_GRAINS);
 assert(merge_of(6, &first) == NULL && merge_of(1, &first) == NULL && merge_of(0, &first) == NULL);
 for (unsigned i = 0; i < 6; i++) f[i].exposure_lines = 1000;
 f[1].sensor = 2; f[2].width = W - 8; f[3].black = 60; f[4].bayer = 2; f[5].stride += 5; assert(merge_of(6, &first) == NULL);
 for (unsigned i = 0; i < 6; i++) free(raw[i]);
 /* the sharpest of the newest three is what it looks like: the hand shook in the others */
 for (unsigned i = 0; i < 6; i++) raw[i] = shot(&f[i], 1, 1, (struct hand){ i, 0, 0 }, STILL_GRAINS);
 for (unsigned i = 0; i < 6; i++) if (i != 2) for (uint32_t y = 0; y < H; y++) {      /* smeared over eight sites */
  static int line[W + 8]; uint8_t *g = raw[i] + (size_t)y * f[i].stride; unpack_line(&f[i], raw[i], (int)y, line);
  for (int x = 0; x < W; x++) { int s = 0, n = 0; for (int d = 0; d < 8 && x + d < W; d += 2) { s += line[x + d]; n++; } const int q = s / n + 64; g[x / 4 * 5 + x % 4] = (uint8_t)(q >> 2); g[x / 4 * 5 + 4] = (uint8_t)((g[x / 4 * 5 + 4] & ~(3 << (2 * (x % 4)))) | (q & 3) << (2 * (x % 4))); }
 }
 { struct isp_merged *m = merge_of(6, &first); assert(m != NULL && first == 2); isp_merged_free(m); }
 for (unsigned i = 0; i < 6; i++) free(raw[i]);
 lights();
 assert(bad == 0);
 puts("camera merged photograph tests passed");
 return 0;
}
"""
LIMITS = [(76, 100, 52), (82, 124, 19), (72, 101, 46), (73, 116, 27), (79, 128, 18), (78, 136, 17), (101, 102, 28), (70, 103, 27), (57, 135, 10)]
# what the measure above has to notice: the header broken on purpose
BROKEN = [
    ("not laid over each other", "= (struct merge_place){ (int16_t)bx, (int16_t)by };", "= (struct merge_place){ 0, 0 };"),
    ("the finest places from the ones beside those above", "const struct merge_place p = above[from[k][1] * above_w + from[k][0]];", "const struct merge_place p = above[from[2 - k][1] < 0 || from[2 - k][1] >= above_h ? 0 : from[2 - k][1] * above_w];"),
    ("a band of cells short of its last line", "y < merge_band(m, a, 0, band + 1); y++", "y < merge_band(m, a, 0, band + 1) - 1; y++"),
    ("a row's lower half made twice", "merge_row(m, to, true, more);", "merge_row(m, to, true, true);"),
    ("... or by nobody", "merge_row(m, to, true, more);", "merge_row(m, to, true, false);"),
    ("averaged whatever moves", "share = room * merge_one_over(far * far + room);", "share = far * 0 + (room > 0 ? 0.95f : 1);"),
    ("the noise as reckoned", "\tm.grain = merge_measured(&m);\n", "\t(void)merge_measured;\n\tm.grain = m.frame[0].grain;\n"),
    ("what is left not held against the noise", "merge_line real = merge_real(merge_load(over[j]), (across + (float)j) / 14);", "merge_line real = across * 0 + 1;"),
    ("the colours held against it one by one", "sum = merge_load(over[j]) + 0.25f * now * now", "sum = now * now"),
    ("the darkest group alone measured", "for (int g = 0; g < GROUPS; g++) {", "for (int g = 0; g < 1; g++) {"),
    ("frames of three times the light merged", "times > MERGE_LIGHT || times * MERGE_LIGHT < 1", "false"),
    ("the newest, however blurred", "best = i;", "(void)i;"),
    ("what the others saw well taken from the darker one", "full[c] = v < 0 ? 0 : v > 1 ? 1 : v;", "full[c] = v < 9 ? 1 : 0;"),
    ("who is before the light in the darker one", "const float here = lit[j][i];", "const float here = 1;"),
    ("the sites from a group's third on taken for others", "2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 15, 23,", "2, 3, 5, 6, 7, 8, 10, 11, 12, 13, 15, 22,"),
    ("their lower bits another's", "= { 4, 6, 0, 2, 4, 6,", "= { 0, 2, 4, 6, 4, 6,"),
    ("the darker one's word taken for it", "sure && (seen > 1.06f * said || seen < 0.94f * said) ? seen : said", "seen > 1e9f ? seen : said"),
    ("its brightness not held against what the others saw", "return 1 + whole * (r - 1);", "return 1 + 0 * whole;"),
    ("the darker one not laid", "merge_take(a, x + 2 * p.x, y + 2 * p.y, other);", "(void)p; merge_take(a, x, y, other);"),
]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in still['FAKES'].items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        for i, (y, c, field) in enumerate(LIMITS):
            TEST = TEST.replace(f"LIMIT_{i}", f"{y}, {c}, {field}")
        (tmp / "t.c").write_text(TEST)
        flags = ["-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-I", str(tmp / "fake")]
        CAMERA = ROOT / "userspace/camera27"
        subprocess.run(["cc", *flags, "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        subprocess.run([str(tmp / "t")], check=True)
        header = (CAMERA / "camera_merge.h").read_text(encoding="utf-8")

        def broken(i):
            what, old, new = BROKEN[i]
            assert header.count(old) == 1, (what, header.count(old))
            at = tmp / f"b{i}"
            at.mkdir()
            (at / "camera_merge.h").write_text(header.replace(old, new))
            for name in ("camera_isp.c", "camera_isp.h", "camera_still.h", "camera_super.h"):
                (at / name).write_text((CAMERA / name).read_text(encoding="utf-8"), encoding="utf-8")
            subprocess.run(["cc", *flags, "-I", str(at), "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(at / "t")], check=True)
            return what, subprocess.run([str(at / "t")], capture_output=True).returncode

        with ThreadPoolExecutor(5) as pool:
            missed = [what for what, code in pool.map(broken, range(len(BROKEN))) if code == 0]
        assert not missed, f"not noticed: {missed}"
        print(f"{len(BROKEN)} headers broken on purpose noticed")
