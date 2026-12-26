#!/usr/bin/env python3
"""The colours of the S10's four sensors (userspace/camera27: camera_sensors.h, isp_own_tuning(), isp_awb()).

A colour chart (24 patches: skin, sky, leaves, the primaries, six greys) as each sensor would see it under lamps and daylight, by
the numbers Samsung publishes of it, made into a frame and developed as the Camera app's are: the white balance has to find
the light by itself, in the first frame, and the patches have to come out as they are. What was there before round 149, one
matrix "typical of a phone's" for every sensor, is measured beside it.
"""
from pathlib import Path
import importlib.util
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("test_camera_isp", ROOT / "tests/test_camera_isp.py")
isp = importlib.util.module_from_spec(spec)
spec.loader.exec_module(isp)

TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static char *test_getenv(const char *name) { (void)name; return NULL; }
#define getenv test_getenv
#define __thread
#include "camera_isp.c"
LIGHT_FROM_THE_DEVICE

/* the chart in sRGB, as it is commonly given */
static const uint8_t chart[24][3] = {
 { 115, 82, 68 }, { 194, 150, 130 }, { 98, 122, 157 }, { 87, 108, 67 }, { 133, 128, 177 }, { 103, 189, 170 },
 { 214, 126, 44 }, { 80, 91, 166 }, { 193, 90, 99 }, { 94, 60, 108 }, { 157, 188, 64 }, { 224, 163, 46 },
 { 56, 61, 150 }, { 70, 148, 73 }, { 175, 54, 60 }, { 231, 199, 31 }, { 187, 86, 149 }, { 8, 133, 161 },
 { 243, 243, 242 }, { 200, 200, 200 }, { 160, 160, 160 }, { 122, 122, 121 }, { 85, 85, 85 }, { 52, 52, 52 },
};
static double linear(double v) { v /= 255; return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4); }
static void by(const double m[9], const double v[3], double o[3]) { for (int i = 0; i < 3; i++) o[i] = m[3 * i] * v[0] + m[3 * i + 1] * v[1] + m[3 * i + 2] * v[2]; }

/* a colour of sRGB as this sensor gives it under this light, green of white 1 (the eye's own white moved to the light's: Bradford) */
static void seen(const struct sensor_colour *s, double cct, double x, double y, const double rgb[3], double o[3]) {
 static const double srgb[9] = { 0.4124564, 0.3575761, 0.1804375, 0.2126729, 0.7151522, 0.0721750, 0.0193339, 0.1191920, 0.9503041 };
 static const double cone[9] = { 0.8951, 0.2664, -0.1614, -0.7502, 1.7135, 0.0367, 0.0389, -0.0685, 1.0296 };
 static const double back[9] = { 0.9869929, -0.1470543, 0.1599627, 0.4323053, 0.5183603, 0.0492912, -0.0085287, 0.0400428, 0.9684867 };
 const double d65[3] = { 0.95047, 1, 1.08883 }, here[3] = { x / y, 1, (1 - x - y) / y };
 const double lamp = cct <= 0 ? 0 : (1 / cct - 1.0 / 6504) / (1.0 / 2856 - 1.0 / 6504), a = lamp < 0 ? 0 : lamp > 1 ? 1 : lamp;
 double xyz[3], c[3], w0[3], w1[3], m[9], white[3];
 by(srgb, rgb, xyz); by(cone, xyz, c); by(cone, d65, w0); by(cone, here, w1);
 for (int i = 0; i < 3; i++) c[i] *= w1[i] / w0[i];
 by(back, c, xyz);
 for (int i = 0; i < 9; i++) m[i] = ((1 - a) * s->from_xyz[0][i] + a * s->from_xyz[1][i]) / 1024;
 by(m, xyz, o); by(m, here, white);
 for (int i = 0; i < 3; i++) o[i] /= white[1];
}

#define T(x) (int)(x), (int)((x) * 10) % 10             /* (a number with one decimal, for a small printf too) */
enum { W = 480, H = 320 };
static uint8_t raw[W / 4 * 5 * H];
/* what each patch of the 6 x 4 sheet gives, at an exposure where white is at `level` of 959 */
static void frame(struct hakios_camera_frame *f, uint32_t sensor, double cam[24][3], double level) {
 int r, b;
 memset(f, 0, sizeof *f); memcpy(f->magic, HAKIOS_CAMERA_MAGIC, 8);
 f->header_bytes = sizeof *f; f->width = W; f->height = H; f->stride = W / 4 * 5; f->format = 1; f->bayer = 1; f->black = 64; f->sensor = sensor;
 f->gain = 32; f->gain_unity = 32; f->gain_max = 512; f->sequence = 1;
 memset(raw, 0, sizeof raw); cell_places(1, &r, &b);
 for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
  const double *c = cam[y / (H / 4) * 6 + x / (W / 6)]; int site = (int)((y & 1) * 2 + (x & 1));
  int v = (int)(64 + level * (site == r ? c[0] : site == b ? c[2] : c[1]) + 0.5); uint8_t *g = raw + (size_t)y * f->stride + x / 4 * 5;
  v = v < 0 ? 0 : v > 1023 ? 1023 : v; g[x % 4] = (uint8_t)(v >> 2); g[4] = (uint8_t)(g[4] | (v & 3) << (2 * (x % 4)));
 }
}
/* how far the developed patches are from the chart: the mean of the largest of the three, in 8-bit steps of sRGB */
static double off(struct isp *isp, const struct hakios_camera_frame *f, double level, double *worst_grey) {
 double sum = 0; struct pipe p; pipe_init(isp, &p); *worst_grey = 0;
 for (int i = 0; i < 24; i++) {
  int v[4], r, b; double most = 0, out[3]; cell_places(1, &r, &b);
  cell(raw + (size_t)(i / 6 * (H / 4) + H / 8) / 2 * 2 * f->stride, f, (uint32_t)(i % 6 * (W / 6) + W / 12) / 2, v);
  float in[3] = { (float)v[r] * p.wb[0], (v[0] + v[1] + v[2] + v[3] - v[r] - v[b]) * 0.5f * p.wb[1], (float)v[b] * p.wb[2] };
  for (int c = 0; c < 3; c++) {
   double l = (p.m[c][0] * in[0] + p.m[c][1] * in[1] + p.m[c][2] * in[2]) / (level / WHITE);      /* (white at white: no exposure's error) */
   out[c] = isp->srgb[l < 0 ? 0 : l > LUT_WHITE ? LUT_WHITE : (int)(l + 0.5)];
   double d = out[c] - chart[i][c]; d = d < 0 ? -d : d; most = d > most ? d : most;
  }
  if (i >= 18) for (int c = 0; c < 3; c += 2) { double d = out[c] - out[1]; d = d < 0 ? -d : d; *worst_grey = d > *worst_grey ? d : *worst_grey; }
  sum += most;
 }
 return sum / 24;
}

int main(void) {
 static const struct { double cct, x, y; float daylight; const char *name; } lights[] = {
  { 2700, 0.4599, 0.4106, 0, "a warm lamp" }, { 4000, 0.3805, 0.3767, 0, "a cool lamp" }, { 6504, 0.3127, 0.3291, 1, "daylight" }, { 7500, 0.2990, 0.3149, 0.3f, "shade" } };
 struct hakios_camera_frame f; struct isp_stats st; double cam[24][3], grey, most_own = 0, least_typical = 1e9, all_known = 0, all_not = 0;
 for (size_t s = 0; s < 4; s++) for (int l = 0; l < 4; l++) {
  struct isp isp, old;
  for (int i = 0; i < 24; i++) {
   double rgb[3] = { linear(chart[i][0]), linear(chart[i][1]), linear(chart[i][2]) };
   seen(&sensor_colours[s], lights[l].cct, lights[l].x, lights[l].y, rgb, cam[i]);
  }
  frame(&f, sensor_colours[s].sensor, cam, 420);
  /* the first frame: the light found, and the sensor's matrix for it */
  isp_init(&isp); assert(isp_own_tuning(&isp, sensor_colours[s].sensor) && isp.tuning->own); isp.daylight = lights[l].daylight;
  isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st); isp.lsc.on = false; isp_general(&isp, 1);
  const float found = isp_cct(&isp), miss = found > lights[l].cct ? found / (float)lights[l].cct : (float)lights[l].cct / found;
  double own = off(&isp, &f, 420, &grey);
  /* the frames after it change nothing much: it does not wander */
  for (int n = 0; n < 60; n++) { isp.lsc.on = false; isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st); }
  const float later = isp_cct(&isp) / found;
  /* as it was: grey world from no gains at all, a second of it, the typical matrix */
  isp_init(&old);
  for (int n = 0; n < 60; n++) { old.lsc.on = false; isp_measure(&old, &f, raw, &st); isp_awb(&old, &st); }
  old.lsc.on = false; isp_general(&old, 1);
  double oldgrey, typical = off(&old, &f, 420, &oldgrey);
  printf("sensor %u, %s: light found %d K; patches %d.%d off, greys %d.%d (before: %d.%d and %d.%d)\n", sensor_colours[s].sensor, lights[l].name,
      (int)found, T(own), T(grey), T(typical), T(oldgrey));
  assert(miss < 1.12f && later > 0.95f && later < 1.05f && own < 12 && grey < 12);
  assert(own < typical);
  most_own = own > most_own ? own : most_own; least_typical = typical < least_typical ? typical : least_typical;
  for (int c = 0; c < 3; c++) { float sum = isp.ccm[c][0] + isp.ccm[c][1] + isp.ccm[c][2]; assert(sum > 0.999f && sum < 1.001f); }
  /* another camera: at the same light at once, whatever the picture is of */
  assert(isp_own_tuning(&isp, sensor_colours[(s + 1) % 4].sensor)); assert(isp_cct(&isp) / (found * later) > 0.97f && isp_cct(&isp) / (found * later) < 1.03f);
  assert(!isp_own_tuning(&isp, 0) && isp.tuning == NULL && isp_cct(&isp) == 0);       /* and one nobody has the colours of: the typical one's */
  isp.lsc.on = false; isp_general(&isp, 1); assert(isp.ccm[0][0] > 1.44f && isp.ccm[0][0] < 1.46f);
  /* round 158: a module that gives less red and less blue than its kind, as its maker wrote down: the same light, the same colours. Not known: neither */
  { static const double less[2][2] = { { 0.855, 0.905 }, { 1.10, 0.84 } }; double grey_known, grey_not;
    for (int k = 0; k < 2; k++) { double here[24][3];
     isp_init(&isp); assert(isp_own_tuning(&isp, sensor_colours[s].sensor)); const float at[2] = { isp.tuning->ref[4][0], isp.tuning->ref[4][1] };
     assert(isp.tuning->ref[4][2] == 5000);
     for (int i = 0; i < 24; i++) { here[i][0] = cam[i][0] * less[k][0]; here[i][1] = cam[i][1]; here[i][2] = cam[i][2] * less[k][1]; }
     frame(&f, sensor_colours[s].sensor, here, 420);
     isp.module[0] = at[0] * 0.978f * (float)less[k][0]; isp.module[1] = at[1] * 0.834f * (float)less[k][1]; assert(isp_own_tuning(&isp, sensor_colours[s].sensor));
     isp.daylight = lights[l].daylight; isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st); isp.lsc.on = false; isp_general(&isp, 1);
     const double known = off(&isp, &f, 420, &grey_known), light = isp_cct(&isp);
     isp_init(&old); assert(isp_own_tuning(&old, sensor_colours[s].sensor)); old.daylight = lights[l].daylight; isp_measure(&old, &f, raw, &st); isp_awb(&old, &st); old.lsc.on = false; isp_general(&old, 1);
     (void)off(&old, &f, 420, &grey_not);
     printf("  a module of its own (%d): light found %d K; patches %d.%d off, greys %d.%d (its kind's: %d.%d)\n", k, (int)light, T(known), T(grey_known), T(grey_not));
     assert(light / found > 0.96 && light / found < 1.04 && known < own + 2 && grey_known < 8); all_known += grey_known; all_not += grey_not;
     /* what cannot be so is not believed */
     isp.module[0] *= 2; assert(isp_own_tuning(&isp, sensor_colours[s].sensor) && isp.tuning->ref[4][0] == at[0] && isp.tuning->ref[4][1] == at[1]);
    } }
 }
 printf("greys of modules of their own: %d.%d off on average, as their kind %d.%d\n", T(all_known / 32), T(all_not / 32)); assert(all_not > 6 * all_known);
 /* what is handed from lens to lens: seconds, not the last word; the other side of the phone's, or an old one, not at all */
 { float had = 0; uint32_t whose = 0; for (int i = 0; i < 300; i++) { had = light_moved(had, whose, 33000, 8400, 1); whose = 1; } assert(had > 8399 && had < 8401);
   for (int i = 0; i < 120; i++) had = light_moved(had, i ? 3 : 1, 33000, 6200, 3);
   printf("after four seconds of another lens that says 6200 K, of 8400: %d K\n", (int)had); assert(had > 7200 && had < 7800);
   assert(light_moved(had, 3, 33000, 3000, 2) == 3000 && light_moved(3000, 2, 33000, 6500, 1) == 6500 && light_moved(had, 3, LIGHT_KEEPS_US + 1, 3000, 1) == 3000 && light_moved(had, 4, 33000, 3000, 1) == 3000);
   assert(light_moved(5000, 4, 33000, 4000, 4) > 4990); }
 /* a picture full of wood, of leaves, of a red wall, by daylight: never taken for lamplight or for a green light */
 static const uint8_t full[3][3] = { { 168, 118, 72 }, { 70, 120, 50 }, { 170, 50, 45 } };
 for (int k = 0; k < 3; k++) {
  struct isp isp; double rgb[3] = { linear(full[k][0]), linear(full[k][1]), linear(full[k][2]) };
  for (int i = 0; i < 24; i++) seen(&sensor_colours[0], 5500, 0.3325, 0.3476, rgb, cam[i]);
  frame(&f, 1, cam, 800);
  isp_init(&isp); assert(isp_own_tuning(&isp, 1)); isp.daylight = 1;
  for (int n = 0; n < 60; n++) { isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st); }
  printf("a picture full of colour %d by daylight: %d K, gains %d.%d %d.%d\n", k, (int)isp_cct(&isp), T(isp.wb[0]), T(isp.wb[2]));
  assert(isp_cct(&isp) > 5000 && isp_cct(&isp) < 7000);
 }
 /* a black frame says nothing: the first one that shows something is still taken whole */
 struct isp isp; for (int i = 0; i < 24; i++) cam[i][0] = cam[i][1] = cam[i][2] = 0;
 frame(&f, 1, cam, 420); isp_init(&isp); assert(isp_own_tuning(&isp, 1)); isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st); assert(!isp.white && isp.wb[0] == 1);
 /*
  * Round 153: the telephoto full of sky at five in the afternoon. On its own the sky is a white under a much bluer light, and is made
  * grey: yellowish roofs. Started under the light the wide camera has just seen, it stays by it; and is on its own half a minute later.
  */
 {
  struct isp alone, after; const double sky[3] = { linear(150), linear(182), linear(222) };
  for (int i = 0; i < 24; i++) seen(&sensor_colours[3], 5000, 0.3457, 0.3587, sky, cam[i]);
  frame(&f, 4, cam, 700);
  isp_init(&alone); assert(isp_own_tuning(&alone, 4)); alone.daylight = 1; isp_init(&after); assert(isp_own_tuning(&after, 4)); after.daylight = 1;
  isp_light(&after, 5000, 15); assert(after.white && isp_cct(&after) > 4900 && isp_cct(&after) < 5100);
  for (int n = 0; n < 60; n++) { isp_measure(&alone, &f, raw, &st); isp_awb(&alone, &st); isp_measure(&after, &f, raw, &st); isp_awb(&after, &st); }
  printf("a sky by 5000 K through the telephoto: %d K on its own, %d K two seconds after the wide camera\n", (int)isp_cct(&alone), (int)isp_cct(&after));
  assert(isp_cct(&alone) > 7000 && isp_cct(&after) > 4800 && isp_cct(&after) < 5900);
  for (int n = 0; n < 900; n++) { isp_measure(&after, &f, raw, &st); isp_awb(&after, &st); }
  assert(after.light == 0 && isp_cct(&after) > 0.95f * isp_cct(&alone));
  /* not a light, or a sensor without colours of its own: nothing changes */
  isp_init(&after); isp_light(&after, 5000, 15); assert(!after.white && after.light == 0 && after.wb[0] == 1);
  assert(isp_own_tuning(&after, 4)); isp_light(&after, 0, 15); assert(!after.white && after.light == 0);
 }
 /* the first frames, six levels above a black that is one level lower than it is said to be: the usual light, not a lamp; then the first one with light */
 {
  struct isp isp; const double wall[3] = { linear(200), linear(200), linear(200) };
  for (int i = 0; i < 24; i++) seen(&sensor_colours[3], 5500, 0.3325, 0.3476, wall, cam[i]);
  isp_init(&isp); assert(isp_own_tuning(&isp, 4)); isp.daylight = 0;
  frame(&f, 4, cam, 12); f.black = 65;
  for (int n = 0; n < 5; n++) { isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st); }
  printf("green %d.%d levels above black: %d K\n", T(st.mean[1]), (int)isp_cct(&isp));
  assert(st.mean[1] < 8 && !isp.white && isp_cct(&isp) > 3600 && isp_cct(&isp) < 5600);
  frame(&f, 4, cam, 420); isp_measure(&isp, &f, raw, &st); isp_awb(&isp, &st);
  assert(isp.white && isp_cct(&isp) > 4900 && isp_cct(&isp) < 6200);
 }
 printf("the four sensors' colours: at worst %d.%d steps off, where the typical matrix was at best %d.%d\n", T(most_own), T(least_typical));
 return 0;
}
'''
# Round 153: who takes whose word for the light, with camera_device.c's own light_from() and light_for()
HANDED = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <pthread.h>
#include "camera_isp.h"
static uint64_t now = 1000000000ull;
static uint64_t camera_now_us(void) { return now; }
#define say(...) ((void)printf(__VA_ARGS__), (void)printf("\n"))
static float seen_cct, handed_cct, handed_room; static unsigned handed;
float isp_cct(const struct isp *isp) { (void)isp; return seen_cct; }
void isp_light(struct isp *isp, float cct, float room) { isp->white = true; handed_cct = cct; handed_room = room; handed++; }
@LIGHT@
static void sees(uint32_t sensor, float cct, unsigned frames, uint32_t level) {
 struct isp isp = { .white = true }; struct isp_stats st = { .mean = { level, level, level } };
 seen_cct = cct; for (unsigned i = 1; i <= frames; i++) light_for(&isp, sensor, &st, i);
}
static float starts(uint32_t sensor, bool zoomed) {
 struct isp isp = { .white = zoomed }; handed = 0; handed_cct = 0; light_from(&isp, sensor, zoomed);
 assert(handed <= 1 && (handed == 0 || isp.white)); return handed_cct;
}
int main(void) {
 enum { WIDE = 1, FRONT, ULTRA, TELE };
 assert(starts(TELE, false) == 0);                                              /* nobody has seen anything */
 sees(WIDE, 3770, 9, 200); assert(starts(TELE, false) == 0);                    /* too few frames of it ... */
 sees(WIDE, 3770, 20, 9); assert(starts(TELE, false) == 0);                     /* ... or too dark ones */
 sees(WIDE, 3770, 20, 200); assert(starts(TELE, false) == 3770 && handed_room == 15);
 assert(starts(TELE, true) == 3770 && starts(ULTRA, false) == 3770 && handed_room == 30 && starts(WIDE, false) == 3770 && handed_room == 40);
 assert(starts(FRONT, false) == 0);                                             /* it looks the other way */
 { struct isp own = { .white = true }; handed = 0; light_from(&own, TELE, false); assert(handed == 0); }       /* a lens at work keeps its own */
 { struct isp own = { .guessed = true }; light_from(&own, TELE, false); assert(handed == 0); }
 sees(TELE, 9986, 20, 200); assert(starts(WIDE, true) == 3770 && starts(TELE, false) == 3770);  /* the telephoto's word is not taken over a wider one's */
 now += LIGHT_KEEPS_US + 1; assert(starts(TELE, false) == 0);                   /* half a minute: old */
 sees(TELE, 9986, 20, 200); assert(starts(TELE, false) == 9986 && starts(WIDE, true) == 0 && starts(ULTRA, false) == 0);      /* its own, for itself */
 sees(ULTRA, 5000, 20, 200); assert(starts(TELE, false) == 5000 && starts(WIDE, false) == 5000);
 sees(FRONT, 2856, 20, 200); assert(starts(WIDE, false) == 0 && starts(FRONT, false) == 2856);
 printf("the light goes from one lens to the next\n");
 return 0;
}
'''


def handed(tmp):
    source = (ROOT / "userspace/camera27/camera_device.c").read_text(encoding="utf-8")
    start = source.index("#define LIGHT_KEEPS_US")
    end = source.index("\n}\n", source.index("\nlight_for(", start)) + 3
    (tmp / "h.c").write_text(HANDED.replace("@LIGHT@", source[start:end]), encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(tmp / "fake"),
                    "-I", str(ROOT / "userspace/camera27"), str(tmp / "h.c"), "-o", str(tmp / "h"), "-lpthread"], check=True)
    subprocess.run([str(tmp / "h")], check=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in isp.FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        device = (ROOT / "userspace/camera27/camera_device.c").read_text(encoding="utf-8")
        light = re.search(r"#define LIGHT_KEEPS_US.*?\n#define LIGHT_MOVES[^\n]*\n", device, re.S).group(0)
        light += re.search(r"static float\nlight_moved\(.*?\n}\n", device, re.S).group(0)
        (tmp / "t.c").write_text(TEST.replace("LIGHT_FROM_THE_DEVICE", light))
        subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(tmp / "fake"),
                        "-I", str(ROOT / "userspace/camera27"), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        subprocess.run([str(tmp / "t")], check=True)
        handed(tmp)
