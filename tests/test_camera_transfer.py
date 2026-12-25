#!/usr/bin/env python3
"""The viewfinder's transfers (userspace/camera27/camera_transfer.c): the processor's own, and the look at iOS's.

A made-up scene goes through m2m_core.h in all eight ways a picture can lie, larger and smaller, in both ranges and both depths:
the same bytes whether one thread makes it or four; the comparison takes each for what it is, says when it lies another
way, and takes an untouched, black, stale or torn picture for none. Then who makes the transfers, step by step, and what
the library around it holds to.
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
static int plain;                                               /* the core's sums, one sample at a time */
#define M2M_PLAIN plain
#include "camera_transfer_check.h"

static void image(struct m2m_image *im, uint32_t format, uint32_t w, uint32_t h, int fill) {
 uint32_t b = ct_ten_bit(format) ? 2 : 1;
 memset(im, 0, sizeof *im); im->format = format; im->width = w; im->height = h;
 for (int p = 0; p < 2; p++) {
  struct m2m_plane *q = &im->plane[p];
  q->width = (w + (uint32_t)p) >> p; q->height = (h + (uint32_t)p) >> p; q->bytes_per_row = (q->width * (p ? 2 : 1) * b + 63) & ~63u;
  q->size = (uint64_t)q->bytes_per_row * q->height; q->base = malloc(q->size); assert(q->base != NULL); memset(q->base, fill, q->size);
 }
}
static void gone(struct m2m_image *im) { free(im->plane[0].base); free(im->plane[1].base); }
static void put(struct m2m_image *im, int p, uint32_t x, uint32_t y, int c, int v8) {
 struct m2m_plane *q = &im->plane[p]; uint32_t at = x * (p ? 2 : 1) + (uint32_t)c;
 if (ct_ten_bit(im->format)) { uint8_t *b = q->base + (size_t)y * q->bytes_per_row + at * 2; b[0] = 0; b[1] = (uint8_t)v8; }
 else q->base[(size_t)y * q->bytes_per_row + at] = (uint8_t)v8;
}
/* no two of its corners alike, so no two ways of lying are */
static void scene(struct m2m_image *im, int shift) {
 uint32_t w = im->width, h = im->height;
 for (uint32_t y = 0; y < h; y++) for (uint32_t x = 0; x < w; x++) {
  int v = 30 + (int)(x * 90 / w) + (int)(y * 40 / h);
  if (x < w / 3 && y < h / 4) v += 80;
  if (x > w * 3 / 4 && y > h / 2) v -= 20;
  v += shift * (int)(((x * 7 / w) ^ (y * 5 / h)) & 1);
  put(im, 0, x, y, 0, v);
 }
 for (uint32_t y = 0; y < h / 2; y++) for (uint32_t x = 0; x < w / 2; x++) { put(im, 1, x, y, 0, 100 + (int)(x * 80 / w)); put(im, 1, x, y, 1, 150 - (int)(y * 90 / h)); }
}

static unsigned tried;
static void one(uint32_t sf, uint32_t df, uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, const uint32_t to[4], uint32_t t) {
 struct m2m_job j = { .transform = t, .options = M2M_OPT_ZERO_FILL };
 struct m2m_image alone; struct ct_cells a, b; uint32_t s[4], d[4], found; int off[2]; enum ct_verdict v;
 image(&j.src, sf, sw, sh, 0); scene(&j.src, 0);
 image(&j.dst, df, dw, dh, 0xAB); image(&alone, df, dw, dh, 0xCD);
 assert(ct_source(-0.25, 10.5, sw + 1, sh - 20.75, &j));
 j.dx = to[0]; j.dy = to[1]; j.dw = to[2]; j.dh = to[3];
 assert(m2m_check(&j) == M2M_OK);
 struct m2m_job whole = j; whole.dst = alone; plain = 1; m2m_run(&whole); plain = 0;
 for (uint32_t part = 4; part-- > 0;) { struct m2m_job k = j; k.parts = 4; k.part = part; m2m_run(&k); }
 for (int p = 0; p < 2; p++) for (uint32_t y = 0; y < j.dst.plane[p].height; y++)
  assert(!memcmp(j.dst.plane[p].base + y * j.dst.plane[p].bytes_per_row, alone.plane[p].base + y * j.dst.plane[p].bytes_per_row, (size_t)j.dst.plane[p].width * (p ? 2 : 1) * (ct_ten_bit(df) ? 2 : 1)));

 assert(ct_rect(-0.25, 10.5, sw + 1, sh - 20.75, sw, sh, s) && ct_rect(to[0], to[1], to[2], to[3], dw, dh, d));
 assert(ct_cells(&j.src, s, &a) && ct_cells(&j.dst, d, &b));
 v = ct_compare(&a, &b, t, &found, off);
 if (v != CT_RIGHT) { printf("turn %u: verdict %d, off %d %d\n", t, v, off[0], off[1]); abort(); }
 for (uint32_t other = 0; other < 8; other++) if (other != t) {
  v = ct_compare(&a, &b, other, &found, off);
  if (v != CT_TURNED || found != t) { printf("turn %u taken for %u: verdict %d, found %u, off %d\n", t, other, v, found, off[0]); abort(); }
 }
 /* black, never written, and torn: every other sixteenth of its rows from somewhere else */
 for (int fill = 0; fill < 256; fill += 85) {
  memset(alone.plane[0].base, fill, alone.plane[0].size); memset(alone.plane[1].base, 128, alone.plane[1].size);
  assert(ct_cells(&alone, d, &b) && ct_compare(&a, &b, t, &found, off) == CT_WRONG);
 }
 for (uint32_t y = 0; y < dh; y++) if (y * 16 / dh & 1) memset(j.dst.plane[0].base + (size_t)y * j.dst.plane[0].bytes_per_row, 250, j.dst.plane[0].bytes_per_row);
 assert(ct_cells(&j.dst, d, &b) && ct_compare(&a, &b, t, &found, off) == CT_WRONG);
 gone(&j.src); gone(&j.dst); gone(&alone);
}

/* m2m_quick.h beside the plain sums: any place, size and way of lying, the source filled up to its last byte and the
 * destination's margins looked at (the memory is no larger than the pictures, and the sanitizer watches it) */
static uint32_t seed = 7;
static uint32_t any(uint32_t from, uint32_t to) { seed = seed * 1103515245u + 12345u; return from + (seed >> 8) % (to - from + 1); }
static void quick(uint32_t sw, uint32_t sh, uint32_t dw, uint32_t dh, const uint32_t to[4], uint32_t t, uint64_t sx, uint64_t sy, uint64_t w, uint64_t h, uint32_t parts) {
 struct m2m_job j = { .transform = t }, k; struct m2m_image two;
 image(&j.src, M2M_FMT_420F, sw, sh, 0); image(&j.dst, M2M_FMT_420F, dw, dh, 0xAB); image(&two, M2M_FMT_420F, dw, dh, 0xAB);
 for (int p = 0; p < 2; p++) for (uint64_t i = 0; i < j.src.plane[p].size; i++) j.src.plane[p].base[i] = (uint8_t)(any(0, 3) == 0 ? 255 * any(0, 1) : any(0, 255));
 j.dx = to[0]; j.dy = to[1]; j.dw = to[2]; j.dh = to[3]; j.sx = sx; j.sy = sy; j.sw = w; j.sh = h;
 if (m2m_check(&j) == M2M_OK) {
  k = j; k.dst = two; plain = 1; m2m_run(&k); plain = 0;
  for (uint32_t part = 0; part < parts; part++) { k = j; k.parts = parts; k.part = part; m2m_run(&k); }
  for (int p = 0; p < 2; p++) assert(!memcmp(j.dst.plane[p].base, two.plane[p].base, two.plane[p].size));
  tried++;
 }
 gone(&j.src); gone(&j.dst); gone(&two);
}

int main(void) {
 static const uint32_t formats[4] = { M2M_FMT_420F, M2M_FMT_420V, M2M_FMT_X420, M2M_FMT_XF20 };
 struct ct_choice c; struct m2m_image flat; struct ct_cells a, b; uint32_t r[4], found; int off[2];

 /* the camera's own sizes, upright and turned; smaller, larger, and by more than two (the box) */
 for (uint32_t t = 0; t < 8; t++) {
  uint32_t full[4] = { 0, 0, 1080, 1440 }, boxed[4] = { 34, 0, 300, 368 }, large[4] = { 0, 6, 640, 700 };
  one(M2M_FMT_420F, M2M_FMT_420F, 1504, 1128, 1080, 1440, full, t);
  one(formats[t & 3], formats[(t + 1) & 3], 1504, 1128, 368, 368, boxed, t);
  one(formats[(t + 2) & 3], M2M_FMT_420V, 330, 250, 640, 720, large, t);
 }
 /* what VideoToolbox's three properties are in the core's bits (its own scaler's: the turn first, then the mirrors) */
 assert(ct_transform(0, false, false) == 0 && ct_transform(90, false, false) == 4 && ct_transform(180, false, false) == 3 && ct_transform(270, false, false) == 7);
 assert(ct_transform(90, true, false) == 6 && ct_transform(270, true, false) == 5 && ct_transform(180, true, true) == 0 && ct_transform(0, false, true) == 1);

 /* rectangles */
 assert(ct_rect(-3, 0, 20, 10, 100, 50, r) && r[0] == 0 && r[2] == 17 && r[3] == 10);
 assert(!ct_rect(0, 0, 0, 0, 100, 50, r) && !ct_rect(200, 0, 10, 10, 100, 50, r) && !ct_rect(0.0 / 1, 60, 5, 5, 100, 50, r));
 assert(ct_rect(3, 5, 1000, 1000, 100, 50, r) && r[0] == 2 && r[1] == 4 && r[0] + r[2] == 100 && r[1] + r[3] == 50);
 { struct m2m_job j = { 0 }; j.src.width = 100; j.src.height = 50; assert(!ct_source(0, 0, 0, 0, &j) && !ct_source(99, 0, 50, 50, &j)); assert(ct_source(0, 0, 1e9, 1e9, &j) && j.sw == 100 << 16 && j.sh == 50 << 16); }

 /* a wall: nothing to go by */
 image(&flat, M2M_FMT_420F, 400, 300, 120); r[0] = r[1] = 0; r[2] = 400; r[3] = 300;
 assert(ct_cells(&flat, r, &a)); memset(flat.plane[0].base, 0, flat.plane[0].size); assert(ct_cells(&flat, r, &b));
 assert(ct_compare(&a, &b, 0, &found, off) == CT_FLAT);
 /* what cannot be read is said, not read */
 r[2] = 402; assert(!ct_cells(&flat, r, &a)); r[2] = 400; flat.plane[1].size--; assert(!ct_cells(&flat, r, &a)); flat.plane[1].size++;
 flat.format = M2M_FOURCC('&', '8', 'f', '0'); assert(!ct_cells(&flat, r, &a)); gone(&flat);

 /* who makes them */
 memset(&c, 0, sizeof c); ct_chosen(&c, 0, true, CT_RIGHT); assert(!c.settled); ct_chosen(&c, 0, true, CT_FLAT); ct_chosen(&c, 0, true, CT_TURNED); assert(c.settled && !c.own && !ct_look_due(&c, 1));
 memset(&c, 0, sizeof c); ct_chosen(&c, 0, true, CT_WRONG); assert(!c.own); ct_chosen(&c, 0, true, CT_RIGHT); ct_chosen(&c, 0, true, CT_WRONG); assert(!c.own); ct_chosen(&c, 0, true, CT_WRONG); assert(c.own && c.settled);
 memset(&c, 0, sizeof c); for (int i = 0; i < 1000; i++) { ct_chosen(&c, i % 3 == 2 ? 0 : -12905, false, CT_FLAT); assert(!c.own && !c.settled); }
 memset(&c, 0, sizeof c); for (int i = 0; i < 3; i++) ct_chosen(&c, -12905, false, CT_FLAT); assert(c.own);
 { unsigned looks = 0; memset(&c, 0, sizeof c); for (unsigned long long n = 1; n <= 54000; n++) looks += ct_look_due(&c, n); assert(looks < 220 && ct_look_due(&c, 1)); }   /* half an hour in the dark */
 /* the viewfinder's own sizes, a film's, the cut for the search of codes; then six hundred others */
 for (uint32_t t = 0; t < 8; t++) {
  quick(1572, 1178, 1180, 2556, (const uint32_t[4]){ 0, 350, 1180, 1580 }, t, 0, 0, 0, 0, 4);
  quick(1572, 1178, 1180, 2556, (const uint32_t[4]){ 0, 350, 1180, 1580 }, t, 1 << 16, 0, 1570 << 16, 1178 << 16, 2);
  quick(1920, 1080, 1180, 2556, (const uint32_t[4]){ 0, 164, 1180, 2102 }, t, 0, 0, 0, 0, 1);
 }
 quick(1180, 2556, 1180, 1574, (const uint32_t[4]){ 0, 0, 1180, 1574 }, 0, 0, 353 << 16, 1180 << 16, 1575 << 16, 4);
 assert(tried == 25);
 for (int i = 0; i < 600; i++) {
  const uint32_t sw = any(2, 90), sh = any(2, 90), dw = any(2, 90), dh = any(2, 90), x = any(0, dw / 2) & ~1u, y = any(0, dh / 2) & ~1u;
  const uint64_t sx = any(0, (sw - 1) << 15), sy = any(0, (sh - 1) << 15), w = any(2 << 16, sw << 16), h = any(2 << 16, sh << 16);
  quick(sw, sh, dw, dh, (const uint32_t[4]){ x, y, any(1, dw - x), any(1, dh - y) }, any(0, 7), sx, sy, w, h, any(1, 4));
 }
 assert(tried > 200);
 puts("the viewfinder's transfer: 24 pictures, four threads as one, 8 ways of lying told apart, black, stale and torn ones seen");
 return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory() as d:
        source, exe = Path(d) / "t.c", Path(d) / "t"
        source.write_text(TEST, encoding="utf-8", newline="\n")
        subprocess.run(["cc", "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(CAMERA),
                        str(source), "-o", str(exe)], check=True)
        print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())

    # the plain sums are the test's: the library has the quick way, for what is of eight bits and keeps its range
    assert "M2M_PLAIN" not in (CAMERA / "camera_transfer.c").read_text(encoding="utf-8")
    assert "if (identity && sr->bits == 8 && !M2M_PLAIN && m2m_run_plane_quick(j, chroma, &g, i0, i1, k0, k1)) {" in \
        (CAMERA / "m2m_core.h").read_text(encoding="utf-8")

    transfer = (CAMERA / "camera_transfer.c").read_text(encoding="utf-8")
    shim = (CAMERA / "camera27.c").read_text(encoding="utf-8")
    # every lock taken is given back, with the same flags
    assert transfer.count("both_locked(src, dst, 0)") == transfer.count("both_unlocked(src, dst, 0)") == 1
    assert transfer.count("both_locked(src, dst, kCVPixelBufferLock_ReadOnly)") == 1
    assert transfer.count("both_unlocked(src, dst, kCVPixelBufferLock_ReadOnly)") == 1
    # the phone counts at 26 MHz: the rate is asked, never written down
    assert "mach_timebase_info(&tb)" in transfer and not re.search(r"24000000|1\s*/\s*24|125\s*/\s*3", transfer)
    # the pictures for the search of codes: told once a node, before the node's own work, and not with cam_transfer=0
    codes = transfer[transfer.index("\nw_codes(id self"):transfer.index("\ncodes_attach(void)")]
    assert codes.index('CFSTR("EnableGPUAcceleratedTransfer"), kCFBooleanFalse') < codes.index("objc_setAssociatedObject") < \
        codes.index("o_codes(self, _cmd, sample, input);")
    assert "if (asked != 0) {\n\t\t\tcodes_attach();" in transfer
    # the reader of codes: its entry is known word for word, given back as it was, and gone on after; 3 becomes 2, a lower one stays
    words = re.search(r"reader_words\[4\] = \{ (.*?) \}", transfer)[1].split(", ")
    assert words == ["0xd503237f", "0xd10183ff", "0xa9025ff8", "0xa90357f6"]
    assert r'" pacibsp\n sub sp, sp, #0x60\n stp x24, x23, [sp, #0x20]\n stp x22, x21, [sp, #0x30]\n"' in transfer
    attach = transfer[transfer.index("\nreader_attach(void)"):transfer.index("\ncodes_attach(void)")]
    assert attach.index("camera_entry_is((const uint32_t *)at, reader_words)") < attach.index("VM_PROT_WRITE") < \
        attach.index("b2l_reader_resume = at + sizeof(jump);") < attach.index("memcpy((void *)at, &jump")
    reader = transfer[transfer.index("\nw_make_reader(CFDictionaryRef"):transfer.index("\nreader_attach(void)")]
    assert "two = 0x20000;" in reader and "if (was == NULL || asked_for >= 0x30000) {" in reader
    assert reader.count("CFRelease(") == 2 and "CFDictionaryCreateMutableCopy(" in reader
    # the scaler's limits: 0 x 0 without a scaler, what the core does taken instead, any other answer passed on
    assert '"FigM2MController", "maxUpscale", false, 2, \'{\'' in shim and '"FigM2MController", "maxDownscale", false, 2, \'{\'' in shim
    most = int(re.search(r"#define SCALE_MOST\s+(\d+)", shim)[1])
    core = (CAMERA / "m2m_core.h").read_text(encoding="utf-8")
    assert most == int(re.search(r"M2M_MAX_UPSCALE\s+(\d+)u", core)[1]) == int(re.search(r"M2M_MAX_DOWNSCALE\s+(\d+)u", core)[1])
    assert shim.index("scioncam_transfer();") < shim.index("scioncam_trace_stitch();")
    # and the build takes as many sources as there are
    build = (ROOT / "scripts/build-gpu-library.py").read_text(encoding="utf-8")
    assert int(re.search(r"len\(cam_sources\) != (\d+)", build)[1]) == len(list(CAMERA.glob("*.c")))


if __name__ == "__main__":
    main()
