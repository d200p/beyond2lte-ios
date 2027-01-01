#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 149: where an argument of a shader is, when Metal leaves the number to the pipeline (air_to_nir.c).

`[[texture(expression)]]` of the function constants names a variable that the module's constructor computes. The number
was not read and every such texture was texture 0: what VideoToolbox's scaler read and what it wrote were the same one,
and boot 157's photographs came out as they had been made, all zeros, a green sheet. Here a module as Metal writes it:
textures numbered one after the other, only the ones the pipeline has. And what VideoToolbox's own has besides: a constructor
that begins with a switch over the pictures' formats, a number chosen by the way through it, and a variable named through a
bitcast (typed pointers)."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
AIR = ROOT / 'scripts/mesa/air'
SRC = (AIR / 'air_to_nir.c').read_text(encoding='utf-8')


def part(begin, end):
    a = SRC.index(begin)
    return SRC[a:SRC.index(end, a)]


PIECES = (part('static const char *\nmd_str(', '/* -- stage ---') +
          part('/* the index !air.function_constants gives this global, or -1 */', '/* The NAME and the required-ness of a function constant') +
          part('enum air_place {', 'static bool\ntranslate_resource('))

# every argument that takes a place asks here: a number alone (md_key_int) is how they were all 0
assert 'md_key_int(node, "air.location_index"' not in SRC
interface = part('static bool\ntranslate_resource(', '/* A TILE SHADER')
assert interface.count('location_index(c, node, ') == 3 and interface.count('if (place == PLACE_REFUSED)') == 3
assert interface.count('place == PLACE_FOUND') == 4        # and one the pipeline leaves out is no resource
assert re.search(r'md_attr_int\(c, node, li \+ 1, &set_index\)', part('translate_argument_buffer(struct', 'static unsigned\nargbuf_index_class'))

PROGRAM = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
typedef struct no_file FILE;      /* the little C library these tests have there */
#endif
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define BITFIELD64_MASK(b) ((b) >= 64 ? ~0ull : (1ull << (b)) - 1)
#include "air_module.h"
struct air_constant_value { unsigned index; uint64_t bits, bits_hi; bool supplied; };
struct air_options { unsigned num_constants; const struct air_constant_value *constants; };
struct air_init;
struct air_ctx { const struct air_module *m; const struct air_options *options; void *mem_ctx; struct air_init *init; char error[256]; };
static uint64_t room[1 << 16]; static size_t taken;      /* one pipeline's memory */
static void *fresh(size_t n) { n = (n + 7) / 8; assert(taken + n <= 1 << 16); void *p = room + taken; taken += n; return memset(p, 0, 8 * n); }
#define rzalloc(ctx, type) ((void)(ctx), (type *)fresh(sizeof(type)))
#define rzalloc_array(ctx, type, n) ((void)(ctx), (type *)fresh(sizeof(type) * (size_t)(n)))
static bool air_error(struct air_ctx *c, const char *format, ...)
{ va_list ap; va_start(ap, format); vsnprintf(c->error, sizeof c->error, format, ap); va_end(ap); return false; }
const char *air_md_string(const struct air_md *md) { return md && md->kind == AIR_MD_STRING ? md->str : NULL; }
""" + PIECES + r"""
/* ---- a module, by hand ---- */
static const struct air_type I32 = { .kind = AIR_TYPE_INT, .bits = 32 }, I1 = { .kind = AIR_TYPE_INT, .bits = 1 }, NONE = { .kind = AIR_TYPE_VOID };
enum { HAVE = 8, MOST = 400 };
static struct air_constant numbers[MOST]; static unsigned nn;
static struct air_inst insts[MOST], *order[MOST]; static unsigned ni;
static struct air_value *slots[4 * MOST]; static unsigned ns;
static struct air_md mds[MOST]; static struct air_md *ops[4 * MOST]; static unsigned nm, no;
static struct air_global globals[64]; static unsigned ng;
static struct air_block *here;                           /* the block that is being written */

static struct air_value *num(const struct air_type *t, uint64_t u)
{ struct air_constant *k = &numbers[nn++]; assert(nn < MOST); k->base.kind = AIR_VALUE_CONSTANT; k->base.type = t; k->ckind = AIR_CONST_INT; k->u = u; return &k->base; }
static struct air_global *var(const struct air_type *t, const char *name)
{ struct air_global *g = &globals[ng++]; assert(ng <= 64); g->base.kind = AIR_VALUE_GLOBAL; g->base.name = name; g->base.id = 7 + ng; g->value_type = t; return g; }
static struct air_value *op(enum air_opcode o, unsigned sub, const struct air_type *t, unsigned n, struct air_value *a, struct air_value *b, struct air_value *c)
{ struct air_inst *in = &insts[ni]; order[ni++] = in; assert(ni < MOST); in->base.kind = AIR_VALUE_INSTRUCTION; in->base.type = t; in->op = o; in->sub = sub; in->parent = here;
  here->num_insts++;
  in->num_operands = n; in->operands = &slots[ns]; slots[ns++] = a; if (n > 1) slots[ns++] = b; if (n > 2) slots[ns++] = c; return &in->base; }
static void block_at(struct air_block *b) { here = b; b->insts = &order[ni]; b->num_insts = 0; }
static struct air_block *to[64]; static unsigned nt;
static struct air_value *leads(struct air_value *v, unsigned n, struct air_block **where)
{ struct air_inst *in = (struct air_inst *)v; in->num_targets = n; in->targets = &to[nt]; memcpy(in->targets, where, n * sizeof *where); nt += n; return v; }
static struct air_value *through_a_bitcast(struct air_global *g)
{ struct air_constant *k = &numbers[nn++]; k->base.kind = AIR_VALUE_CONSTANT; k->base.type = g->base.type; k->ckind = AIR_CONST_EXPR; k->expr_op = AIR_OP_CAST;
  k->expr_sub = AIR_CAST_BITCAST; k->num_operands = 1; k->operands = &slots[ns]; slots[ns++] = &g->base; return &k->base; }
static struct air_value *load(struct air_global *g) { return op(AIR_OP_LOAD, 0, g->value_type, 1, &g->base, NULL, NULL); }
static struct air_md *str(const char *s) { struct air_md *m = &mds[nm++]; assert(nm < MOST); m->kind = AIR_MD_STRING; m->str = s; m->len = (unsigned)strlen(s); return m; }
static struct air_md *val(struct air_value *v) { struct air_md *m = &mds[nm++]; assert(nm < MOST); m->kind = AIR_MD_VALUE; m->value = v; return m; }
static struct air_md *node(unsigned n, struct air_md **with)
{ struct air_md *m = &mds[nm++]; assert(nm < MOST); m->kind = AIR_MD_NODE; m->num_ops = n; m->ops = &ops[no]; memcpy(m->ops, with, n * sizeof *with); no += n; return m; }
#define NODE(...) node(sizeof((struct air_md *[]){ __VA_ARGS__ }) / sizeof(struct air_md *), (struct air_md *[]){ __VA_ARGS__ })

int main(void)
{
   /* eight textures, each behind a constant of its own; the n-th's place counts the ones before it that are there */
   struct air_global *has[HAVE], *pred[HAVE], *place[HAVE];
   struct air_md *constants[HAVE], *argument[HAVE];
   static struct air_function on = { .base = { .kind = AIR_VALUE_FUNCTION, .name = "air.normalize_function_constant_predicate.i1" }, .is_declaration = true };
   for (unsigned i = 0; i < HAVE; i++) {
      has[i] = var(&I1, "has"); pred[i] = var(&I1, "__metal_implicit_fc_pred"); place[i] = var(&I32, "__metal_implicit_attr_int_expr");
      constants[i] = NODE(val(&has[i]->base), str("bool"), str("has"), val(num(&I32, 100 + i)), val(num(&I1, 0)));
   }
   struct air_block block = { 0 };
   block_at(&block);
   for (unsigned i = 0; i < HAVE; i++) {
      op(AIR_OP_STORE, 0, &NONE, 2, op(AIR_OP_CALL, 0, &I1, 2, &on.base, load(has[i]), NULL), &pred[i]->base, NULL);
      struct air_value *sum = num(&I32, 0);
      for (unsigned k = 0; k < i; k++)
         sum = op(AIR_OP_BINOP, AIR_BINOP_ADD, &I32, 2, sum, op(AIR_OP_CAST, AIR_CAST_ZEXT, &I32, 1, load(has[k]), NULL, NULL), NULL);
      op(AIR_OP_STORE, 0, &NONE, 2, sum, &place[i]->base, NULL);
      argument[i] = NODE(val(num(&I32, i)), str("air.function_constant"), NODE(val(&pred[i]->base), str("bool"), str("has")), str("air.texture"),
         str("air.location_index"), val(&place[i]->base), val(num(&I32, 1)), str("air.sample"), str("air.arg_name"), str("in"));
   }
   op(AIR_OP_RET, 0, &NONE, 1, NULL, NULL, NULL);

   /* the other constructor: switch (format) { case 1: 3; case 2: 5; default: 7 }, and one texture more where there is the first */
   struct air_global *format = var(&I32, "format"), *chosen = var(&I32, "chosen"), *after = var(&I32, "after"), *lost = var(&I32, "lost");
   struct air_block way[5] = { { 0 } }, turn[2] = { { 0 } };
   block_at(&way[0]);
   leads(op(AIR_OP_SWITCH, 0, &NONE, 3, op(AIR_OP_LOAD, 0, &I32, 1, through_a_bitcast(format), NULL, NULL), num(&I32, 1), num(&I32, 2)), 3,
         (struct air_block *[]){ &way[3], &way[1], &way[2] });
   for (unsigned i = 1; i < 4; i++) {
      block_at(&way[i]);
      leads(op(AIR_OP_BR, 0, &NONE, 1, NULL, NULL, NULL), 1, (struct air_block *[]){ &way[4] });
   }
   block_at(&way[4]);
   struct air_value *phi = leads(op(AIR_OP_PHI, 0, &I32, 3, num(&I32, 3), num(&I32, 5), num(&I32, 7)), 3, (struct air_block *[]){ &way[1], &way[2], &way[3] });
   op(AIR_OP_STORE, 0, &NONE, 2, phi, &chosen->base, NULL);
   op(AIR_OP_STORE, 0, &NONE, 2, op(AIR_OP_BINOP, AIR_BINOP_ADD, &I32, 2, phi, op(AIR_OP_CAST, AIR_CAST_ZEXT, &I32, 1, load(has[0]), NULL, NULL), NULL),
      through_a_bitcast(after), NULL);
   op(AIR_OP_RET, 0, &NONE, 1, NULL, NULL, NULL);
   /* and one that goes round for ever: nothing of it is known */
   block_at(&turn[0]);
   op(AIR_OP_STORE, 0, &NONE, 2, num(&I32, 4), &lost->base, NULL);
   leads(op(AIR_OP_BR, 0, &NONE, 1, NULL, NULL, NULL), 1, (struct air_block *[]){ &turn[1] });
   block_at(&turn[1]);
   leads(op(AIR_OP_BR, 0, &NONE, 1, NULL, NULL, NULL), 1, (struct air_block *[]){ &turn[0] });
#define COMPUTED(g) NODE(val(num(&I32, 0)), str("air.texture"), str("air.location_index"), val(&(g)->base), val(num(&I32, 1)), str("air.arg_name"), str("in"))
   struct air_md *known[HAVE + 1];
   memcpy(known, constants, sizeof constants);
   known[HAVE] = NODE(val(&format->base), str("uint"), str("format"), val(num(&I32, 50)), val(num(&I1, 0)));
   struct air_function start = { .base = { .kind = AIR_VALUE_FUNCTION, .name = "init" }, .section = "air.static_init", .num_blocks = 1, .blocks = &block };
   struct air_function second = { .base = { .kind = AIR_VALUE_FUNCTION, .name = "init" }, .section = "air.static_init", .num_blocks = 5, .blocks = way };
   struct air_function third = { .base = { .kind = AIR_VALUE_FUNCTION, .name = "init" }, .section = "air.static_init", .num_blocks = 2, .blocks = turn };
   struct air_function *functions[] = { &start, &on, &second, &third };
   struct air_named_md named = { "air.function_constants", HAVE + 1, known };
   struct air_module m = { .num_functions = 4, .functions = functions, .num_module_values = 7 + 64, .num_named_md = 1, .named_md = &named };

   /* every choice of the eight: the ones that are there are numbered in a row, no two alike, and the others have no place */
   for (unsigned mask = 0; mask < 1u << HAVE; mask++) {
      struct air_constant_value given[HAVE];
      for (unsigned i = 0; i < HAVE; i++)
         given[i] = (struct air_constant_value){ .index = 100 + i, .bits = mask >> i & 1, .supplied = true };
      const struct air_options options = { HAVE, given };
      struct air_ctx c = { .m = &m, .options = &options };
      taken = 0;
      unsigned next = 0;
      for (unsigned i = 0; i < HAVE; i++) {
         uint64_t index = 77;
         const enum air_place p = location_index(&c, argument[i], 32, &index);
         assert(p == (mask >> i & 1 ? PLACE_FOUND : PLACE_LEFT_OUT));
         if (p == PLACE_FOUND)
            assert(index == next++);
      }
      assert(c.error[0] == 0);
      /* past what the encoders have: refused, and said */
      uint64_t index;
      if (mask == 0xff)
         assert(location_index(&c, argument[7], 7, &index) == PLACE_REFUSED && strstr(c.error, "at place 7, of 7"));
   }

   const struct air_options nothing = { 0, NULL };
   struct air_ctx c = { .m = &m, .options = &nothing };
   taken = 0;
   uint64_t index = 5;
   /* a number is a number, whatever the predicate says; no key at all is 0, as it was */
   struct air_md *plain = NODE(val(num(&I32, 0)), str("air.texture"), str("air.location_index"), val(num(&I32, 9)), val(num(&I32, 1)));
   assert(location_index(&c, plain, 32, &index) == PLACE_FOUND && index == 9);
   assert(location_index(&c, NODE(val(num(&I32, 0)), str("air.texture")), 32, &index) == PLACE_FOUND && index == 0);
   /* a computed place that cannot be computed is not texture 0: refused by name */
   assert(location_index(&c, argument[3], 32, &index) == PLACE_REFUSED && strstr(c.error, "argument in has a computed place"));

   /* the way through a switch: each format has its number, and what is counted on from it */
   for (unsigned i = 0; i < 8; i++) {
      const unsigned kind = i / 2, want = kind == 1 ? 3 : kind == 2 ? 5 : 7;
      const struct air_constant_value given[2] = { { .index = 50, .bits = kind, .supplied = true }, { .index = 100, .bits = i & 1, .supplied = true } };
      const struct air_options both = { 2, given };
      struct air_ctx d = { .m = &m, .options = &both };
      taken = 0;
      assert(location_index(&d, COMPUTED(after), 32, &index) == PLACE_FOUND && index == want + (i & 1));
      assert(location_index(&d, COMPUTED(chosen), 32, &index) == PLACE_FOUND && index == want && d.error[0] == 0);
      assert(location_index(&d, COMPUTED(lost), 32, &index) == PLACE_REFUSED && strstr(d.error, "computed place"));
   }
   /* no format given: which way it goes is not known, and no way is taken for it */
   c = (struct air_ctx){ .m = &m, .options = &nothing };
   taken = 0;
   assert(location_index(&c, COMPUTED(chosen), 32, &index) == PLACE_REFUSED);
   puts("the arguments' places: 256 pipelines of a shader that numbers its own textures, none twice, none at 0 for want of an answer");
   return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 't.c').write_text(PROGRAM, encoding='utf-8')
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Wno-unused-function', '-Werror', '-fsanitize=address,undefined', '-I' + str(AIR),
                    str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
