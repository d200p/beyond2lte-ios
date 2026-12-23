#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 142: air.sincos (Metal's sincos(x, cosval)) returns the sine and writes the cosine where its pointer points.

The translator's own function (scripts/mesa/air/air_intrinsics.c) with the few calls it makes recorded instead of made.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
text = (ROOT / 'scripts/mesa/air/air_intrinsics.c').read_text(encoding='utf-8')
start = text.index('static bool\nsincos_op(')
body = text[start:text.index('\n}\n', start) + 3]
calls = text[text.index('\nair_translate_call('):]
assert calls.index('return sincos_op(c, in, &n);') < calls.index('if (!math_op(')     # math_op takes no pointer
assert '!strcmp(n.part[0], "sincos") || !strcmp(n.part[0], "fast_sincos")' in calls
PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
typedef struct { char what; int of; } nir_def;
struct nir_builder { bool exact; };
struct air_ptr { int class, at; };
enum { AIR_VAL_SSA, AIR_VAL_PTR };
struct air_val { int kind; nir_def *ssa; struct air_ptr ptr; };
struct air_value { struct air_val val; };
struct air_inst { struct air_value base; const struct air_value *operands[4]; unsigned num_operands; };
struct air_name { const char *part[2]; };
struct air_ctx { struct nir_builder b; struct air_val set; unsigned sets, stores, errors; nir_def *stored; int at; bool refuse; };
static nir_def made[8];
static unsigned count;
static nir_def *make(struct nir_builder *b, char what, nir_def *x)
{
	assert(!b->exact);
	made[count] = (nir_def){ what, x->of };
	return &made[count++];
}
static nir_def *nir_fsin(struct nir_builder *b, nir_def *x) { return make(b, 's', x); }
static nir_def *nir_fcos(struct nir_builder *b, nir_def *x) { return make(b, 'c', x); }
static struct air_val *air_get(struct air_ctx *c, const struct air_value *v) { (void)c; return v ? (struct air_val *)&v->val : NULL; }
static nir_def *air_get_ssa(struct air_ctx *c, const struct air_value *v)
{
	return air_get(c, v) != NULL && v->val.kind == AIR_VAL_SSA ? v->val.ssa : NULL;
}
static bool air_error(struct air_ctx *c, const char *f, ...) { (void)f; c->errors++; return false; }
static bool air_store_ptr(struct air_ctx *c, struct air_ptr p, nir_def *v, unsigned align)
{
	assert(align == 0);
	c->stores++; c->stored = v; c->at = p.at;
	return !c->refuse;
}
static struct air_val air_val_ssa(struct air_ctx *c, nir_def *d) { (void)c; return (struct air_val){ AIR_VAL_SSA, d, { 0, 0 } }; }
static void air_set(struct air_ctx *c, const struct air_value *v, struct air_val to) { (void)v; c->set = to; c->sets++; }
BODY
int
main(void)
{
	nir_def seven = { 'x', 7 };
	const struct air_value x = { { AIR_VAL_SSA, &seven, { 0, 0 } } }, p = { { AIR_VAL_PTR, NULL, { 1, 48 } } };
	const struct air_name name = { { "fast_sincos", "f32" } };
	struct air_inst in = { .operands = { NULL, &x, &p }, .num_operands = 3 };
	struct air_ctx c = { .b = { .exact = true } };
	assert(sincos_op(&c, &in, &name) && c.b.exact && c.sets == 1 && c.stores == 1 && !c.errors);
	assert(c.set.ssa->what == 's' && c.set.ssa->of == 7 && c.stored->what == 'c' && c.stored->of == 7 && c.at == 48);
	struct air_ctx no = { .refuse = true };
	assert(!sincos_op(&no, &in, &name) && !no.sets);
	in.operands[2] = &x;                    /* no pointer, or too few arguments: said and refused */
	struct air_ctx bad = { .errors = 0 };
	assert(!sincos_op(&bad, &in, &name) && bad.errors == 1 && !bad.stores);
	in.num_operands = 2;
	assert(!sincos_op(&bad, &in, &name) && bad.errors == 2 && !bad.stores && !bad.sets);
	puts("air.sincos: passed");
	return 0;
}
'''.replace('BODY', body)
with tempfile.TemporaryDirectory() as folder:
    source, binary = Path(folder, 'sincos.c'), Path(folder, 'sincos')
    source.write_text(PROGRAM)
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=gnu11', '-Wall', '-Wextra', '-Werror', str(source), '-o', str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True)
