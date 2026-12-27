#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 166: Core Animation's targets kept red first, so that the chip can compress them (scripts/mesa/b2l-target/b2l_packed.h).

The Metal layer's own code runs here over textures of a small Gallium that knows only what Panfrost knows: a resource's bytes
and the format somebody looks at them in. Beside each texture stands what Metal says its bytes are. Checked:

- twenty thousand random uploads, reads, copies between textures, drawings and reads through a view, some of the textures
  packed and some not: every byte that comes out is Metal's, and every colour a shader would read as well;
- which textures are taken: private ones, blue first, that are drawn into; none that compute writes, that is looked at in
  another format, that the processor fills, or that is small;
- a copy goes to the processor where a drawing would not give the same bytes (other formats, several samples, one texture
  onto itself, past an edge), and for a process that has packed nothing;
- a pass that reads the packed texture it draws into has it unpacked first, and only then;
- what a pass does not keep is not written; what it keeps, an IOSurface, a texture on a buffer, or a texture that another
  place of the same pass keeps, is;
- and the same with parts of the code broken on purpose: every time something is wrong.
"""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
FOLDER = ROOT / 'scripts/mesa/b2l-target'
MTL = (FOLDER / 'b2l_mtl.c').read_text(encoding='utf-8')
HEADER = (FOLDER / 'b2l_packed.h').read_text(encoding='utf-8')
assert '"$repo/scripts/mesa/b2l-target/b2l_packed.h"' in (ROOT / 'scripts/mesa/build-panfrost-ios.sh').read_text(encoding='utf-8')


def body(start, end):
    a = MTL.index(start)
    return MTL[a:MTL.index(end, a)]


PARTS = '\n'.join([
    body('static enum pipe_format\nred_first(', '\n/*\n'),
    body('/* The caller\'s pixels into the texture. Under dev->lock. */', 'static void\ntexture_replace('),
    body('/* Rows of a mapped texture into memory laid out as the caller asked. */', '\n}\n') + '\n}\n',
    body('/* Is it one of the textures the pass draws into? */', '\n}\n') + '\n}\n',
    body('static void\ncmdbuf_set_texture(', '\n}\n') + '\n}\n',
    body('/*\n * Round 166. What a pass draws into and does not keep', 'static void\nexec_pass_end('),
    body('/*\n * Round 166. A pass that reads the texture it draws into', 'static void\nexec_buffer_texture('),
])
# where they are used
assert MTL.count('texture_put_locked(') == 3 and MTL.count('texture_subdata(t->dev->pipe, t->res, level, PIPE_MAP_WRITE, box') == 1
assert 'if (copy_drawn(dev, from,' in MTL and '\t\t\tif (op->reads_own) {\n\t\t\t\tpass_unpack(dev, &op->u.pass);\n\t\t\t}\n\t\t\texec_pass_begin(' in MTL
assert '{\n\texec_discard(dev, pass);' in MTL and 'if (base->packed) {\n\t\tformat = red_first(format);' in MTL
assert '\tt->packed = base->packed;\n' in MTL and 'templat.format = red_first(templat.format);' in MTL
assert MTL.count('packs_on()') >= 3 and 'return !off && b2l_drm_ahead();' in MTL

SRC = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_packed.h"
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define B2L_MTL_MAX_COLORS 8
#define u_minify(v, l) MAX2((v) >> (l), 1u)
#define PIPE_MASK_RGBA 15
#define PIPE_TEX_FILTER_NEAREST 0
#define PIPE_IMAGE_ACCESS_READ 1
enum { PIPE_MAP_READ = 1, PIPE_MAP_WRITE = 2 }; enum { PIPE_SHADER_COMPUTE = 5 };
enum pipe_texture_target { PIPE_TEXTURE_2D, PIPE_TEXTURE_3D };
enum pipe_format { PIPE_FORMAT_NONE, PIPE_FORMAT_B8G8R8A8_UNORM, PIPE_FORMAT_B8G8R8A8_SRGB, PIPE_FORMAT_R8G8B8A8_UNORM,
	PIPE_FORMAT_R8G8B8A8_SRGB, PIPE_FORMAT_R8_UNORM, PIPE_FORMAT_R16_UINT };
struct pipe_box { int x, y, z, width, height, depth; };
#define SIDE 24
struct pipe_resource { unsigned width0, height0, last_level, nr_samples; enum pipe_texture_target target; enum pipe_format format; uint8_t pixels[SIDE * SIDE * 4]; };
struct pipe_transfer { unsigned stride, layer_stride; };
struct side { struct pipe_resource *resource; unsigned level; enum pipe_format format; struct pipe_box box; };
struct pipe_blit_info { struct side src, dst; unsigned mask, filter; };
struct pipe_image_view { struct pipe_resource *resource; enum pipe_format format; unsigned access, shader_access; };
struct pipe_context {
	void (*texture_subdata)(struct pipe_context *, struct pipe_resource *, unsigned, unsigned, const struct pipe_box *, const void *, unsigned, uintptr_t);
	void (*blit)(struct pipe_context *, const struct pipe_blit_info *);
	void (*invalidate_resource)(struct pipe_context *, struct pipe_resource *);
	void (*set_shader_images)(struct pipe_context *, unsigned, unsigned, unsigned, unsigned, const struct pipe_image_view *);
};
struct b2l_mtl_device { struct pipe_context *pipe; bool pending; };
struct obj { int refs; };
struct b2l_mtl_texture { struct obj base; struct b2l_mtl_device *dev; struct pipe_resource *res; enum pipe_format format; bool packed, stencil8;
	struct { uint32_t pixel_format; } desc; void *surface, *linear_buffer; uint8_t metal[SIDE * SIDE * 4]; };
struct b2l_mtl_attachment { struct b2l_mtl_texture *texture; uint32_t store; };
struct b2l_mtl_pass_desc { struct b2l_mtl_attachment color[B2L_MTL_MAX_COLORS], depth, stencil; };
enum op_kind { OP_PASS_BEGIN = 1, OP_SET_TEXTURE };
struct op { enum op_kind kind; bool reads_own; union { struct b2l_mtl_pass_desc pass; struct { uint32_t stage, index; struct b2l_mtl_texture *texture; } resource; } u; };
struct util_dynarray { struct op ops[16]; unsigned count; };
#define util_dynarray_element(a, type, i) (&(a)->ops[i])
struct b2l_mtl_cmdbuf { struct util_dynarray ops; unsigned pass_open; };
static struct op *cmdbuf_push(struct b2l_mtl_cmdbuf *cb, enum op_kind kind) { struct op *op = &cb->ops.ops[cb->ops.count++]; memset(op, 0, sizeof(*op)); op->kind = kind; return op; }
#define obj_ref(o) (o)
static unsigned targets_dropped, packs_undone; static bool on = true, forbidden;
static bool packs_on(void) { return on; }
static bool switched_off(const char *what) { return !strcmp(what, "b2l_gpu_drop=0") && forbidden; }
static enum pipe_format pixel_format(uint32_t m) { return m == 80 ? PIPE_FORMAT_B8G8R8A8_UNORM : m == 81 ? PIPE_FORMAT_B8G8R8A8_SRGB :
	m == 70 ? PIPE_FORMAT_R8G8B8A8_UNORM : m == 71 ? PIPE_FORMAT_R8G8B8A8_SRGB : m == 10 ? PIPE_FORMAT_R8_UNORM : PIPE_FORMAT_R16_UINT; }
static enum pipe_format util_format_linear(enum pipe_format f) { return f == PIPE_FORMAT_B8G8R8A8_SRGB ? PIPE_FORMAT_B8G8R8A8_UNORM : f == PIPE_FORMAT_R8G8B8A8_SRGB ? PIPE_FORMAT_R8G8B8A8_UNORM : f; }
static unsigned util_format_get_blocksize(enum pipe_format f) { return f == PIPE_FORMAT_R8_UNORM ? 1 : f == PIPE_FORMAT_R16_UINT ? 2 : 4; }
static unsigned util_format_get_nblocksx(enum pipe_format f, int w) { (void)f; return (unsigned)w; }
static unsigned util_format_get_nblocksy(enum pipe_format f, int h) { (void)f; return (unsigned)h; }
static void u_box_3d(int x, int y, int z, int w, int h, int d, struct pipe_box *b) { *b = (struct pipe_box){ x, y, z, w, h, d }; }
/* the resource looked at in a format: red, green, blue, alpha */
static void look(const uint8_t *p, enum pipe_format f, uint8_t c[4]) { const bool blue = util_format_linear(f) == PIPE_FORMAT_B8G8R8A8_UNORM;
	c[0] = p[blue ? 2 : 0]; c[1] = p[1]; c[2] = p[blue ? 0 : 2]; c[3] = p[3]; }
static void leave(uint8_t *p, enum pipe_format f, const uint8_t c[4]) { const bool blue = util_format_linear(f) == PIPE_FORMAT_B8G8R8A8_UNORM;
	p[blue ? 2 : 0] = c[0]; p[1] = c[1]; p[blue ? 0 : 2] = c[2]; p[3] = c[3]; }
static void subdata(struct pipe_context *c, struct pipe_resource *r, unsigned level, unsigned usage, const struct pipe_box *b, const void *data, unsigned row, uintptr_t image)
{ (void)c; (void)image; assert(level == 0 && usage == PIPE_MAP_WRITE); for (int y = 0; y < b->height; y++) memcpy(r->pixels + 4 * ((b->y + y) * SIDE + b->x), (const uint8_t *)data + (size_t)y * row, 4 * (size_t)b->width); }
static void blit(struct pipe_context *c, const struct pipe_blit_info *i)
{ (void)c; assert(i->src.box.width == i->dst.box.width && i->src.box.height == i->dst.box.height && i->mask == PIPE_MASK_RGBA);
  assert(util_format_linear(i->src.format) == i->src.format && util_format_linear(i->dst.format) == i->dst.format);     /* sRGB on one side would round */
  for (int y = 0; y < i->src.box.height; y++) for (int x = 0; x < i->src.box.width; x++) { uint8_t col[4];
	look(i->src.resource->pixels + 4 * ((i->src.box.y + y) * SIDE + i->src.box.x + x), i->src.format, col);
	leave(i->dst.resource->pixels + 4 * ((i->dst.box.y + y) * SIDE + i->dst.box.x + x), i->dst.format, col); } }
static struct pipe_resource *dropped[16]; static unsigned ndropped, taken_out, let_go;
static void invalidate(struct pipe_context *c, struct pipe_resource *r) { (void)c; dropped[ndropped++] = r; }
static struct pipe_resource *taken;
static void images(struct pipe_context *c, unsigned stage, unsigned first, unsigned count, unsigned more, const struct pipe_image_view *v)
{ (void)c; assert(stage == PIPE_SHADER_COMPUTE && first == 0 && count == 1 && more == 0); if (v != NULL) { taken = v->resource; taken_out++; } else let_go++; }
static struct pipe_transfer one;
static uint8_t *pipe_texture_map_3d(struct pipe_context *c, struct pipe_resource *r, unsigned level, unsigned usage, int x, int y, int z, int w, int h, int d, struct pipe_transfer **t)
{ (void)c; (void)level; (void)usage; (void)z; (void)w; (void)h; (void)d; one.stride = SIDE * 4; one.layer_stride = 0; *t = &one; return r->pixels + 4 * (y * SIDE + x); }
static void pipe_texture_unmap(struct pipe_context *c, struct pipe_transfer *t) { (void)c; (void)t; }
static void stencil8_rows(struct b2l_mtl_texture *t, const struct pipe_box *b, uint32_t l, uint8_t *o, const uint8_t *i, uint64_t r, uint64_t m) { (void)t; (void)b; (void)l; (void)o; (void)i; (void)r; (void)m; }
@PARTS@
static struct pipe_context pipe = { subdata, blit, invalidate, images };
static struct b2l_mtl_device dev = { .pipe = &pipe };
#define N 6
static struct pipe_resource res[N]; static struct b2l_mtl_texture tex[N];
static uint32_t seed = 7; static uint32_t rnd(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 11) % n; }
static void make(unsigned i, uint32_t metal, bool packed)
{ res[i] = (struct pipe_resource){ .width0 = SIDE, .height0 = SIDE }; tex[i] = (struct b2l_mtl_texture){ .dev = &dev, .res = &res[i], .packed = packed, .desc = { metal } };
  tex[i].format = packed ? red_first(pixel_format(metal)) : pixel_format(metal); res[i].format = tex[i].format; }
/* every byte of the texture as Metal has it, and every colour as a shader reads it */
static bool right(const struct b2l_mtl_texture *t)
{ for (unsigned p = 0; p < SIDE * SIDE; p++) { uint8_t a[4], b[4]; look(t->res->pixels + 4 * p, t->format, a); look(t->metal + 4 * p, pixel_format(t->desc.pixel_format), b); if (memcmp(a, b, 4) != 0) return false; }
  return true; }
#define MUST(x) do { if (!(x)) { printf("WRONG at line %d\n", __LINE__); return 1; } } while (0)
int main(void)
{
	static uint8_t up[SIDE * 8 * SIDE], down[SIDE * 8 * SIDE];
	/* who is taken */
	MUST(b2l_packed_wanted(80, 5, 2, 2, 1179, 2556, 1, 0) && b2l_packed_wanted(81, 4, 2, 2, 472, 120, 1, 1) && b2l_packed_wanted(80, 0x14005, 2, 2, 200, 200, 1, 0));
	MUST(!b2l_packed_wanted(70, 5, 2, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(115, 5, 2, 2, 1179, 2556, 1, 0));
	MUST(!b2l_packed_wanted(80, 7, 2, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(80, 0x15, 2, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(80, 0, 2, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(80, 1, 2, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(80, 0x25, 2, 2, 1179, 2556, 1, 0));
	MUST(!b2l_packed_wanted(80, 5, 0, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(80, 5, 1, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(80, 5, 3, 2, 1179, 2556, 1, 0) && !b2l_packed_wanted(80, 5, 2, 3, 1179, 2556, 1, 0));
	MUST(!b2l_packed_wanted(80, 5, 2, 2, 1179, 2556, 6, 0) && !b2l_packed_wanted(80, 5, 2, 4, 1179, 2556, 1, 4) && !b2l_packed_wanted(80, 5, 2, 2, 1179, 2556, 1, 4) && !b2l_packed_wanted(80, 5, 2, 2, 1179, 16, 1, 0) && !b2l_packed_wanted(80, 5, 2, 2, 100, 100, 1, 0));
	/* a long life of six textures */
	make(0, 80, true); make(1, 80, true); make(2, 80, false); make(3, 81, true); make(4, 81, false); make(5, 70, false);
	unsigned drawn = 0, carried = 0;
	for (unsigned turn = 0; turn < 20000; turn++) {
		struct b2l_mtl_texture *t = &tex[rnd(N)], *o = &tex[rnd(N)]; struct pipe_box b = { 0 };
		b.width = 1 + (int)rnd(SIDE); b.height = 1 + (int)rnd(SIDE); b.depth = 1; b.x = (int)rnd(SIDE - (uint32_t)b.width + 1); b.y = (int)rnd(SIDE - (uint32_t)b.height + 1);
		const uint64_t row = 4 * (uint64_t)b.width + 4 * rnd(3); on = rnd(4) != 0;
		switch (rnd(4)) {
		case 0:                 /* the caller's bytes in, with gaps between the rows */
			for (size_t i = 0; i < row * (size_t)b.height; i++) up[i] = (uint8_t)rnd(256);
			texture_put_locked(t, &b, 0, up, row, row * (uint64_t)b.height);
			for (int y = 0; y < b.height; y++) memcpy(t->metal + 4 * ((b.y + y) * SIDE + b.x), up + (size_t)y * row, 4 * (size_t)b.width);
			break;
		case 1:                 /* and out */
			memset(down, 0xee, sizeof(down)); texture_read_locked(t, &b, 0, down, row, 0);
			for (int y = 0; y < b.height; y++) { MUST(memcmp(down + (size_t)y * row, t->metal + 4 * ((b.y + y) * SIDE + b.x), 4 * (size_t)b.width) == 0); for (uint64_t g = 4 * (uint64_t)b.width; g < row; g++) MUST(down[(size_t)y * row + g] == 0xee); }
			break;
		case 2: {               /* from texture to texture: bytes, whatever the two are called */
			const unsigned x = rnd(SIDE - (uint32_t)b.width + 1), y0 = rnd(SIDE - (uint32_t)b.height + 1); static uint8_t was[SIDE * SIDE * 4]; memcpy(was, t->metal, sizeof(was));
			const bool did = copy_drawn(&dev, t, 0, &b, o, 0, x, y0, 0);
			if (!did) { MUST(t == o || (!on && !t->packed && !o->packed)); carried++; if (t == o) break;
				for (int y = 0; y < b.height; y++) memcpy(o->res->pixels + 4 * ((y0 + (unsigned)y) * SIDE + x), t->res->pixels + 4 * ((b.y + y) * SIDE + b.x), 4 * (size_t)b.width); }
			else drawn++;
			for (int y = 0; y < b.height; y++) memcpy(o->metal + 4 * ((y0 + (unsigned)y) * SIDE + x), was + 4 * ((b.y + y) * SIDE + b.x), 4 * (size_t)b.width);
			break; }
		default: {              /* a pass draws a colour: what a shader wrote is what a shader reads */
			const uint8_t c[4] = { (uint8_t)rnd(256), (uint8_t)rnd(256), (uint8_t)rnd(256), (uint8_t)rnd(256) };
			for (int y = b.y; y < b.y + b.height; y++) for (int x = b.x; x < b.x + b.width; x++) { leave(t->res->pixels + 4 * (y * SIDE + x), t->format, c); leave(t->metal + 4 * (y * SIDE + x), pixel_format(t->desc.pixel_format), c); }
			break; }
		}
		MUST(right(t) && right(o));
	}
	MUST(drawn > 3000 && carried > 500 && dev.pending);
	/* a view of a packed one in each format of its size: Metal's bytes read in that format */
	for (uint32_t f = 70; f <= 81; f += f == 71 ? 9 : 1) { const enum pipe_format v = red_first(pixel_format(f)); MUST(v != PIPE_FORMAT_NONE);
		for (unsigned p = 0; p < SIDE * SIDE; p++) { uint8_t a[4], b[4]; look(res[0].pixels + 4 * p, v, a); look(tex[0].metal + 4 * p, pixel_format(f), b); MUST(memcmp(a, b, 4) == 0); } }
	MUST(red_first(PIPE_FORMAT_R16_UINT) == PIPE_FORMAT_NONE && red_first(PIPE_FORMAT_R8_UNORM) == PIPE_FORMAT_NONE);
	/* what is not a drawing */
	on = true; struct pipe_box all = { 0, 0, 0, SIDE, SIDE, 1 };
	MUST(copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 0, 0, 0)); on = false; MUST(!copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 0, 0, 0)); on = true;
	MUST(!copy_drawn(&dev, &tex[2], 0, &all, &tex[2], 0, 0, 0, 0) && !copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 1, 0, 0) && !copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 0, 1, 0) && !copy_drawn(&dev, &tex[2], 1, &all, &tex[4], 0, 0, 0, 0) && !copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 1, 0, 0, 0));
	tex[4].desc.pixel_format = 10; MUST(!copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 0, 0, 0)); tex[4].desc.pixel_format = 23; tex[2].desc.pixel_format = 23; MUST(!copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 0, 0, 0));
	tex[2].desc.pixel_format = tex[4].desc.pixel_format = 80; res[4].nr_samples = 4; MUST(!copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 0, 0, 0)); res[4].nr_samples = 0; res[2].target = PIPE_TEXTURE_3D; MUST(!copy_drawn(&dev, &tex[2], 0, &all, &tex[4], 0, 0, 0, 0)); res[2].target = PIPE_TEXTURE_2D;
	/* a pass that reads what it draws into */
	static struct b2l_mtl_cmdbuf cb; struct op *begin = cmdbuf_push(&cb, OP_PASS_BEGIN); begin->u.pass.color[0].texture = &tex[0]; begin->u.pass.color[1].texture = &tex[2]; cb.pass_open = cb.ops.count;
	cmdbuf_set_texture(&cb, 1, 0, &tex[1]); cmdbuf_set_texture(&cb, 1, 0, NULL); cmdbuf_set_texture(&cb, 1, 0, &tex[2]); MUST(!begin->reads_own);
	struct b2l_mtl_texture view = tex[0]; cmdbuf_set_texture(&cb, 1, 0, &view); MUST(begin->reads_own); cmdbuf_set_texture(&cb, 1, 1, &tex[1]); MUST(begin->reads_own);
	cb.pass_open = 0; begin->reads_own = false; cmdbuf_set_texture(&cb, 1, 0, &tex[0]); MUST(!begin->reads_own);
	pass_unpack(&dev, &begin->u.pass); MUST(taken == &res[0] && taken_out == 1 && let_go == 1 && packs_undone == 1);
	/* what is kept */
	struct b2l_mtl_pass_desc p; memset(&p, 0, sizeof(p));
	p.color[0] = (struct b2l_mtl_attachment){ &tex[0], 1 }; p.color[1] = (struct b2l_mtl_attachment){ &tex[1], 0 }; p.color[2] = (struct b2l_mtl_attachment){ &tex[2], 2 }; p.color[3] = (struct b2l_mtl_attachment){ &tex[3], 4 };
	p.depth = (struct b2l_mtl_attachment){ &tex[4], 0 }; p.stencil = (struct b2l_mtl_attachment){ &tex[4], 0 };
	exec_discard(&dev, &p); MUST(ndropped == 2 && dropped[0] == &res[1] && dropped[1] == &res[4] && targets_dropped == 2);
	ndropped = 0; p.stencil.store = 1; exec_discard(&dev, &p); MUST(ndropped == 1 && dropped[0] == &res[1]);
	ndropped = 0; p.depth.texture = NULL; p.stencil.store = 0; exec_discard(&dev, &p); MUST(ndropped == 2 && dropped[1] == &res[4]);
	ndropped = 0; p.stencil.texture = NULL; tex[1].surface = &one; exec_discard(&dev, &p); MUST(ndropped == 0); tex[1].surface = NULL; tex[1].linear_buffer = &one; exec_discard(&dev, &p); MUST(ndropped == 0); tex[1].linear_buffer = NULL;
	view = tex[1]; p.color[4] = (struct b2l_mtl_attachment){ &view, 1 }; exec_discard(&dev, &p); MUST(ndropped == 0);
	puts("PASS: packed targets keep Metal's bytes");
	return 0;
}
'''


def run(parts, header, name):
    with tempfile.TemporaryDirectory() as d:
        place = Path(d)
        (place / 'b2l_packed.h').write_text(header, encoding='utf-8')
        (place / 't.c').write_text(SRC.replace('@PARTS@', parts), encoding='utf-8')
        subprocess.run(['clang', '-std=gnu11', '-O1', *(['-Wall', '-Wextra', '-Werror', '-Wno-unused-function'] if name is None else ['-w']), '-I', d, str(place / 't.c'), '-o', str(place / 't')], check=True)
        out = subprocess.run([str(place / 't')], capture_output=True, text=True)
        if name is None:
            print(out.stdout.strip())
            assert out.returncode == 0, out.stdout + out.stderr
        else:
            assert out.returncode != 0, 'not told: ' + name


run(PARTS, HEADER, None)
BROKEN = [
    ('if (t->packed) {                                /* round 166 (b2l_packed.h) */', 'if (0) {'),
    ('\t\t\tif (t->packed) {\n\t\t\t\tb2l_packed_turn(', '\t\t\tif (0) {\n\t\t\t\tb2l_packed_turn('),
    ('blit.src.format = from->packed ? red_first(bytes) : bytes;', 'blit.src.format = bytes;'),
    ('blit.dst.format = to->packed ? red_first(bytes) : bytes;', 'blit.dst.format = bytes;'),
    ('util_format_linear(pixel_format(from->desc.pixel_format))', 'pixel_format(from->desc.pixel_format)'),
    ('from->res == to->res ||', ''), ('(!from->packed && !to->packed && !packs_on())', 'false'),
    ('x + (unsigned)box->width > u_minify(to->res->width0, to_level) ||', ''),
    ('begin->reads_own = begin->reads_own || pass_draws_into(&begin->u.pass, texture);', 'begin->reads_own = pass_draws_into(&begin->u.pass, texture);'),
    ('t == NULL || !t->packed', 't == NULL'), ('(all[i]->store != 0 || all[i]->texture->surface != NULL ||', '(all[i]->store != 0 || false ||'),
    ('const struct b2l_mtl_attachment *all[B2L_MTL_MAX_COLORS + 2] = { &pass->depth, &pass->stencil };', 'static const struct b2l_mtl_attachment none; const struct b2l_mtl_attachment *all[B2L_MTL_MAX_COLORS + 2] = { &none, &none };'),
]
for old, new in BROKEN:
    assert PARTS.count(old) == 1, (PARTS.count(old), old)
    run(PARTS.replace(old, new), HEADER, old)
for old, new in [('storage == 2', 'storage != 0'), ('(usage & ~B2L_PACKED_USAGE) == 0 &&', ''), ('row[4 * i + 2] = first;', 'row[4 * i + 2] = row[4 * i]; (void)first;'), ('levels <= 1 &&', ''),
                 ('+ z * image + y * row', '+ y * packed')]:
    assert HEADER.count(old) == 1, old
    run(PARTS, HEADER.replace(old, new), old)
print(f'PASS: and {len(BROKEN) + 5} broken ones are told')
sys.exit(0)
