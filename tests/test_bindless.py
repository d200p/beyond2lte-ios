#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 179: one of an array of descriptors, chosen by the instance (Maps' Flyover).

scripts/mesa/air/air_pick.c reads, in the shader's own arithmetic, how the byte of the set follows from the instance;
scripts/mesa/b2l-target/b2l_argbuf.h does the same sum before a draw with the program's memory; b2l_mtl.c gives every
instance a draw of its own, and refuses a fragment function whose input is not the instance. Here thousands of shaders'
offsets are made at random, each computed whole as a GPU would and by those two, which must agree; what is none of this
shape must be refused. Broken variants of each part must be told from the good one."""
import os, pathlib, re, shutil, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
MESA = ROOT / 'scripts/mesa'
PICK = (MESA / 'air/air_pick.c').read_text(encoding='utf-8')
PUBLIC = (MESA / 'air/nir_air.h').read_text(encoding='utf-8')
ARGBUF = (MESA / 'b2l-target/b2l_argbuf.h').read_text(encoding='utf-8')
MTL = (MESA / 'b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
PRIVATE = (MESA / 'air/air_private.h').read_text(encoding='utf-8')


def part(src, begin, end):
    a = src.index(begin)
    return src[a:src.index(end, a) + len(end)]


# as little of NIR as air_pick.c knows
NIR = r"""
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define reralloc(ctx, p, type, n) ((type *)realloc(p, sizeof(type) * (n)))
enum { nir_instr_type_alu, nir_instr_type_intrinsic, nir_instr_type_load_const };
typedef enum { nir_op_iadd, nir_op_imul, nir_op_ishl, nir_op_iand, nir_op_i2i64, nir_op_u2u64, nir_op_i2i32, nir_op_u2u32, nir_op_mov } nir_op;
enum { nir_intrinsic_load_ubo, nir_intrinsic_load_ssbo, nir_intrinsic_load_instance_id, nir_intrinsic_load_input };
typedef struct nir_def nir_def;
typedef struct { nir_def *ssa; } nir_src;
typedef struct { nir_def *def; unsigned comp; } nir_scalar;
typedef struct nir_instr { int type, intrinsic; nir_op op; nir_src src[2]; unsigned swizzle[2]; uint64_t value[4]; } nir_instr;
typedef nir_instr nir_intrinsic_instr;
struct nir_def { nir_instr *parent_instr, in; uint8_t num_components, bit_size; };
#define nir_instr_as_intrinsic(i) (i)
static nir_scalar nir_get_scalar(nir_def *d, unsigned c) { return (nir_scalar){ d, c }; }
static bool nir_scalar_is_const(nir_scalar s) { return s.def->in.type == nir_instr_type_load_const; }
static uint64_t cut(uint64_t v, unsigned bits) { return bits >= 64 ? v : v & ((1ull << bits) - 1); }
static uint64_t nir_scalar_as_uint(nir_scalar s) { return cut(s.def->in.value[s.comp], s.def->bit_size); }
static bool nir_scalar_is_alu(nir_scalar s) { return s.def->in.type == nir_instr_type_alu; }
static nir_op nir_scalar_alu_op(nir_scalar s) { return s.def->in.op; }
static nir_scalar nir_scalar_chase_alu_src(nir_scalar s, unsigned i) { return (nir_scalar){ s.def->in.src[i].ssa, s.def->in.swizzle[i] }; }
static nir_scalar nir_scalar_chase_movs(nir_scalar s)
{ while (nir_scalar_is_alu(s) && s.def->in.op == nir_op_mov) s = nir_scalar_chase_alu_src(s, 0); return s; }
static bool nir_src_is_const(nir_src s) { return s.ssa->in.type == nir_instr_type_load_const; }
static uint64_t nir_src_as_uint(nir_src s) { return cut(s.ssa->in.value[0], s.ssa->bit_size); }
"""
KINDS = (part(PUBLIC, 'enum air_resource_kind {', '\n};\n') + re.search(r'#define AIR_ARGBUF_STEPS .*\n', PUBLIC)[0] +
         part(PUBLIC, 'enum air_pick_by {', '\n};\n') + part(PUBLIC, 'struct air_argbuf_pick {', '\n};\n') + r"""
struct air_resource { enum air_resource_kind kind; unsigned index, argbuf_set, argbuf_steps, argbuf_path[AIR_ARGBUF_STEPS]; bool write; struct air_argbuf_pick pick; };
struct air_varying { const char *link; unsigned slot; bool instance; };
struct air_shader_info { unsigned num_resources, num_varyings; struct air_resource *resources; struct air_varying *varyings; };
struct air_ctx { struct air_shader_info *info; void *mem_ctx;
""" + part(PRIVATE, '   nir_def *instance_id;\n', '*flat_inputs;\n') + '};\n')

PROGRAM = r"""
static uint32_t seed = 1;
static uint32_t any(uint32_t n) { seed = seed * 1664525u + 1013904223u; return (seed >> 8) % n; }

/* -- a shader -- */
static nir_def pool[256];
static unsigned used;
static nir_def *def(int type, unsigned bits, unsigned comps)
{ assert(used < 256); nir_def *d = &pool[used++]; memset(d, 0, sizeof(*d)); d->in.type = type; d->bit_size = bits; d->num_components = comps; d->parent_instr = &d->in; return d; }
static nir_def *num(uint64_t v, unsigned bits) { nir_def *d = def(nir_instr_type_load_const, bits, 1); d->in.value[0] = v; return d; }
static nir_def *alu(nir_op op, nir_def *a, nir_def *b, unsigned bits)
{ nir_def *d = def(nir_instr_type_alu, bits, 1); d->in.op = op; d->in.src[0].ssa = a; d->in.src[1].ssa = b; return d; }
static nir_def *load(bool device, unsigned binding, nir_def *at, unsigned bits, unsigned comps)
{ nir_def *d = def(nir_instr_type_intrinsic, bits, comps); d->in.intrinsic = device ? nir_intrinsic_load_ssbo : nir_intrinsic_load_ubo;
  d->in.src[0].ssa = num(binding, 32); d->in.src[1].ssa = at; return d; }

static uint8_t memory[4096];
static uint32_t instance_now;
/* as a GPU computes it */
static uint64_t eval(const nir_def *d, unsigned comp)
{
   const nir_instr *i = &d->in;
   uint64_t a, b, v = 0;
   switch (i->type) {
   case nir_instr_type_load_const: return cut(i->value[comp], d->bit_size);
   case nir_instr_type_intrinsic:
      if (i->intrinsic >= nir_intrinsic_load_instance_id) return instance_now;
      a = eval(i->src[1].ssa, 0) + comp * (d->bit_size / 8);
      assert(a + d->bit_size / 8 <= sizeof(memory));
      memcpy(&v, memory + a, d->bit_size / 8);
      return v;
   default: break;
   }
   a = eval(i->src[0].ssa, i->swizzle[0]);
   b = i->src[1].ssa ? eval(i->src[1].ssa, i->swizzle[1]) : 0;
   switch (i->op) {
   case nir_op_iadd: v = a + b; break;
   case nir_op_imul: v = a * b; break;
   case nir_op_ishl: v = a << (b & (d->bit_size - 1)); break;
   case nir_op_iand: v = a & b; break;
   case nir_op_i2i64: case nir_op_i2i32: v = i->src[0].ssa->bit_size == 32 ? (uint64_t)(int64_t)(int32_t)a :
      i->src[0].ssa->bit_size == 16 ? (uint64_t)(int64_t)(int16_t)a : a; break;
   default: v = a; break;
   }
   return cut(v, d->bit_size);
}

/* x * by + more, written in one of the ways a compiler writes it */
static nir_def *line(nir_def *x, unsigned by, unsigned more)
{
   unsigned bits = x->bit_size;
   if (bits == 32 && any(3)) { x = alu(any(2) ? nir_op_u2u64 : nir_op_i2i64, x, NULL, 64); bits = 64; }
   if (more % by == 0 && any(2)) { x = any(2) ? alu(nir_op_iadd, x, num(more / by, bits), bits) : alu(nir_op_iadd, num(more / by, bits), x, bits); more = 0; }
   const bool power = (by & (by - 1)) == 0;
   if (power && any(2)) { unsigned s = 0; while ((1u << s) < by) s++; x = alu(nir_op_ishl, x, num(s, 32), bits); }
   else x = any(2) ? alu(nir_op_imul, x, num(by, bits), bits) : alu(nir_op_imul, num(by, bits), x, bits);
   if (any(3) == 0) x = alu(nir_op_mov, x, NULL, bits);
   if (more) { const unsigned first = any(more + 1); x = alu(nir_op_iadd, x, num(first, bits), bits); x = alu(nir_op_iadd, num(more - first, bits), x, bits); }
   if (bits == 64 && any(2)) x = alu(any(2) ? nir_op_u2u32 : nir_op_i2i32, x, NULL, 32);
   return x;
}

/* -- the program's objects -- */
static struct b2l_handles handles = { .lock = PTHREAD_MUTEX_INITIALIZER };
struct buf { const uint8_t *bytes; uint64_t length; };
static bool bytes_of(void *who, void *buffer, uint64_t offset, const uint8_t **bytes, uint64_t *left)
{ (void)who; const struct buf *b = buffer; if (offset >= b->length) return false; *bytes = b->bytes + offset; *left = b->length - offset; return true; }

static struct air_resource res[3];
static struct air_shader_info info = { 3, 0, res, NULL };
static struct air_ctx ctx = { .info = &info };

static struct b2l_pick pick_of(const struct air_argbuf_pick *p)
{
   struct b2l_pick a = { (uint8_t)p->set, (uint8_t)p->steps, { 0 }, p->offset, p->stride, p->scale, p->first, p->end };
   memcpy(a.path, p->path, sizeof(a.path));
   return a;
}

static void chosen(unsigned rounds)
{
   struct buf inner = { memory, sizeof(memory) };
   uint64_t outer[4] = { 0, 0, 0, 0 };
   outer[2] = b2l_handle_address(b2l_handle_new(&handles, B2L_HANDLE_BUFFER, &inner), 0);
   for (unsigned n = 0; n < rounds; n++) {
      used = 0;
      free(ctx.flat_inputs);
      ctx.flat_inputs = NULL;
      ctx.num_flat_inputs = 0;
      ctx.instance_id = NULL;
      for (unsigned i = 0; i < sizeof(memory); i++) memory[i] = (uint8_t)any(256);
      const bool device = any(2), through = any(2), fragment = any(2);
      const unsigned binding = any(8), stride = 4 * (1 + any(60)), at = 4 * any(20), comps = 1 + any(4), comp = any(comps);
      const unsigned scale = 8 * (1 + any(4)), base = 8 * any(6), count = 20 + any(20);
      memset(res, 0, sizeof(res));
      for (unsigned i = 0; i < 3; i++) res[i].argbuf_set = ~0u;
      res[0] = (struct air_resource){ .kind = device ? AIR_RESOURCE_CONSTANT_BUFFER : AIR_RESOURCE_DEVICE_BUFFER, .index = binding, .argbuf_set = ~0u, .write = true };   /* the other kind, same number */
      res[1] = (struct air_resource){ .kind = device ? AIR_RESOURCE_DEVICE_BUFFER : AIR_RESOURCE_CONSTANT_BUFFER, .index = binding, .argbuf_set = through ? 6 : ~0u, .argbuf_steps = through, .argbuf_path = { 16 } };
      nir_def *id = def(nir_instr_type_intrinsic, 32, 1);
      id->in.intrinsic = fragment ? nir_intrinsic_load_input : nir_intrinsic_load_instance_id;
      if (fragment) { air_pick_flat_input(&ctx, num(0, 32), "other"); air_pick_flat_input(&ctx, id, "instance"); }
      else ctx.instance_id = id;
      nir_def *word = load(device, binding, line(id, stride, at), 32, comps);
      /* the numbers the program wrote there: most in the array, some beyond it */
      for (unsigned i = 0; i < 8; i++) { const uint32_t v = any(8) ? any(count) : any(2) ? 0xffffffffu - any(9) : 1000 + any(1u << 20); memcpy(memory + at + 4 * comp + i * stride, &v, 4); }
      nir_def *one = alu(nir_op_mov, word, NULL, 32);
      one->in.swizzle[0] = comp;
      nir_def *offset = line(one, scale, base);
      struct air_argbuf_pick pick;
      uint64_t from = 0;
      assert(air_pick(&ctx, offset, &from, &pick));
      assert(pick.by == (fragment ? AIR_PICK_INPUT : AIR_PICK_INSTANCE) && (!fragment || !strcmp(pick.link, "instance")));
      assert(pick.set == (through ? 6 : binding) && pick.steps == through && (!through || pick.path[0] == 16));
      assert(air_same_pick(&pick, &pick));
      pick.first = base % 8;
      pick.end = 8 * count;
      const struct b2l_arg a = { B2L_HANDLE_TEXTURE, 0, 1, 1, { (uint32_t)from } };
      const struct b2l_pick by = pick_of(&pick);
      for (instance_now = 0; instance_now < 8; instance_now++) {
         struct b2l_arg got;
         const uint32_t want = (uint32_t)eval(offset, 0);
         const uint8_t *bytes = through ? (const uint8_t *)outer : memory;
         const bool is = b2l_arg_pick(&a, &by, &handles, bytes, through ? sizeof(outer) : sizeof(memory), instance_now, bytes_of, &handles, &got);
         assert(is == (want < 8 * count));
         assert(!is || (got.path[0] == want && got.steps == 1 && got.root == 1));
      }
   }
   b2l_handle_free(&handles, (uint32_t)(outer[2] >> 32));
}

/* what is not a number of the instance's own, or not only its */
static void refused(void)
{
   struct air_argbuf_pick p;
   uint64_t base;
   for (unsigned n = 0; n < 13; n++) {
      used = 0;
      nir_def *id = def(nir_instr_type_intrinsic, 32, 1), *other = def(nir_instr_type_intrinsic, 32, 1), *o;
      id->in.intrinsic = nir_intrinsic_load_instance_id;
      other->in.intrinsic = nir_intrinsic_load_input;
      ctx.instance_id = id;
      ctx.num_flat_inputs = 0;
      memset(res, 0, sizeof(res));
      res[1] = res[2] = res[0] = (struct air_resource){ .kind = AIR_RESOURCE_DEVICE_BUFFER, .index = 3, .argbuf_set = ~0u };
      nir_def *at = alu(nir_op_imul, id, num(16, 32), 32), *w = load(true, 3, at, 32, 1);
      bool good = false;
      switch (n) {
      case 0: o = alu(nir_op_imul, w, num(8, 32), 32); good = true; break;
      case 1: o = alu(nir_op_imul, id, num(8, 32), 32); break;                                    /* no number of the program's */
      case 2: o = alu(nir_op_imul, load(true, 3, alu(nir_op_imul, other, num(16, 32), 32), 32, 1), num(8, 32), 32); break;   /* by a vertex */
      case 3: o = alu(nir_op_imul, w, load(true, 3, num(0, 32), 32, 1), 32); break;               /* times another */
      case 4: o = alu(nir_op_imul, alu(nir_op_iadd, w, load(true, 3, at, 32, 1), 32), num(8, 32), 32); break;      /* two of them */
      case 5: o = alu(nir_op_imul, alu(nir_op_iand, w, num(255, 32), 32), num(8, 32), 32); break; /* a part of it */
      case 6: o = alu(nir_op_imul, load(true, 3, alu(nir_op_imul, alu(nir_op_iand, id, num(3, 32), 32), num(16, 32), 32), 32, 1), num(8, 32), 32); break;
      case 7: o = alu(nir_op_imul, alu(nir_op_u2u32, load(true, 3, at, 16, 1), NULL, 32), num(8, 32), 32); break;  /* 16 bits */
      case 8: for (unsigned i = 0; i < 3; i++) res[i].write = true; o = alu(nir_op_imul, w, num(8, 32), 32); break;   /* the shader writes there */
      case 9: for (unsigned i = 0; i < 3; i++) res[i].pick.by = AIR_PICK_INSTANCE; o = alu(nir_op_imul, w, num(8, 32), 32); break;   /* itself chosen */
      case 10: o = alu(nir_op_imul, load(true, 4, at, 32, 1), num(8, 32), 32); break;             /* of no buffer */
      case 11: o = alu(nir_op_ishl, num(1, 32), w, 32); break;
      default: o = alu(nir_op_imul, w, num(0, 32), 32); break;
      }
      assert(air_pick(&ctx, o, &base, &p) == good && (p.by != AIR_PICK_NONE) == good);
   }
   /* a flat input of halves, of two numbers or without a name is none to choose by */
   ctx.num_flat_inputs = 0;
   used = 0;
   nir_def *x = def(nir_instr_type_intrinsic, 16, 1), *y = def(nir_instr_type_intrinsic, 32, 2), *z = def(nir_instr_type_intrinsic, 32, 1);
   air_pick_flat_input(&ctx, x, "x");
   air_pick_flat_input(&ctx, y, "y");
   air_pick_flat_input(&ctx, z, NULL);
   assert(ctx.num_flat_inputs == 0);
}

/* the program's memory: too short, not there, an address that names nothing */
static void nowhere(void)
{
   struct air_argbuf_pick p = { .by = AIR_PICK_INSTANCE, .set = 0, .offset = 4, .stride = 8, .scale = 8, .first = 0, .end = 80 };
   const struct b2l_arg a = { B2L_HANDLE_TEXTURE, 0, 1, 1, { 0 } };
   struct b2l_pick by = pick_of(&p);
   struct b2l_arg got;
   memset(&got, 0, sizeof(got));
   const uint32_t numbers[4] = { 9, 1, 9, 2 };
   const uint8_t *m = (const uint8_t *)numbers;
   assert(b2l_arg_pick(&a, &by, &handles, m, 16, 0, bytes_of, &handles, &got) && got.path[0] == 8);
   assert(b2l_arg_pick(&a, &by, &handles, m, 16, 1, bytes_of, &handles, &got) && got.path[0] == 16);
   assert(!b2l_arg_pick(&a, &by, &handles, m, 16, 2, bytes_of, &handles, &got));
   assert(!b2l_arg_pick(&a, &by, &handles, m, 16, ~0u, bytes_of, &handles, &got));
   assert(!b2l_arg_pick(&a, &by, &handles, m, 3, 0, bytes_of, &handles, &got));
   assert(!b2l_arg_pick(&a, &by, &handles, NULL, 0, 0, bytes_of, &handles, &got));
   by.steps = 1;
   assert(!b2l_arg_pick(&a, &by, &handles, m, 16, 0, bytes_of, &handles, &got));
}

/* -- b2l_mtl.c -- */
enum { B2L_MTL_VERTEX, B2L_MTL_FRAGMENT };
#define B2L_MTL_MAX_BUFFERS 31
struct b2l_mtl_function { const char *name; struct air_shader_info info; };
struct stage_bindings { uint8_t npicks; };
struct b2l_mtl_render_pipeline { struct b2l_mtl_function *vertex; struct stage_bindings bind[2]; };
struct b2l_mtl_render_pipeline_desc { struct b2l_mtl_function *vertex, *fragment; struct { uint32_t step_function, step_rate; } layout[B2L_MTL_MAX_BUFFERS]; };
struct b2l_mtl_draw { uint32_t instances, base_instance; };
struct encoder_state { struct b2l_mtl_render_pipeline *pipeline; uint32_t instance; };
struct b2l_mtl_device { int none; };
static struct { uint32_t n, base, instance; } drawn[16];
static unsigned draws;
static bool is_off;
static void exec_draw(struct b2l_mtl_device *dev, struct encoder_state *st, const struct b2l_mtl_draw *d, char *first, size_t n)
{ (void)dev; (void)first; (void)n; drawn[draws].n = d->instances; drawn[draws].base = d->base_instance; drawn[draws++].instance = st->instance; }
static const char *function_name(const struct b2l_mtl_function *f) { return f->name; }
static void b2l_drm_note(const char *format, ...) { (void)format; }
static void say(char *why, size_t size, const char *format, ...) { va_list ap; va_start(ap, format); vsnprintf(why, size, format, ap); va_end(ap); }
static bool switched_off(const char *what) { assert(!strcmp(what, "b2l_bindless=0")); return is_off; }
LAYER
static void layer(void)
{
   char why[256];
   struct air_varying out[2] = { { "place", 0, false }, { "instance", 1, true } };
   struct air_resource rv[1] = { { .pick = { .by = AIR_PICK_INSTANCE } } }, rf[2] = { { .pick = { .by = AIR_PICK_NONE } }, { .pick = { .by = AIR_PICK_INPUT, .link = "instance" } } };
   struct b2l_mtl_function v = { "v", { 1, 2, rv, out } }, f = { "f", { 2, 0, rf, NULL } };
   struct b2l_mtl_render_pipeline p = { &v, { { 1 }, { 0 } } };
   struct encoder_state st = { &p, 0 };
   struct b2l_mtl_draw d = { 5, 3 };
   struct b2l_mtl_render_pipeline_desc desc = { .vertex = &v, .fragment = &f };
   exec_draws(NULL, &st, &d, NULL, 0);
   assert(draws == 5);
   for (unsigned i = 0; i < 5; i++) assert(drawn[i].n == 1 && drawn[i].base == 3 + i && drawn[i].instance == 3 + i);
   draws = 0;
   p.bind[0].npicks = 0;
   exec_draws(NULL, &st, &d, NULL, 0);
   assert(draws == 1 && drawn[0].n == 5 && drawn[0].base == 3);
   draws = 0;
   p.bind[1].npicks = 2;
   exec_draws(NULL, &st, &d, NULL, 0);
   assert(draws == 5);

   desc.layout[2].step_function = 2;
   desc.layout[2].step_rate = 1;
#ifdef IS_OFF
   is_off = true;
   assert(!picks_known(&desc, why, sizeof(why)) && strstr(why, "b2l_bindless=0"));
   v.info.num_resources = 0;
   desc.fragment = NULL;
   assert(picks_known(&desc, why, sizeof(why)));        /* nothing chosen: the switch is no business of its */
   return;
#endif
   assert(picks_known(&desc, why, sizeof(why)));
   desc.layout[2].step_rate = 2;
   assert(!picks_known(&desc, why, sizeof(why)));
   desc.layout[2].step_rate = 1;
   out[1].instance = false;             /* made of the instance, and not it */
   assert(!picks_known(&desc, why, sizeof(why)) && strstr(why, "instance"));
   out[1].instance = true;
   out[1].link = "else";
   assert(!picks_known(&desc, why, sizeof(why)));
   desc.fragment = NULL;
   assert(picks_known(&desc, why, sizeof(why)));
}

int main(void)
{
   chosen(20000);
   refused();
   nowhere();
   layer();
   free(handles.slots);
   free(ctx.flat_inputs);
   return 0;
}
"""


def program(pick=PICK, argbuf=ARGBUF, mtl=MTL, off=False):
    layer = (part(mtl, 'static bool\npicks_known(', '\n}\n') + part(mtl, 'static void\nexec_draws(', '\n}\n'))
    return (('#define IS_OFF 1\n' if off else '') + NIR + KINDS + 'bool air_same_pick(const struct air_argbuf_pick *a, const struct air_argbuf_pick *b);\n'
            'bool air_pick(const struct air_ctx *c, nir_def *offset, uint64_t *base, struct air_argbuf_pick *pick);\n'
            'void air_pick_flat_input(struct air_ctx *c, nir_def *def, const char *link);\n' +
            pick.replace('#include "air_private.h"', '') + argbuf + PROGRAM.replace('LAYER', layer))


def broken(src, right, wrong):
    assert src.count(right) == 1, right
    return src.replace(right, wrong)


WRONG = {
    'the number taken from the first component': dict(pick=broken(PICK, 'word.base + 4 * at.of.comp', 'word.base')),
    'a buffer the shader writes': dict(pick=broken(PICK, 'from->write || ', '')),
    'a number of 16 bits': dict(pick=broken(PICK, 'def->bit_size >= 32)', 'def->bit_size >= 1)')
                                .replace(' || at.of.def->bit_size != 32', '')),
    'two numbers': dict(pick=broken(PICK, ' || (x.has && y.has))\n            return false;\n         *out', ')\n            return false;\n         *out')),
    'what is added before the multiplication': dict(pick=broken(PICK, 'out->base = x.base * y.base;', 'out->base = x.base;')),
    'past the end of the array': dict(argbuf=broken(ARGBUF, ' && *last < p->end', '')),
    'past the end of the numbers': dict(argbuf=broken(ARGBUF, ' || at > left - sizeof(number)', '')),
    'every instance the first': dict(mtl=broken(MTL, 'one.base_instance = st->instance = d->base_instance + i;', 'one.base_instance = d->base_instance + i;')),
    'an input that is something else': dict(mtl=broken(MTL, 'known = v->instance && v->link', 'known = v->link')),
}
with tempfile.TemporaryDirectory(prefix='b2l-bindless-') as td:
    top = pathlib.Path(td)
    cc = (os.environ.get('CC') or shutil.which('clang') or 'clang').split()

    def run(name, text, good):
        (top / (name + '.c')).write_text(text, encoding='utf-8', newline='\n')
        sanitize = ['-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-fno-sanitize=shift'] if good and os.name != 'nt' else []
        subprocess.run([*cc, '-std=gnu11', '-Wall', '-Wextra', '-Wno-unused-function', '-Wno-unused-variable', *(['-Werror'] if good else ['-w']),
                        *sanitize, str(top / (name + '.c')), '-o', str(top / name)], check=True)
        return subprocess.run([str(top / name)], capture_output=True, text=True).returncode == 0

    assert run('good', program(), True), 'what the shader computes and what the draw binds are not the same'
    assert run('off', program(off=True), True), 'b2l_bindless=0'
    for n, (what, changed) in enumerate(WRONG.items()):
        assert not run('broken%d' % n, program(**changed), False), what + ': the broken variant is not told from the good one'
print('PASS: a descriptor chosen by the instance, 20000 shaders; %d broken variants told from the good one' % len(WRONG))
