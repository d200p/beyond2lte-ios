#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 159: -functionConstantsDictionary (userspace/b2l-metal.c, as it is, with Metal's class made up).

It was always empty. VFX, which draws Weather's sky, gives a function only the constants it finds there; the clouds of
boot 175 were drawn by a shader that had been given none, without their picture: grey rectangles."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
METAL = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')
HEADER = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.h').read_text(encoding='utf-8')
MESA = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
at = METAL.index('static id\nfunction_constants_dictionary(')
BODY = METAL[at:METAL.index('\n}\n', at) + 3]
DECL = re.search(r'struct b2l_mtl_constant_decl \{.*?\n\};\n', HEADER, re.S)[0]

assert 'S("functionConstantsDictionary"), (IMP)function_constants_dictionary, "@@:")' in METAL
assert '.function_constant = function_constant,' in MESA and 'f->num_decls = num_decls;' in MESA
version = int(re.search(r'#define B2L_MTL_API_VERSION (\d+)', HEADER)[1])
assert version >= 15 and '11 to %d add to the end' % version in MESA

PROGRAM = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_constant_type.h"
""" + DECL + r"""
typedef struct thing { char name[40]; unsigned long type, index; bool required; int refs; } *id;
typedef const char *SEL;
typedef const char *Class;
typedef bool BOOL;
#define nil ((id)0)
#define Nil ((Class)0)
#define S(x) (x)
static unsigned said, objects;
#define say(...) ((void)said++)
struct b2l_mtl_function { const struct b2l_mtl_constant_decl *decls; unsigned count; };
struct function_state { struct b2l_mtl_function *mf; };
static struct function_state *state_of(id o) { return (struct function_state *)(void *)o; }
static bool function_constant(struct b2l_mtl_function *f, uint32_t which, struct b2l_mtl_constant_decl *decl)
{ if (which >= f->count) return false; *decl = f->decls[which]; return true; }
static const struct { bool (*function_constant)(struct b2l_mtl_function *, uint32_t, struct b2l_mtl_constant_decl *); } table = { function_constant }, *const mtl = &table;
static bool metal_has_it = true;
static Class objc_getClass(const char *name) { return metal_has_it && strcmp(name, "MTLFunctionConstantInternal") == 0 ? name : Nil; }
static void *class_getInstanceMethod(Class c, SEL s) { return c != Nil && strcmp(s, "initWithName:type:index:required:") == 0 ? &said : NULL; }
static id fresh(void) { id o = calloc(1, sizeof(*o)); assert(o != nil); o->refs = 1; objects++; return o; }
static id class_createInstance(Class c, size_t extra) { assert(c != Nil && extra == 0); return fresh(); }
static id nsstring(const char *text) { id o = fresh(); assert(strlen(text) < sizeof(o->name)); strcpy(o->name, text); return o; }
static id objc_retain(id o) { o->refs++; return o; }
static void objc_release(id o) { assert(o->refs > 0); if (--o->refs == 0) { objects--; free(o); } }
static id objc_autorelease(id o) { return o; }
static id objc_msgSend(id self, SEL s, id name, unsigned long type, unsigned long index, BOOL required)
{ assert(class_getInstanceMethod("", s) != NULL); strcpy(self->name, name->name); self->type = type; self->index = index; self->required = required; return self; }
/* a dictionary of things by name */
typedef struct dictionary { id key[64], value[64]; unsigned count; } *CFMutableDictionaryRef;
static const int kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks;
static CFMutableDictionaryRef CFDictionaryCreateMutable(void *a, long n, const int *k, const int *v)
{ assert(a == NULL && n == 0 && k == &kCFTypeDictionaryKeyCallBacks && v == &kCFTypeDictionaryValueCallBacks); return calloc(1, sizeof(struct dictionary)); }
static void CFDictionarySetValue(CFMutableDictionaryRef d, const void *key, const void *value)
{ assert(d->count < 64); d->key[d->count] = objc_retain((id)(uintptr_t)key); d->value[d->count++] = objc_retain((id)(uintptr_t)value); }
""" + BODY + r"""
int main(void)
{
	static const struct b2l_mtl_constant_decl decls[] = {
		{ "enable_texture_2d", "bool", 601, true }, { "texture_channel", "int", 607, true }, { "rendering_mode", "int", 462, false },
		{ "tint", "float4", 3, true }, { NULL, "bool", 4, true }, { "odd", "matrix", 5, true }, { "last", "ushort2", 65535, false },
	};
	struct b2l_mtl_function f = { decls, 7 };
	struct function_state s = { &f };
	CFMutableDictionaryRef d = (CFMutableDictionaryRef)(void *)function_constants_dictionary((id)(void *)&s, "x");
	assert(d->count == 5 && said == 2 && objects == 10);    /* the nameless one and the matrix are not there */
	static const unsigned long types[] = { 53, 29, 29, 6, 42 };
	for (unsigned i = 0, k = 0; i < 7; i++) {
		if (i == 4 || i == 5) {
			continue;
		}
		assert(strcmp(d->key[k]->name, decls[i].name) == 0 && strcmp(d->value[k]->name, decls[i].name) == 0);
		assert(d->value[k]->type == types[k] && d->value[k]->index == decls[i].index && d->value[k]->required == decls[i].required);
		assert(d->key[k]->refs == 1 && d->value[k]->refs == 1);
		k++;
	}
	metal_has_it = false;                                   /* another iOS: empty, as before */
	d = (CFMutableDictionaryRef)(void *)function_constants_dictionary((id)(void *)&s, "x");
	assert(d != NULL && d->count == 0 && objects == 10);
	metal_has_it = true;
	d = (CFMutableDictionaryRef)(void *)function_constants_dictionary(nil, "x");
	assert(d != NULL && d->count == 0);

	static const struct { const char *name; uint32_t type; } all[] = {
		{ "float", 3 }, { "float2", 4 }, { "float4", 6 }, { "half", 16 }, { "half3", 18 }, { "int", 29 }, { "int3", 31 }, { "uint", 33 },
		{ "uint4", 36 }, { "short", 37 }, { "ushort", 41 }, { "char", 45 }, { "uchar", 49 }, { "uchar2", 50 }, { "uchar4", 52 },
		{ "bool", 53 }, { "bool4", 56 }, { "long", 81 }, { "ulong", 85 }, { "ulong4", 88 }, { "bfloat", 121 }, { "bfloat3", 123 },
		{ "float5", 0 }, { "float1", 0 }, { "float4x4", 0 }, { "", 0 }, { "4", 0 }, { "boo", 0 }, { "boolean", 0 }, { NULL, 0 },
	};
	for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) {
		assert(b2l_constant_type(all[i].name) == all[i].type);
	}
	puts("PASS: function constants by name");
	return 0;
}
"""

with tempfile.TemporaryDirectory() as directory:
    d = pathlib.Path(directory)
    (d / 't.c').write_text(PROGRAM, encoding='utf-8', newline='\n')
    subprocess.run(['cc', '-std=gnu11', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-fsanitize=address,undefined',
                    '-fno-sanitize-recover=all', '-I', str(ROOT / 'userspace'), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
