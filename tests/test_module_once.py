#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 139: b2l_mtl.c reads a function's module once, also one the reader does not take (Weather, boot 142)."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')


def body(name):
    m = re.search(r'^static [^;{}]*\n' + name + r'\([^;{}]*\)\n\{.*?^\}\n', SRC, re.S | re.M)
    assert m, name + ' not found'
    return m.group(0)


FUNCTION = re.search(r'^struct b2l_mtl_function \{.*?^\};\n', SRC, re.S | re.M).group(0)
LIBRARY = re.search(r'^struct b2l_mtl_library \{.*?^\};\n', SRC, re.S | re.M).group(0)
PROGRAM = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
struct obj { int n; void (*gone)(void *); };
struct b2l_mtl_device;
typedef struct nir_shader nir_shader;
struct air_shader_info { int unused; };
struct air_module { int id; };
struct air_constant_value { unsigned index; uint64_t bits, bits_hi; bool supplied; };
struct air_constant_decl { unsigned index; const char *name, *type_name; bool required; };
struct air_metallib_function { const char *name; const void *bitcode; size_t bitcode_size; };
struct air_metallib { unsigned num_functions; struct air_metallib_function *functions; };
struct b2l_mtl_constant { int32_t index; const char *name; const void *bytes; size_t size; };
enum { STALL_FUNCTION };
static void stall_add(int what, uint64_t us) { (void)what; (void)us; }
static uint64_t now_us(void) { static uint64_t t; return t += 1000; }
static void obj_init(struct obj *o, void (*gone)(void *)) { o->n = 1; o->gone = gone; }
#define obj_ref(o) ((o)->base.n++, (o))
static void *ralloc_context(const void *c) { (void)c; return calloc(1, 16); }
#define rzalloc_array(c, t, n) ((void)(c), (t *)calloc((n), sizeof(t)))
static char noted[256];
static void b2l_drm_note(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(noted, sizeof(noted), f, a); va_end(a); }
static void say(char *why, size_t n, const char *f, ...) { va_list a; va_start(a, f); if (why) vsnprintf(why, n, f, a); va_end(a); }
static void function_destroy(void *f) { (void)f; }
#ifndef __APPLE__
#define pthread_mutex_init(m, a) ((void)(m), (void)(a))
#endif
/* Function 0 is read, function 1 is not taken; every look at the bytes is counted. */
static unsigned opened, whole;
static struct air_module *air_module_open(void *c, const void *b, size_t n, const char **e)
{
	static struct air_module m = { 7 };
	(void)c; (void)n; opened++;
	if (*(const char *)b == 'x') { *e = "call of 66 arguments"; return NULL; }
	return &m;
}
static int air_module_stage_of(void *c, const struct air_module *m, const char **k) { (void)c; (void)k; return m->id; }
static unsigned air_module_function_constants_of(void *c, const struct air_module *m, struct air_constant_value **o)
{ (void)m; *o = rzalloc_array(c, struct air_constant_value, 1); (*o)[0].index = 5; return 1; }
static unsigned air_module_function_constant_decls_of(void *c, const struct air_module *m, struct air_constant_decl **o)
{ (void)m; *o = rzalloc_array(c, struct air_constant_decl, 1); (*o)[0].index = 5; (*o)[0].name = "k"; return 1; }
static int air_module_stage(void *c, const void *b, size_t n, const char **k, const char **e)
{ (void)c; (void)b; (void)n; (void)k; *e = "no"; whole++; return -1; }
static unsigned air_module_function_constants(void *c, const void *b, size_t n, struct air_constant_value **o)
{ (void)c; (void)b; (void)n; *o = NULL; whole++; return 0; }
static unsigned air_module_function_constant_decls(void *c, const void *b, size_t n, struct air_constant_decl **o)
{ (void)c; (void)b; (void)n; *o = NULL; whole++; return 0; }
""" + LIBRARY + body('library_module') + body('library_module_unreadable') + FUNCTION + body('function_new') + r"""
int main(void)
{
	struct air_metallib_function f[2] = { { "good", "g", 1 }, { "bad", "x", 1 } };
	static struct b2l_mtl_library l;
	const uint32_t seven = 7;
	const struct b2l_mtl_constant k = { -1, "k", &seven, 4 };
	char why[200];
	l.lib.num_functions = 2; l.lib.functions = f;
	for (int i = 0; i < 100; i++) {
		struct b2l_mtl_function *g = function_new(&l, 0, &k, 1, why, sizeof(why));
		assert(g && g->stage == 7 && g->num_constants == 1 && g->constants[0].supplied && g->constants[0].bits == 7);
	}
	assert(opened == 1 && whole == 0);
	for (int i = 0; i < 100; i++) {
		struct b2l_mtl_function *b = function_new(&l, 1, &k, 1, why, sizeof(why));
		assert(b && b->stage == -1 && b->num_constants == 0 && b->constants == NULL);
		if (i == 0) assert(strstr(noted, "bad: ") && strstr(noted, "unreadable: call of 66 arguments"));
	}
	assert(opened == 2 && whole == 0);
	puts("Metal functions: a module is read once, understood or not PASS");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td); (d / 't.c').write_text(PROGRAM, encoding='utf-8')
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wno-unused-function', str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
reader = (ROOT / 'scripts/mesa/air/air_module.c').read_text(encoding='utf-8')
assert 'unsigned ids[256];\n      if (n >= ARRAY_SIZE(ids))\n         return fail(r, "call of %u arguments", n);' in reader
print('reader: calls of up to 255 arguments PASS')
