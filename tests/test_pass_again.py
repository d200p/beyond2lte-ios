#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: a pass that takes up a target again is one with the last (scripts/mesa/b2l-target/b2l_mtl.c).

The layer's own pass_surface and exec_pass_begin run here against a small Panfrost: batches kept by their
framebuffer (the surfaces' addresses, as util_framebuffer_state_equal compares them), who draws a texture by its
resource, who reads one by its memory, the current batch first at a flush. Checked:

- Core Animation's pattern (the panel, a layer of its own, the panel again) runs in fewer job chains;
- three thousand random command buffers leave in every texture what drawing pass by pass, in order, leaves there;
- with an IOSurface in a command buffer as two textures nothing is different from before;
- a pass that clears starts anew: a clear after draws would be a draw;
- a pass that reads the texture it draws into finds what the passes before it left there, not what their batch began with;
- the first 1200 command buffers of a process, iOS's start among them, are as before;
- b2l_gpu_again=0 is every pass by itself, as before.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
MTL = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
PASSES = MTL[MTL.index('/*\n * Round 144: a pass taken up again.'):
             MTL.index('/*\n * Round 122 (boot 121): the end of a pass that draws with several samples.')]
SRC = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define B2L_MTL_MAX_COLORS 8
#define PIPE_CLEAR_DEPTH 1u
#define PIPE_CLEAR_STENCIL 2u
#define PIPE_CLEAR_COLOR0 4u
enum { B2L_MTL_VERTEX, B2L_MTL_FRAGMENT };
/* util/u_dynarray.h, as much as is used */
struct util_dynarray { char *data; unsigned size, capacity; };
static void *grown(struct util_dynarray *a, unsigned bytes)
{
	if (a->size + bytes > a->capacity) { a->capacity = 2 * a->capacity + bytes + 64; a->data = realloc(a->data, a->capacity); assert(a->data != NULL); }
	a->size += bytes;
	return a->data + a->size - bytes;
}
#define util_dynarray_append(a, type, v) do { type value_ = (v); memcpy(grown((a), sizeof(type)), &value_, sizeof(type)); } while (0)
#define util_dynarray_num_elements(a, type) ((a)->size / (unsigned)sizeof(type))
#define util_dynarray_element(a, type, i) ((type *)(void *)(a)->data + (i))
#define util_dynarray_foreach(a, type, e) \
	for (type *e = (type *)(void *)(a)->data; (char *)e < (a)->data + (a)->size; e++)
#define u_minify(v, l) MAX2((v) >> (l), 1u)
enum pipe_format { FORMAT_A = 1, FORMAT_B };
union pipe_color_union { float f[4]; int i[4]; unsigned ui[4]; };
struct pipe_resource { unsigned width0, height0, last_level, nr_samples, memory, number; };
struct pipe_surface { struct pipe_resource *texture; enum pipe_format format; struct { struct { unsigned level, first_layer, last_layer; } tex; } u; };
struct pipe_framebuffer_state { uint16_t width, height, layers; uint8_t samples, nr_cbufs; struct pipe_surface *cbufs[8], *zsbuf; };
struct pipe_context {
	struct pipe_surface *(*create_surface)(struct pipe_context *, struct pipe_resource *, const struct pipe_surface *);
	void (*set_framebuffer_state)(struct pipe_context *, const struct pipe_framebuffer_state *);
	void (*clear)(struct pipe_context *, unsigned, const void *, const union pipe_color_union *, double, unsigned);
};
typedef struct surface { uint32_t id; } *IOSurfaceRef;
static uint32_t IOSurfaceGetID(IOSurfaceRef s) { return s->id; }
struct b2l_mtl_texture { struct pipe_resource *res; IOSurfaceRef surface; enum pipe_format format; bool stencil8; };
struct b2l_mtl_attachment { struct b2l_mtl_texture *texture; uint32_t level, slice, depth_plane, load, store; double clear[4]; uint32_t clear_stencil; struct b2l_mtl_texture *resolve; };
struct b2l_mtl_pass_desc { struct b2l_mtl_attachment color[B2L_MTL_MAX_COLORS], depth, stencil; uint32_t width, height; };
struct b2l_mtl_render_pipeline { struct { unsigned nargs; } bind[2]; };
enum op_kind { OP_PASS_BEGIN, OP_PASS_END, OP_SET_TEXTURE, OP_GENERATE_MIPMAPS, OP_COPY_TEXTURE, OP_BUFFER_TO_TEXTURE, OP_TEXTURE_TO_BUFFER, OP_SET_PIPELINE, OP_DRAW };
struct op { enum op_kind kind; union { struct b2l_mtl_pass_desc *pass; struct { struct b2l_mtl_texture *texture; } resource, buffer_texture;
	struct { struct b2l_mtl_texture *from, *to; } copy_texture; struct b2l_mtl_render_pipeline *pipeline; } u; };
struct b2l_mtl_device { struct pipe_context *pipe; uint64_t serial; bool pending; };
static bool ahead;
static bool b2l_drm_ahead(void) { return ahead; }
struct b2l_mtl_cmdbuf { struct b2l_mtl_device *dev; struct util_dynarray ops, surfaces; int once; bool executed; };
struct encoder_state { unsigned width; };
static unsigned texture_level(const struct b2l_mtl_texture *t, uint32_t level) { (void)t; return level; }
static unsigned texture_layer(const struct b2l_mtl_texture *t, uint32_t slice, uint32_t plane) { (void)t; (void)plane; return slice; }
static bool util_format_is_pure_sint(enum pipe_format f) { (void)f; return false; }
static bool util_format_is_pure_uint(enum pipe_format f) { (void)f; return false; }
static void shadow_drawn(struct b2l_mtl_device *dev, struct pipe_resource *r) { (void)dev; (void)r; }
static void plane_drawn(struct b2l_mtl_device *dev, const struct b2l_mtl_texture *t) { (void)dev; assert(t != NULL); }
static void encoder_reset(struct encoder_state *st, unsigned w, unsigned h, unsigned s) { (void)h; (void)s; st->width = w; }
static void say(char *why, size_t size, const char *format, ...) { (void)why; (void)size; (void)format; abort(); }
static const char *boot_args = "";
int sysctlbyname(const char *name, void *old, size_t *old_size, void *new_value, size_t new_size)
{
	(void)new_value; (void)new_size;
	assert(strcmp(name, "kern.bootargs") == 0 && strlen(boot_args) + 1 <= *old_size);
	*old_size = strlen(boot_args) + 1;
	memcpy(old, boot_args, *old_size);
	return 0;
}
''' + PASSES + r'''
/* ---- a small Panfrost ---- */
#define MEMORIES 12
static uint64_t memory[MEMORIES];               /* what each texture's memory holds, all that was drawn there in one number */
struct work { uint64_t what; int reads; bool clear; };          /* reads: a memory, -1 none */
struct batch { unsigned seqnum; struct pipe_framebuffer_state key; struct work work[600]; unsigned works, draws; bool uses[MEMORIES]; };
static struct batch slots[32], *current;
static struct pipe_framebuffer_state bound;
static struct batch *writer[2 * MEMORIES];      /* by the resource's number */
static unsigned seqnum, chains;
static uint64_t mix(uint64_t a, uint64_t b) { a = (a ^ b) * 0x9e3779b97f4a7c15ull; return a ^ a >> 29; }
static struct pipe_resource *target(const struct pipe_framebuffer_state *fb) { return fb->cbufs[0] != NULL ? fb->cbufs[0]->texture : fb->zsbuf->texture; }
static void submit_batch(struct batch *b)
{
	const unsigned to = target(&b->key)->memory;
	const uint64_t found = memory[to];      /* what a read of the target itself sees: the tiles are written at the end */
	for (unsigned i = 0; i < b->works; i++) {
		const int reads = b->work[i].reads;
		memory[to] = b->work[i].clear ? b->work[i].what : mix(memory[to], mix(b->work[i].what, reads < 0 ? 1 : reads == (int)to ? found : memory[reads]));
	}
	if (b->works != 0) chains += 2;         /* the tiler's and the fragments' */
	for (unsigned i = 0; i < ARRAY_SIZE(writer); i++) if (writer[i] == b) writer[i] = NULL;
	if (current == b) current = NULL;
	memset(b, 0, sizeof(*b));
}
static void access_of(struct batch *b, const struct pipe_resource *r, bool writes)
{
	b->uses[r->memory] = true;
	struct batch *w = writer[r->number];
	if (w != NULL && w != b) submit_batch(w);
	if (writes) {
		writer[r->number] = b;
		for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) if (&slots[i] != b && slots[i].seqnum != 0 && slots[i].uses[r->memory]) submit_batch(&slots[i]);
	}
}
static bool same_framebuffer(const struct pipe_framebuffer_state *a, const struct pipe_framebuffer_state *b)
{
	return a->width == b->width && a->height == b->height && a->samples == b->samples && a->nr_cbufs == b->nr_cbufs &&
	    memcmp(a->cbufs, b->cbufs, sizeof(a->cbufs)) == 0 && a->zsbuf == b->zsbuf;
}
static struct batch *batch_of(void)
{
	if (current != NULL) return current;
	struct batch *b = NULL;
	for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) {
		if (slots[i].seqnum != 0 && same_framebuffer(&slots[i].key, &bound)) { slots[i].seqnum = ++seqnum; return current = &slots[i]; }
		if (b == NULL || b->seqnum > slots[i].seqnum) b = &slots[i];
	}
	if (b->seqnum != 0) submit_batch(b);
	b->seqnum = ++seqnum;
	b->key = bound;
	for (unsigned i = 0; i < bound.nr_cbufs; i++) if (bound.cbufs[i] != NULL) access_of(b, bound.cbufs[i]->texture, true);
	if (bound.zsbuf != NULL) access_of(b, bound.zsbuf->texture, true);
	return current = b;
}
static void add(struct batch *b, uint64_t what, int reads, bool clear)
{
	assert(b->works < ARRAY_SIZE(b->work));
	b->work[b->works].what = what;
	b->work[b->works].reads = reads;
	b->work[b->works++].clear = clear;
}
static struct pipe_surface *create_surface(struct pipe_context *p, struct pipe_resource *r, const struct pipe_surface *templ)
{
	(void)p;
	struct pipe_surface *s = malloc(sizeof(*s));
	assert(s != NULL);
	*s = *templ;
	s->texture = r;
	return s;
}
static void set_framebuffer_state(struct pipe_context *p, const struct pipe_framebuffer_state *fb) { (void)p; bound = *fb; current = NULL; }
static void clear(struct pipe_context *p, unsigned buffers, const void *scissor, const union pipe_color_union *color, double depth, unsigned stencil)
{
	(void)p; (void)scissor; (void)depth; (void)stencil;
	struct batch *b = batch_of();
	assert(b->draws == 0);                  /* or Panfrost clears by drawing over the whole target */
	add(b, mix((uint64_t)(color->f[0] * 1000), buffers), -1, true);
}
static void draw(uint64_t what, const struct pipe_resource *reads)
{
	struct batch *b = batch_of();
	if (reads != NULL) access_of(b, reads, false);
	add(b, what, reads != NULL ? (int)reads->memory : -1, false);
	b->draws++;
}
static void flush(void)
{
	submit_batch(batch_of());
	for (unsigned i = 0; i < ARRAY_SIZE(slots); i++) if (slots[i].seqnum != 0) submit_batch(&slots[i]);
}

/* ---- command buffers ---- */
static struct pipe_context pipe_ = { create_surface, set_framebuffer_state, clear };
static struct b2l_mtl_device device = { &pipe_, 1201, false };
static struct pipe_resource resources[2 * MEMORIES];
static struct surface surfaces[MEMORIES];
static struct b2l_mtl_texture textures[2 * MEMORIES];           /* the second half: other textures over the same memory */
struct step { unsigned to, from; uint32_t load; unsigned draws; bool samples; double colour; };
static uint32_t dice = 1;
static uint32_t roll(uint32_t n) { dice = dice * 1103515245u + 12345u; return (dice >> 16) % n; }

static unsigned run(const struct step *step, unsigned steps, uint64_t out[MEMORIES])
{
	struct b2l_mtl_cmdbuf cb;
	struct encoder_state st;
	char why[80] = "";
	struct b2l_mtl_pass_desc *passes = calloc(steps + 1, sizeof(*passes));
	memset(&cb, 0, sizeof(cb));
	cb.dev = &device;
	chains = 0;
	for (unsigned i = 0; i < MEMORIES; i++) memory[i] = 1000 + i;
	for (unsigned i = 0; i < steps; i++) {
		struct op op;
		memset(&op, 0, sizeof(op));
		op.kind = OP_PASS_BEGIN;
		op.u.pass = &passes[i];
		op.u.pass->color[0].texture = &textures[step[i].to];
		op.u.pass->color[0].load = step[i].load;
		op.u.pass->color[0].clear[0] = step[i].colour;
		util_dynarray_append(&cb.ops, struct op, op);
		if (step[i].samples) {
			memset(&op, 0, sizeof(op));
			op.kind = OP_SET_TEXTURE;
			op.u.resource.texture = &textures[step[i].from];
			util_dynarray_append(&cb.ops, struct op, op);
		}
		memset(&op, 0, sizeof(op));
		op.kind = OP_PASS_END;
		util_dynarray_append(&cb.ops, struct op, op);
	}
	unsigned i = 0;
	util_dynarray_foreach(&cb.ops, struct op, op) {
		if (op->kind != OP_PASS_BEGIN) continue;
		exec_pass_begin(&cb, &st, op->u.pass, why, sizeof(why));
		assert(st.width == 1179);
		for (unsigned d = 0; d < step[i].draws; d++) draw(100 * i + d, step[i].samples ? textures[step[i].from].res : NULL);
		i++;
	}
	flush();
	memcpy(out, memory, sizeof(memory));
	util_dynarray_foreach(&cb.surfaces, struct pipe_surface *, s) free(*s);
	free(cb.surfaces.data);
	free(cb.ops.data);
	free(passes);
	return chains;
}
/* What Metal says the textures hold: pass after pass. */
static void in_order(const struct step *step, unsigned steps, uint64_t out[MEMORIES])
{
	for (unsigned i = 0; i < MEMORIES; i++) out[i] = 1000 + i;
	for (unsigned i = 0; i < steps; i++) {
		const unsigned to = textures[step[i].to].res->memory, from = textures[step[i].from].res->memory;
		const uint64_t found = out[to];
		if (step[i].load != 1) out[to] = mix((uint64_t)((float)(step[i].load == 2 ? step[i].colour : 0) * 1000), PIPE_CLEAR_COLOR0);
		for (unsigned d = 0; d < step[i].draws; d++)
			out[to] = mix(out[to], mix(100 * i + d, !step[i].samples ? 1 : from == to ? found : out[from]));
	}
}

int main(int argc, char **argv)
{
	(void)argv;
	const bool off = argc > 1;
	boot_args = off ? "-v b2l_gpu_again=0 b2l_x=1" : "-v b2l_gpu_again=01 xb2l_gpu_again=0";
	for (unsigned i = 0; i < 2 * MEMORIES; i++) {
		resources[i].width0 = 1179; resources[i].height0 = 2556; resources[i].memory = i % MEMORIES; resources[i].number = i;
		surfaces[i % MEMORIES].id = 50 + i % MEMORIES;
		textures[i].res = &resources[i];
		textures[i].format = FORMAT_A;
		textures[i].surface = i % MEMORIES < 6 || i >= MEMORIES ? &surfaces[i % MEMORIES] : NULL;
	}
	uint64_t got[MEMORIES], want[MEMORIES];
	/* The panel, then three times a layer of its own and the panel again with it. */
	const struct step scene[] = { { 0, 0, 0, 5, false, 0 }, { 7, 1, 2, 3, true, 0.5 }, { 0, 7, 1, 2, true, 0 }, { 8, 2, 2, 3, true, 0.25 },
	    { 0, 8, 1, 2, true, 0 }, { 9, 3, 2, 1, true, 0 }, { 0, 9, 1, 4, true, 0 } };
	unsigned n = run(scene, 7, got);
	in_order(scene, 7, want);
	assert(memcmp(got, want, sizeof(want)) == 0);
	printf("the panel taken up three times: %u job chains (14 with every pass by itself)\n", n);
	assert(n == (off ? 14u : 8u) && passes_run == 7 && passes_again == (off ? 0u : 3u));
	/* The same layer's texture used again: what is drawn with it has to be drawn before it is cleared. */
	const struct step reused[] = { { 0, 0, 0, 5, false, 0 }, { 7, 1, 2, 3, true, 0.5 }, { 0, 7, 1, 2, true, 0 }, { 7, 2, 2, 3, true, 0.25 },
	    { 0, 7, 1, 2, true, 0 } };
	n = run(reused, 5, got);
	in_order(reused, 5, want);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (off ? 10u : 8u));
	/* The third pass of the panel reads the panel: what the first two drew has to be in it by then. */
	const struct step itself[] = { { 0, 0, 0, 5, false, 0 }, { 7, 1, 2, 3, true, 0.5 }, { 0, 7, 1, 2, true, 0 }, { 0, 0, 1, 2, true, 0 } };
	n = run(itself, 4, got);
	in_order(itself, 4, want);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == 8);
	/* iOS's start: nothing is taken up again, and the 1201st command buffer is the first that may. */
	const unsigned started = passes_again;
	device.serial = 1200;
	assert(run(scene, 7, got) == 14 && passes_again == started);
	/* (round 151: but from the first on when the kernel says that this build has got through its trials) */
	device.serial = 3;
	ahead = true;
	assert(run(scene, 7, got) == (off ? 14u : 8u) && (off || passes_again > started));
	ahead = false;
	device.serial = 1201;
	unsigned long before = 0, now = 0;
	for (unsigned round = 0; round < 3000; round++) {
		struct step step[24];
		const unsigned steps = 1 + roll(24), used = 2 + roll(MEMORIES - 2);
		const bool reads_itself = roll(4) == 0; /* a pass of this command buffer may read what it draws into */
		for (unsigned i = 0; i < steps; i++) {
			step[i].to = roll(2) ? 0 : roll(used);
			do step[i].from = roll(used); while (step[i].from == step[i].to && !reads_itself);
			step[i].load = roll(4) == 0 ? 0 : roll(3) == 0 ? 2 : 1;
			step[i].draws = roll(6);
			step[i].samples = roll(4) != 0;
			step[i].colour = roll(4) / 4.0;
		}
		now += run(step, steps, got);
		in_order(step, steps, want);
		assert(memcmp(got, want, sizeof(want)) == 0);
		before += 2 * steps;
	}
	printf("random: %lu job chains, at most %lu before\n", now, before);
	/* A surface in the command buffer as two textures: every pass by itself, as it was. */
	const unsigned again = passes_again;
	const struct step twice[] = { { 0, 0, 0, 5, false, 0 }, { 7, MEMORIES, 2, 3, true, 0.5 }, { 0, 7, 1, 2, true, 0 } };
	n = run(twice, 3, got);
	in_order(twice, 3, want);
	assert(n == 6 && passes_again == again && memcmp(got, want, sizeof(want)) == 0);
	return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-again-') as d:
    c, exe = Path(d) / 'again.c', Path(d) / 'again'
    c.write_text(SRC)
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-function', str(c), '-o', str(exe)], check=True)
    for args in ([], ['off']):
        print(subprocess.run([str(exe)] + args, check=True, capture_output=True, text=True).stdout, end='')
assert '#define PASS_AGAIN_AFTER        1200u' in MTL and 'if (++count < 600) {' in MTL     # the first two summaries are without it
for wanted in ('fb.cbufs[i] = pass_surface(cb, a, keeps);', 'fb.zsbuf = pass_surface(cb, zs, keeps);'):
    assert wanted in MTL, wanted
print('passes taken up again: ok')
