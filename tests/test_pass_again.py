#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: a pass that takes up a target again is one with the last (scripts/mesa/b2l-target/b2l_mtl.c).
Round 179: and so it is when the layer between had the texture of the one before (scripts/mesa/b2l-drm/patch_pan_fresh.py).

The layer's own pass_surface and exec_pass_begin and the patch's functions run here against a small Panfrost: batches kept by
their framebuffer (the surfaces' addresses, as util_framebuffer_state_equal compares them), who draws a texture by its
resource, who reads one by its memory, where a target lies looked up when its batch goes, the current batch first at a flush. Checked:

- Core Animation's pattern (the panel, a layer of its own, the panel again) runs in fewer job chains;
- three thousand random command buffers leave in every texture what drawing pass by pass, in order, leaves there;
- with an IOSurface that is drawn into in a command buffer as two textures nothing is different from before; as two that are only
  read, or with sixty others, it is no reason any more;
- a texture drawn anew while the panel's open pass reads it does not end that pass: it has new memory, never more than 24 MB in a command
  buffer, never when it is a surface or when a pass still draws into it. When the pass clears a part of it only, in the process that
  shows the pictures alone: what is beside the part is nobody's there, and has to stay everywhere else;
- a pass that clears starts anew: a clear after draws would be a draw;
- a pass that reads the texture it draws into finds what the passes before it left there, not what their batch began with;
- the first 1200 command buffers of a process, iOS's start among them, are as before;
- b2l_gpu_again=0 is every pass by itself, as before round 144; =1 is round 144; b2l_gpu_fresh=0 leaves the memory alone;
- versions of it with one of these looks left out draw something else, or do not do what they are for.
"""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
MTL = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
PASSES = MTL[MTL.index('/*\n * Round 144: a pass taken up again.'):
             MTL.index('/*\n * Round 122 (boot 121): the end of a pass that draws with several samples.')]
sys.path.insert(0, str(ROOT / 'scripts/mesa/b2l-drm'))
import patch_pan_fresh                                          # noqa: E402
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
enum { PIPE_TEXTURE_2D, PAN_BIND_SHARED_MASK = 8, PAN_BO_SHARED = 2, PAN_MAX_BATCHES = 32 };
struct pipe_resource { unsigned width0, height0, last_level, nr_samples, number, target, array_size, bind, format; struct pipe_resource *next; };
struct pipe_surface { struct pipe_resource *texture; enum pipe_format format; struct { struct { unsigned level, first_layer, last_layer; } tex; } u; };
struct pipe_framebuffer_state { uint16_t width, height, layers; uint8_t samples, nr_cbufs; struct pipe_surface *cbufs[8], *zsbuf; };
struct pipe_context {
	struct pipe_surface *(*create_surface)(struct pipe_context *, struct pipe_resource *, const struct pipe_surface *);
	void (*set_framebuffer_state)(struct pipe_context *, const struct pipe_framebuffer_state *);
	void (*clear)(struct pipe_context *, unsigned, const void *, const union pipe_color_union *, double, unsigned);
	void *screen;
};
size_t b2l_panfrost_fresh(struct pipe_context *pipe, struct pipe_resource *res, size_t most);
bool b2l_panfrost_goes_on(struct pipe_context *pipe);
typedef struct surface { uint32_t id; } *IOSurfaceRef;
static uint32_t IOSurfaceGetID(IOSurfaceRef s) { return s->id; }
struct b2l_mtl_texture { struct pipe_resource *res; IOSurfaceRef surface; enum pipe_format format; bool stencil8; void *linear_buffer, *turn_into, *turn_root; };
struct b2l_mtl_attachment { struct b2l_mtl_texture *texture; uint32_t level, slice, depth_plane, load, store; double clear[4]; uint32_t clear_stencil; struct b2l_mtl_texture *resolve; };
struct b2l_mtl_pass_desc { struct b2l_mtl_attachment color[B2L_MTL_MAX_COLORS], depth, stencil; uint32_t width, height; };
struct b2l_mtl_render_pipeline { struct { unsigned nargs; } bind[2]; };
enum op_kind { OP_PASS_BEGIN, OP_PASS_END, OP_SET_TEXTURE, OP_GENERATE_MIPMAPS, OP_COPY_TEXTURE, OP_BUFFER_TO_TEXTURE, OP_TEXTURE_TO_BUFFER, OP_SET_PIPELINE, OP_DRAW };
struct op { enum op_kind kind; union { struct b2l_mtl_pass_desc *pass; struct { struct b2l_mtl_texture *texture; } resource, buffer_texture;
	struct { struct b2l_mtl_texture *from, *to; } copy_texture; struct b2l_mtl_render_pipeline *pipeline; } u; };
struct b2l_mtl_device { struct pipe_context *pipe; uint64_t serial; bool pending; };
static bool ahead;
static bool b2l_drm_ahead(void) { return ahead; }
struct b2l_mtl_cmdbuf { struct b2l_mtl_device *dev; struct util_dynarray ops, surfaces; int once; size_t fresh; bool executed; };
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
#define MEMORIES 12                             /* the textures; the memories are more: 24, and what b2l_panfrost_fresh asks for */
#define PLACES 400
#define LABELS 60
static uint64_t memory[PLACES];                 /* what each memory holds, all that was drawn there in one number */
struct work { uint64_t what; int reads; bool clear; };          /* reads: a memory, -1 none */
struct panfrost_bo { struct { uint64_t gpu; } ptr; unsigned memory; int references; size_t size; uint32_t flags; const char *label; };
struct panfrost_resource { struct pipe_resource base; struct panfrost_bo *bo; struct panfrost_resource *separate_stencil, *shadow_image;
	struct { struct { uint64_t modifier; } layout; struct { uint64_t base; } data; } image; struct { bool crc; uint32_t data[1]; } valid; };
struct panfrost_batch { unsigned seqnum; struct pipe_framebuffer_state key; struct work work[600]; unsigned works, draw_count; bool uses[PLACES]; };
#define batch panfrost_batch
struct panfrost_context { struct pipe_context base; struct { struct batch slots[PAN_MAX_BATCHES]; } batches; struct pipe_framebuffer_state pipe_framebuffer; };
static struct panfrost_context context;
#define pan_context(p) ((struct panfrost_context *)(void *)(p))
#define pan_resource(r) ((struct panfrost_resource *)(void *)(r))
#define pan_device(s) (s)
#define BITSET_ZERO(x) memset((x), 0, sizeof(x))
static bool same_framebuffer(const struct pipe_framebuffer_state *a, const struct pipe_framebuffer_state *b);
#define util_framebuffer_state_equal same_framebuffer
#define util_format_is_depth_or_stencil(f) ((f) == 99)
#define drm_is_afbc(m) ((m) == 77)
static struct batch *current, *const all = context.batches.slots;
static struct batch *writer[2 * MEMORIES + LABELS];             /* by the resource's number */
static unsigned seqnum, chains, allocated;
static bool beside_is_lost;     /* only what is inside the part a pass is over counts: Core Animation's own textures */
static struct panfrost_bo places[PLACES];
static uint64_t mix(uint64_t a, uint64_t b) { a = (a ^ b) * 0x9e3779b97f4a7c15ull; return a ^ a >> 29; }
static size_t panfrost_bo_size(const struct panfrost_bo *bo) { return bo->size; }
static struct panfrost_bo *panfrost_bo_create(void *dev, size_t size, uint32_t flags, const char *label)
{
	(void)dev;
	for (unsigned i = 1; i < PLACES; i++) {
		if (places[i].references != 0) continue;
		places[i] = (struct panfrost_bo){ { 0x1000u * i }, i, 1, size, flags, label };
		memory[i] = mix(i, ++allocated);        /* what somebody else left there */
		return &places[i];
	}
	return NULL;
}
static void panfrost_bo_unreference(struct panfrost_bo *bo) { assert(bo->references > 0); bo->references--; }
static void panfrost_dirty_state_all(struct panfrost_context *ctx) { assert(ctx == &context); }
static bool panfrost_any_batch_writes_rsrc(struct panfrost_context *ctx, struct panfrost_resource *r) { (void)ctx; return writer[r->base.number] != NULL; }
static bool panfrost_any_batch_reads_rsrc(struct panfrost_context *ctx, struct panfrost_resource *r)
{
	for (unsigned i = 0; i < PAN_MAX_BATCHES; i++) if (ctx->batches.slots[i].seqnum != 0 && ctx->batches.slots[i].uses[r->bo->memory]) return true;
	return false;
}
''' + patch_pan_fresh.NEW + r'''
static struct pipe_resource *target(const struct pipe_framebuffer_state *fb) { return fb->cbufs[0] != NULL ? fb->cbufs[0]->texture : fb->zsbuf->texture; }
static unsigned place(const struct pipe_resource *r)
{
	const struct panfrost_resource *p = (const struct panfrost_resource *)(const void *)r;
	assert(p->image.data.base == p->bo->ptr.gpu && p->bo->references > 0);
	return p->bo->memory;
}
static void submit_batch(struct batch *b)
{
	const unsigned to = place(target(&b->key));
	const uint64_t found = memory[to];      /* what a read of the target itself sees: the tiles are written at the end */
	for (unsigned i = 0; i < b->works; i++) {
		const int reads = b->work[i].reads;
		memory[to] = b->work[i].clear ? b->work[i].what : mix(memory[to], mix(b->work[i].what, reads < 0 ? 1 : reads == (int)to ? found : memory[reads]));
	}
	if (b->works != 0) chains += 2;         /* the tiler's and the fragments' */
	for (unsigned i = 0; i < PLACES; i++) if (b->uses[i]) panfrost_bo_unreference(&places[i]);
	for (unsigned i = 0; i < ARRAY_SIZE(writer); i++) if (writer[i] == b) writer[i] = NULL;
	if (current == b) current = NULL;
	memset(b, 0, sizeof(*b));
}
static void access_of(struct batch *b, const struct pipe_resource *r, bool writes)
{
	places[place(r)].references += !b->uses[place(r)];
	b->uses[place(r)] = true;
	if (writes) writer[r->number] = b;      /* first, as panfrost_batch_update_access does */
	struct batch *w = writer[r->number];
	if (w != NULL && w != b) submit_batch(w);
	if (writes) {
		for (unsigned i = 0; i < PAN_MAX_BATCHES; i++) if (&all[i] != b && all[i].seqnum != 0 && all[i].uses[place(r)]) submit_batch(&all[i]);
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
	for (unsigned i = 0; i < PAN_MAX_BATCHES; i++) {
		if (all[i].seqnum != 0 && same_framebuffer(&all[i].key, &context.pipe_framebuffer)) { all[i].seqnum = ++seqnum; return current = &all[i]; }
		if (b == NULL || b->seqnum > all[i].seqnum) b = &all[i];
	}
	if (b->seqnum != 0) submit_batch(b);
	b->seqnum = ++seqnum;
	b->key = context.pipe_framebuffer;
	for (unsigned i = 0; i < context.pipe_framebuffer.nr_cbufs; i++) if (context.pipe_framebuffer.cbufs[i] != NULL) access_of(b, context.pipe_framebuffer.cbufs[i]->texture, true);
	if (context.pipe_framebuffer.zsbuf != NULL) access_of(b, context.pipe_framebuffer.zsbuf->texture, true);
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
static void set_framebuffer_state(struct pipe_context *p, const struct pipe_framebuffer_state *fb) { (void)p; context.pipe_framebuffer = *fb; current = NULL; }
static void clear(struct pipe_context *p, unsigned buffers, const void *scissor, const union pipe_color_union *color, double depth, unsigned stencil)
{
	(void)p; (void)scissor; (void)depth; (void)stencil;
	struct batch *b = batch_of();
	assert(b->draw_count == 0);             /* or Panfrost clears by drawing over the whole target */
	add(b, mix((uint64_t)(color->f[0] * 1000), buffers), -1, b->key.width == target(&b->key)->width0 || beside_is_lost);   /* of a part: the rest stays */
}
static void draw(uint64_t what, const struct pipe_resource *reads)
{
	struct batch *b = batch_of();
	if (reads != NULL) access_of(b, reads, false);
	add(b, what, reads != NULL ? (int)place(reads) : -1, false);
	b->draw_count++;
}
static void flush(void)
{
	submit_batch(batch_of());
	for (unsigned i = 0; i < PAN_MAX_BATCHES; i++) if (all[i].seqnum != 0) submit_batch(&all[i]);
}

/* ---- command buffers ---- */
static struct b2l_mtl_device device = { &context.base, 1201, false };
static struct panfrost_resource resources[2 * MEMORIES + LABELS];
static struct surface surfaces[MEMORIES + LABELS];
static struct b2l_mtl_texture textures[2 * MEMORIES + LABELS];  /* the second half: other textures over the surfaces' memory; the labels, only read */
struct step { unsigned to, from; uint32_t load; unsigned draws; bool samples; double colour; bool part; };
static unsigned labels, fresh_most;             /* so many labels in the first pass, the first also as a second texture; of new memory in a command buffer */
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
	for (unsigned i = 0; i < 2 * MEMORIES; i++) memory[place(&resources[i].base)] = 1000 + i % MEMORIES;
	for (unsigned i = 0; i < steps; i++) {
		struct op op;
		memset(&op, 0, sizeof(op));
		op.kind = OP_PASS_BEGIN;
		op.u.pass = &passes[i];
		op.u.pass->color[0].texture = &textures[step[i].to];
		op.u.pass->color[0].load = step[i].load;
		op.u.pass->color[0].clear[0] = step[i].colour;
		op.u.pass->width = step[i].part ? 1000 : 0;
		util_dynarray_append(&cb.ops, struct op, op);
		for (unsigned k = 0; i == 0 && k < labels; k++) {
			memset(&op, 0, sizeof(op));
			op.kind = OP_SET_TEXTURE;
			op.u.resource.texture = &textures[2 * MEMORIES + k];
			util_dynarray_append(&cb.ops, struct op, op);
		}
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
		exec_pass_begin(&cb, &st, op->u.pass, op, why, sizeof(why));
		assert(st.width == (step[i].part ? 1000u : 1179u));
		for (unsigned d = 0; d < step[i].draws; d++) draw(100 * i + d, step[i].samples ? textures[step[i].from].res : NULL);
		i++;
	}
	flush();
	assert(cb.fresh <= (24u << 20) + (4u << 20));
	fresh_most = cb.fresh > fresh_most ? (unsigned)cb.fresh : fresh_most;
	for (unsigned k = 0; k < MEMORIES; k++) out[k] = memory[place(&resources[k].base)];
	unsigned held = 0;                      /* nothing of the old memory is kept */
	for (unsigned k = 0; k < PLACES; k++) held += places[k].references != 0;
	assert(held == MEMORIES + MEMORIES / 2 + LABELS);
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
		const unsigned to = step[i].to % MEMORIES, from = step[i].from % MEMORIES;
		const uint64_t found = out[to];
		const uint64_t colour = mix((uint64_t)((float)(step[i].load == 2 ? step[i].colour : 0) * 1000), PIPE_CLEAR_COLOR0);
		if (step[i].load != 1) out[to] = step[i].part && !beside_is_lost ? mix(out[to], mix(colour, 1)) : colour;
		for (unsigned d = 0; d < step[i].draws; d++)
			out[to] = mix(out[to], mix(100 * i + d, !step[i].samples ? 1 : from == to ? found : out[from]));
	}
}

int main(int argc, char **argv)
{
	const int how = argc > 1 ? argv[1][0] - '0' : 2;           /* b2l_gpu_again: 0, 1, 2; 3: everything but new memory */
	boot_args = how == 0 ? "-v b2l_gpu_again=0 b2l_x=1" : how == 1 ? "b2l_gpu_again=1" : how == 3 ? "b2l_gpu_fresh=0" :
	    "-v b2l_gpu_again=01 xb2l_gpu_again=0 b2l_gpu_fresh=00";
	const bool off = how == 0, fresh = how == 2;
	context.base = (struct pipe_context){ create_surface, set_framebuffer_state, clear, NULL };
	for (unsigned i = 0; i < ARRAY_SIZE(resources); i++) {
		const bool label = i >= 2 * MEMORIES, again = i >= MEMORIES && i < MEMORIES + 6, shared = label || i < 6 || again;
		const unsigned surface = label ? i - MEMORIES : i % MEMORIES;
		resources[i].base = (struct pipe_resource){ .width0 = 1179, .height0 = 2556, .number = i, .array_size = 1, .bind = shared ? PAN_BIND_SHARED_MASK : 0 };
		if (again) {
			resources[i].bo = resources[i - MEMORIES].bo;
			resources[i].bo->references++;
		} else {
			resources[i].bo = panfrost_bo_create(NULL, (size_t)(i % MEMORIES == 8 ? 9 : 8 - i % 3) << 19, shared ? PAN_BO_SHARED : 0, "x");
		}
		resources[i].image.data.base = resources[i].bo->ptr.gpu;
		surfaces[surface].id = 50 + surface;
		textures[i].res = &resources[i].base;
		textures[i].format = FORMAT_A;
		textures[i].surface = shared ? &surfaces[surface] : NULL;
	}
	uint64_t got[MEMORIES], want[MEMORIES];
	/* The panel, then three times a layer of its own and the panel again with it. */
	const struct step scene[] = { { 0, 0, 0, 5, false, 0, false }, { 6, 1, 2, 3, true, 0.5, false }, { 0, 6, 1, 2, true, 0, false },
	    { 7, 2, 2, 3, true, 0.25, false }, { 0, 7, 1, 2, true, 0, false }, { 8, 3, 2, 1, true, 0, false }, { 0, 8, 1, 4, true, 0, false } };
	unsigned n = run(scene, 7, got);
	in_order(scene, 7, want);
	assert(memcmp(got, want, sizeof(want)) == 0);
	printf("the panel taken up three times: %u job chains (14 with every pass by itself)\n", n);
	assert(n == (off ? 14u : 8u) && passes_run == 7 && passes_again == (off ? 0u : 3u) && passes_kept.on == passes_again && passes_kept.fresh == 0);
	/* The same layer's texture used again, as Core Animation does: it has to be drawn with before it is cleared, or it is another memory. */
	const struct step reused[] = { { 0, 0, 0, 5, false, 0, false }, { 6, 1, 2, 3, true, 0.5, false }, { 0, 6, 1, 2, true, 0, false },
	    { 6, 2, 2, 3, true, 0.25, false }, { 0, 6, 1, 2, true, 0, false }, { 6, 3, 0, 3, true, 0.25, false }, { 0, 6, 1, 2, true, 0, false } };
	n = run(reused, 7, got);
	in_order(reused, 7, want);
	printf("with one texture for the three: %u\n", n);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (off ? 14u : fresh ? 8u : 12u) && passes_kept.fresh == (fresh ? 2u : 0u));
	/* Twelve of four megabytes: six get new memory, and then the order is Panfrost's again. */
	struct step many[25] = { { 0, 0, 0, 5, false, 0, false } };
	for (unsigned i = 1; i < 25; i++) many[i] = i % 2 != 0 ? (struct step){ 9, 1, 2, 3, true, 0.5, false } : (struct step){ 0, 9, 1, 2, true, 0, false };
	n = run(many, 25, got);
	in_order(many, 25, want);
	printf("twelve times, 4 MB each: %u\n", n);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (off ? 50u : fresh ? 36u : 48u) && fresh_most == (fresh ? 24u << 20 : 0));
	passes_kept.fresh = fresh ? 2 : 0;
	/* Too large a one, or a part of it cleared: as before. */
	struct step large[7], parts[7];
	memcpy(large, reused, sizeof(large));
	memcpy(parts, reused, sizeof(parts));
	for (unsigned i = 0; i < 7; i++) {
		large[i].to = large[i].to == 6 ? 8 : 0;
		large[i].from = large[i].from == 6 ? 8 : large[i].from;
		parts[i].part = parts[i].to == 6;
	}
	n = run(large, 7, got);
	in_order(large, 7, want);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (off ? 14u : 12u));
	n = run(parts, 7, got);
	in_order(parts, 7, want);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (off ? 14u : 12u) && passes_kept.fresh == (fresh ? 2u : 0u));
	/* But in the process that shows the pictures, whose textures are larger than its layers. */
	ahead = beside_is_lost = true;
	n = run(parts, 7, got);
	in_order(parts, 7, want);
	printf("with one texture larger than the three, Core Animation's: %u\n", n);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (off ? 14u : fresh ? 8u : 12u) && passes_kept.fresh == (fresh ? 4u : 0u));
	ahead = beside_is_lost = false;
	/* The third pass of the panel reads the panel: what the first two drew has to be in it by then. */
	const struct step itself[] = { { 0, 0, 0, 5, false, 0, false }, { 6, 1, 2, 3, true, 0.5, false }, { 0, 6, 1, 2, true, 0, false },
	    { 0, 0, 1, 2, true, 0, false }, { 0, 1, 1, 2, true, 0, false } };
	n = run(itself, 5, got);
	in_order(itself, 5, want);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (how < 2 ? 10u : 6u));
	/* Sixty surfaces that are only read, one of them as two textures (a picture's planes). */
	labels = LABELS;
	n = run(scene, 7, got);
	in_order(scene, 7, want);
	assert(memcmp(got, want, sizeof(want)) == 0 && n == (how < 2 ? 14u : 8u));
	labels = 2;
	textures[2 * MEMORIES + 1].surface = textures[2 * MEMORIES].surface;
	assert(run(scene, 7, got) == (how < 2 ? 14u : 8u));
	textures[2 * MEMORIES + 1].surface = &surfaces[MEMORIES + 1];
	labels = 40;
	assert(run(scene, 7, got) == (off ? 14u : 8u));
	labels = 0;
	/* iOS's start: nothing is taken up again, and the 1201st command buffer is the first that may. */
	const unsigned started = passes_again, given = passes_kept.fresh;
	device.serial = 1200;
	assert(run(scene, 7, got) == 14 && run(reused, 7, got) == 14 && passes_again == started && passes_kept.fresh == given);
	/* (round 151: but from the first on when the kernel says that this build has got through its trials) */
	device.serial = 3;
	ahead = true;
	assert(run(scene, 7, got) == (off ? 14u : 8u) && (off || passes_again > started));
	ahead = false;
	device.serial = 1201;
	unsigned long before = 0, now = 0;
	for (unsigned round = 0; round < 6000; round++) {
		struct step step[40];
		const unsigned steps = 1 + roll(round % 8 == 0 ? 40 : 24), used = 2 + roll(MEMORIES - 2), first = roll(2) ? 0 : roll(MEMORIES);
		const bool reads_itself = roll(4) == 0; /* a pass of this command buffer may read what it draws into */
		const bool as_two = roll(8) == 0;       /* surfaces as two textures */
		for (unsigned i = 0; i < steps; i++) {
			step[i].to = roll(2) ? 0 : (first + roll(used)) % MEMORIES;
			do step[i].from = (first + roll(used)) % MEMORIES; while (step[i].from == step[i].to && !reads_itself);
			step[i].load = roll(4) == 0 ? 0 : roll(3) == 0 ? 2 : 1;
			step[i].draws = roll(6);
			step[i].samples = roll(4) != 0;
			step[i].colour = roll(4) / 4.0;
			step[i].part = roll(8) == 0;
		}
		ahead = beside_is_lost = round % 2 != 0;
		in_order(step, steps, want);
		if (as_two) {                           /* (what is right here is what every pass by itself gives: Panfrost does not see that they are one) */
			for (unsigned i = 0; i < steps; i++) step[i].from += step[i].from < 6 && roll(2) ? MEMORIES : 0;
			bool drawn = false;             /* only those that nobody draws into, so that the order is not in question */
			for (unsigned i = 0; i < steps; i++) for (unsigned k = 0; k < steps; k++) drawn |= step[i].from >= MEMORIES && step[k].to == step[i].from - MEMORIES;
			if (drawn) continue;
		}
		now += run(step, steps, got);
		assert(memcmp(got, want, sizeof(want)) == 0);
		before += 2 * steps;
	}
	printf("random: %lu job chains, at most %lu before; %u textures in new memory, at most %u MB in a command buffer\n", now, before, passes_kept.fresh, fresh_most >> 20);
	ahead = beside_is_lost = false;
	/* A surface drawn into that is in the command buffer as two textures: every pass by itself, as it was. */
	const unsigned again = passes_again;
	const struct step twice[] = { { 0, 0, 0, 5, false, 0, false }, { 6, MEMORIES, 2, 3, true, 0.5, false }, { 0, 6, 1, 2, true, 0, false } };
	n = run(twice, 3, got);
	in_order(twice, 3, want);
	assert(n == 6 && passes_again == again && memcmp(got, want, sizeof(want)) == 0);
	return 0;
}
'''
def built(d, name, source):
    c, exe = Path(d) / (name + '.c'), Path(d) / name
    c.write_text(source)
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-fsanitize=address,undefined', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unused-function', str(c), '-o', str(exe)], check=True)
    return str(exe)


BROKEN = {
    'a texture that a pass still draws into': ('panfrost_any_batch_writes_rsrc(ctx, rsrc) ||\n       !', 'false ||\n       !'),
    'a surface': (' || t->surface != NULL || t->linear_buffer != NULL', ''),
    'a part of a texture': ('part_is_all = b2l_drm_ahead();', 'part_is_all = true;'),
    'a part of one that is nobody\'s beside it': ('part_is_all = b2l_drm_ahead();', 'part_is_all = false;'),
    'a pass that reads its target': ('if (cb->once > 0 && pass_reads_itself(cb, begin)) {', 'if (false) {'),
    'a surface drawn into as two': ('once = !(table[i].twice && (table[i].written || narrow));', 'once = true;'),
    'no end to the memory': ('cb->fresh >= PASS_FRESH_ALL', 'false'),
    'the old memory let go of too early': ('   panfrost_bo_unreference(bo);\n', '   panfrost_bo_unreference(bo); panfrost_bo_unreference(bo);\n'),
}
with tempfile.TemporaryDirectory(prefix='b2l-again-') as d:
    exe = built(d, 'again', SRC)
    for how in ('2', '0', '1', '3'):
        print('b2l_gpu_again', how)
        print(subprocess.run([exe, how], check=True, capture_output=True, text=True).stdout, end='')
    for n, (what, (good, bad)) in enumerate(BROKEN.items()):
        source = SRC
        assert source.count(good) == 1, what
        source = source.replace(good, bad)
        if what == 'a surface':                 # both places that look
            source = source.replace('(resource->bind & PAN_BIND_SHARED_MASK) ||', '').replace('(bo->flags & PAN_BO_SHARED) ||', '')
        r = subprocess.run([built(d, 'broken%d' % n, source), '2'], capture_output=True, text=True)
        assert r.returncode != 0, 'not caught: ' + what
        print('caught:', what)
assert '#define PASS_AGAIN_AFTER        1200u' in MTL and 'if (++count < 600) {' in MTL     # the first two summaries are without it
for wanted in ('fb.cbufs[i] = pass_surface(cb, a, keeps);', 'fb.zsbuf = pass_surface(cb, zs, keeps);'):
    assert wanted in MTL, wanted
for wanted in ('exec_pass_begin(cb, st, op->u.pass, op, ', 'passes_kept.on += keeps && b2l_panfrost_goes_on(pipe);'):
    assert wanted in MTL, wanted
BUILD = (ROOT / 'scripts/mesa/build-panfrost-ios.sh').read_text(encoding='utf-8')
assert 'b2l-drm/patch_pan_fresh.py" \\\n  "$src/src/gallium/drivers/panfrost/pan_resource.c"' in BUILD and '! -name patch_pan_fresh.py' in BUILD
patched = patch_pan_fresh.patch('\n'.join(patch_pan_fresh.NEEDS))
assert patch_pan_fresh.patch(patched) == patched and patched.count(patch_pan_fresh.MARK) == 1
print('passes taken up again: ok')
