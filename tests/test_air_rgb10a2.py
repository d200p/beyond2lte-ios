#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 154: air.pack.unorm.rgb10a2 and air.unpack.unorm.rgb10a2, a picture's pixel of ten bits a colour in one word.

The translator's own function (scripts/mesa/air/air_intrinsics.c), with NIR's operations made on numbers at once.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
text = (ROOT / 'scripts/mesa/air/air_intrinsics.c').read_text(encoding='utf-8')
start = text.index('static bool\nrgb10a2_op(')
body = text[start:text.index('\n}\n', start) + 3]
calls = text[text.index('\nair_translate_call('):]
assert '!strcmp(n.part[2], "rgb10a2"))\n      return rgb10a2_op(c, in, op[0] == \'p\');' in calls
assert calls.index('return rgb10a2_op(') < calls.index("of Apple's pack family the norms")    # before the refusal
PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
typedef struct { unsigned num_components, bit_size; union { float f; uint32_t u; } v[4]; } nir_def;
struct nir_builder { bool exact; };
enum { AIR_VAL_SSA };
struct air_val { int kind; nir_def *ssa; };
struct air_type { unsigned bits; };
struct air_value { const struct air_type *type; nir_def *ssa; };
struct air_inst { struct air_value base; const struct air_value *operands[4]; unsigned num_operands; };
struct air_ctx { struct nir_builder b; nir_def *set; unsigned sets, errors; };
static nir_def made[64];
static unsigned count, widened, narrowed;
static nir_def *new_(struct nir_builder *b, unsigned n, unsigned bits)
{
	assert(b->exact && count < 64);
	made[count] = (nir_def){ .num_components = n, .bit_size = bits };
	return &made[count++];
}
static nir_def *f1(struct nir_builder *b, float f) { nir_def *r = new_(b, 1, 32); r->v[0].f = f; return r; }
static nir_def *u1(struct nir_builder *b, uint32_t u) { nir_def *r = new_(b, 1, 32); r->v[0].u = u; return r; }
static nir_def *nir_imm_int(struct nir_builder *b, int i) { return u1(b, (uint32_t)i); }
static nir_def *nir_imm_float(struct nir_builder *b, float f) { return f1(b, f); }
static nir_def *nir_channel(struct nir_builder *b, nir_def *x, unsigned c) { nir_def *r = new_(b, 1, x->bit_size); r->v[0] = x->v[c]; return r; }
static nir_def *nir_f2f32(struct nir_builder *b, nir_def *x) { assert(x->bit_size == 16); widened++; return f1(b, x->v[0].f); }
static nir_def *nir_f2f16(struct nir_builder *b, nir_def *x) { nir_def *r = new_(b, x->num_components, 16); narrowed++; for (int i = 0; i < 4; i++) r->v[i] = x->v[i]; return r; }
static nir_def *nir_fsat(struct nir_builder *b, nir_def *x) { assert(x->bit_size == 32); return f1(b, x->v[0].f > 0 ? x->v[0].f < 1 ? x->v[0].f : 1 : 0); }
static nir_def *nir_fmul_imm(struct nir_builder *b, nir_def *x, double y) { return f1(b, x->v[0].f * (float)y); }
static nir_def *nir_fround_even(struct nir_builder *b, nir_def *x)
{
	const float down = (float)(long)x->v[0].f, rest = x->v[0].f - down;     /* (never below nought here) */
	return f1(b, rest > 0.5f || (rest == 0.5f && ((long)down & 1)) ? down + 1 : down);
}
static nir_def *nir_f2u32(struct nir_builder *b, nir_def *x) { return u1(b, (uint32_t)x->v[0].f); }
static nir_def *nir_u2f32(struct nir_builder *b, nir_def *x) { return f1(b, (float)x->v[0].u); }
static nir_def *nir_ishl_imm(struct nir_builder *b, nir_def *x, unsigned n) { return u1(b, x->v[0].u << n); }
static nir_def *nir_ushr_imm(struct nir_builder *b, nir_def *x, unsigned n) { return u1(b, x->v[0].u >> n); }
static nir_def *nir_iand_imm(struct nir_builder *b, nir_def *x, uint32_t m) { return u1(b, x->v[0].u & m); }
static nir_def *nir_ior(struct nir_builder *b, nir_def *x, nir_def *y) { return u1(b, x->v[0].u | y->v[0].u); }
static nir_def *nir_fdiv(struct nir_builder *b, nir_def *x, nir_def *y) { return f1(b, x->v[0].f / y->v[0].f); }
static nir_def *nir_vec(struct nir_builder *b, nir_def **p, unsigned n) { nir_def *r = new_(b, n, 32); for (unsigned i = 0; i < n; i++) r->v[i] = p[i]->v[0]; return r; }
static nir_def *air_get_ssa(struct air_ctx *c, const struct air_value *v) { (void)c; return v->ssa; }
static unsigned air_nir_bit_size(struct air_ctx *c, const struct air_type *t) { (void)c; return t->bits; }
static bool air_error(struct air_ctx *c, const char *f, ...) { (void)f; c->errors++; return false; }
static struct air_val air_val_ssa(struct air_ctx *c, nir_def *d) { (void)c; return (struct air_val){ AIR_VAL_SSA, d }; }
static void air_set(struct air_ctx *c, const struct air_value *v, struct air_val to) { (void)v; c->set = to.ssa; c->sets++; }
BODY
static nir_def *run(nir_def *x, unsigned result_bits, bool pack)
{
	const struct air_type t = { result_bits };
	const struct air_value v = { NULL, x };
	struct air_inst in = { .base = { &t, NULL }, .operands = { NULL, &v }, .num_operands = 2 };
	struct air_ctx c = { .b = { .exact = false } };
	count = widened = narrowed = 0;
	assert(rgb10a2_op(&c, &in, pack) && c.sets == 1 && !c.errors && !c.b.exact);
	return c.set;
}
static uint32_t pack4(float a, float b, float g, float d, unsigned bits)
{
	nir_def x = { 4, bits, { { a }, { b }, { g }, { d } } };
	const uint32_t r = run(&x, 32, true)->v[0].u;
	assert(widened == (bits == 16 ? 4 : 0));
	return r;
}
int
main(void)
{
	assert(pack4(1, 0, 0, 0, 32) == 0x3ff && pack4(0, 1, 0, 0, 32) == 0xffc00 && pack4(0, 0, 1, 0, 16) == 0x3ff00000);
	assert(pack4(0, 0, 0, 1, 16) == 0xc0000000u && pack4(2, -1, 7, 0.34f, 32) == (0x3ffu | 0x3ff00000u | 1u << 30));
	assert(pack4(0.5f, 0, 0, 0.5f, 32) == (512u | 2u << 30));       /* 511.5 and 1.5: to the even one */
	for (uint32_t i = 0; i < 1024; i++) {
		nir_def w = { 1, 32, { { .u = i | (1023 - i) << 10 | (i * 7 & 1023) << 20 | (i & 3) << 30 } } };
		nir_def *f = run(&w, i & 1 ? 16 : 32, false);
		assert(f->num_components == 4 && f->bit_size == (i & 1 ? 16u : 32u) && narrowed == (i & 1));
		assert(f->v[0].f >= 0 && f->v[0].f <= 1 && f->v[3].f == (float)(i & 3) / 3);
		assert(pack4(f->v[0].f, f->v[1].f, f->v[2].f, f->v[3].f, 32) == w.v[0].u);       /* there and back */
	}
	nir_def three = { 3, 32, { { 0 } } };
	const struct air_type t = { 32 };
	const struct air_value v = { NULL, &three };
	struct air_inst in = { .base = { &t, NULL }, .operands = { NULL, &v }, .num_operands = 2 };
	struct air_ctx c = { .errors = 0 };
	assert(!rgb10a2_op(&c, &in, true) && !rgb10a2_op(&c, &in, false) && c.errors == 2 && !c.sets);
	printf("rgb10a2: 1024 words there and back, bounds, halves widened first: PASS\n");
	return 0;
}
'''


def run(code):
    with tempfile.TemporaryDirectory() as folder:
        source, program = Path(folder) / 't.c', Path(folder) / 't'
        source.write_text(PROGRAM.replace('BODY', code), encoding='utf-8', newline='\n')
        subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                       str(source), '-o', str(program)], check=True)
        return subprocess.run([str(program)], capture_output=True).returncode


assert run(body) == 0
for old, new in (('{ 0, 10, 20, 30 }', '{ 22, 12, 2, 0 }'), ('nir_fround_even(&c->b, x)', 'x'), ('nir_fsat(&c->b, x)', 'x')):
    assert body.count(old) == 1, old
    assert run(body.replace(old, new)) != 0, 'unnoticed: ' + new
print('air rgb10a2: 1024 words there and back, bounds, halves widened first, three broken variants noticed: PASS')
