#!/usr/bin/env python3
"""The photograph's cut and scaling by the processor (userspace/camera27/camera_scale.[ch]).

A made-up scene of the camera's own size is cut and scaled as the Camera app's photograph, its preview (BGRA) and a file's
small picture are: the right part of the scene in the right place, the whole range kept, nothing outside the rectangle
touched (or black, when asked), and what cannot be done refused with nothing written. Then the way into VideoToolbox: iOS
goes first, its four first instructions are given back as they were, and any other VideoToolbox is left alone.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CAMERA = ROOT / "userspace/camera27"
TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "camera_scale.h"

static void backwards(size_t parts, void *context, void (*part)(void *, size_t)) { while (parts-- > 0) part(context, parts); }

static void image(struct m2m_image *im, uint32_t format, uint32_t w, uint32_t h, int fill) {
 memset(im, 0, sizeof *im); im->format = format; im->width = w; im->height = h;
 for (int p = 0; p < (format == CS_FMT_BGRA ? 1 : 2); p++) {
  struct m2m_plane *q = &im->plane[p]; uint32_t bytes = format == CS_FMT_BGRA ? 4 : (p ? 2 : 1) * (ct_ten_bit(format) ? 2u : 1u);
  q->width = (w + (uint32_t)p) >> p; q->height = (h + (uint32_t)p) >> p; q->bytes_per_row = (q->width * bytes + 63) & ~63u;
  q->size = (uint64_t)q->bytes_per_row * q->height; q->base = malloc(q->size); assert(q->base != NULL); memset(q->base, fill, q->size);
 }
}
static void gone(struct m2m_image *im) { free(im->plane[0].base); free(im->plane[1].base); }
/* brightness by the column, colour by the row, of the sensor's 4032 x 3024: any part of it says where it is from */
static int luma_at(double x) { return (int)(x * 255 / 4032); }
static int cb_at(double y) { return 40 + (int)(y * 170 / 3024); }
static void scene(struct m2m_image *im) {
 for (uint32_t y = 0; y < im->height; y++) for (uint32_t x = 0; x < im->width; x++) im->plane[0].base[(size_t)y * im->plane[0].bytes_per_row + x] = (uint8_t)luma_at(x);
 for (uint32_t y = 0; y < im->height / 2; y++) for (uint32_t x = 0; x < im->width / 2; x++) {
  uint8_t *c = im->plane[1].base + (size_t)y * im->plane[1].bytes_per_row + x * 2; c[0] = (uint8_t)cb_at(y * 2); c[1] = 128; }
}
static int near(int a, int b, int by) { return (a > b ? a - b : b - a) <= by; }

static void photograph(const struct m2m_image *src, uint32_t w, uint32_t h, const double sr[4], const double to[4]) {
 struct m2m_image dst; const double all[4] = { 0, 0, w, h }, *dr = to ? to : all;
 image(&dst, M2M_FMT_420F, w, h, 0xAB);
 assert(cs_transfer(src, sr, &dst, dr, false, CS_709, backwards) == M2M_OK);
 for (uint32_t y = 0; y < h; y += 7) for (uint32_t x = 0; x < w; x += 5) {
  int l = dst.plane[0].base[(size_t)y * dst.plane[0].bytes_per_row + x], c = dst.plane[1].base[(size_t)(y / 2) * dst.plane[1].bytes_per_row + (x & ~1u)];
  if (x < dr[0] || x >= dr[0] + dr[2] || y < dr[1] || y >= dr[1] + dr[3]) { assert(l == 0xAB && c == 0xAB); continue; }
  double fx = sr[0] + (x - dr[0] + 0.5) * sr[2] / dr[2], fy = sr[1] + ((y & ~1u) - dr[1] + 1) * sr[3] / dr[3];
  if (!near(l, luma_at(fx), 2) || !near(c, cb_at(fy), 2)) { printf("%ux%u at %u %u: %d for %d, %d for %d\n", w, h, x, y, l, luma_at(fx), c, cb_at(fy)); abort(); }
 }
 gone(&dst);
}

static void preview(const struct m2m_image *src, uint32_t w, uint32_t h, const double sr[4], const double to[4], bool black) {
 struct m2m_image dst; const double all[4] = { 0, 0, w, h }, *dr = to ? to : all;
 image(&dst, CS_FMT_BGRA, w, h, 0xAB);
 assert(cs_transfer(src, sr, &dst, dr, black, CS_709, backwards) == M2M_OK);
 for (uint32_t y = 0; y < h; y += 3) for (uint32_t x = 0; x < w; x += 3) {
  const uint8_t *p = dst.plane[0].base + (size_t)y * dst.plane[0].bytes_per_row + x * 4;
  if (x < dr[0] || x >= dr[0] + dr[2] || y < dr[1] || y >= dr[1] + dr[3]) { const uint8_t k = black ? 0 : 0xAB; assert(p[0] == k && p[1] == k && p[2] == k && p[3] == (black ? 255 : 0xAB)); continue; }
  double l = luma_at(sr[0] + (x - dr[0] + 0.5) * sr[2] / dr[2]), u = cb_at(sr[1] + ((y & ~1u) - dr[1] + 1) * sr[3] / dr[3]) - 128;
  double b = l + 1.8556 * u, g = l - 0.18732 * u, r = l;
  b = b < 0 ? 0 : b > 255 ? 255 : b; g = g < 0 ? 0 : g > 255 ? 255 : g;
  if (!near(p[0], (int)b, 5) || !near(p[1], (int)g, 3) || !near(p[2], (int)r, 2) || p[3] != 255) { printf("BGRA %ux%u at %u %u: %d %d %d for %g %g %g\n", w, h, x, y, p[0], p[1], p[2], b, g, r); abort(); }
 }
 gone(&dst);
}

int main(void) {
 struct m2m_image src, dst; const double whole[4] = { 0, 0, 4032, 3024 };
 image(&src, M2M_FMT_420F, 4032, 3024, 0); scene(&src);

 photograph(&src, 4032, 3024, (const double[4]){ 100.5, 76.25, 3830, 2872.5 }, NULL);            /* the shutter's own case: what the viewfinder shows, at the whole size */
 photograph(&src, 4032, 3024, (const double[4]){ 1008, 756, 2016, 1512 }, NULL);                 /* the zoom at 2x */
 photograph(&src, 1572, 1178, whole, NULL);
 photograph(&src, 640, 640, (const double[4]){ 504, 0, 3024, 3024 }, (const double[4]){ 80, 80, 480, 480 });
 photograph(&src, 160, 120, whole, NULL);                                                        /* 25 times smaller: by a step of 8 */
 photograph(&src, 60, 44, whole, NULL);                                                          /* 67 times */
 preview(&src, 1284, 962, whole, NULL, false);
 preview(&src, 512, 384, (const double[4]){ 201.6, 151.2, 3628.8, 2721.6 }, NULL, false);
 preview(&src, 400, 400, whole, (const double[4]){ 0, 50, 400, 300 }, true);
 preview(&src, 121, 91, whole, NULL, false);

 /* white is white, black is black, grey has no colour, whatever the matrix */
 for (int m = 0; m < 3; m++) for (int v = 0; v < 256; v += 51) {
  struct m2m_image a, b; image(&a, M2M_FMT_420F, 64, 64, 128); memset(a.plane[0].base, v, a.plane[0].size); image(&b, CS_FMT_BGRA, 32, 32, 1);
  assert(cs_transfer(&a, (const double[4]){ 0, 0, 64, 64 }, &b, (const double[4]){ 0, 0, 32, 32 }, false, (enum cs_matrix)m, backwards) == M2M_OK);
  assert(b.plane[0].base[0] == v && b.plane[0].base[1] == v && b.plane[0].base[2] == v && b.plane[0].base[3] == 255); gone(&a); gone(&b);
 }

 /* refused, and not a byte written: a format it does not know, no rectangle, a row too short, a line for a picture */
 image(&dst, M2M_FMT_420F, 320, 240, 0x5C); dst.format = M2M_FOURCC('&', '8', 'f', '0');
 const double all[4] = { 0, 0, 320, 240 };
 assert(cs_transfer(&src, whole, &dst, all, false, CS_709, backwards) == M2M_EFORMAT); dst.format = M2M_FMT_420F;
 assert(cs_transfer(&src, (const double[4]){ 5000, 0, 10, 10 }, &dst, all, false, CS_709, backwards) == M2M_ERECT);
 assert(cs_transfer(&src, whole, &dst, (const double[4]){ 400, 0, 10, 10 }, false, CS_709, backwards) == M2M_ERECT);
 assert(cs_transfer(&src, whole, &dst, (const double[4]){ 0, 0, 320, 40 }, false, CS_709, backwards) == M2M_OK);
 memset(dst.plane[0].base, 0x5C, dst.plane[0].size); memset(dst.plane[1].base, 0x5C, dst.plane[1].size);
 assert(cs_transfer(&src, (const double[4]){ 0, 0, 16, 3024 }, &dst, all, false, CS_709, backwards) == M2M_ESCALE);
 assert(cs_transfer(&src, (const double[4]){ 0, 0, 4032, 100 }, &dst, (const double[4]){ 0, 0, 20, 200 }, false, CS_709, backwards) == M2M_ESCALE);
 dst.plane[1].size -= 64; assert(cs_transfer(&src, whole, &dst, all, false, CS_709, backwards) == M2M_EPLANE); dst.plane[1].size += 64;
 for (int p = 0; p < 2; p++) for (uint64_t i = 0; i < dst.plane[p].size; i++) assert(dst.plane[p].base[i] == 0x5C);
 gone(&dst); image(&dst, CS_FMT_BGRA, 320, 240, 0x5C); dst.plane[0].bytes_per_row = 1000;
 assert(cs_transfer(&src, whole, &dst, all, false, CS_709, backwards) == M2M_EPLANE);
 for (uint64_t i = 0; i < dst.plane[0].size; i++) assert(dst.plane[0].base[i] == 0x5C);
 gone(&dst); gone(&src);
 puts("the photograph's scaling: whole size, 2x, preview, small pictures: right place, right colours; refusals write nothing");
 return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory() as d:
        source, exe = Path(d) / "t.c", Path(d) / "t"
        source.write_text(TEST, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(CAMERA),
                        str(source), "-o", str(exe)], check=True)
        print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

    scale = (CAMERA / "camera_scale.c").read_text(encoding="utf-8")
    # what the entry is checked for is what the way back does, and the way back goes on after it
    words = re.search(r"entry_words\[4\] = \{ (.*?) \}", scale)[1].split(", ")
    assert words == ["0xd503237f", "0xd10543ff", "0xa90f6ffc", "0xa91067fa"]
    assert r'" pacibsp\n sub sp, sp, #0x150\n stp x28, x27, [sp, #0xf0]\n stp x26, x25, [sp, #0x100]\n"' in scale
    assert "b2l_vt_transfer_resume = at + sizeof(jump);" in scale
    assert scale.index("memcmp((const void *)at, entry_words") < scale.index("VM_PROT_WRITE") < scale.index("memcpy((void *)at, &jump")
    assert scale.index("b2l_vt_transfer_resume = at") < scale.index("memcpy((void *)at, &jump")
    # iOS first, and its answer when nothing was made
    hook = scale[scale.index("\ntransfer_image(void"):scale.index("\nscioncam_scale(void)")]
    assert hook.index("status = vt_transfer(session, src, dst)") < hook.index("if (status == 0 ||") < hook.index("own_scale(")
    assert "return why == M2M_OK ? 0 : status;" in hook
    assert scale.count("CVPixelBufferLockBaseAddress(") == scale.count("CVPixelBufferUnlockBaseAddress(") == 2
    # the phone counts at 26 MHz: the rate is asked
    assert "mach_timebase_info(&tb)" in scale and not re.search(r"24000000|125\s*/\s*3", scale)
    assert "scioncam_scale();" in (CAMERA / "camera27.c").read_text(encoding="utf-8")


if __name__ == "__main__":
    main()
