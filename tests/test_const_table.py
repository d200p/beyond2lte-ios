#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 146: a table of constants read at a computed place (scripts/mesa/b2l-target/b2l_const_table.h).

Boot 153: the Pride wallpaper's extension ended in Panfrost's compiler, which has no code for NIR's load_constant. Mesa's
headers are not here, so NIR is a short stand-in whose values are functions of one number, the place: every read made a
choice is evaluated at every place the table has and at places past its end. Checked: the values, with every width, number
of parts, base and alignment; that a place known beforehand becomes plain values; how many compares one value goes through;
that a table too large, or a read of nothing, is left and counted. The real NIR and Panfrost's compiler run the same in the
Mesa workflow (b2l_pass_check.c, check_tables).

Round 179: several tables one after another, each read in its own only, at places made of an index times a struct's size and
what lies in front of it: the values, how few places are looked at, and an index that has gone round the end of its bits. The
variants in which one of those is left out have to be noticed.

And patch_bi_unhandled.py: what it looks for has to be there once, it changes nothing the second time, and the operation the
compiler does not know gives a value in every case.
"""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
NIR = r"""
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NIR_MAX_VEC_COMPONENTS 16
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define DIV_ROUND_UP(a, b) (((a) + (b) - 1) / (b))
typedef struct nir_def { unsigned bit_size, num_components; int op; uint64_t v; struct nir_def *s[16]; } nir_def;
enum { IMM, PLACE, IADD, USHR, ULT, SEL, VEC, ADD, MUL, SHL, CUT, WIDE };
typedef struct { nir_def *ssa; } nir_src;
typedef struct { bool gone; } nir_instr;
enum { nir_intrinsic_load_constant, nir_intrinsic_load_ubo, nir_metadata_control_flow };
typedef struct { nir_instr instr; int intrinsic; nir_def def; nir_src src[1]; unsigned base, range, mul, off; nir_def *now; } nir_intrinsic_instr;
typedef struct { void *constant_data; unsigned constant_data_size; nir_intrinsic_instr *in; unsigned n; } nir_shader;
typedef struct { nir_shader *shader; int cursor; } nir_builder;
static inline unsigned nir_intrinsic_base(nir_intrinsic_instr *i) { return i->base; }
static inline unsigned nir_intrinsic_range(nir_intrinsic_instr *i) { return i->range; }
static inline unsigned nir_intrinsic_align_mul(nir_intrinsic_instr *i) { return i->mul; }
static inline unsigned nir_intrinsic_align_offset(nir_intrinsic_instr *i) { return i->off; }
static inline bool nir_src_is_const(nir_src s) { return s.ssa->op == IMM; }
static inline uint64_t nir_src_as_uint(nir_src s) { return s.ssa->v; }
static inline int nir_before_instr(nir_instr *i) { (void)i; return 0; }
static inline void nir_instr_remove(nir_instr *i) { assert(!i->gone); i->gone = true; }
static inline void ralloc_free(void *p) { free(p); }
static inline unsigned util_logbase2(unsigned n) { unsigned r = 0; while (n >>= 1) r++; return r; }
static nir_def pool[1 << 20]; static unsigned used, selects;
static inline nir_def *mk(int op, unsigned bits, unsigned n) { nir_def *d = &pool[used++]; assert(used < 1 << 20); *d = (nir_def){ .bit_size = bits, .num_components = n, .op = op }; return d; }
static inline nir_def *nir_imm_intN_t(nir_builder *b, uint64_t v, unsigned bits) { (void)b; assert(bits == 64 || v >> bits == 0); nir_def *d = mk(IMM, bits, 1); d->v = v; return d; }
static inline nir_def *nir_iadd_imm(nir_builder *b, nir_def *x, uint64_t y) { (void)b; if (!y) return x; nir_def *d = mk(IADD, 32, 1); d->s[0] = x; d->v = y; return d; }
static inline nir_def *nir_ushr_imm(nir_builder *b, nir_def *x, unsigned y) { (void)b; if (!y) return x; nir_def *d = mk(USHR, 32, 1); d->s[0] = x; d->v = y; return d; }
static inline nir_def *nir_ult(nir_builder *b, nir_def *x, nir_def *y) { (void)b; assert(x->bit_size == y->bit_size); nir_def *d = mk(ULT, 1, 1); d->s[0] = x; d->s[1] = y; return d; }
static inline nir_def *nir_bcsel(nir_builder *b, nir_def *c, nir_def *x, nir_def *y) { (void)b; assert(c->bit_size == 1 && x->bit_size == y->bit_size); selects++; nir_def *d = mk(SEL, x->bit_size, 1); d->s[0] = c; d->s[1] = x; d->s[2] = y; return d; }
static inline nir_def *nir_vec(nir_builder *b, nir_def **p, unsigned n) { (void)b; nir_def *d = mk(VEC, p[0]->bit_size, n); for (unsigned i = 0; i < n; i++) { assert(p[i]->bit_size == d->bit_size); d->s[i] = p[i]; } return d; }
/* the numbers a place is made of */
typedef struct { nir_def *def; unsigned comp; } nir_scalar;
enum { nir_op_none, nir_op_iadd, nir_op_imul, nir_op_ishl, nir_op_u2u32, nir_op_i2i32, nir_op_u2u64, nir_op_i2i64 };
static inline nir_scalar nir_get_scalar(nir_def *d, unsigned c) { return (nir_scalar){ d, c }; }
static inline bool nir_scalar_is_const(nir_scalar s) { return s.def->op == IMM; }
static inline uint64_t nir_scalar_as_uint(nir_scalar s) { return s.def->v; }
static inline int64_t nir_scalar_as_int(nir_scalar s) { const unsigned up = 64 - s.def->bit_size; return (int64_t)(s.def->v << up) >> up; }
static inline bool nir_scalar_is_alu(nir_scalar s) { return s.def->op >= ADD; }
static inline int nir_scalar_alu_op(nir_scalar s) { return s.def->op == ADD ? nir_op_iadd : s.def->op == MUL ? nir_op_imul : s.def->op == SHL ? nir_op_ishl : s.def->op == WIDE ? nir_op_u2u32 : nir_op_none; }
static inline nir_scalar nir_scalar_chase_alu_src(nir_scalar s, unsigned i) { return (nir_scalar){ s.def->s[i], 0 }; }
static inline nir_def *op2(int op, nir_def *x, nir_def *y) { nir_def *d = mk(op, x->bit_size, 1); d->s[0] = x; d->s[1] = y; return d; }
static inline nir_def *op1(int op, nir_def *x, unsigned bits) { nir_def *d = mk(op, bits, 1); d->s[0] = x; return d; }
static nir_intrinsic_instr *current;
static inline void nir_def_rewrite_uses(nir_def *a, nir_def *b) { assert(a == &current->def && a->bit_size == b->bit_size && a->num_components == b->num_components); current->now = b; }
static inline bool nir_shader_intrinsics_pass(nir_shader *s, bool (*f)(nir_builder *, nir_intrinsic_instr *, void *), int m, void *data) {
 (void)m; bool any = false; nir_builder b = { s, 0 };
 for (unsigned i = 0; i < s->n; i++) { current = &s->in[i]; any |= f(&b, current, data); }
 return any; }
"""
TEST = r"""
#include "b2l_const_table.h"
static unsigned steps;
static uint64_t value(const nir_def *d, uint32_t place) {
 switch (d->op) {
 case IMM: return d->v;
 case PLACE: return place;
 case IADD: return (uint32_t)(value(d->s[0], place) + d->v);
 case USHR: return (uint32_t)value(d->s[0], place) >> d->v;
 case ULT: steps++; return value(d->s[0], place) < value(d->s[1], place);
 case SEL: return value(d->s[0], place) ? value(d->s[1], place) : value(d->s[2], place);
 case ADD: return (uint32_t)(value(d->s[0], place) + value(d->s[1], place));
 case MUL: return (uint32_t)(value(d->s[0], place) * value(d->s[1], place));
 case SHL: return (uint32_t)(value(d->s[0], place) << value(d->s[1], place));
 case CUT: return value(d->s[0], place) & 0xff;
 case WIDE: return value(d->s[0], place);
 }
 assert(!"a vector"); return 0;
}
static uint32_t state = 1;
static unsigned rnd(unsigned n) { state = state * 1664525u + 1013904223u; return (state >> 8) % n; }
static nir_def place_ = { .bit_size = 32, .num_components = 1, .op = PLACE };
static nir_shader shader(unsigned size, unsigned n, bool flat) {
 nir_shader s = { malloc(size), size, calloc(n, sizeof(nir_intrinsic_instr)), n };
 for (unsigned i = 0; i < size; i++) ((uint8_t *)s.constant_data)[i] = flat ? 7 : (uint8_t)rnd(256);
 return s;
}
static nir_def *in_now(const nir_shader *s) { return s->in[0].now->s[0]; }
int main(void) {
 for (unsigned k = 0; k < 3000; k++) {
  const unsigned bits = 8u << rnd(4), per = bits / 8, comps = 1 + rnd(4), apart = 1u << rnd(6), size = per * comps + rnd(400);
  const bool known = k % 5 == 4, flat = k % 11 == 0;
  nir_shader s = shader(size, 1, flat); nir_intrinsic_instr *in = s.in; uint8_t *copy = malloc(size); memcpy(copy, s.constant_data, size);
  const unsigned base = rnd(3) ? 0 : apart * rnd((size - per * comps) / apart + 1), last = (size - base - per * comps) / apart;
  nir_def fixed = { .bit_size = 32, .num_components = 1, .op = IMM, .v = apart * rnd(last + 1) };
  *in = (nir_intrinsic_instr){ .intrinsic = nir_intrinsic_load_constant, .def = { .bit_size = bits, .num_components = comps },
   .src = { { known ? &fixed : &place_ } }, .base = base, .mul = apart };
  used = selects = 0;
  const struct b2l_const_tables t = b2l_const_tables(&s);
  assert(t.reads == 1 && !t.left && in->instr.gone && in->now->op == VEC && !s.constant_data && !s.constant_data_size);
  assert(known || t.places == (size - base + apart - 1) / apart);
  if (known || flat) assert(known ? !selects : selects <= 2 * 8 * comps);          /* all the same but the bytes past the end */
  for (unsigned i = 0; i <= last; i++) {
   if (known && i * apart != fixed.v) continue;
   for (unsigned c = 0; c < comps; c++) {
    uint64_t want = 0; for (unsigned j = 0; j < per; j++) want |= (uint64_t)copy[base + i * apart + c * per + j] << (8 * j);
    steps = 0; assert(value(in->now->s[c], i * apart) == want); assert(steps <= 9);          /* 400 places: 9 halvings */
   }
  }
  if (!known) for (unsigned c = 0; c < comps; c++) (void)value(in->now->s[c], 0x7ffffff0u);      /* past the end: a value */
  free(copy); free(s.in);
 }
 /* the wallpaper's: 11 half3, 8 bytes apart: ten choices for each part at most */
 { nir_shader s = shader(88, 1, false); used = selects = 0;
   s.in[0] = (nir_intrinsic_instr){ .intrinsic = nir_intrinsic_load_constant, .def = { .bit_size = 16, .num_components = 3 }, .src = { { &place_ } }, .mul = 8 };
   const struct b2l_const_tables t = b2l_const_tables(&s); assert(t.reads == 1 && t.places == 11 && selects <= 30); free(s.in); }
 /* round 179: three tables in one; each is read at [(index + before) * struct + field] of its own alone */
 for (unsigned k = 0; k < 4000; k++) {
  const unsigned per = 1u << rnd(4), one = per * (1 + rnd(9)), n = 2 + rnd(30), lead = 8 * rnd(20), tail = 8 * rnd(20);
  const unsigned table = one * n, field = per * rnd(one / per), before = rnd(3);
  nir_shader s = shader(lead + table + tail, 1, false); uint8_t *copy = malloc(s.constant_data_size + 8); memcpy(copy, s.constant_data, s.constant_data_size);
  used = selects = 0;
  nir_builder b = { &s, 0 };
  nir_def *minus = nir_imm_intN_t(&b, (uint32_t)-(int)(before * one), 32), *less = nir_imm_intN_t(&b, (uint32_t)-(int)before, 32);
  nir_def *size = nir_imm_intN_t(&b, one, 32), *in_it = nir_imm_intN_t(&b, field, 32), *at;
  const unsigned how = rnd(4);
  /* (i - before) * one + field; i * one + field - before * one; the same from a smaller index; i * 3 in 8 bits that go round */
  if (how == 0) at = op2(ADD, op2(MUL, op2(ADD, &place_, less), size), in_it);
  else if (how == 1) at = op2(ADD, op2(ADD, op2(MUL, size, &place_), in_it), minus);
  else if (how == 2) at = op2(ADD, op2(MUL, op1(WIDE, op1(CUT, &place_, 8), 32), size), in_it);
  else at = op2(ADD, op2(MUL, op1(WIDE, op1(CUT, op2(MUL, &place_, nir_imm_intN_t(&b, 3, 32)), 8), 32), size), in_it);
  s.in[0] = (nir_intrinsic_instr){ .intrinsic = nir_intrinsic_load_constant, .def = { .bit_size = 8 * per, .num_components = 1 },
   .src = { { at } }, .base = lead, .range = table, .mul = rnd(2) ? per : 1 };
  const struct b2l_const_tables t = b2l_const_tables(&s);
  assert(t.reads == 1 && !t.left);
  if (per > 1) assert(t.places <= n);                                              /* one place a struct */
  else assert(t.places <= table);
  for (unsigned i = 0; i < 256; i++) {
   const uint64_t where = value(at, i); if (where >= table) continue;
   uint64_t want = 0; for (unsigned j = 0; j < per; j++) want |= (uint64_t)copy[lead + where + j] << (8 * j);
   assert(value(in_now(&s), i) == want);
  }
  free(copy); free(s.in);
 }
 /* the index times three goes round in its own 32 bits: nothing but the struct's four bytes may be made of it */
 { nir_shader s = shader(40, 1, false); uint8_t copy[40]; memcpy(copy, s.constant_data, 40); used = selects = 0; nir_builder b = { &s, 0 };
   nir_def *at = op2(SHL, op2(MUL, &place_, nir_imm_intN_t(&b, 3, 32)), nir_imm_intN_t(&b, 2, 32));
   s.in[0] = (nir_intrinsic_instr){ .intrinsic = nir_intrinsic_load_constant, .def = { .bit_size = 32, .num_components = 1 }, .src = { { at } }, .mul = 4, .range = 40 };
   (void)b2l_const_tables(&s);
   const uint32_t round = 0x55555556u; assert(value(at, round) == 8);
   uint32_t want; memcpy(&want, copy + 8, 4); assert(value(in_now(&s), round) == want); free(s.in); }
 /* another operation is not touched; no data, and a table too large, are left and counted, the data too */
 { nir_shader s = shader(16, 2, false); s.in[0] = (nir_intrinsic_instr){ .intrinsic = nir_intrinsic_load_ubo };
   s.in[1] = (nir_intrinsic_instr){ .intrinsic = nir_intrinsic_load_constant, .def = { .bit_size = 32, .num_components = 1 }, .src = { { &place_ } }, .mul = 4 };
   struct b2l_const_tables t = b2l_const_tables(&s); assert(t.reads == 1 && !t.left && !s.in[0].instr.gone && s.in[1].instr.gone);
   s.in[1].instr.gone = false; t = b2l_const_tables(&s); assert(!t.reads && t.left == 1 && !s.in[1].instr.gone); free(s.in); }
 { nir_shader s = shader(4 * B2L_TABLE_PLACES + 4, 1, false);
   s.in[0] = (nir_intrinsic_instr){ .intrinsic = nir_intrinsic_load_constant, .def = { .bit_size = 32, .num_components = 1 }, .src = { { &place_ } }, .mul = 4 };
   struct b2l_const_tables t = b2l_const_tables(&s); assert(!t.reads && t.left == 1 && s.constant_data_size); free(s.constant_data); free(s.in); }
 puts("test_const_table: ok"); return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "compiler/nir").mkdir(parents=True)
    (tmp / "compiler/nir/nir.h").write_text(NIR)
    (tmp / "compiler/nir/nir_builder.h").write_text('#include "nir.h"\n')
    (tmp / "t.c").write_text(TEST)
    header = (ROOT / "scripts/mesa/b2l-target/b2l_const_table.h").read_text(encoding="utf-8")

    def run(text):
        (tmp / "b2l_const_table.h").write_text(text, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(tmp),
                        str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
        return subprocess.run([str(tmp / "t")], capture_output=True, text=True)

    done = run(header)
    assert done.returncode == 0, done.stderr
    print(done.stdout.strip())
    for good, bad in (("range != 0 && range < size - base ? range : size - base", "range > size ? 0 : size - base"),       # the next tables too
                      ("nir_intrinsic_range(in);", "nir_intrinsic_range(in) - 1;"),
                      ("size, base + first +", "size, first +"),                                       # another table's values
                      ("apart &= 0u - apart;\n\t\t*first = a * times;", "*first = a * times;"),        # an index gone round
                      ("((from % apart) + apart) % apart", "from"),                                    # less than nothing in front
                      ("(uint64_t)i * apart + c", "(uint64_t)i * aligned + c")):                         # one struct's values
        assert header.count(good) == 1, good
        assert run(header.replace(good, bad)).returncode != 0, f"not noticed: {bad}"

sys.path.insert(0, str(ROOT / "scripts/mesa/b2l-drm"))
import patch_bi_unhandled as p
given = sys.argv[1] if len(sys.argv) > 1 else None      # Mesa's own bifrost_compile.c, when there is one
text = Path(given).read_text(encoding="utf-8") if given else p.HEAD + "   switch (x) {\n" + p.OLD
done = p.patch(text)
assert done != text and p.patch(done) == done and done.count(p.MARK) == 1 and done.count("b2l_compiler_says(") == 1
assert "assert(0)" not in done[done.index(p.MARK):done.index(p.MARK) + 900]
assert done.count("{") - done.count("}") == text.count("{") - text.count("}")
for broken in (text.replace("Unhandled intrinsic", "x"), text.replace("bi_emit_intrinsic(", "y(")):
    try:
        p.patch(broken)
    except SystemExit:
        continue
    raise AssertionError("a text that is not Mesa's was changed")
# round 147: demote (Metal's discard_fragment) has terminate's code, and the phone's compiled shaders are renewed for it
import patch_bi_demote as d
if not given:
    text = "".join(f"{old}      break;\n\n" for old, _ in d.CASES)
done = d.patch(text)
assert d.patch(done) == done and done.count("nir_intrinsic_demote_if:") == 1 and p.MARK not in d.patch(text)
for word in ("terminate", "terminate_if"):
    assert f"case nir_intrinsic_{word.replace('terminate', 'demote')}:" in done.split(f"   case nir_intrinsic_{word}:")[0].rsplit("break;", 1)[-1]
for broken in (text.replace("bi_discard_b32", "x"), text + "   case nir_intrinsic_demote:\n"):
    try:
        d.patch(broken)
    except SystemExit:
        continue
    raise AssertionError("a compiler that has its own code for demote was changed")
mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
build = (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text(encoding="utf-8")
translate = mtl[mtl.index("f->nir = air_to_nir("):]
assert translate.index("b2l_const_tables(f->nir)") < translate.index("tidy(f->nir)") < translate.index("function_to_disk(")
assert "b2l_compiler_says = compiler_says;" in mtl and "patch_bi_unhandled.py" in build and "b2l_const_table.h" in build
assert "patch_bi_demote.py" in build and build.index("patch_bi_demote.py") < build.index("cache_id=$(")
assert "! -name patch_bi_unhandled.py" in build        # the shaders the phone has compiled stay good
# Round 146, the frontend's part (tests/air/*.ll run in the Mesa workflow): the size that says "no buffer" is given to that
# binding alone, and it lies inside the zeros
air = (ROOT / "scripts/mesa/air/air_to_nir.c").read_text(encoding="utf-8")
assert mtl.count("buffer_size = AIR_NO_BUFFER_BYTES") == 1 and "== AIR_NO_BUFFER_BYTES) {" in mtl
assert "AIR_NO_BUFFER_BYTES)" in air and "tests/air/*.ll" in build and len(list((ROOT / "tests/air").glob("*.ll"))) == 22
print("test_const_table: the compiler's patch and the sources ok")
