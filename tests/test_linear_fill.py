#!/usr/bin/env python3
"""A texture on a buffer's memory: its storage gets the pixels, whatever malloc gives for the copy (linear_sync).

Boot 140: labels and the battery's figures drawn as rows of compressed pixels of an older target. The copy the
next command buffer compares with came from malloc, and held the same label's pixels from the time before.
"""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
mesa = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "scripts/mesa/b2l-target/b2l_mtl.c"
text = mesa.read_text(encoding="utf-8")
part = text[text.index("static void\nlinear_sync(struct b2l_mtl_texture *t, bool to_buffer)"):]
part = part[:part.index("\n}\n") + 3]
TEST = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
struct b2l_mtl_device { struct pipe_context *pipe; unsigned linear_uploads, linear_unchanged, linear_writebacks; uint64_t linear_us; };
struct b2l_mtl_texture {
 struct b2l_mtl_device *dev; struct pipe_resource *res; struct b2l_mtl_buffer *linear_buffer;
 uint64_t linear_offset, linear_row; uint8_t *linear_copy; size_t linear_packed_row; bool linear_filled;
};
static bool refuse, moving;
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
static struct b2l_mtl_device dev = { &pipe, 0, 0, 0, 0 };
static struct b2l_mtl_buffer buffer = { source };
static struct pipe_resource res = { W, H, { 0 } };
static void label(unsigned seed) { for (size_t i = 0; i < sizeof(source); i++) source[i] = (uint8_t)(i * 7 + seed); }
static bool shown(void) {
 for (int y = 0; y < H; y++) if (memcmp(res.storage + y * STRIDE, source + 64 + y * STRIDE, W) != 0) return false;
 return true;
}
static void old_target(void) { memset(res.storage, 0xf5, sizeof(res.storage)); }        /* Panfrost's cache: what it held */
static struct b2l_mtl_texture made(uint8_t *copy) {
 return (struct b2l_mtl_texture){ .dev = &dev, .res = &res, .linear_buffer = &buffer, .linear_offset = 64, .linear_row = STRIDE,
     .linear_copy = copy, .linear_packed_row = W };
}
int main(void) {
 static uint8_t block[W * H];
 (void)refuse;
 /* the block malloc gives held the same label: the storage is filled all the same */
 label(1); old_target();
 for (int y = 0; y < H; y++) memcpy(block + y * W, source + 64 + y * STRIDE, W);
 struct b2l_mtl_texture t = made(block);
 linear_sync(&t, false);
 assert(shown());
 /* and a picture of zeroes over a block of zeroes */
 memset(source, 0, sizeof(source)); memset(block, 0, sizeof(block)); old_target();
 t = made(block);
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
 /* no memory for a copy: copied every time */
 t = made(NULL); label(5); linear_sync(&t, false); assert(shown());
 old_target(); linear_sync(&t, false); assert(shown());
 /* drawn into: back in the buffer, and known */
 t = made(block); linear_sync(&t, false);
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
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.strip())
print("test_linear_fill: ok")
