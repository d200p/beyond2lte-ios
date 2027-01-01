#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The moving picture of a film in HDR (userspace/camera27/camera_isp.c, isp_render_hlg()): ten bits a sample, HLG, BT.2020.

The made-up scene of test_camera_isp.py, drawn whole and in pieces, turned, zoomed, lens-shaded, with a tone: every sample within a step
or two of what the sums give one pixel at a time; HLG's own numbers; white where BT.2408 has it and the lights over it, up to what the
sensor has; the darks as the picture of eight bits has them; nothing written outside the picture, nor in the six bits below a sample.
Both ways, the phone's own steps too. And what it costs beside the eight bits.
"""
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
from test_camera_isp import FAKES, NEON, TEST  # noqa: E402
MAIN = r'''
static double exact(double light) { if (light <= 0) return 0; double e = t_exp(t_log(light * 0.203) / 1.2); return e <= 1 / 12.0 ? __builtin_sqrt(3 * e) : 0.17883277 * t_log(12 * e - 0.28466892) + 0.55991073; }
/* a cell's colours of the film the long way: its Y, Cb and Cr before anything is rounded */
static void hdr_cells(const struct isp *isp, const struct isp_hlg *h, const struct hakios_camera_frame *f, const uint8_t *raw) {
 int W = (int)f->width / 2, H = (int)f->height / 2, r, b; struct pipe p; cell_rgb = malloc(sizeof(double) * 3 * (size_t)W * (size_t)H); assert(cell_rgb);
 cell_places(f->bayer, &r, &b); pipe_init(isp, &p);
 const double kr = h->p3 ? 0.2126 : 0.2627, kb = h->p3 ? 0.0722 : 0.0593, sy = h->video_range ? 876 : 1023, sc = h->video_range ? 896 : 1023;
 for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
  double m[3] = { 0, 0, 0 }, own = 0, in[3], out[3]; int n = 0; float gains[3] = { 1, 1, 1 };
  for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
   int v[4], g = 0; if (x + dx < 0 || x + dx >= W || y + dy < 0 || y + dy >= H) continue;
   cell(raw + (size_t)(y + dy) * 2 * f->stride, f, (uint32_t)(x + dx), v); for (int j = 0; j < 4; j++) g += j != r && j != b ? v[j] : 0;
   m[0] += v[r]; m[1] += g * 0.5; m[2] += v[b]; n++; if (!dx && !dy) own = g * 0.5;
  }
  if (isp->lsc.on) lsc_at(isp, (float)x / (W - 1), (float)y / (H - 1), gains);
  in[0] = own + (m[0] - m[1]) / n; in[1] = own; in[2] = own + (m[2] - m[1]) / n;
  for (int c = 0; c < 3; c++) { in[c] *= gains[c] * p.wb[c]; in[c] = in[c] > p.clip ? p.clip : in[c]; }
  for (int c = 0; c < 3; c++) { double v = h->m[c][0] * in[0] + h->m[c][1] * in[1] + h->m[c][2] * in[2]; int i = v < 0 ? 0 : v > 4095 ? 4095 : (int)(v + 0.5); out[c] = h->code[i] / 4095.0; }
  double Y = kr * out[0] + (1 - kr - kb) * out[1] + kb * out[2], *at = cell_rgb + (y * W + x) * 3;
  at[0] = (h->video_range ? 64 : 0) + sy * Y; at[1] = 512 + sc * (out[2] - Y) / (2 * (1 - kb)); at[2] = 512 + sc * (out[0] - Y) / (2 * (1 - kr));
 }
}
static int worst_ten[2]; static unsigned long over[2], samples[2];
static void off(int which, double want, uint16_t got) { assert((got & 63) == 0); want = want > 1023 ? 1023 : want; double d = want - (got >> 6); d = d < 0 ? -d : d; worst_ten[which] = (int)d > worst_ten[which] ? (int)d : worst_ten[which]; over[which] += d > 2; samples[which]++; }
static void ten(const struct isp *isp, const struct isp_hlg *h, const struct hakios_camera_frame *f, const uint8_t *raw, uint32_t w, uint32_t ht) {
 const size_t ys = 2 * w + 14, cs = 2 * w + 2 + 10; const uint32_t ch = (ht + 1) / 2; uint32_t cw, chh; float x0, y0; const int W = (int)f->width / 2, H = (int)f->height / 2;
 uint8_t *y = malloc(ys * ht + 32), *c = malloc(cs * ch + 32), *y2 = malloc(ys * ht + 32), *c2 = malloc(cs * ch + 32); assert(y && c && y2 && c2);
 memset(y, 0xEE, ys * ht + 32); memset(c, 0xEE, cs * ch + 32); memset(y2, 0xEE, ys * ht + 32); memset(c2, 0xEE, cs * ch + 32);
 crop_aside(isp, f, w, ht, &x0, &y0, &cw, &chh);
 assert(isp_render_hlg(isp, h, f, raw, y, ys, c, cs, w, ht, 0, ht)); sum_up(y, ys * ht); sum_up(c, cs * ch);
 for (uint32_t at = 0, piece = ((ht / 16) + 2) & ~1u; at < ht; at += piece) assert(isp_render_hlg(isp, h, f, raw, y2, ys, c2, cs, w, ht, at, at + piece));
 assert(!memcmp(y, y2, ys * ht + 32) && !memcmp(c, c2, cs * ch + 32));
 hdr_cells(isp, h, f, raw);
 for (uint32_t j = 0; j < ht; j++) { const uint16_t *row = (const uint16_t *)(const void *)(y + j * ys);
  for (uint32_t i = 0; i < w; i++) { double fx = x0 + ((isp->turned ? w - 1 - i : i) + 0.5) * cw / w - 0.5, fy = y0 + ((isp->turned ? ht - 1 - j : j) + 0.5) * chh / ht - 0.5; off(0, plain_at(fx, fy, W, H, 0), row[i]); assert(!h->video_range || (row[i] >> 6 >= 64 && row[i] >> 6 <= 940)); }
  for (size_t i = 2 * w; i < ys; i++) assert(y[j * ys + i] == 0xEE); }
 for (uint32_t j = 0; j < ch; j++) { const uint16_t *row = (const uint16_t *)(const void *)(c + j * cs);
  for (uint32_t i = 0; i < (w + 1) / 2; i++) { double s[2] = { 0, 0 }, n = 0;
   for (uint32_t q = 0; q < 4; q++) { uint32_t px = 2 * i + (q & 1), py = 2 * j + (q >> 1); if (px >= w || py >= ht) continue;
    double fx = x0 + ((isp->turned ? w - 1 - px : px) + 0.5) * cw / w - 0.5, fy = y0 + ((isp->turned ? ht - 1 - py : py) + 0.5) * chh / ht - 0.5;
    s[0] += plain_at(fx, fy, W, H, 1); s[1] += plain_at(fx, fy, W, H, 2); n++; }
   if (w <= cw || ht <= chh) { const double mx = 2 * i + (2 * i + 1 < w ? 0.5 : 0), my = 2 * j + (2 * j + 1 < ht ? 0.5 : 0), fx = x0 + ((isp->turned ? w - 1 - mx : mx) + 0.5) * cw / w - 0.5, fy = y0 + ((isp->turned ? ht - 1 - my : my) + 0.5) * chh / ht - 0.5;
    s[0] = plain_at(fx, fy, W, H, 1); s[1] = plain_at(fx, fy, W, H, 2); n = 1; }
   off(1, s[0] / n, row[2 * i]); off(1, s[1] / n, row[2 * i + 1]); }
  for (size_t i = (w + 1) / 2 * 4; i < cs; i++) assert(c[j * cs + i] == 0xEE); }
 for (int i = 0; i < 32; i++) assert(y[ys * ht + (size_t)i] == 0xEE && c[cs * ch + (size_t)i] == 0xEE);
 free(cell_rgb); free(y); free(c); free(y2); free(c2);
}

/* the curve: of the darks the eight bits' own light, then the lights go on over its white, never back, and no further than a screen's 1000 nits */
static void curve_checks(void) {
 static struct isp isp; static struct isp_hlg h; static const float power[] = { 1, 0.8f, 0.65f, 0.5f };
 for (int k = 0; k < 4; k++) {
  isp_init(&isp); memset(&h, 0, sizeof h); isp.tone = isp.toned = (struct isp_toned){ power[k], 4, 0.004f }; tone_curve(&isp, &isp.toned, 1);
  assert(isp_hlg_make(&isp, false, true, &h) && !isp_hlg_make(&isp, false, true, &h));
  int over_white = 0;
  for (int v = 1; v < 4096; v++) {
   const double light = light_of(isp.curve[v < LUT_WHITE ? v : LUT_WHITE]), as = h.code[v] / 4095.0; assert(h.code[v] >= h.code[v - 1]);
   if (light < 0.49) assert(as > exact(light) - 0.002 && as < exact(light) + 0.002);
   if (light > 0.001) assert(as > exact(light) - 0.002 || light > 0.5); else assert(as < 0.1);
   over_white += as > 0.7505; }
  const double top = h.code[LUT_WHITE] / 4095.0; assert(top > exact(1.95) && top <= 1 && h.code[4095] == h.code[LUT_WHITE] && over_white > 250);
  printf("tone %d: the sensor's white at %d%% of HLG, %d of 3836 levels over the eight bits' white\n", k, (int)(top * 100 + 0.5), over_white);
 }
 assert(exact(1) > 0.7495 && exact(1) < 0.7505 && hlg_of(1) > 0.7495f && hlg_of(1) < 0.7505f && hlg_of(1 / 0.203f) > 0.9995f && hlg_of(1 / 0.203f) < 1.0005f && hlg_of(0) < 0.001f);
 /* grey is grey, whatever the matrix; and the weights are BT.2020's: white is the whole of the range and no colour */
 isp_set_ccm(&isp, (const float[9]){ 1.7f, -0.5f, -0.2f, -0.3f, 1.6f, -0.3f, 0, -0.6f, 1.6f });
 for (int p3 = 0; p3 < 2; p3++) { (void)isp_hlg_make(&isp, p3, true, &h);
  for (int c = 0; c < 3; c++) { const float s = h.m[c][0] + h.m[c][1] + h.m[c][2]; assert(s > 0.998f && s < 1.002f); }
  uint16_t w[1] = { 4095 }, n[1] = { 0 }, y, cb, cr; colour_tens(&h, w, w, w, 1, &y, &cb, &cr); assert(y == 940 && cb == 512 && cr == 512);
  colour_tens(&h, n, n, n, 1, &y, &cb, &cr); assert(y == 64 && cb == 512 && cr == 512);
  colour_tens(&h, w, n, n, 1, &y, &cb, &cr); assert(y == (p3 ? 250 : 294) && cr == 960); colour_tens(&h, n, n, w, 1, &y, &cb, &cr); assert(y == (p3 ? 127 : 116) && cb == 960); }
}

static void fine_lines(void) {  /* what single pixels show is in the picture of ten bits as in the one of eight, and no light comes of it */
 enum { PW = 400, PH = 300 }; static uint16_t y[PW * PH], u[PW * PH / 2], y2[PW * PH]; static struct isp_hlg h; struct isp isp; struct hakios_camera_frame f;
 uint8_t *raw = lines_on_grey(&f, 512, 384, 1, 32, 4, false, 60, 0); isp_init(&isp); isp.wb[0] = 1.9f; isp.wb[2] = 1.6f; (void)isp_hlg_make(&isp, false, true, &h);
 assert(isp_render_hlg(&isp, &h, &f, raw, (uint8_t *)y, 2 * PW, (uint8_t *)u, 2 * PW, PW, PH, 0, PH)); isp.detail = 0;
 assert(isp_render_hlg(&isp, &h, &f, raw, (uint8_t *)y2, 2 * PW, (uint8_t *)u, 2 * PW, PW, PH, 0, PH));
 double with = 0, without = 0, sum = 0, sum2 = 0; int n = 0;
 for (int j = 20; j < PH - 20; j++) for (int i = 20; i < PW - 20; i++) { int a = (y[j * PW + i] >> 6) - (y[j * PW + i + 2] >> 6), b = (y2[j * PW + i] >> 6) - (y2[j * PW + i + 2] >> 6); with += a < 0 ? -a : a; without += b < 0 ? -b : b; sum += y[j * PW + i]; sum2 += y2[j * PW + i]; n++; }
 printf("lines of two pixels: %d steps of ten bits between light and dark, %d without the detail\n", (int)(with / n), (int)(without / n));
 assert(with > 1.25 * without && with < 4 * without && sum / sum2 > 0.99 && sum / sum2 < 1.01); free(raw);
}

int main(void) {
 static struct isp isp; static struct isp_hlg h; struct hakios_camera_frame f;
 static const struct { uint32_t w, h, bayer; int noisy; uint32_t pw, ph; float zoom, aside; bool turned, video, lsc, ccm, p3; } cases[] = {
  { 512, 384, 1, 2, 480, 270, 1, 0, false, true, false, false, false }, { 512, 384, 1, 3, 480, 270, 1, 0, false, true, true, true, false },
  { 512, 384, 0, 3, 400, 226, 1.3f, 5, true, true, true, true, false }, { 456, 342, 2, 3, 333, 251, 1.95f, 0, false, false, false, true, true },
  { 512, 384, 3, 0, 160, 90, 1, 0, false, true, true, false, false }, { 512, 384, 1, 2, 101, 77, 1, 0, true, false, false, true, false },       /* smaller than its cells */
 };
 curve_checks();
 for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
  isp_init(&isp); isp.wb[0] = 1.9f; isp.wb[2] = 1.6f; isp.zoom = cases[i].zoom; isp.turned = cases[i].turned; isp.lsc.on = cases[i].lsc; isp.detail = 0; isp.cut = cases[i].aside != 0 ? 1.1f : 0; isp.aside[0] = cases[i].aside;
  for (int c = 0; c < 3; c++) for (int gy = 0; gy < LSC_H; gy++) for (int gx = 0; gx < LSC_W; gx++) { float dx = (gx - 8) / 8.0f, dy = (gy - 6) / 6.0f; isp.lsc.gain[c][gy][gx] = 1 + (0.5f + 0.1f * (float)c) * (dx * dx + dy * dy); }
  if (cases[i].ccm) isp_set_ccm(&isp, (const float[9]){ 1.7f, -0.5f, -0.2f, -0.3f, 1.6f, -0.3f, 0, -0.6f, 1.6f });
  isp.toned = (struct isp_toned){ 0.7f, 4, 0 }; tone_curve(&isp, &isp.toned, 1); (void)isp_hlg_make(&isp, cases[i].p3, cases[i].video, &h);
  uint8_t *raw = scene(&f, cases[i].w, cases[i].h, cases[i].bayer, 32, cases[i].noisy);
  memset(worst_ten, 0, sizeof worst_ten); memset(over, 0, sizeof over); memset(samples, 0, sizeof samples); ten(&isp, &h, &f, raw, cases[i].pw, cases[i].ph);
  printf("case %u: Y within %d of 1023 (%lu of %lu more than 2), colours within %d (%lu)\n", i, worst_ten[0], over[0], samples[0], worst_ten[1], over[1]);
  assert(worst_ten[0] <= 30 && over[0] * 500 < samples[0] && worst_ten[1] <= 20 && over[1] * 500 < samples[1]); free(raw);
 }
 fine_lines();
 printf("all the bytes: %08x\n", (unsigned)all_bytes); puts("the picture of a film in HDR: all right"); return 0;
}
'''
SOURCE = "userspace/camera27/camera_isp.c"
MUTANTS = [
    ("white of eight bits at HLG's top", "const float e = powf(light * HLG_WHITE, 1 / 1.2f);", "const float e = powf(light, 1 / 1.2f);"),
    ("the lights drawn together as eight bits have them", "const float light = i <= knee ? light_of(isp->curve[i]) :", "const float light = i <= LUT_WHITE ? light_of(isp->curve[i]) :"),
    ("the sensor's colours taken for BT.2020's", "wide[c][j] = into[p3][c][0] * isp->ccm[0][j] + into[p3][c][1] * isp->ccm[1][j] + into[p3][c][2] * isp->ccm[2][j];", "wide[c][j] = isp->ccm[c][j] * 1.01f;"),
    ("BT.709's brightness in BT.2020", "const float *by = share[p3];", "const float *by = share[1];"),
    ("the low bits filled", "+ 8192) >> 14 << 6);\n\t}\n}\n\n/* the colours' row", "+ 8192) >> 8);\n\t}\n}\n\n/* the colours' row"),
    ("the curve never made anew", "if (same) {\n\t\treturn false;\n\t}\n\th->made = true;", "if (h->made) {\n\t\treturn false;\n\t}\n\th->made = true;"),
    ("the detail of eight bits", "+ 16 * d);", "+ 4 * d);"),
    ("the colours' zero a step off", "oc = 512 * 65536 + 32768;", "oc = 515 * 65536;"),
]


def build(tmp, source, more):
    (tmp / "src").mkdir(exist_ok=True)
    (tmp / "src/camera_isp.c").write_text(source, encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-O2", "-fno-math-errno", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-unused-const-variable", "-Wno-unused-variable", "-Wno-macro-redefined", *more,
                    "-I", str(tmp / "src"), "-I", str(tmp / "fake"), "-I", str(ROOT / "userspace/camera27"), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
    return subprocess.run([str(tmp / "t")], check=False, capture_output=True, text=True)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for name, text in FAKES.items():
            (tmp / "fake" / name).parent.mkdir(parents=True, exist_ok=True)
            (tmp / "fake" / name).write_text(text)
        (tmp / "neon").mkdir()
        (tmp / "neon/arm_neon.h").write_text(NEON)
        (tmp / "t.c").write_text(TEST[:TEST.index("int main(void)")] + MAIN)
        source = (ROOT / SOURCE).read_text(encoding="utf-8")
        whole = build(tmp, source, [])
        print(whole.stdout, end="")
        assert whole.returncode == 0, whole.stderr
        phone = build(tmp, source, ["-D__ARM_NEON=1", "-I", str(tmp / "neon")])
        assert phone.stdout == whole.stdout, phone.stdout + phone.stderr
        for what, old, new in MUTANTS:
            assert source.count(old) == 1, (what, source.count(old))
            assert build(tmp, source.replace(old, new), []).returncode != 0, f"not caught: {what}"
        print(f"the same with the phone's own steps, and {len(MUTANTS)} variants broken on purpose caught: PASS")
