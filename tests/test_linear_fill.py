#!/usr/bin/env python3
"""A texture on a buffer's memory: its storage gets the pixels, whatever malloc gives for the copy (linear_sync).

Boot 140: labels and the battery's figures drawn as rows of compressed pixels of an older target. The copy the
next command buffer compares with came from malloc, and held the same label's pixels from the time before. Since
round 151 it compares a number made of the pixels (scripts/mesa/b2l-target/b2l_same.h): here also that any one bit, any
two rows that change places and any size give another one, and that the numbers of similar pictures are spread evenly.
"""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
mesa = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "scripts/mesa/b2l-target/b2l_mtl.c"
text = mesa.read_text(encoding="utf-8")
part = text[text.index("/* Room for one texture's pixels on their way in"):]
part = part[:part.index("static void\nlinear_sync(")] + part[part.index("static void\nlinear_sync("):]
part = part[:part.index("\n}\n", part.index("linear_sync(struct b2l_mtl_texture *t, bool to_buffer)")) + 3]
TEST = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_same.h"
enum { W = 126, H = 48, STRIDE = 128 };                 /* the label under Photos' icon, its rows as the GPU has them */
enum { PIPE_MAP_WRITE = 2, PIPE_MAP_DISCARD_RANGE = 256 };
struct pipe_box { int x, y, z, width, height, depth; };
struct pipe_transfer { unsigned stride; };
struct pipe_resource { unsigned width0, height0; uint8_t storage[STRIDE * H]; };
struct pipe_context {
 void (*texture_subdata)(struct pipe_context *, struct pipe_resource *, unsigned, unsigned, const struct pipe_box *,
     const void *, unsigned, uintptr_t);
};
struct b2l_mtl_buffer { const uint8_t *source; };
struct b2l_mtl_device { struct pipe_context *pipe; unsigned linear_uploads, linear_unchanged, linear_writebacks; uint64_t linear_us; uint8_t *linear_room; size_t linear_room_bytes; };
struct b2l_mtl_texture {
 struct b2l_mtl_device *dev; struct pipe_resource *res; struct b2l_mtl_buffer *linear_buffer;
 uint64_t linear_offset, linear_row; struct b2l_same linear_same; size_t linear_packed_row; bool linear_filled;
};
static bool refuse, moving, poor;
static void *some(size_t n) { return poor ? NULL : malloc(n); }
#define malloc(n) some(n)
static uint8_t source[64 + STRIDE * H];
static struct pipe_transfer one = { STRIDE };
static uint64_t now_us(void) { return 0; }
static void b2l_drm_note(const char *f, ...) { (void)f; }
static uint8_t *buffer_cpu(struct b2l_mtl_buffer *b) { return (uint8_t *)(uintptr_t)b->source; }
static void u_box_2d(int x, int y, int w, int h, struct pipe_box *b) { *b = (struct pipe_box){ x, y, 0, w, h, 1 }; }
static void texture_read_locked(struct b2l_mtl_texture *t, const struct pipe_box *box, uint32_t level, uint8_t *out,
    uint64_t row, uint64_t image) {
 (void)level; (void)image;
 for (int y = 0; y < box->height; y++) memcpy(out + y * row, t->res->storage + y * STRIDE, (size_t)box->width);
}
/* the caller goes on writing while its pixels are taken */
static void caller_writes(void) { if (moving) memset(source, 0x77, sizeof(source)); }
static void subdata(struct pipe_context *p, struct pipe_resource *r, unsigned l, unsigned u, const struct pipe_box *box,
    const void *data, unsigned stride, uintptr_t ls) {
 (void)p; (void)l; (void)u; (void)ls;
 if (refuse) return;
 for (int y = 0; y < box->height; y++) memcpy(r->storage + y * STRIDE, (const uint8_t *)data + y * stride, (size_t)box->width);
 caller_writes();
}
static inline void *pipe_texture_map_3d(struct pipe_context *p, struct pipe_resource *r, unsigned level, unsigned access,
    int x, int y, int z, int w, int h, int d, struct pipe_transfer **transfer) {
 (void)p; assert(level == 0 && x == 0 && y == 0 && z == 0 && w == (int)r->width0 && h == (int)r->height0 && d == 1);
 assert(access == (PIPE_MAP_WRITE | PIPE_MAP_DISCARD_RANGE));
 if (refuse) return NULL;
 *transfer = &one;
 return r->storage;
}
static inline void pipe_texture_unmap(struct pipe_context *p, struct pipe_transfer *t) { (void)p; assert(t == &one); caller_writes(); }
""" + part + r"""
static struct pipe_context pipe = { subdata };
#undef malloc
static struct b2l_mtl_device dev = { .pipe = &pipe };
static struct b2l_mtl_buffer buffer = { source };
static struct pipe_resource res = { W, H, { 0 } };
static void label(unsigned seed) { for (size_t i = 0; i < sizeof(source); i++) source[i] = (uint8_t)(i * 7 + seed); }
static bool shown(void) {
 for (int y = 0; y < H; y++) if (memcmp(res.storage + y * STRIDE, source + 64 + y * STRIDE, W) != 0) return false;
 return true;
}
static void old_target(void) { memset(res.storage, 0xf5, sizeof(res.storage)); }        /* Panfrost's cache: what it held */
static struct b2l_mtl_texture made(struct b2l_same same) {
 return (struct b2l_mtl_texture){ .dev = &dev, .res = &res, .linear_buffer = &buffer, .linear_offset = 64, .linear_row = STRIDE,
     .linear_same = same, .linear_packed_row = W };
}
/* 128 bits as one of `n` places */
static unsigned place(struct b2l_same s, unsigned which, unsigned n) { return (unsigned)((s.is[which] >> 20) % n); }
static bool other(struct b2l_same a, struct b2l_same b) { return a.is[0] != b.is[0] && a.is[1] != b.is[1]; }
static void numbers(void) {
 enum { ROW = 1500, ROWS = 9, SPACE = 1600 };
 static uint8_t p[SPACE * ROWS + 1], q[ROW * ROWS];
 uint32_t seed = 1;
 for (size_t i = 0; i < sizeof(p); i++) { seed = seed * 1103515245 + 12345; p[i] = (uint8_t)(seed >> 16); }
 for (size_t row = 1; row <= ROW; row += row < 200 ? 1 : 97) {
  const struct b2l_same a = b2l_same_of(p, SPACE, row, ROWS);
  for (unsigned y = 0; y < ROWS; y++) memcpy(q + y * row, p + y * SPACE, row);
  const struct b2l_same b = b2l_same_of(q, row, row, ROWS);
  assert(a.is[0] == b.is[0] && a.is[1] == b.is[1]);                     /* the pixels, wherever they lie */
  p[(ROWS - 1) * SPACE + row] ^= 0xff;                                  /* and nothing beside them */
  p[row] ^= 0xff;
  const struct b2l_same c = b2l_same_of(p, SPACE, row, ROWS);
  assert(a.is[0] == c.is[0] && a.is[1] == c.is[1]);
  p[(ROWS - 1) * SPACE + row] ^= 0xff; p[row] ^= 0xff;
  assert(other(a, b2l_same_of(p, SPACE, row, ROWS - 1)));
  if (row > 1) assert(other(a, b2l_same_of(p, SPACE, row - 1, ROWS)));
  for (unsigned k = 0; k < 40; k++) {                                   /* one bit */
   seed = seed * 1103515245 + 12345;
   const size_t at = (seed >> 8) % ROWS * SPACE + (seed >> 12) % row; const uint8_t bit = (uint8_t)(1u << (k & 7));
   p[at] ^= bit; assert(other(a, b2l_same_of(p, SPACE, row, ROWS))); p[at] ^= bit;
  }
 }
 /* two rows, and two words of a row, that change places: a line of text one pixel further is another picture */
 const struct b2l_same a = b2l_same_of(p, SPACE, ROW, ROWS);
 for (unsigned y = 1; y < ROWS; y++) {
  memcpy(q, p, ROW); memcpy(p, p + y * SPACE, ROW); memcpy(p + y * SPACE, q, ROW);
  assert(other(a, b2l_same_of(p, SPACE, ROW, ROWS)));
  memcpy(q, p, ROW); memcpy(p, p + y * SPACE, ROW); memcpy(p + y * SPACE, q, ROW);
 }
 for (size_t w = 4; w + 4 <= 1408; w += 4) {
  memcpy(q, p, 4); memcpy(p, p + w, 4); memcpy(p + w, q, 4);
  assert(other(a, b2l_same_of(p, SPACE, ROW, ROWS)));
  memcpy(q, p, 4); memcpy(p, p + w, 4); memcpy(p + w, q, 4);
 }
 /* black and white pictures that differ in one or two pixels: 32896 of them, none alike, spread over a thousand places */
 static struct b2l_same all[32896]; static unsigned count[2][1000]; unsigned n = 0;
 static uint8_t small[256];
 for (unsigned i = 0; i < 256; i++) for (unsigned k = i; k < 256; k++) {
  small[i] = 255; small[k] = 255; all[n++] = b2l_same_of(small, 16, 16, 16); small[i] = small[k] = 0;
 }
 assert(n == 32896);
 static uint32_t first[65536], next[32897];
 for (unsigned i = 0; i < n; i++) {
  const unsigned h = (unsigned)(all[i].is[0] & 0xffff);
  for (uint32_t e = first[h]; e != 0; e = next[e]) assert(all[e - 1].is[0] != all[i].is[0] && all[e - 1].is[1] != all[i].is[1]);
  next[i + 1] = first[h]; first[h] = i + 1;
  count[0][place(all[i], 0, 1000)]++; count[1][place(all[i], 1, 1000)]++;
 }
 for (unsigned k = 0; k < 2; k++) for (unsigned i = 0; i < 1000; i++) assert(count[k][i] > 5 && count[k][i] < 80);
}
int main(void) {
 numbers();
 /* what was there where the texture's number lies was the same label's: the storage is filled all the same */
 label(1); old_target();
 struct b2l_mtl_texture t = made(b2l_same_of(source + 64, STRIDE, W, H));
 linear_sync(&t, false);
 assert(shown());
 /* and a picture of zeroes over the number of zeroes */
 memset(source, 0, sizeof(source)); old_target();
 t = made(b2l_same_of(source + 64, STRIDE, W, H));
 linear_sync(&t, false);
 assert(shown());
 /* from then on only when it changed */
 unsigned uploads = dev.linear_uploads;
 linear_sync(&t, false); linear_sync(&t, false);
 assert(dev.linear_uploads == uploads && dev.linear_unchanged == 2);
 label(2); linear_sync(&t, false);
 assert(shown() && dev.linear_uploads == uploads + 1);
 /* a refused map is not a filled one: the next command buffer fills it */
 label(3); refuse = true; linear_sync(&t, false);
 assert(!shown());
 refuse = false; linear_sync(&t, false);
 assert(shown());
 /* written again while it is copied: the next command buffer brings the rest */
 label(4); moving = true; linear_sync(&t, false); moving = false;
 linear_sync(&t, false);
 assert(shown());
 /* no memory for the way in: copied every time */
 free(dev.linear_room); dev.linear_room = NULL; dev.linear_room_bytes = 0; poor = true;
 t = made((struct b2l_same){ { 0 } }); label(5); linear_sync(&t, false); assert(shown());
 old_target(); linear_sync(&t, false); assert(shown());
 poor = false;
 /* drawn into: back in the buffer, and known */
 t = made((struct b2l_same){ { 0 } }); linear_sync(&t, false);
 assert(dev.linear_room_bytes == W * H);
 memset(res.storage, 0x42, sizeof(res.storage)); linear_sync(&t, true);
 assert(shown() && source[64] == 0x42 && dev.linear_writebacks == 1);
 uploads = dev.linear_uploads; linear_sync(&t, false); assert(dev.linear_uploads == uploads);
 puts("linear fill tests passed");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(TEST)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "scripts/mesa/b2l-target"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())
print("test_linear_fill: ok")
