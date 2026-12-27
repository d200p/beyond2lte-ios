#!/usr/bin/env python3
"""The camera's focus (userspace/camera27/camera_af.h) with a lens and a scene made up here.

The lens is where it was last told to go, a frame late in part (LAG of the frame's exposure is over when the command comes);
the sharpness is a curve about the place in focus, over a floor of noise. From everywhere to everywhere: the focus is found,
near enough, in fewer frames than a tap may take; a scene with nothing in it leaves the lens where it was and is not searched
again; the lens never goes near its stops, nor far in one frame; a still scene in focus is left alone; a scene that changes is
found again by itself.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "userspace/camera27/camera_af.h"
TEST = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "hakios.camera.h"
static double t_ln(double x) { int n = 0; double y, z, t, s = 0; while (x > 1.5) { x /= 2; n++; } while (x < 0.75) { x *= 2; n--; }
 y = (x - 1) / (x + 1); z = y * y; t = y; for (int i = 1; i < 30; i += 2, t *= z) s += t / i; return 2 * s + n * 0.69314718055994531; }
static float t_abs(float x) { return x < 0 ? -x : x; }
#define logf(x) ((float)t_ln(x))
#define fabsf t_abs

static struct { double focus, width, floor, height, level, noise, lag, scale; uint32_t now, before, most, least, furthest, late, had[4]; } lens;
#define TENTHS(x) (int)(x), (int)((x) * 10) % 10
static uint32_t rnd = 1;
static double noise(void) { rnd = rnd * 1103515245u + 12345u; return ((int)(rnd >> 16 & 0x7fff) - 16384) / 16384.0; }
static double curve(uint32_t at) { double d = ((double)at - lens.focus) / lens.width; return lens.floor + lens.height / (1 + d * d); }
static float isp_sharpness(const struct hakios_camera_frame *f, const uint8_t *raw, float a, float b, float c, float d, uint32_t block, float *level) {
 (void)f; (void)raw; (void)a; (void)b; (void)c; (void)d;
 *level = (float)(lens.level * (1 + 0.01 * noise()));
 assert(block == (f->gain > 10 * f->gain_unity ? 4u : f->gain <= 6 * f->gain_unity ? 2u : block)); if (block == 4 && lens.scale) return (float)(lens.scale * curve(lens.now));
 /* (round 170: whoever reads the frames may be some behind) */
 const uint32_t now = lens.late ? lens.had[lens.late - 1] : lens.now, before = lens.late ? lens.had[lens.late] : lens.before;
 return (float)((curve(before) * lens.lag + curve(now) * (1 - lens.lag)) * (1 + lens.noise * noise()));
}
static long t_write(int fd, const void *p, size_t n) {
 const struct hakios_camera_command *c = p; uint32_t step;
 assert(fd == 7 && n == sizeof *c && c->command == HAKIOS_CAMERA_FOCUS && c->a >= 16 && c->a <= 768);
 step = c->a > lens.now ? c->a - lens.now : lens.now - c->a;
 lens.furthest = step > lens.furthest ? step : lens.furthest; lens.most = c->a > lens.most ? c->a : lens.most;
 lens.least = c->a < lens.least ? c->a : lens.least; lens.now = c->a; return (long)n;
}
#define write t_write
#define say(...) ((void)0)
#include AF_HEADER

static struct hakios_camera_frame f;
static const float middle[4] = { .3f, .3f, .7f, .7f };
/* a frame: exposed with the lens as it was before the last command for LAG of the time; what is written now moves it for the next */
static bool blind;             /* a kernel that says where the lens was told to go last, as before round 170 */
static void frame(struct af *af) { uint32_t here = lens.now; for (int i = 0; i < 4; i++) lens.had[i] = lens.had[i] ? lens.had[i] : here;
 const uint32_t now = lens.late ? lens.had[lens.late - 1] : here, before = lens.late ? lens.had[lens.late] : lens.before;
 if (f.focus != HAKIOS_CAMERA_NO_FOCUS) f.focus = blind ? here & ~1u : ((lens.lag >= .5 ? before : now) & ~1u) | (now != before ? HAKIOS_CAMERA_FOCUS_MOVED : 0);
 af_frame(7, af, &f, NULL, middle, false); lens.before = here; for (int i = 3; i > 0; i--) lens.had[i] = lens.had[i - 1]; lens.had[0] = here; }
static unsigned settle(struct af *af, unsigned most) { unsigned n = 0; do { frame(af); n++; } while (af_searching(af) && n < most); return n; }

int main(void)
{
 unsigned n = 0, worst = 0, far = 0, all = 0; double sum = 0, off = 0, off_worst = 0;
 f.gain_unity = 32;
 for (int known = 0; known < 2; known++) for (int dark = 0; dark < 2; dark++) {
  f.focus_far = known ? 388 : 0; f.focus_near = known ? 782 : 0;
  n = worst = far = 0; sum = off = off_worst = 0;
  for (int lag = 0; lag < 3; lag++) for (int width = 0; width < 3; width++) for (uint32_t from = 16; from <= 768; from += 94)
  for (int to = 40; to <= 740; to += 50) {
   if (known && to < 190) continue;
   struct af af; unsigned t; double d;
   memset(&af, 0, sizeof af); memset(&lens, 0, sizeof lens);
   lens.focus = to; lens.width = 50 + 45 * width; lens.floor = .02; lens.height = .5; lens.level = 100; lens.noise = dark ? .05 : .02;
   lens.lag = lag ? .4 * lag : .7; lens.now = lens.before = from; lens.least = 768;
   f.focus = from; f.gain = dark ? 32 * 16 : 64; af.at = af.target = from;
   af_ask(&af); assert(af_searching(&af));
   t = settle(&af, 200); assert(!af_searching(&af) && lens.now == af.at);
   d = lens.now > to ? lens.now - to : to - lens.now;
   n++; sum += t; off += d; worst = t > worst ? t : worst; off_worst = d > off_worst ? d : off_worst; far += d > lens.width * .5;
   assert(lens.furthest <= 96 && lens.least >= 16 && lens.most <= 768);
   /* in focus: left alone */
   { uint32_t at = lens.now; for (int i = 0; i < 300; i++) frame(&af); all += at != lens.now; }
  }
  printf("camera-af: asked for%s%s: %u searches, %d.%d frames on average (%u at most), off by %d on average (%d at most), %u not found; %u searched again for nothing\n",
         known ? ", the lens known" : "", dark ? ", in the dark" : "", n, TENTHS(sum / n), worst, (int)(off / n), (int)off_worst, far, all);
  if (LIMITS) { assert(far * 100 <= n * (dark ? 4 : 1) && sum / n < (dark ? 62 : 27) && worst <= (dark ? 100 : 45) && all * 50 <= n); }
  all = 0;
 }
 /* round 170: the frames are one behind (boot 182: from 338, where what is far is sharp, to 386, every time the camera came up) */
 for (int late = 1; late < 5; late++) { blind = late > 2; const int by = late > 2 ? late - 2 : late;
  n = far = worst = 0; sum = off = off_worst = 0; f.focus_far = 388; f.focus_near = 782; f.gain = 32;
  for (int width = 0; width < 3; width++) for (uint32_t from = 200; from <= 768; from += 23) for (int to = 210; to <= 740; to += 32) {
   struct af af; unsigned t; double d; memset(&af, 0, sizeof af); memset(&lens, 0, sizeof lens);
   lens.focus = to; lens.width = 50 + 30 * width; lens.floor = .02; lens.height = 3; lens.level = 100; lens.noise = .02; lens.lag = .7; lens.late = (uint32_t)by; lens.now = lens.before = from; lens.least = 768;
   f.focus = from; af.at = af.target = from; af_ask(&af); t = settle(&af, 200); assert(!af_searching(&af) && lens.now == af.at);
   d = lens.now > to ? lens.now - to : to - lens.now; n++; sum += t; off += d; worst = t > worst ? t : worst; off_worst = d > off_worst ? d : off_worst; far += d > lens.width * .5;
  }
  printf("camera-af: the frames %d behind%s: %u searches, %d.%d frames on average (%u at most), off by %d on average (%d at most), %u not found\n", by, blind ? ", and nobody says so" : "", n, TENTHS(sum / n), worst, (int)(off / n), (int)off_worst, far);
  if (LIMITS) assert(late > 2 || (far * 100 <= n && sum / n < 40 && worst <= 70));
 }
 blind = false;
 f.focus_far = f.focus_near = 0;
 /* by itself: the scene changes, to one near and to one far */
 n = worst = far = 0; sum = off = 0;
 for (int near = 0; near < 2; near++) for (uint32_t from = 64; from <= 720; from += 41) for (int by = -1; by <= 1; by += 2) {
  struct af af; unsigned t = 0; double d; int to = (int)from + by * (near ? 90 : 330);
  if (to < 40 || to > 740) continue;
  memset(&af, 0, sizeof af); memset(&lens, 0, sizeof lens);
  lens.focus = from; lens.width = 80; lens.floor = .02; lens.height = .5; lens.level = 100; lens.noise = .02; lens.lag = .7; lens.least = 768;
  lens.now = lens.before = from; f.focus = from; f.gain = 64; af.at = af.target = from;
  for (int i = 0; i < 100; i++) frame(&af);
  assert(!af_searching(&af)); d = lens.now > from ? lens.now - from : from - lens.now; assert(d < 30);
  lens.focus = to; lens.level = 130; lens.furthest = 0;
  while (!af_searching(&af) && t < 200) { frame(&af); t++; }
  t += settle(&af, 200); d = lens.now > to ? lens.now - to : to - lens.now;
  n++; sum += t; off += d; far += d > 40; worst = t > worst ? t : worst;
 }
 printf("camera-af: by itself: %u scenes, %d.%d frames on average (%u at most), off by %d, %u not found\n", n, TENTHS(sum / n), worst, (int)(off / n), far);
 if (LIMITS) assert(far == 0 && sum / n < 40 && worst <= 60);
 if (LIMITS) {
  /* nothing to see: one look at the whole travel, back to where it was, and no more */
  struct af af; uint32_t at, moves;
  memset(&af, 0, sizeof af); memset(&lens, 0, sizeof lens);
  lens.focus = 400; lens.width = 1; lens.floor = .02; lens.level = 100; lens.noise = .03; lens.lag = .7; lens.least = 768;
  lens.now = lens.before = f.focus = 300; f.gain = 64; af.at = af.target = 300;
  for (int i = 0; i < 400; i++) frame(&af);
  at = lens.now; assert(!af_searching(&af)); moves = af.steps;
  for (int k = 0; k < 6; k++) { lens.level *= k & 1 ? 1.6 : .6; for (int i = 0; i < 100; i++) frame(&af); assert(af.steps <= 12 && !af_searching(&af)); }
  printf("camera-af: a blank wall: one search of %u moves, then a few steps when its light changes; from 300 to %u to %u\n", moves, at, lens.now); assert(at == 300 && lens.now == 300);
  /* then something to see in the same light: looked for, wherever it is */
  for (int to = 120; to <= 700; to += 145) {
   struct af wall = af; lens.level = 100; lens.now = lens.before = wall.at = wall.target = 300; lens.height = 0; wall.level = 100; wall.sharpness = .02f; wall.unlike = 0;
   for (int i = 0; i < 60; i++) frame(&wall);
   assert(lens.now == 300 && !af_searching(&wall)); lens.focus = to; lens.width = 80; lens.height = .5;
   for (int i = 0; i < 100; i++) frame(&wall);
   assert(!af_searching(&wall) && lens.now + 40 > (uint32_t)to && lens.now < (uint32_t)to + 40); lens.height = 0;
  }
  /* a tap: what was tapped is kept through a passing hand, and a tap while it searches begins again */
  memset(&af, 0, sizeof af); lens.focus = 500; lens.width = 80; lens.height = .5; lens.level = 100; lens.now = lens.before = f.focus = af.at = af.target = 100;
  af_ask(&af); for (int i = 0; i < 6; i++) frame(&af);
  af_ask(&af); settle(&af, 200); at = lens.now; assert(at > 470 && at < 530);
  lens.focus = 200; for (int i = 0; i < 30; i++) frame(&af);
  assert(lens.now == at); lens.focus = 500; for (int i = 0; i < 100; i++) frame(&af);
  assert(lens.now == at);
  /* it gets dark: other details are looked at, half or twice as sharp, and that alone is no other scene */
  for (int k = 0; k < 2; k++) {
   lens.focus = lens.now; lens.scale = k ? 2 : .4; for (int i = 0; i < 40; i++) frame(&af); f.gain = 32 * 16; at = lens.now; for (int i = 0; i < 40; i++) frame(&af);
   assert(lens.now == at && af.block == 4); f.gain = 32 * 8; for (int i = 0; i < 40; i++) frame(&af); assert(lens.now == at && af.block == 4);
   f.gain = 64; for (int i = 0; i < 40; i++) frame(&af); assert(lens.now == at && af.block == 2);
  }
  /* no motor: nothing written, and nothing waited for */
  memset(&af, 0, sizeof af); f.focus = HAKIOS_CAMERA_NO_FOCUS; af_ask(&af); frame(&af); assert(!af_searching(&af) && lens.now == at);
 }
 puts("camera-af: ok");
 return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="b2l-camera-af-") as folder:
    tmp = Path(folder)
    (tmp / "t.c").write_text(TEST, encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-sign-compare",
                    f'-DAF_HEADER="{HEADER.as_posix()}"', f"-DLIMITS={int(len(sys.argv) < 2)}", "-I", str(ROOT / "userspace/camera27"),
                    str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
    subprocess.run([str(tmp / "t")], check=True)
