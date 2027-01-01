#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 148: which program-scope variables of a shader are values, asked of a list of uses (air_to_nir.c).

Each variable's question used to go through every instruction again: 92 ms of a PC for VideoToolbox's scaler, seconds
on the phone, and iOS closed the wallpapers that waited for it (boot 154). The answers have to stay the same: here both
ways answer for modules made at random, the old way written as it was."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
AIR = ROOT / 'scripts/mesa/air'
SRC = (AIR / 'air_to_nir.c').read_text(encoding='utf-8')


def body(name):
    m = re.search(r'^static [a-z ]+\n' + name + r'\([^;{}]*\)\n\{.*?^\}\n', SRC, re.S | re.M)
    assert m, name + ' not found'
    return m.group(0)


USES = SRC[SRC.index('struct air_use {'):SRC.index('/* S10 port, round 179: where each of several [[threadgroup')]
assert body('plan_globals').count('uses_of_module(') == 1       # once a module, for both questions
HEADERS = {
    'util/ralloc.h': r"""
#pragma once
#include <stdlib.h>
#include <string.h>
void *arena(size_t n);
static inline void *rz(size_t n) { void *p = arena(n); memset(p, 0, n); return p; }
#define rzalloc(c, t) ((void)(c), (t *)rz(sizeof(t)))
#define rzalloc_size(c, n) ((void)(c), rz(n))
#define rzalloc_array(c, t, n) ((void)(c), (t *)rz(sizeof(t) * (size_t)(n)))
#define ralloc_array(c, t, n) ((void)(c), (t *)arena(sizeof(t) * (size_t)(n)))
#define ralloc_free(p) ((void)(p))
""",
    'util/macros.h': '#pragma once\n#define MAX2(a, b) ((a) > (b) ? (a) : (b))\n#define MIN2(a, b) ((a) < (b) ? (a) : (b))\n',
}
PROGRAM = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "util/ralloc.h"
#include "util/macros.h"
#ifdef _WIN32
typedef struct no_file FILE;      /* the little C library these tests have there */
#endif
#include "air_module.h"
static char *base; static size_t at; enum { ROOM = 64 << 20 };
void *arena(size_t n) { n = (n + 15) & ~(size_t)15; assert(at + n <= ROOM); void *p = base + at; at += n; return p; }
enum air_ptr_class { AIR_PTR_SHARED, AIR_PTR_SCRATCH };
struct air_global_plan { enum air_ptr_class class; bool has_offset, skip, fold, field_fold; unsigned size; uint8_t *kbytes, *kmask; };
struct air_ctx { const struct air_module *m; struct air_global_plan *global_plan; void *mem_ctx; };
uint64_t air_type_alloc_size(const struct air_module *m, const struct air_type *t)
{ (void)m; return t->kind == AIR_TYPE_STRUCT ? t->bits : (t->bits + 7) / 8; }
""" + USES + body('plan_global_folding') + body('field_fold_scan') + body('plan_field_folding') + r"""
/* ---- as it was ---- */
static bool const_mentions(const struct air_value *v, const struct air_value *target, unsigned depth)
{
   if (!v || depth == 0)
      return false;
   if (v == target)
      return true;
   const struct air_constant *k = air_value_as_constant(v);
   if (!k)
      return false;
   if (k->ckind == AIR_CONST_AGGREGATE) {
      for (unsigned i = 0; i < k->num_elems; i++)
         if (const_mentions(k->elems[i], target, depth - 1))
            return true;
   } else if (k->ckind == AIR_CONST_EXPR) {
      for (unsigned i = 0; i < k->num_operands; i++)
         if (const_mentions(k->operands[i], target, depth - 1))
            return true;
   }
   return false;
}
static bool old_fold(const struct air_module *m, unsigned i)
{
   const struct air_global *g = m->globals[i];
   const struct air_type *t = g->value_type;
   unsigned stores = 0;
   if (!t || t->kind != AIR_TYPE_INT || (t->bits != 8 && t->bits != 16 && t->bits != 32 && t->bits != 64))
      return false;
   for (unsigned k = 0; k < m->num_globals; k++)
      if (k != i && const_mentions(m->globals[k]->init, &g->base, 8))
         return false;
   for (unsigned fi = 0; fi < m->num_functions; fi++) {
      const struct air_function *f = m->functions[fi];
      const bool is_init = f->section && !strcmp(f->section, "air.static_init");
      for (unsigned bi = 0; bi < f->num_blocks; bi++)
         for (unsigned ii = 0; ii < f->blocks[bi].num_insts; ii++) {
            const struct air_inst *in = f->blocks[bi].insts[ii];
            for (unsigned oi = 0; oi < in->num_operands; oi++) {
               const struct air_value *v = in->operands[oi];
               if (v == &g->base) {
                  if (in->op == AIR_OP_LOAD && oi == 0 && in->base.type == t)
                     continue;
                  if (in->op == AIR_OP_STORE && oi == 1 && in->operands[0]->type == t && is_init) {
                     stores++;
                     continue;
                  }
                  return false;
               }
               if (const_mentions(v, &g->base, 8))
                  return false;
            }
         }
   }
   return stores == 1;
}
enum { MOST = 400 };
struct set { const void *v[MOST]; unsigned n; };
static bool has(const struct set *s, const void *p) { for (unsigned i = 0; i < s->n; i++) if (s->v[i] == p) return true; return false; }
static bool related(const struct air_value *v, const struct air_value *g, const struct set *derived)
{ return v && (v == g || has(derived, v) || const_mentions(v, g, 8)); }
static bool old_field(const struct air_module *m, const struct air_global *g)
{
   static struct set derived, chosen;
   for (unsigned k = 0; k < m->num_globals; k++)
      if (m->globals[k] != g && const_mentions(m->globals[k]->init, &g->base, 8))
         return false;
   for (unsigned fi = 0; fi < m->num_functions; fi++) {
      const struct air_function *f = m->functions[fi];
      const bool is_init = f->section && !strcmp(f->section, "air.static_init");
      derived.n = chosen.n = 0;
      for (bool grew = true; grew;) {
         grew = false;
         for (unsigned bi = 0; bi < f->num_blocks; bi++)
            for (unsigned ii = 0; ii < f->blocks[bi].num_insts; ii++) {
               const struct air_inst *in = f->blocks[bi].insts[ii];
               if (in->op != AIR_OP_GEP && in->op != AIR_OP_CAST && in->op != AIR_OP_SELECT && in->op != AIR_OP_PHI)
                  continue;
               bool rel = false, through = in->op == AIR_OP_SELECT || in->op == AIR_OP_PHI;
               for (unsigned oi = 0; oi < in->num_operands; oi++)
                  if (related(in->operands[oi], &g->base, &derived)) {
                     rel = true;
                     through |= has(&chosen, in->operands[oi]);
                  }
               if (!rel)
                  continue;
               if (!in->base.type || in->base.type->kind != AIR_TYPE_POINTER)
                  return false;
               for (unsigned oi = 1; in->op == AIR_OP_GEP && oi < in->num_operands; oi++)
                  if (!air_value_as_constant(in->operands[oi]))
                     return false;
               if (!has(&derived, &in->base)) { derived.v[derived.n++] = &in->base; grew = true; }
               if (through && !has(&chosen, &in->base)) { chosen.v[chosen.n++] = &in->base; grew = true; }
            }
      }
      for (unsigned bi = 0; bi < f->num_blocks; bi++)
         for (unsigned ii = 0; ii < f->blocks[bi].num_insts; ii++) {
            const struct air_inst *in = f->blocks[bi].insts[ii];
            for (unsigned oi = 0; oi < in->num_operands; oi++) {
               const struct air_value *v = in->operands[oi];
               if (!related(v, &g->base, &derived))
                  continue;
               bool ok = in->op == AIR_OP_GEP || in->op == AIR_OP_CAST || in->op == AIR_OP_SELECT || in->op == AIR_OP_PHI ||
                         in->op == AIR_OP_CMP || (in->op == AIR_OP_LOAD && oi == 0) ||
                         (in->op == AIR_OP_STORE && oi == 1 && is_init && bi == 0 && !has(&chosen, v));
               if (!ok)
                  return false;
            }
         }
   }
   return true;
}
/* ---- modules at random ---- */
static uint64_t seed = 1;
static unsigned rnd(unsigned n) { seed = seed * 6364136223846793005ull + 1442695040888963407ull; return (unsigned)(seed >> 33) % n; }
static struct air_type types[9];
#define INT32 (&types[2])
#define POINTER (&types[4])
static struct air_constant *constant(struct air_value **pool, unsigned n, unsigned *id)
{
   struct air_constant *k = rzalloc(NULL, struct air_constant);
   k->base.kind = AIR_VALUE_CONSTANT; k->base.id = (*id)++; k->base.type = INT32;
   const unsigned what = rnd(6);
   if (what < 2 && n) {                            /* an expression, or an aggregate, of what there is */
      k->ckind = what ? AIR_CONST_EXPR : AIR_CONST_AGGREGATE;
      k->num_operands = k->num_elems = 1 + rnd(3);
      k->operands = k->elems = rzalloc_array(NULL, struct air_value *, 3);
      for (unsigned i = 0; i < k->num_elems; i++)
         k->elems[i] = rnd(8) ? pool[rnd(n)] : NULL;
      if (what) k->num_elems = 0; else k->num_operands = 0;
      k->base.type = POINTER;
   } else if (what == 2) {                         /* numbers: a count, and nothing in elems */
      k->ckind = AIR_CONST_DATA; k->num_elems = 4;
   } else {
      k->ckind = AIR_CONST_INT;
   }
   return k;
}
static struct air_module *module(void)
{
   struct air_module *m = rzalloc(NULL, struct air_module);
   struct air_value *pool[200]; unsigned n = 0, id = 0;
   m->num_globals = 1 + rnd(6);
   m->globals = rzalloc_array(NULL, struct air_global *, m->num_globals);
   for (unsigned i = 0; i < m->num_globals; i++) {
      struct air_global *g = m->globals[i] = rzalloc(NULL, struct air_global);
      g->base.kind = AIR_VALUE_GLOBAL; g->base.id = id++; g->base.type = POINTER;
      g->value_type = &types[rnd(9)];
      if (rnd(30) == 0) g->value_type = NULL;
      pool[n++] = &g->base;
   }
   m->num_functions = 1 + rnd(3);
   m->functions = rzalloc_array(NULL, struct air_function *, m->num_functions);
   for (unsigned i = 0; i < m->num_functions; i++) {
      struct air_function *f = m->functions[i] = rzalloc(NULL, struct air_function);
      f->base.kind = AIR_VALUE_FUNCTION; f->base.id = id++;
      f->section = rnd(3) ? "air.static_init" : rnd(2) ? "other" : NULL;
      pool[n++] = &f->base;
   }
   /* one built of the one before it, deeper than the eight the walk goes; the rest of anything */
   for (unsigned i = 0, chain = rnd(4) == 0 ? 12 : 0; i < 12; i++) {
      struct air_constant *k = constant(pool, n, &id);
      if (chain) { k->ckind = AIR_CONST_EXPR; k->num_operands = 1; k->operands = rzalloc_array(NULL, struct air_value *, 1); k->operands[0] = pool[i ? n - 1 : 0]; }
      pool[n++] = &k->base;
   }
   for (unsigned i = 0; i < m->num_globals; i++)
      if (rnd(4) == 0) m->globals[i]->init = rnd(4) ? pool[n - 1 - rnd(12)] : pool[rnd(m->num_globals)];
   m->num_module_values = id;
   const unsigned module_values = n;
   for (unsigned fi = 0; fi < m->num_functions; fi++) {
      struct air_function *f = m->functions[fi];
      n = module_values; id = m->num_module_values;
      for (unsigned i = 0; i < 4; i++) { struct air_constant *k = constant(pool, n, &id); pool[n++] = &k->base; }
      f->num_blocks = 1 + rnd(3);
      f->blocks = rzalloc_array(NULL, struct air_block, f->num_blocks);
      struct air_inst *all[60]; unsigned na = 0;
      for (unsigned bi = 0; bi < f->num_blocks; bi++) {
         struct air_block *b = &f->blocks[bi];
         b->num_insts = 1 + rnd(16);
         b->insts = rzalloc_array(NULL, struct air_inst *, b->num_insts);
         for (unsigned ii = 0; ii < b->num_insts; ii++) {
            static const unsigned char ops[] = { AIR_OP_LOAD, AIR_OP_LOAD, AIR_OP_LOAD, AIR_OP_STORE, AIR_OP_STORE, AIR_OP_STORE, AIR_OP_GEP,
               AIR_OP_GEP, AIR_OP_CAST, AIR_OP_SELECT, AIR_OP_PHI, AIR_OP_CMP, AIR_OP_CALL, AIR_OP_BINOP };
            struct air_inst *in = b->insts[ii] = all[na++] = rzalloc(NULL, struct air_inst);
            in->op = ops[rnd(rnd(3) ? 12 : 14)]; in->parent = b;
            in->base.kind = AIR_VALUE_INSTRUCTION;
            const bool pointer = in->op == AIR_OP_GEP || in->op == AIR_OP_CAST || in->op == AIR_OP_SELECT || in->op == AIR_OP_PHI;
            in->base.type = pointer && rnd(25) ? POINTER : &types[rnd(9)];
            if (in->op != AIR_OP_STORE) { in->base.id = id++; pool[n++] = &in->base; }
         }
      }
      f->num_values = id - m->num_module_values;
      for (unsigned i = 0; i < na; i++) {
         struct air_inst *in = all[i];
         in->num_operands = in->op == AIR_OP_LOAD || in->op == AIR_OP_CAST ? 1 : in->op == AIR_OP_SELECT ? 3 : 2;
         in->operands = rzalloc_array(NULL, struct air_value *, 3);
         for (unsigned oi = 0; oi < in->num_operands; oi++) {
            /* a phi may name a value that comes later; often a global, so that something is reached */
            in->operands[oi] = rnd(3) == 0 ? pool[rnd(m->num_globals)] : pool[rnd(n)];
            const bool number = (in->op == AIR_OP_STORE && oi == 0) || (in->op == AIR_OP_GEP && oi > 0) || (in->op == AIR_OP_CALL && rnd(2));
            if (number && rnd(12)) in->operands[oi] = pool[module_values + rnd(4)];
         }
         if (in->op == AIR_OP_CALL && rnd(3) == 0) in->operands[1] = NULL;
         if ((in->op == AIR_OP_LOAD || in->op == AIR_OP_STORE) && rnd(4)) {
            /* whole loads and stores of a scalar, which are what a fold needs */
            struct air_global *g = m->globals[rnd(m->num_globals)];
            if (g->value_type && in->op == AIR_OP_LOAD) { in->operands[0] = &g->base; in->base.type = g->value_type; }
            if (g->value_type && in->op == AIR_OP_STORE) {
               struct air_constant *k = rzalloc(NULL, struct air_constant);
               k->base.kind = AIR_VALUE_CONSTANT; k->base.type = g->value_type; k->ckind = AIR_CONST_INT; k->base.id = 0;
               in->operands[0] = &k->base; in->operands[1] = &g->base;
            }
         }
      }
   }
   return m;
}
static struct air_inst *inst(struct air_block *b, enum air_opcode op, unsigned id, unsigned n, struct air_value *x, struct air_value *y)
{
   struct air_inst *in = b->insts[b->num_insts++] = rzalloc(NULL, struct air_inst);
   in->op = op; in->parent = b; in->num_operands = n; in->operands = rzalloc_array(NULL, struct air_value *, 2);
   in->operands[0] = x; in->operands[1] = y;
   in->base = (struct air_value){ .kind = AIR_VALUE_INSTRUCTION, .id = id, .type = POINTER };
   return in;
}
/* A pointer already looked at, with a store through it, that turns out to come from a choice as well: the store may not
 * be into the variable. x is made of the variable (named inside its index) and of c, a choice that comes after it. */
static void chosen_late(void)
{
   at = 0;
   struct air_module *m = rzalloc(NULL, struct air_module);
   struct air_global *g = rzalloc(NULL, struct air_global);
   struct air_constant *k = rzalloc_array(NULL, struct air_constant, 2);
   struct air_function *f = rzalloc(NULL, struct air_function);
   struct air_value *named = &g->base;
   g->base = (struct air_value){ .kind = AIR_VALUE_GLOBAL, .id = 0, .type = POINTER }; g->value_type = &types[6];
   k[0].base = (struct air_value){ .kind = AIR_VALUE_CONSTANT, .id = 1, .type = INT32 }; k[0].ckind = AIR_CONST_EXPR;
   k[0].num_operands = 1; k[0].operands = &named;
   k[1].base = (struct air_value){ .kind = AIR_VALUE_CONSTANT, .id = 2, .type = INT32 }; k[1].ckind = AIR_CONST_INT;
   m->num_globals = 1; m->globals = &g; m->num_functions = 1; m->functions = &f; m->num_module_values = 3;
   f->section = "air.static_init"; f->num_blocks = 1; f->num_values = 2;
   f->blocks = rzalloc(NULL, struct air_block); f->blocks->insts = rzalloc_array(NULL, struct air_inst *, 3);
   struct air_inst *x = inst(f->blocks, AIR_OP_GEP, 3, 2, NULL, &k[0].base);
   inst(f->blocks, AIR_OP_STORE, 0, 2, &k[1].base, &x->base);
   for (int choice = 0; choice < 2; choice++) {
      struct air_uses *u;
      if (choice) x->operands[0] = &inst(f->blocks, AIR_OP_PHI, 4, 2, &g->base, &g->base)->base;
      else x->operands[0] = &g->base;
      assert((u = uses_of_module(NULL, m)) != NULL);
      assert(field_fold_scan(u, 0) == !choice && old_field(m, g) == !choice);
   }
}
int main(void)
{
   base = malloc(ROOM);
   assert(base);
   const struct { enum air_type_kind kind; unsigned bits; } kinds[9] = { { AIR_TYPE_INT, 8 }, { AIR_TYPE_INT, 16 }, { AIR_TYPE_INT, 32 },
      { AIR_TYPE_INT, 64 }, { AIR_TYPE_POINTER, 64 }, { AIR_TYPE_INT, 1 }, { AIR_TYPE_STRUCT, 48 }, { AIR_TYPE_STRUCT, 5000 }, { AIR_TYPE_FLOAT, 32 } };
   for (unsigned i = 0; i < 9; i++) { types[i].kind = kinds[i].kind; types[i].bits = kinds[i].bits; }
   unsigned folds = 0, fields = 0, asked = 0;
   for (unsigned round = 0; round < 60000; round++) {
      at = 0; seed = round + 1; for (int i = 0; i < 4; i++) rnd(2);
      struct air_module *m = module();
      struct air_ctx c = { .m = m, .global_plan = rzalloc_array(NULL, struct air_global_plan, m->num_globals) };
      for (unsigned i = 0; i < m->num_globals; i++) {
         c.global_plan[i].class = rnd(10) ? AIR_PTR_SCRATCH : AIR_PTR_SHARED;
         c.global_plan[i].has_offset = true; c.global_plan[i].skip = rnd(20) == 0;
      }
      struct air_uses *u = uses_of_module(NULL, m);
      assert(u);
      plan_global_folding(&c, u);
      plan_field_folding(&c, u);
      for (unsigned i = 0; i < m->num_globals; i++) {
         const struct air_global_plan *pl = &c.global_plan[i];
         const struct air_type *t = m->globals[i]->value_type;
         const bool ours = !pl->skip && pl->class == AIR_PTR_SCRATCH, fold = ours && old_fold(m, i);
         const uint64_t size = t ? air_type_alloc_size(m, t) : 0;
         const bool field = ours && !fold && size && size <= 4096 && old_field(m, m->globals[i]);
         if (pl->fold != fold || pl->field_fold != field || (field && (pl->size != size || !pl->kbytes || !pl->kmask))) {
            printf("module %u variable %u: %d %d, was %d %d\n", round, i, pl->fold, pl->field_fold, fold, field);
            return 1;
         }
         folds += fold; fields += field; asked++;
      }
   }
   printf("%u variables of 60000 modules, %u values, %u read by field: the same answers\n", asked, folds, fields);
   assert(folds > 1000 && fields > 5000);
   chosen_late();
   /* numbers that are not the function's own: no list, and nothing is folded */
   at = 0; seed = 77;
   struct air_module *m = module();
   struct air_inst *in = NULL;
   for (unsigned r = 1; !in; r++) {
      at = 0; seed = r; m = module();
      for (unsigned i = 0; i < m->functions[0]->blocks[0].num_insts && !in; i++)
         if (m->functions[0]->blocks[0].insts[i]->op == AIR_OP_GEP) in = m->functions[0]->blocks[0].insts[i];
   }
   in->base.id = m->num_module_values + m->functions[0]->num_values;
   assert(!uses_of_module(NULL, m));
   struct air_ctx c = { .m = m, .global_plan = rzalloc_array(NULL, struct air_global_plan, m->num_globals) };
   plan_global_folding(&c, NULL);
   plan_field_folding(&c, NULL);
   puts("AIR: which variables are values, from one reading of the module PASS");
   return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    for name, text in HEADERS.items():
        (d / name).parent.mkdir(exist_ok=True)
        (d / name).write_text(text, encoding='utf-8')
    (d / 't.c').write_text(PROGRAM, encoding='utf-8')
    subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-I', str(d), '-I', str(AIR), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
