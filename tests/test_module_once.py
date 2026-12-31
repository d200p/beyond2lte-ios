#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""b2l_mtl.c reads a function's module once: also one the reader does not take (round 139, Weather in boot 142), and once
for all the libraries that bring the same bytes (round 148: VideoToolbox makes one for each tile of a picture, boot 154)."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
SRC = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')


def body(name):
    m = re.search(r'^static [^;{}()]*\n' + name + r'\([^;{}]*\)\n\{.*?^\}\n', SRC, re.S | re.M)
    assert m, name + ' not found'
    return m.group(0)


FACTS = re.search(r'^struct module_facts \{.*?^\};\n', SRC, re.S | re.M).group(0)
FUNCTION = re.search(r'^struct b2l_mtl_function \{.*?^\};\n', SRC, re.S | re.M).group(0)
LIBRARY = re.search(r'^struct b2l_mtl_library \{.*?^\};\n', SRC, re.S | re.M).group(0)
SHARED = re.search(r'^struct shared_module \{.*?^\};\n\n#define MODULE_SHARED_FROM \d+u\n', SRC, re.S | re.M).group(0)
KEPT = int(re.search(r'struct shared_module \*modules\[(\d+)\];', SRC).group(1))
assert 'shared_modules_let_go(dev);' in body('trim_main')
# round 174: every call that has a module's address in hand says so, or it could go meanwhile
for user, times in (('library_facts', 1), ('function_arguments_off', 1), ('function_argument_buffer', 1), ('function_signature', 1),
                    ('function_translate', 2)):
    text = body(user)
    assert text.count('library_module(') == times and text.index(', 1);') < text.index('library_module(') < text.rindex('library_module(') + 1 < text.index(', -1);'), user
assert len(re.findall(r'(?<!static const struct air_module \*\n)\blibrary_module\(', re.sub(r'/\*.*?\*/', '', SRC, flags=re.S))) == 6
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
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
struct shared_module;
struct b2l_mtl_library;
struct b2l_mtl_device { pthread_mutex_t modules_lock; struct shared_module *modules[KEPT]; pthread_mutex_t libraries_lock; struct b2l_mtl_library *libraries; unsigned reading; };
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
#define obj_ref(o) (__atomic_add_fetch(&(o)->base.n, 1, __ATOMIC_RELAXED), (o))
static void obj_unref(void *p) { struct obj *o = p; if (o != NULL && __atomic_sub_fetch(&o->n, 1, __ATOMIC_ACQ_REL) == 0) o->gone(o); }
static unsigned freed;
static void ralloc_free(void *p) { if (p != NULL) freed++; free(p); }
static int munmap(void *p, size_t n) { (void)p; (void)n; return 0; }
static void *ralloc_context(const void *c) { (void)c; return calloc(1, 16); }
#define rzalloc_array(c, t, n) ((void)(c), (t *)calloc((n), sizeof(t)))
#define rzalloc(c, t) rzalloc_array(c, t, 1)
static char noted[256];
static void b2l_drm_note(const char *f, ...) { va_list a; va_start(a, f); vsnprintf(noted, sizeof(noted), f, a); va_end(a); }
static bool b2l_drm_talks(void) { return true; }
#define b2l_drm_detail b2l_drm_note
static void say(char *why, size_t n, const char *f, ...) { va_list a; va_start(a, f); if (why) vsnprintf(why, n, f, a); va_end(a); }
static void function_destroy(void *f) { (void)f; }
#ifndef __APPLE__
#define pthread_mutex_init(m, a) ((void)(a), memset((m), 0, sizeof(*(m))))
#define pthread_mutex_destroy(m) ((void)(m))
#endif
/* Function 0 is read, function 1 is not taken; every look at the bytes is counted. */
static unsigned opened, whole;
static struct air_module *air_module_open(void *c, const void *b, size_t n, const char **e)
{
	static struct air_module m = { 7 };
	(void)c; (void)n; __atomic_add_fetch(&opened, 1, __ATOMIC_RELAXED);
	for (volatile unsigned wait = 0; n >= 32768 && wait < 3000000; wait++) { }     /* long enough for the others to come */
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
""".replace('KEPT', str(KEPT)) + LIBRARY + FACTS + SHARED + body('shared_module_destroy') + body('shared_module_get') + body('shared_modules_let_go') + \
    body('modules_reading') + body('library_destroy') + body('library_module') + body('library_module_unreadable') + body('library_facts') + FUNCTION + \
    body('function_new') + r"""
static struct b2l_mtl_device dev;
static struct b2l_mtl_library *library(struct air_metallib_function *f, unsigned n)
{
	struct b2l_mtl_library *l = calloc(1, sizeof(*l));
	obj_init(&l->base, library_destroy);
	pthread_mutex_init(&l->modules_lock, NULL);
	l->dev = &dev; l->lib.num_functions = n; l->lib.functions = f;
	return l;
}
static char big[4][40000];
static void *one_tile(void *arg)
{
	struct air_metallib_function f = { "tile", big[0], sizeof(big[0]) };
	(void)arg;
	for (int i = 0; i < 50; i++) {
		struct b2l_mtl_library *l = library(&f, 1);
		assert(library_module(l, 0) != NULL && library_module(l, 0)->id == 7);
		obj_unref(l);
	}
	return NULL;
}
static void the_same_bytes(void)
{
	struct air_metallib_function f[4];
	for (int i = 0; i < 4; i++) {
		memset(big[i], 'g', sizeof(big[i])); big[i][sizeof(big[i]) - 1] = (char)i;      /* the last byte alone tells them apart */
		f[i] = (struct air_metallib_function){ "big", big[i], sizeof(big[i]) };
	}
	opened = freed = 0;
	/* a library for every tile, one after the other: one read, and the module is still good when its library is gone */
	for (int i = 0; i < 100; i++) {
		struct b2l_mtl_library *l = library(f, 1);
		assert(library_module(l, 0) != NULL); obj_unref(l);
	}
	assert(opened == 1 && strstr(noted, "same bytes"));
	/* two in turn, as VideoToolbox's: two reads */
	for (int i = 0; i < 100; i++) {
		struct b2l_mtl_library *l = library(&f[i % 2], 1);
		assert(library_module(l, 0) != NULL); obj_unref(l);
	}
	assert(opened == 2);
	/* others push the oldest out; one a library still holds stays good for it */
	struct b2l_mtl_library *holds = library(&f[0], 1);
	const struct air_module *was = library_module(holds, 0);
	assert(opened == 2);
	for (int i = 1; i < 4; i++) { struct b2l_mtl_library *l = library(&f[i], 1); assert(library_module(l, 0)); obj_unref(l); }
	assert(opened == 4 && library_module(holds, 0) == was && opened == 4);
	struct shared_module *h = holds->modules[0];
	assert(h->base.n == 1);                         /* the device has let go of it, the library has not */
	const unsigned before = freed;
	obj_unref(holds);
	assert(freed == before + 1);                    /* the module's memory */
	/* the process goes quiet: nothing is held, and the next one is read again */
	shared_modules_let_go(&dev);
	for (unsigned i = 0; i < ARRAY_SIZE(dev.modules); i++) assert(dev.modules[i] == NULL);
	{ struct b2l_mtl_library *l = library(&f[3], 1); assert(library_module(l, 0)); obj_unref(l); }
	assert(opened == 5);
	/* a big one that is not understood: once for all of them, and it says so */
	big[2][0] = 'x';
	for (int i = 0; i < 20; i++) {
		struct b2l_mtl_library *l = library(&f[2], 1);
		assert(library_module(l, 0) == NULL && library_module_unreadable(l, 0)); obj_unref(l);
	}
	assert(opened == 6);
	/* small ones are a library's own */
	struct air_metallib_function small = { "small", "g", 1 };
	for (int i = 0; i < 3; i++) { struct b2l_mtl_library *l = library(&small, 1); assert(library_module(l, 0)); obj_unref(l); }
	assert(opened == 9);
	/* several at once: one reads, the others wait for it */
	shared_modules_let_go(&dev);
	opened = 0;
	pthread_t t[4];
	for (int i = 0; i < 4; i++) assert(pthread_create(&t[i], NULL, one_tile, NULL) == 0);
	for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
	assert(opened == 1);
	shared_modules_let_go(&dev);
	puts("Metal functions: libraries with the same bytes share one reading PASS");
}
int main(void)
{
	struct air_metallib_function f[2] = { { "good", "g", 1 }, { "bad", "x", 1 } };
	static struct b2l_mtl_library l;
	const uint32_t seven = 7;
	const struct b2l_mtl_constant k = { -1, "k", &seven, 4 };
	char why[200];
	pthread_mutex_init(&dev.modules_lock, NULL);
	pthread_mutex_init(&l.modules_lock, NULL);
	l.dev = &dev; l.lib.num_functions = 2; l.lib.functions = f;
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
	/* round 174: the process goes quiet. The module goes, not while somebody reads it; a function of it is made as before, and only
	 * who asks for the module itself has it read again; what was not understood is not read again */
	dev.libraries = &l; l.at = &dev.libraries;
	dev.reading = 1; shared_modules_let_go(&dev);
	assert(l.modules[0] != NULL);
	dev.reading = 0; shared_modules_let_go(&dev);
	assert(l.modules[0] == NULL && l.modules[1] != NULL);
	struct b2l_mtl_function *g = function_new(&l, 0, &k, 1, why, sizeof(why)), *b = function_new(&l, 1, &k, 1, why, sizeof(why));
	assert(g && g->stage == 7 && g->num_constants == 1 && g->constants[0].supplied && b && b->stage == -1 && opened == 2 && whole == 0);
	assert(library_module(&l, 0) != NULL && opened == 3 && dev.reading == 0);
	g = function_new(&l, 0, NULL, 0, why, sizeof(why));
	assert(g && !g->constants[0].supplied && g->constants[0].bits == 0);    /* the values given to another are not its own */
	dev.libraries = NULL; l.at = NULL;
	puts("Metal functions: a quiet process keeps no module and makes its functions all the same PASS");
	the_same_bytes();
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
