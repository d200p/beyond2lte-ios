#!/usr/bin/env python3
"""The photograph's cut and scaling by the processor (userspace/camera27/camera_scale.[ch]).

A made-up scene of the camera's own size is cut and scaled as the Camera app's photograph, its preview (BGRA) and a file's
small picture are: the right part of the scene in the right place, the whole range kept, nothing outside the rectangle
touched (or black, when asked), and what cannot be done refused with nothing written. Then the way into VideoToolbox: its
four first instructions are known both as the file has them and as the kernel leaves them in memory (round 149: they were
not, and nothing of this ran on the phone), given back as they were, and any other VideoToolbox is left alone; the processor
goes first, because iOS's answer that it did it is not a picture.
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
#include "camera_entry.h"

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
 assert(cs_transfer(src, sr, &dst, dr, false, CS_709, 0, backwards) == M2M_OK);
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
 assert(cs_transfer(src, sr, &dst, dr, black, CS_709, 0, backwards) == M2M_OK);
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

 /* round 150: a crop that is not of this picture; boot 159's, in pixels twice over, and what is given for it */
 assert(cs_inside(whole, 4032, 3024) && cs_inside((const double[4]){ 100.5, 76.25, 3830, 2872.5 }, 4032, 3024));
 assert(cs_inside((const double[4]){ -1, 0, 4033.5, 3025 }, 4032, 3024));                        /* rounded over the edge */
 assert(!cs_inside((const double[4]){ 504. * 4032, 0, 3024. * 4032, 3024. * 3024 }, 4032, 3024));
 assert(!cs_inside((const double[4]){ 0, 0, 0, 3024 }, 4032, 3024) && !cs_inside((const double[4]){ 4032, 0, 4032, 3024 }, 4032, 3024));
 { double middle[4] = { 0, 0, 4032, 3024 }; cs_trim(middle, (const double[4]){ 0, 0, 1920, 1080 }); photograph(&src, 1920, 1080, middle, NULL);
   assert(middle[0] == 0 && middle[1] == 378 && middle[2] == 4032 && middle[3] == 2268); }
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
  assert(cs_transfer(&a, (const double[4]){ 0, 0, 64, 64 }, &b, (const double[4]){ 0, 0, 32, 32 }, false, (enum cs_matrix)m, 0, backwards) == M2M_OK);
  assert(b.plane[0].base[0] == v && b.plane[0].base[1] == v && b.plane[0].base[2] == v && b.plane[0].base[3] == 255); gone(&a); gone(&b);
 }

 /* refused, and not a byte written: a format it does not know, no rectangle, a row too short, a line for a picture */
 image(&dst, M2M_FMT_420F, 320, 240, 0x5C); dst.format = M2M_FOURCC('&', '8', 'f', '0');
 const double all[4] = { 0, 0, 320, 240 };
 assert(cs_transfer(&src, whole, &dst, all, false, CS_709, 0, backwards) == M2M_EFORMAT); dst.format = M2M_FMT_420F;
 assert(cs_transfer(&src, (const double[4]){ 5000, 0, 10, 10 }, &dst, all, false, CS_709, 0, backwards) == M2M_ERECT);
 assert(cs_transfer(&src, whole, &dst, (const double[4]){ 400, 0, 10, 10 }, false, CS_709, 0, backwards) == M2M_ERECT);
 assert(cs_transfer(&src, whole, &dst, (const double[4]){ 0, 0, 320, 40 }, false, CS_709, 0, backwards) == M2M_OK);
 memset(dst.plane[0].base, 0x5C, dst.plane[0].size); memset(dst.plane[1].base, 0x5C, dst.plane[1].size);
 assert(cs_transfer(&src, (const double[4]){ 0, 0, 16, 3024 }, &dst, all, false, CS_709, 0, backwards) == M2M_ESCALE);
 assert(cs_transfer(&src, (const double[4]){ 0, 0, 4032, 100 }, &dst, (const double[4]){ 0, 0, 20, 200 }, false, CS_709, 0, backwards) == M2M_ESCALE);
 dst.plane[1].size -= 64; assert(cs_transfer(&src, whole, &dst, all, false, CS_709, 0, backwards) == M2M_EPLANE); dst.plane[1].size += 64;
 for (int p = 0; p < 2; p++) for (uint64_t i = 0; i < dst.plane[p].size; i++) assert(dst.plane[p].base[i] == 0x5C);
 gone(&dst); image(&dst, CS_FMT_BGRA, 320, 240, 0x5C); dst.plane[0].bytes_per_row = 1000;
 assert(cs_transfer(&src, whole, &dst, all, false, CS_709, 0, backwards) == M2M_EPLANE);
 for (uint64_t i = 0; i < dst.plane[0].size; i++) assert(dst.plane[0].base[i] == 0x5C);
 gone(&dst); gone(&src);
 /* the two scaling modes that keep the proportions: all of it in the middle, or the middle of it over everything */
 { double s4[4] = { 100, 50, 400, 300 }, d4[4] = { 0, 0, 1000, 300 }; cs_letterbox(s4, d4); assert(d4[0] == 300 && d4[1] == 0 && d4[2] == 400 && d4[3] == 300);
   double e4[4] = { 0, 0, 200, 600 }; cs_letterbox(s4, e4); assert(e4[0] == 0 && e4[1] == 225 && e4[2] == 200 && e4[3] == 150);
   cs_trim(s4, (const double[4]){ 0, 0, 100, 100 }); assert(s4[0] == 150 && s4[1] == 50 && s4[2] == 300 && s4[3] == 300);
   double t4[4] = { 0, 0, 300, 400 }; cs_trim(t4, (const double[4]){ 5, 5, 300, 100 }); assert(t4[0] == 0 && t4[1] == 150 && t4[2] == 300 && t4[3] == 100); }

 /* round 151: a film's picture keeps its size. Every number of either range, a cut on even pixels, next to what the core says;
    the numbers of the two ends are the ends, and nothing is written beside the rectangle */
 for (int way = 0; way < 4; way++) {
  const uint32_t F = way & 1 ? M2M_FMT_420F : M2M_FMT_420V, T = way & 2 ? M2M_FMT_420F : M2M_FMT_420V;
  struct m2m_image a, b, k; image(&a, F, 320, 64, 0); image(&b, T, 300, 70, 0x5C); image(&k, T, 300, 70, 0x5C);
  for (int p = 0; p < 2; p++) for (uint64_t i = 0; i < a.plane[p].size; i++) a.plane[p].base[i] = (uint8_t)(i * 7 + i / 320);
  const double s4[4] = { 6, 2, 258, 60 }, d4[4] = { 4, 8, 258, 60 };
  assert(cs_transfer(&a, s4, &b, d4, false, CS_709, 0, backwards) == M2M_OK);
  struct m2m_job j = { .src = a, .dst = k, .sx = 6 << 16, .sy = 2 << 16, .sw = 258 << 16, .sh = 60 << 16, .dx = 4, .dy = 8, .dw = 258, .dh = 60 };
  assert(m2m_check(&j) == M2M_OK); m2m_run(&j);
  int apart = 0;
  for (int p = 0; p < 2; p++) for (uint64_t i = 0; i < b.plane[p].size; i++) { int e = b.plane[p].base[i] - k.plane[p].base[i]; e = e < 0 ? -e : e; if (e > 1) { printf("way %d plane %d at %d: %d for %d\n", way, p, (int)i, b.plane[p].base[i], k.plane[p].base[i]); abort(); } apart += e; }
  assert(F != T || apart == 0);
  if (F != T) { const uint8_t in[4] = { F == M2M_FMT_420V ? 16 : 0, F == M2M_FMT_420V ? 235 : 255, 128, 128 }, out[4] = { T == M2M_FMT_420V ? 16 : 0, T == M2M_FMT_420V ? 235 : 255, 128, 128 };
   for (int v = 0; v < 2; v++) { memset(a.plane[0].base, in[v], a.plane[0].size); memset(a.plane[1].base, 128, a.plane[1].size);
    assert(cs_transfer(&a, s4, &b, d4, false, CS_709, 0, backwards) == M2M_OK);
    assert(b.plane[0].base[(size_t)8 * b.plane[0].bytes_per_row + 4] == out[v] && b.plane[1].base[(size_t)4 * b.plane[1].bytes_per_row + 4] == 128); } }
  gone(&a); gone(&b); gone(&k);
 }
 /* turned: where each corner goes, for a turn by nothing, by half and by a quarter either way, at the size asked */
 { struct m2m_image a; image(&a, M2M_FMT_420F, 320, 240, 128);
   for (uint32_t y = 0; y < 240; y++) for (uint32_t x = 0; x < 320; x++) a.plane[0].base[(size_t)y * a.plane[0].bytes_per_row + x] = (uint8_t)((y < 120 ? 0 : 100) + (x < 160 ? 20 : 60));
   const uint32_t half = M2M_XF_FLIP_H | M2M_XF_FLIP_V; const struct { uint32_t turn; uint8_t at[4]; } want[] = { { 0, { 20, 60, 120, 160 } },
    { half, { 160, 120, 60, 20 } }, { M2M_XF_FLIP_H, { 60, 20, 160, 120 } }, { M2M_XF_ROTATE_90, { 120, 20, 160, 60 } }, { M2M_XF_ROTATE_90 | half, { 60, 160, 20, 120 } } };
   for (unsigned i = 0; i < 5; i++) for (int small = 0; small < 3; small++) {
    const bool q = want[i].turn & M2M_XF_ROTATE_90; const uint32_t by = small == 0 ? 1 : small == 1 ? 2 : 4, w = (q ? 240 : 320) / by, h = (q ? 320 : 240) / by;
    struct m2m_image b; image(&b, small == 1 ? CS_FMT_BGRA : M2M_FMT_420F, w, h, 0);
    assert(cs_transfer(&a, (const double[4]){ 0, 0, 320, 240 }, &b, (const double[4]){ 0, 0, w, h }, false, CS_709, want[i].turn, backwards) == M2M_OK);
    for (int c = 0; c < 4; c++) { const uint32_t x = c & 1 ? w - 5 : 4, y = c & 2 ? h - 5 : 4; const int v = b.plane[0].base[(size_t)y * b.plane[0].bytes_per_row + x * (small == 1 ? 4 : 1)];
     if (!near(v, want[i].at[c], 1)) { printf("turn %u corner %d: %d for %d\n", want[i].turn, c, v, want[i].at[c]); abort(); } }
    gone(&b); }
   gone(&a); }

 /* a function's first words: pacibsp in the file is a nop in the phone's memory (boot 157), and nothing else may differ */
 { const uint32_t file[4] = { CE_PACIBSP, 0xd10543ff, 0xa90f6ffc, 0xa91067fa }; uint32_t phone[4]; memcpy(phone, file, sizeof phone); phone[0] = CE_NOP;
   assert(camera_entry_is(file, file) && camera_entry_is(phone, file) && camera_entry_is(file, phone));
   for (int i = 0; i < 4; i++) { uint32_t other[4]; memcpy(other, phone, sizeof other); other[i] ^= 0x400; assert(!camera_entry_is(other, file)); } }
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
    # what each entry is checked for is what its way back does, and the way back goes on after it
    doors = {"entry": ("transfer", "0xd503237f 0xd10543ff 0xa90f6ffc 0xa91067fa",
                       r"pacibsp\n sub sp, sp, #0x150\n stp x28, x27, [sp, #0xf0]\n stp x26, x25, [sp, #0x100]\n"),
             "rotate": ("rotate", "0xd503237f 0xd103c3ff 0x6d053bef 0x6d0633ed",
                        r"pacibsp\n sub sp, sp, #0xf0\n stp d15, d14, [sp, #0x50]\n stp d13, d12, [sp, #0x60]\n"),
             "rotate_part": ("rotate_part", "0xd503237f 0xd10643ff 0x6d0f3bef 0x6d1033ed",
                             r"pacibsp\n sub sp, sp, #0x190\n stp d15, d14, [sp, #0xf0]\n stp d13, d12, [sp, #0x100]\n")}
    for name, (door, words, back) in doors.items():
        assert re.search(r"\b" + name + r"_words\[4\] = \{ (.*?) \}", scale)[1].replace(",", "") == words, name
        way = scale[scale.index("\nvt_" + door + "(void *session"):]
        assert back in way[:way.index("\n}\n")] and "b2l_vt_" + door + "_resume@PAGEOFF" in way[:way.index("\n}\n")], name
        assert len(re.findall(name + r"_words,\s*\(uint64_t\)" + {"entry": "transfer_image", "rotate": "rotate_image",
                   "rotate_part": "rotate_part"}[name] + r",\s*&b2l_vt_" + door + "_resume", scale)) == 1, name
    lead = scale[scale.index("\nlead(const char *name"):scale.index("\nscioncam_scale(void)")]
    assert lead.index("camera_entry_is((const uint32_t *)at, words)") < lead.index("VM_PROT_WRITE") < lead.index("*resume = at + sizeof(jump);") < lead.index("memcpy((void *)at, &jump")
    # the processor first; what it leaves alone, or cannot do, is iOS's with iOS's own answer, by the door it came in by
    hook = scale[scale.index("\ncarry(enum door door"):scale.index("\ntransfer_image(void")]
    assert hook.index("why = own_scale(a, src, dst, sr);") < hook.index("if (why != M2M_OK) {") < hook.index("status = theirs(door, a, src, dst);")
    assert "\treturn status;\n" in hook and "vt_rotate_part(a->session, src, dst, *a->part, *a->where)" in scale
    own = scale[scale.index("\nown_scale(const"):scale.index("\ncarry(enum door door")]
    assert own.index("if (!session_turn(a, &turn)) {") < own.index("CVPixelBufferLockBaseAddress(dst")
    # a crop from outside the picture: its middle, whatever the mode, before anything is measured with it
    assert own.index('CFSTR("DestinationRectangle")') < own.index("if (!cs_inside(sr,") < own.index("cs_trim(sr, dr);") < own.index('CFSTR("Letterbox")')
    # what iOS is told of a frame: the crop in parts of the picture, the valid rect in pixels (CMCapture's own defaults)
    device = (CAMERA / "camera_device.c").read_text(encoding="utf-8")
    assert "all = CGRectCreateDictionaryRepresentation(CGRectMake(0, 0, 1, 1));" in device
    assert "CFDictionarySetValue(m, *final_crop, in_pixels > 0 ? whole : all);" in device and "CFDictionarySetValue(m, *valid_rect, whole);" in device
    # nobody compares a function's first words with the file's alone again (boot 157: neither hook was ever in place)
    for f in sorted(CAMERA.glob("*.c")):
        text = f.read_text(encoding="utf-8")
        assert not re.search(r"memcmp\([^;]*_words", text), f.name
        if "0xd503237f" in text and "_words[4]" in text:
            hooks = text.count("camera_entry_is(") if f.name != "camera_scale.c" else text.count("lead(\"")
            assert '#include "camera_entry.h"' in text and hooks == text.count("_words[4] ="), f.name
    assert scale.count("CVPixelBufferLockBaseAddress(") == scale.count("CVPixelBufferUnlockBaseAddress(") == 2
    # the phone counts at 26 MHz: the rate is asked
    assert "mach_timebase_info(&tb)" in scale and not re.search(r"24000000|125\s*/\s*3", scale)
    assert "scioncam_scale();" in (CAMERA / "camera27.c").read_text(encoding="utf-8")


if __name__ == "__main__":
    main()
