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
static int walker = -1000;      /* a dark post, 40 wide: where it stands in this frame */
/* a frame of the scene as the hand holds the phone; light: the exposure's times */
static uint8_t *shot(struct hakios_camera_frame *f, uint32_t gain, double light, struct hand at, double grains) {
 uint8_t *raw; int r, b;
 memset(f, 0, sizeof *f); memcpy(f->magic, HAKIOS_CAMERA_MAGIC, 8);
 f->header_bytes = sizeof *f; f->width = W; f->height = H; f->stride = W / 4 * 5; f->format = 1; f->bayer = 1; f->black = 64;
 f->gain = gain * 32; f->gain_unity = 32; f->gain_max = 512; f->sequence = 1; f->sensor = 1; f->exposure_lines = (uint32_t)(1000 * light + 0.5);
 raw = calloc(1, (size_t)f->stride * H); assert(raw != NULL);
 cell_places(1, &r, &b);
 for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
  const int site = (int)((y & 1) * 2 + (x & 1)), k = site == r ? 0 : site == b ? 2 : 1; double c[3], v;
  const double u = x + at.x - at.turn * (y - H / 2.0), w = y + at.y + at.turn * (x - W / 2.0);
  scene_at(u, w, c); if (u > walker && u < walker + 40) c[0] = c[1] = c[2] = 0.03;
  v = c[k] / gains[k] * WHITE * light;
  { double n = v * gain / grains + STILL_READ * STILL_READ * (0.5 + 0.5 * gain) * (0.5 + 0.5 * gain); v += bell() / t_exp(-0.5 * t_log(n)); }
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
static struct isp_merged *merge_of(unsigned frames, unsigned *first) {
 const struct hakios_camera_frame *p[6]; const uint8_t *q[6];
 for (unsigned i = 0; i < 6; i++) { p[i] = &f[i]; q[i] = raw[i]; }
 return isp_merge(p, q, frames, one_by_one, first);
}
/* the mean square error of brightness in a field without edges, and in the stripes, five sites wide */
static void places(double e[2]) {
 static const int at[2][4] = { { 190, 90, 310, 240 }, { 20, 280, 210, 370 } }; static const double part[3] = { 0.299, 0.587, 0.114 };
 for (int k = 0; k < 2; k++) { int n = 0; e[k] = 0;
  for (int y = 2 * at[k][1]; y < 2 * at[k][3]; y++) for (int x = 2 * at[k][0]; x < 2 * at[k][2]; x++) { double c[3], l = 0; scene_at((x + 0.5) / 2 - 0.5, (y + 0.5) / 2 - 0.5, c);
   for (int i = 0; i < 3; i++) l += part[i] * isp.gamma[(int)(c[i] * LUT_WHITE + 0.5)]; l -= Y[y * (PW + 11) + x]; e[k] += l * l; n++; }
  e[k] /= n; }
}
int main(void) {
 /* (hundredths of a frame's own error that may be left) */
 static const struct { const char *what; uint32_t gain; struct hand per; double light, grains; int walks; int y, c; } cases[] = {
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
  if (!cases[k].walks && what[0] > 0.75 * where[0]) { puts("  A FIELD AS NOISY AS ONE FRAME'S"); bad++; }
  /* nobody left a ghost: beside the post, where it was in the others and is not in this one */
  if (cases[k].walks) {
   double worst = 0;
   for (int y = 40; y < PH - 40; y++) { double d = 0; for (int x = 2 * (150 + 60); x < 2 * (150 + 180); x++) d += Y[y * (PW + 11) + x] - Y2[y * (PW + 11) + x]; d /= 240; if (d < 0) d = -d; worst = d > worst ? d : worst; }
   printf("  where somebody was: a line's mean is off by %d hundredths of a step at most\n", (int)(100 * worst)); assert(worst < 4);
  }
  isp_merged_free(m);
  for (unsigned i = 0; i < 6; i++) free(raw[i]);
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
 assert(bad == 0);
 puts("camera merged photograph tests passed");
 return 0;
}
"""
LIMITS = [(95, 112), (90, 65), (93, 108), (83, 85), (87, 66), (87, 68), (100, 100), (83, 86), (55, 46)]
# what the measure above has to notice: the header broken on purpose
BROKEN = [
    ("not laid over each other", "\tif (which == 0) {\n\t\treturn;\n\t}\n", "\tif (m->frames != 0) {\n\t\tmemset(places, 0, sizeof(*places) * (size_t)m->tiles_w * m->tiles_h);\n\t\treturn;\n\t}\n"),
    ("averaged whatever moves", "const float share = room / (apart[j][i] * apart[j][i] + room);", "const float share = room > 0 ? 0.95f : 1;"),
    ("the noise as reckoned", "\tm.noise = merge_measured(&m);\n", "\t(void)merge_measured;\n"),
    ("frames of three times the light merged", "times > MERGE_LIGHT || times * MERGE_LIGHT < 1", "false"),
    ("the newest, however blurred", "best = i;", "(void)i;"),
]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in still['FAKES'].items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        for i, (y, c) in enumerate(LIMITS):
            TEST = TEST.replace(f"LIMIT_{i}", f"{y}, {c}")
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
            for name in ("camera_isp.c", "camera_isp.h", "camera_still.h"):
                (at / name).write_text((CAMERA / name).read_text(encoding="utf-8"), encoding="utf-8")
            subprocess.run(["cc", *flags, "-I", str(at), "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(at / "t")], check=True)
            return what, subprocess.run([str(at / "t")], capture_output=True).returncode

        with ThreadPoolExecutor(5) as pool:
            missed = [what for what, code in pool.map(broken, range(len(BROKEN))) if code == 0]
        assert not missed, f"not noticed: {missed}"
        print(f"{len(BROKEN)} headers broken on purpose noticed")
