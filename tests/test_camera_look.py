#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""A photograph's black, local contrast and sharpness (userspace/camera27/camera_look.h, round 170), on made-up scenes.

How unsharp a picture is has to be found from its own edges and undone, without seams of light along them and without making noise of an
empty wall; a veil over everything goes, and the middle stays as bright as it was; what a wall has on it is seen through the tone curve;
beside a great edge nothing glows. However the picture is cut into pieces, the same bytes. And the measure notices a version broken on purpose.
"""
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path
import runpy
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
still = runpy.run_path(str(ROOT / 'tests/test_camera_still.py'))
TEST = still['TEST'][:still['TEST'].index('\nint main(void) {\n') + 1] + r"""
static struct isp isp; static struct hakios_camera_frame f; static uint8_t *raw; static int blurred, black;
static double bell_to(double z) { double e = 0; const int n = (int)((z < -6 ? 0 : z > 6 ? 12 : z + 6) * 100); for (int i = 0; i < n; i++) { const double q = -6 + (i + 0.5) * 0.01; e += t_exp(-0.5 * q * q) * 0.01; } return e / 2.5066283; }
/* a scene in grey, of the sensor's white: light(x, y) */
static double sigma, veil; static double (*light)(double x, double y); static double table[4001];
static void bells(double s) { sigma = s; for (int i = 0; i <= 4000; i++) { const double u = (i - 2000) / 100.0; table[i] = 0; for (int k = 0; k < 10; k++) table[i] += bell_to((u + (k - 4.5) / 10) / (sigma + 1e-3)) / 10; } }
static double wall(double x, double y) { const double u = x - W / 2.0 - 0.1 * (y - H / 2.0); const int k = (int)(u * 100 + 2000.5); return 0.08 + 0.32 * table[k < 0 ? 0 : k > 4000 ? 4000 : k]; }
static double plaster(double x, double y) { (void)x; (void)y; return 0.12; }
static double nothing(double x, double y) { (void)x; (void)y; return 0; }
static double white(double x, double y) { (void)x; (void)y; return 3; }
/* a ground with stones a fifth darker, under a sky twenty times as bright, and a hole nearly black */
static double street(double x, double y) { if (y < 120) return 0.8; if (x > 40 && x < 90 && y > 300 && y < 350) return 0.0005; return ((int)(x / 12) + (int)(y / 12)) % 2 ? 0.04 : 0.032; }
static bool blue; static const double of_sky[3] = { 0.48, 0.75, 1.06 };
static void shoot(double (*of)(double, double), uint32_t gain) {
 int r, b; free(raw); cell_places(1, &r, &b); memset(&f, 0, sizeof f); memcpy(f.magic, HAKIOS_CAMERA_MAGIC, 8); f.header_bytes = sizeof f; f.width = W; f.height = H; f.stride = W / 4 * 5; f.format = 1; f.bayer = 1; f.black = 64;
 f.gain = gain * 32; f.gain_unity = 32; f.gain_max = 512; f.sensor = 1; f.exposure_lines = 1000; raw = calloc(1, (size_t)f.stride * H); light = of;
 for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) { const int s = (y & 1) * 2 + (x & 1), c = s == r ? 0 : s == b ? 2 : 1; double v = (of(x, y) + veil) * (blue && y < 120 ? of_sky[c] : 1) / gains[c] * WHITE;
  const double n = v * gain / STILL_GRAINS + STILL_READ * STILL_READ * (0.5 + 0.5 * gain) * (0.5 + 0.5 * gain); int z = (int)(v + 64.5 + bell() / t_exp(-0.5 * t_log(n))); z = z < 0 ? 0 : z > 1023 ? 1023 : z;
  uint8_t *q = raw + (size_t)y * f.stride + x / 4 * 5; q[x % 4] = (uint8_t)(z >> 2); q[4] = (uint8_t)(q[4] | (z & 3) << (2 * (x % 4))); }
}
static void tone(float power) { isp_init(&isp); for (int i = 0; i < 3; i++) isp.wb[i] = gains[i]; isp.tone = (struct isp_toned){ power, 4.2f, 0.002f }; isp_tone_range(&isp, 1); }
static void show(bool with) { struct isp_look *k = with ? isp_look(&isp, &f, raw, &blurred, &black) : NULL; assert(!with || k != NULL); isp.look = k; memset(Y, 0xEE, sizeof Y); memset(C, 0xEE, sizeof C);
 isp_render_still_nv12(&isp, &f, raw, Y, PW + 11, C, PW + 6, PW, PH, 0, PH, false);
 if (with) { for (int way = 0; way < 3; way++) { memset(Y2, 0xEE, sizeof Y2); memset(C2, 0xEE, sizeof C2);
   if (way < 2) isp_render_still(&isp, &f, raw, Y2, PW + 11, C2, PW + 6, PW, PH, false, way ? eight_at_once : only_the_third);
   else for (uint32_t at = 0; at < PH; at += 70) isp_render_still_nv12(&isp, &f, raw, Y2, PW + 11, C2, PW + 6, PW, PH, at, at + 70, false);
   assert(!memcmp(Y, Y2, sizeof Y) && !memcmp(C, C2, sizeof C)); }
  printf("  the bytes: %d\n", (int)sum_of()); }
 isp.look = NULL; isp_look_free(k); }
static double mean_at(int x, int y, int half) { double s = 0; for (int j = -half; j <= half; j++) for (int i = -half; i <= half; i++) s += Y[(2 * y + j) * (PW + 11) + 2 * x + i]; return s / ((2 * half + 1) * (2 * half + 1)); }
static double width_of(double *over) { static double s[400], w[400]; memset(s, 0, sizeof s); memset(w, 0, sizeof w);
 for (int y = PH / 4; y < PH * 3 / 4; y++) for (int x = 0; x < PW; x++) { const double u = (x + 0.5) / 2 - 0.5 - W / 2.0 - 0.1 * ((y + 0.5) / 2 - 0.5 - H / 2.0); const int i = (int)(u * 8 + 200.5); if (i >= 0 && i < 400) { s[i] += Y[y * (PW + 11) + x]; w[i]++; } }
 double lo = 0, hi = 0, top = 0; for (int i = 0; i < 400; i++) s[i] /= w[i] > 0 ? w[i] : 1; for (int i = 20; i < 80; i++) lo += s[i] / 60; for (int i = 320; i < 380; i++) hi += s[i] / 60; for (int i = 100; i < 300; i++) top = s[i] > top ? s[i] : top;
 int a = 100, b = 100; while (a < 399 && s[a] < lo + 0.1 * (hi - lo)) a++; while (b < 399 && s[b] < lo + 0.9 * (hi - lo)) b++; *over = (top - hi) / (hi - lo); return (b - a) / 8.0; }
static double rough_of(void) { double s = 0; int n = 0; for (int y = 60; y < PH - 60; y++) for (int x = 60; x < PW - 60; x++) { const double d = Y[y * (PW + 11) + x] - (Y[y * (PW + 11) + x - 9] + Y[y * (PW + 11) + x + 9] + Y[(y - 9) * (PW + 11) + x] + Y[(y + 9) * (PW + 11) + x]) / 4.0; s += d * d; n++; } return s / n; }
static float power_of(void) { return 0; }
int main(void) {
 static const struct { double sigma, most; } cases[] = { { 0.5, 1.35 }, { 0.8, 1.6 }, { 1.2, 2.2 }, { 1.6, 3.2 } };
 (void)power_of;
 /* stops and back */
 for (int i = -60; i < 60; i++) { merge_line v = { 0 }; v += (float)i / 7; const merge_line t = look_times(v), s = look_stops(t); const double want = 1 / t_exp(-i / 7.0 * 0.6931471805599453); assert(t[3] > 0.9999 * want && t[3] < 1.0001 * want && s[5] - v[5] < 1e-3f && v[5] - s[5] < 1e-3f); }
 /* an unsharp edge: found, and undone */
 for (unsigned i = 0; i < 4; i++) { double was, is, before, after; bells(cases[i].sigma); tone(1); shoot(wall, 1); show(false); before = width_of(&was); show(true); after = width_of(&is);
  printf("unsharp by %d hundredths of a site, found %d: an edge %d hundredths wide, was %d; over its side by %d%%\n", (int)(100 * cases[i].sigma), blurred, (int)(100 * after), (int)(100 * before), (int)(100 * is));
  assert(blurred > 100 * cases[i].sigma - 12 && blurred < 100 * cases[i].sigma + 20 && after < cases[i].most && is < 0.075); }
 /* an empty wall: no noise is made of it, at any gain, though the picture is unsharp elsewhere (told so) */
 for (uint32_t gain = 1; gain < 17; gain *= 4) { tone(0.6f); shoot(plaster, gain); show(false); const double was = rough_of(); struct isp_look *k = isp_look(&isp, &f, raw, &blurred, &black); assert(k != NULL && k->blur == 0 && black <= 30); k->blur = 1.2f; isp.look = k;
  isp_render_still_nv12(&isp, &f, raw, Y, PW + 11, C, PW + 6, PW, PH, 0, PH, false); isp.look = NULL; const double is = rough_of(); printf("an empty wall at %ux: its noise's square %d hundredths of a step, was %d (contrast %d%%)\n", gain, (int)(100 * is), (int)(100 * was), (int)(100 * k->detail)); isp_look_free(k);
  assert(is < 2.6 * was + 0.1); }
 /* the street: stones, a sky, a hole; then the same with a veil over it */
 double plain[4], with[4], veiled[4], cleared[4];
 for (int k = 0; k < 2; k++) { double *a = k ? veiled : plain, *b = k ? cleared : with; veil = k ? 0.012 : 0; tone(0.6f); shoot(street, 1);
  show(false); a[0] = mean_at(258, 258, 5); a[1] = mean_at(270, 258, 5); a[2] = mean_at(65, 325, 9); a[3] = mean_at(258, 60, 9); show(true); b[0] = mean_at(258, 258, 5); b[1] = mean_at(270, 258, 5); b[2] = mean_at(65, 325, 9); b[3] = mean_at(258, 60, 9);
  printf("%s: stones %d and %d (were %d and %d), the hole %d (%d), the sky %d (%d), black at %d thousandths\n", k ? "through a veil" : "a street", (int)b[0], (int)b[1], (int)a[0], (int)a[1], (int)b[2], (int)a[2], (int)b[3], (int)a[3], black);
  const double had = a[0] - a[1], has = b[0] - b[1]; assert((has < 0 ? -has : has) > 1.3 * (had < 0 ? -had : had)); assert((b[0] + b[1]) / 2 > (a[0] + a[1]) / 2 - 7 && (b[0] + b[1]) / 2 < (a[0] + a[1]) / 2 + 14 && b[3] > a[3] - 8 && b[3] < a[3] + 8);
  assert(b[2] < (k ? 14 : 10) && (!k || a[2] > 40));
  /* beside the sky nothing glows and nothing is darker: the stones there are as those far from it */
  { double far = 0, by = 0, sky = 0, edge = 0; for (int i = 0; i < 6; i++) { far += (mean_at(210 + 12 * i, 270, 3) + mean_at(210 + 12 * i, 258, 3)) / 12; by += (mean_at(210 + 12 * i, 138, 3) + mean_at(210 + 12 * i, 126, 3)) / 12; sky += mean_at(210 + 12 * i, 40, 3) / 6; edge += mean_at(210 + 12 * i, 112, 3) / 6; }
    printf("  the stones beside the sky %d, far from it %d; the sky beside the stones %d, far from them %d\n", (int)by, (int)far, (int)edge, (int)sky); assert(by > far - 14 && by < far + 14 && edge > sky - 8 && edge < sky + 8); } }
 veil = 0;
 /* a blue sky over a dark ground: its colour drawn together by the curve, and given back; the ground's grey stays, and no light is lost where the curve is an ordinary one */
 for (int k = 0; k < 2; k++) { double had[2], light_[2], grey[2]; blue = true; tone(k ? 1 : 0.5f); if (!k) isp_tone_range(&isp, 1.4f); shoot(street, 1);
  for (int with = 0; with < 2; with++) { show(with != 0); double l = mean_at(258, 60, 9), u = 0, v = 0, lin[3], most = 0; for (int j = 50; j < 70; j++) for (int i = 250; i < 270; i++) { const uint8_t *q = C + j * (PW + 6) + 2 * i; u += (q[0] - 128) / 400.0; v += (q[1] - 128) / 400.0; }
   const double is[3] = { l + 1.402 * v, l - 0.344136 * u - 0.714136 * v, l + 1.772 * u }; for (int c = 0; c < 3; c++) { int n = 0; while (n < 4095 && isp.srgb[n] < is[c]) n++; lin[c] = n; most = is[c] > most ? is[c] : most; }
   had[with] = lin[0] / lin[2]; light_[with] = l; grey[with] = 0; for (int j = 250; j < 280; j++) for (int i = 200; i < 260; i++) { const uint8_t *q = C + j * (PW + 6) + 2 * i; grey[with] += (q[0] - 128) + (q[1] - 128); } grey[with] /= 3600; assert(most < 256); }
  struct isp_look *a = isp_look(&isp, &f, raw, NULL, NULL); const float lights = a->lights; isp.look = NULL; isp_look_free(a);
  printf("a blue sky, %s curve: red %d%% of its blue, without this %d%%, on the sensor 45%%; as light as %d, was %d; the ground's colour %d hundredths (lights %d%%)\n", k ? "an ordinary" : "a strong", (int)(100 * had[1]), (int)(100 * had[0]), (int)light_[1], (int)light_[0], (int)(100 * grey[1]), (int)(100 * lights));
  if (k) assert(lights == 0 && had[1] > had[0] - 0.02 && light_[1] > light_[0] - 3); else assert(lights > 0.9 && had[1] < had[0] - 0.12 && had[1] > 0.4 && light_[1] < light_[0] - 5 && light_[1] > light_[0] - 16);
  assert(grey[1] < 0.5 && grey[1] > -0.5); }
 blue = false;
 /* nothing at all, all white; turned, zoomed, in the video range: within its ends, whoever makes it */
 tone(0.6f); shoot(nothing, 4); show(true); assert(mean_at(200, 200, 20) < 12); shoot(white, 1); show(true); assert(mean_at(200, 200, 20) > 252 && black <= 30);
 bells(1); shoot(street, 4);
 for (int i = 0; i < 4; i++) { const uint32_t w = i == 1 ? 333 : 1024, h = i == 1 ? 251 : 576, cw = (w + 1) / 2 * 2; tone(0.6f); isp.turned = i & 1; isp.zoom = i > 1 ? 3 : 1; struct isp_look *k = isp_look(&isp, &f, raw, NULL, NULL); assert(k != NULL); k->blur = 0.9f; isp.look = k;
  memset(Y, 0xEE, sizeof Y); memset(C, 0xEE, sizeof C); isp_render_still_nv12(&isp, &f, raw, Y, w + 3, C, cw + 4, w, h, 0, h, true); memset(Y2, 0xEE, sizeof Y2); memset(C2, 0xEE, sizeof C2); isp_render_still(&isp, &f, raw, Y2, w + 3, C2, cw + 4, w, h, true, eight_at_once);
  assert(!memcmp(Y, Y2, sizeof Y) && !memcmp(C, C2, sizeof C)); for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w + 3; x++) assert(x < w ? Y[y * (w + 3) + x] >= 16 && Y[y * (w + 3) + x] <= 235 : Y[y * (w + 3) + x] == 0xEE); printf("  the bytes: %d\n", (int)sum_of()); isp.look = NULL; isp_look_free(k); }
 /* too small for it */
 { struct hakios_camera_frame small = f; small.width = 96; small.height = 96; small.stride = 120; tone(1); assert(isp_look(&isp, &small, raw, NULL, NULL) == NULL && isp.look == NULL); }
 free(raw); puts("camera look tests passed"); return 0;
}
"""
BROKEN = [
    ("nothing undone", "own + back * square", "own + 0 * back * square"),
    ("undone twice as much", "3 * own - 6 * sum[0]", "9 * own - 12 * sum[0]"),
    ("noise taken for what was lost", "s->amplified = 9 * whole;", "s->amplified = 0 * whole;"),
    ("no limit to an edge", "still_least(now, most + room), least - room", "still_least(now, most + 99 * room), least - 99 * room"),
    ("the lights' colours as pale as the curve leaves them", "0.7f - 0.3f * *cr *", "0 * *cr *"),
    ("the lights stay up", "#define LIGHTS_DOWN     14.0f", "#define LIGHTS_DOWN     0.0f"),
    ("the lights of every picture", "return more < 0 ? 0 : more > 1 ? 1 : more;", "return 1 + 0 * more;"),
    ("a line before the one it needs", "s->calm_to - STILL_REACH, still_restore", "s->calm_to - STILL_REACH + 2, still_restore"),
    ("the veil stays", "if (is > now.black) {", "if (is > 9) {"),
    ("the middle darker for it", "now.power *= logf(had) / logf(has);", "now.power *= logf(has) / logf(had);"),
    ("no more contrast than the curve leaves", "k->detail = (more < 0 ? 0 : more > 0.7f ? 0.7f : more) * rough;", "k->detail = 0 * more * rough;"),
    ("contrast over the great edges too", "apart > 0 ? apart / (apart + LOOK_EDGE) : 0", "0 * apart"),
    ("the grid upside down", "(float)still_mirror(j, s->height) - 2.5f", "(float)still_mirror(s->height - 1 - j, s->height) - 2.5f"),
]

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in still['FAKES'].items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        (tmp / "t.c").write_text(TEST)
        flags = ["-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-variable", "-I", str(tmp / "fake")]
        subprocess.run(["cc", *flags, "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        said = subprocess.run([str(tmp / "t")], check=True, capture_output=True, text=True).stdout
        print(said, end="")
        assert "camera look tests passed" in said
        whole = {name: (CAMERA / name).read_text(encoding="utf-8") for name in ("camera_isp.c", "camera_isp.h", "camera_merge.h", "camera_look.h", "camera_still.h")}

        def built(where, texts):
            (tmp / where).mkdir()
            for name, text in texts.items():
                (tmp / where / name).write_text(text, encoding="utf-8")
            subprocess.run(["cc", *flags, "-I", str(tmp / where), "-I", str(CAMERA), str(tmp / "t.c"), "-o", str(tmp / where / "t")], check=True)
            return str(tmp / where / "t")

        # the lines that are kept are enough: with four times as many of each plane, and fewer steps at a time, the same bytes
        more = whole["camera_still.h"]
        for old, new in (("STILL_AT_ONCE   8 ", "STILL_AT_ONCE   2 "), ("STILL_SHORT     16 ", "STILL_SHORT     64 "), ("STILL_LONG      32 ", "STILL_LONG      128 ")):
            assert more.count(old) == 1, old
            more = more.replace(old, new)
        again = subprocess.run([built("more", {**whole, "camera_still.h": more})], check=True, capture_output=True, text=True).stdout
        assert "the bytes" in said and again == said, "lines are read that are not there any more"

        def broken(case):
            i, (what, old, new) = case
            name = next(n for n in ("camera_still.h", "camera_look.h") if whole[n].count(old))
            assert whole[name].count(old) == 1, (what, whole[name].count(old))
            ran = subprocess.run([built(f"b{i}", {**whole, name: whole[name].replace(old, new)})], capture_output=True, text=True)
            assert ran.returncode != 0 or ran.stdout != said, f"not noticed: {what}"
            assert "camera look tests passed" not in ran.stdout or "line" in what, f"only other bytes: {what}"

        with ThreadPoolExecutor(6) as pool:
            list(pool.map(broken, enumerate(BROKEN)))
        print(f"{len(BROKEN)} ways to make it broken on purpose noticed")
