#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""What a function says of itself, and functions joined by a graph (round 177).

-returnType and -arguments of a [[stitchable]] function, -vertexAttributes, -reflectionWithOptions: and
-newLibraryWithStitchedDescriptor:, as they are in b2l-metal.c, with objects that count who holds them and tell what they were made
with: each type as Metal's own reader makes it, all or nothing when a class is not there; each function of ours asked of Metal's
library over the same bytes, made once; every refusal; every object let go.
"""
from pathlib import Path
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")


def cut(a, b):
    i = m.index(a)
    return m[i:m.index(b, i)]


states = cut("struct library_state {", "static void\nlibrary_free(void *p)")
frees = cut("static void\nlibrary_free(void *p)", "static void\nlibrary_dealloc(") + cut("static void\nfunction_free(void *p)", "static void\nfunction_dealloc(")
theirs = cut("static id\nlibrary_of_theirs(", "static id\ndevice_new_library_source(")
body = cut("static pthread_mutex_t facts_lock", "/* ---- render pipelines ---- */")
for need in ('S("vertexAttributes"), (IMP)function_vertex_attributes, "@@:")', 'S("stageInputAttributes"), (IMP)function_stage_attributes, "@@:")',
             'S("returnType"), (IMP)function_returns, "@@:")', 'S("arguments"), (IMP)function_takes, "@@:")',
             'S("reflectionWithOptions:"), (IMP)function_reflection, "@@:Q")',
             'S("newLibraryWithStitchedDescriptor:error:"), (IMP)device_new_library_stitched, "@@:@^@")',
             '(IMP)device_new_library_stitched_async, "v@:@@?")'):
    assert need in m, need


def field(tag, data):
    return tag + struct.pack("<H", len(data)) + data


def library():
    """two functions: one with three attributes, one with none"""
    public = [field(b"VATT", b"\x03\0position\0\x00\x80uv\0\x05\x00corner\0\x02\xc0") + field(b"VATY", b"\x03\0\x05\x04\x06") + b"ENDT", b"ENDT"]
    offsets, section = [], b""
    for p in public:
        offsets.append(len(section))
        section += struct.pack("<I", len(p)) + p
    entries = b""
    for name, off in zip((b"plain_vert", b"no_inputs"), offsets):
        e = field(b"NAME", name + b"\0") + field(b"TYPE", b"\0") + field(b"OFFT", struct.pack("<3Q", off, 0, 0)) + b"ENDT"
        entries += struct.pack("<I", len(e) + 4) + e
    entries = struct.pack("<I", 2) + entries + b"ENDT"
    head = b"MTLB" + bytes(0x14) + struct.pack("<8Q", 0x58, len(entries), 0x58 + len(entries), len(section), 0, 0, 0, 0)
    return head + entries + section


SRC = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define nil ((id)0)
#define Nil ((Class)0)
#define NO false
#define S(x) (x)
#define _Atomic
typedef struct object *id; typedef const char *SEL; typedef const char *Class; typedef void (*IMP)(void); typedef bool BOOL; typedef const char *Method;
typedef long CFIndex;
struct object { int held; const char *cls; char what[900]; id parts[8]; unsigned n; void *state; const void *bytes; size_t size; };
struct base { void *label; };
struct b2l_mtl_library { int held; };
struct b2l_mtl_function { const char *name; int stage; struct b2l_mtl_signature *(*signature)(char *why, size_t n); const void *library; size_t size; };
#include "b2l_reflection.h"
#define B2L_MTL_MAX_ATTRIBUTES 31
TYPES
static unsigned alive, said; static char last[600];
static id new_object(const char *cls) { id o = calloc(1, sizeof *o); o->held = 1; o->cls = cls; alive++; return o; }
static id objc_retain(id o) { assert(o && o->held > 0); o->held++; return o; }
static void objc_release(id o) { assert(o && o->held > 0); if (--o->held) return; for (unsigned i = 0; i < o->n; i++) if (o->parts[i]) objc_release(o->parts[i]); alive--; free(o); }
static id pool[64]; static unsigned pooled;
static id objc_autorelease(id o) { assert(pooled < 64); pool[pooled++] = o; return o; }
static void drain(void) { while (pooled) objc_release(pool[--pooled]); }
static void *objc_autoreleasePoolPush(void) { return &alive; }
static void objc_autoreleasePoolPop(void *p) { assert(p == &alive); drain(); }
static void object_dispose(id o) { assert(o->held == 1); objc_release(o); }
static void keep(id o, id part) { assert(o->n < 8); o->parts[o->n++] = part ? objc_retain(part) : nil; }
static void *state_of(id o) { return o->state; }
static id nsstring(const char *t) { id o = new_object("string"); snprintf(o->what, sizeof o->what, "%s", t ? t : ""); return o; }
static const char *cstring(id o, char *out, size_t n) { snprintf(out, n, "%s", o ? o->what : ""); return out; }
static void say(const char *f, ...) { va_list v; va_start(v, f); vsnprintf(last, sizeof last, f, v); va_end(v); said++; }
static struct object an_error = { 1, "error", "what it\nsaid", {0}, 0, 0, 0, 0 };
static void set_error(id *e, long c, const char *t) { (void)c; assert(t && *t); if (e) *e = &an_error; }
static uint64_t now_us(void) { static uint64_t t; return t += 1500; }
static bool gpu_ready(const char *w) { (void)w; return true; }
static bool off; static bool boot_arg_word(const char *n, char *out, size_t s) { assert(!strcmp(n, "b2l_stitch=") && s > 1); strcpy(out, "0"); return off; }
/* arrays */
typedef id CFMutableArrayRef; typedef id CFArrayRef; static const int kCFTypeArrayCallBacks;
#define CFArrayCreateMutable(a, n, c) new_object("array")
#define CFArrayCreate(a, v, n, c) new_object("array")
#define CFArrayAppendValue(a, v) keep(a, (id)(v))
#define CFRelease(a) objc_release(a)
/* the classes Metal has: all but `missing' */
static const char *missing; static SEL now;
static Class objc_getClass(const char *n) { return missing && !strcmp(n, missing) ? NULL : n; }
static Method class_getInstanceMethod(Class c, SEL s) { (void)c; now = s; return s; }
static id class_createInstance(Class c, size_t n) { (void)n; return new_object(c); }
#define PUT(...) snprintf(o->what, sizeof o->what, __VA_ARGS__)
static id made_type(id o, SEL s, unsigned long t) { (void)s; assert(!strcmp(o->cls, "MTLTypeInternal")); PUT("%lu", t); return o; }
static id made_texture(id o, SEL s, unsigned long texel, unsigned long shape, unsigned long access, BOOL depth) { (void)s; assert(!strcmp(o->cls, "MTLTextureReferenceTypeInternal")); PUT("tex(%lu %lu %lu %d)", texel, shape, access, depth); return o; }
static id made_pointer(id o, SEL s, unsigned long t, id of, unsigned long access, unsigned long align, unsigned long size, BOOL set, BOOL constant) { (void)s; assert(!strcmp(o->cls, "MTLPointerTypeInternal") && !access && !set && !constant); keep(o, of); PUT("ptr(%lu %s a%lu s%lu)", t, of->what, align, size); return o; }
static id made_array(id o, SEL s, unsigned long n, unsigned long t, unsigned long stride, unsigned long format, unsigned long alu, id of) { (void)s; assert(!strcmp(o->cls, "MTLArrayTypeInternal") && !format && !alu); keep(o, of); PUT("[%lu x %lu %s /%lu]", n, t, of->what, stride); return o; }
static id made_member(id o, SEL s, id name, unsigned long at, unsigned long t, unsigned long a, unsigned long b, unsigned long c, unsigned long d, unsigned long e, id of) { (void)s; assert(!strcmp(o->cls, "MTLStructMemberInternal") && !a && !b && !c && !d && !e); keep(o, name); keep(o, of); PUT("%s@%lu:%lu %s", name->what, at, t, of->what); return o; }
static id made_struct(id o, SEL s, const id *list, unsigned long n, id name) { (void)s; assert(!strcmp(o->cls, "MTLStructTypeInternal")); keep(o, name); int k = PUT("%s{", name->what); for (unsigned long i = 0; i < n; i++) { keep(o, list[i]); k += snprintf(o->what + k, sizeof o->what - k, " %s", list[i]->what); } snprintf(o->what + k, sizeof o->what - k, " }"); return o; }
static id made_binding(id o, SEL s, id name, unsigned long type, unsigned long access, unsigned long index, BOOL active, unsigned long n) { (void)s; assert(!strcmp(o->cls, "MTLBindingInternal") && !access && !index && !active && !n); keep(o, name); PUT("%s=%lu", name->what, type); return o; }
static id made_described(id o, SEL s, id name, unsigned long type, unsigned long access, unsigned long index, BOOL active, unsigned long n, id of) { (void)made_binding(o, s, name, type, access, index, active, n); keep(o, of); PUT("%s=%lu %s", name->what, type, of->what); return o; }
static id made_bound_texture(id o, SEL s, id name, unsigned long access, BOOL active, unsigned long at, unsigned long n, unsigned long texel, unsigned long shape, BOOL depth) { (void)s; assert(!strcmp(o->cls, "MTLTextureBindingInternal") && !active && !at && !n); keep(o, name); PUT("%s=2 tex(%lu %lu %lu %d)", name->what, texel, shape, access, depth); return o; }
static id made_attribute(id o, SEL s, id name, unsigned long at, unsigned long t, unsigned long flags) { (void)s; keep(o, name); PUT("%s:%lu:%lu:%lu", name->what, at, t, flags); return o; }
typedef struct data { int n; } *dispatch_data_t; static int datas;
static id made_reflection(id o, SEL s, id device, dispatch_data_t d, unsigned long type) { (void)s; assert(!strcmp(o->cls, "MTLFunctionReflectionInternal") && device && d->n == 0); PUT("reflection of %lu", type); return o; }
static id front_new_function(id library, SEL s, id name, id values, id cache, id specialized, id *error);
static id any(id o, SEL s, void *a, void *b, void *c, void *d, void *e) {
	if (!strcmp(s, "newFunctionWithName:")) return front_new_function(o, s, a, nil, nil, nil, NULL);
	if (!strcmp(s, "newFunctionWithName:constantValues:functionCache:specializedName:error:")) return front_new_function(o, s, a, b, c, d, e);
	assert(o->n == 3 && (!strcmp(s, "setFunctions:") || !strcmp(s, "setBinaryArchives:")));
	const unsigned at = !strcmp(s, "setFunctions:") ? 0 : 2; objc_release(o->parts[at]); o->parts[at] = objc_retain(a); return nil;
}
static IMP sent(void) {
	static const struct { SEL s; IMP f; } all[] = {
		{ "initWithDataType:", (IMP)made_type }, { "initWithDataType:textureType:access:isDepthTexture:", (IMP)made_texture },
		{ "initWithElementType:elementTypeDescription:access:alignment:dataSize:elementIsIndirectArgumentBuffer:isConstantBuffer:", (IMP)made_pointer },
		{ "initWithArrayLength:elementType:stride:pixelFormat:aluType:details:", (IMP)made_array },
		{ "initWithName:offset:dataType:pixelFormat:aluType:indirectArgumentIndex:render_target:raster_order_group:details:", (IMP)made_member },
		{ "initWithMembers:count:typeName:", (IMP)made_struct }, { "initWithName:type:access:index:active:arrayLength:", (IMP)made_binding },
		{ "initWithName:type:access:index:active:arrayLength:typeDescription:", (IMP)made_described },
		{ "initWithName:access:isActive:locationIndex:arraySize:dataType:textureType:isDepthTexture:", (IMP)made_bound_texture },
		{ "initWithName:attributeIndex:attributeType:flags:", (IMP)made_attribute }, { "initWithDevice:libReflectionData:functionType:", (IMP)made_reflection },
	};
	for (unsigned i = 0; now && i < sizeof all / sizeof all[0]; i++) if (!strcmp(now, all[i].s)) { now = NULL; return all[i].f; }
	assert(!now); return (IMP)any;
}
#define objc_msgSend (sent())
static id msg(id o, SEL s) {
	if (!o) return nil;
	if (!strcmp(s, "device")) return o;
	if (!strcmp(s, "functions")) return o->parts[0];
	if (!strcmp(s, "functionGraphs")) return o->parts[1];
	if (!strcmp(s, "localizedDescription")) return o;
	if (!strcmp(s, "libraryDataContents")) return o->bytes ? objc_retain(o) : nil;
	if (!strcmp(s, "bytes")) return (id)o->bytes;
	assert(!strcmp(s, "copy")); id c = new_object(o->cls); for (unsigned i = 0; i < o->n; i++) keep(c, o->parts[i]); return c;
}
static unsigned long msg_u(id o, SEL s) { if (!o) return 0; if (!strcmp(s, "functionType")) return 5; if (!strcmp(s, "length")) return o->size; assert(!strcmp(s, "count")); return o->n; }
static id msg_at(id o, unsigned long i) { assert(i < o->n); return o->parts[i]; }
static bool responds(id o, SEL s) { (void)o; (void)s; return true; }
typedef struct { int on; } pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER { 0 }
static void pthread_mutex_lock(pthread_mutex_t *l) { assert(!l->on); l->on = 1; }
static void pthread_mutex_unlock(pthread_mutex_t *l) { assert(l->on); l->on = 0; }
#define B2L_REFLECTION_HEAD_ 80
static bool no_table;
static dispatch_data_t reflected_data(id f, size_t head, unsigned *left) { (void)f; (void)left; assert(head == 0); if (no_table) return NULL; dispatch_data_t d = calloc(1, sizeof *d); datas++; return d; }
#define DISPATCH_DATA_DESTRUCTOR_DEFAULT NULL
static dispatch_data_t dispatch_data_create(const void *b, size_t n, void *q, void *d) { (void)q; (void)d; assert(b && n); dispatch_data_t x = calloc(1, sizeof *x); x->n = (int)n; datas++; return x; }
static void dispatch_release(dispatch_data_t d) { datas--; free(d); }
STATES
/* the driver's side */
static struct b2l_mtl_signature *signature_of(struct b2l_mtl_function *f, char *why, size_t n) { why[0] = 0; return f->signature ? f->signature(why, n) : NULL; }
static int32_t stage_of(struct b2l_mtl_function *f) { return f->stage; }
static const char *name_of(struct b2l_mtl_function *f) { return f->name; }
static const void *library_bytes(struct b2l_mtl_function *f, size_t *n) { *n = f->size; return f->library; }
static bool unread; static struct b2l_mtl_library *new_data(void *d, const void *b, size_t n, char *why, size_t room) { (void)d; assert(n == 6 && !memcmp(b, "joined", 6)); if (unread) { snprintf(why, room, "not read"); return NULL; } return calloc(1, sizeof(struct b2l_mtl_library)); }
static unsigned count_of(struct b2l_mtl_library *l) { (void)l; return 1; }
static void let_go(struct b2l_mtl_library *p) { (void)p; }
static void let_function_go(struct b2l_mtl_function *p) { (void)p; }
static struct { struct b2l_mtl_signature *(*function_signature)(struct b2l_mtl_function *, char *, size_t); int32_t (*function_stage)(struct b2l_mtl_function *);
	const char *(*function_name)(struct b2l_mtl_function *); const void *(*function_library)(struct b2l_mtl_function *, size_t *);
	struct b2l_mtl_library *(*library_new_data)(void *, const void *, size_t, char *, size_t); unsigned (*library_count)(struct b2l_mtl_library *);
	void (*library_release)(struct b2l_mtl_library *); void (*function_release)(struct b2l_mtl_function *); }
    table = { signature_of, stage_of, name_of, library_bytes, new_data, count_of, let_go, let_function_go }, *mtl = &table;
static void *mdev;
static id library_wrap(struct b2l_mtl_library *l, const char *w, uint64_t t0) { (void)w; (void)t0; free(l); return new_object("ours"); }
static struct b2l_mtl_function *mesa_function(id f) { return f && !strcmp(f->cls, "function") ? ((struct function_state *)f->state)->mf : NULL; }
/* Metal's own device, which joins */
static Class gDeviceBase = "_MTLDevice"; struct objc_super { id receiver; Class super_class; };
static unsigned libraries, joins; static bool refuses, unknown;
static id front_new_function(id library, SEL s, id name, id values, id cache, id specialized, id *error) {
	(void)s; assert(!strcmp(library->cls, "front") && !cache); if (unknown) { if (error) *error = &an_error; return nil; }
	id f = new_object("theirs"); snprintf(f->what, sizeof f->what, "%s%s%s%s", library->what, name->what, values ? "+" : "", specialized ? specialized->what : ""); return f;
}
static id to_super(struct objc_super *to, SEL s, void *a, id *error) {
	assert(to->super_class == gDeviceBase && to->receiver);
	if (!strcmp(s, "newLibraryWithData:error:")) { id l = new_object("front"); snprintf(l->what, sizeof l->what, "%d/", ((dispatch_data_t)a)->n); libraries++; return l; }
	assert(!strcmp(s, "newLibraryWithStitchedDescriptor:error:")); id d = a; joins++;
	assert(d->n == 3 && d->parts[2]->n == 0);
	char all[200] = ""; int k = 0; for (unsigned i = 0; i < d->parts[0]->n; i++) { assert(!strcmp(d->parts[0]->parts[i]->cls, "theirs")); k += snprintf(all + k, sizeof all - k, "%s ", d->parts[0]->parts[i]->what); }
	assert(!strcmp(all, "7/one 7/two+two_of_three 9/other "));
	if (refuses) { *error = &an_error; return nil; }
	id l = new_object("joined"); l->bytes = "joined"; l->size = 6; return l;
}
#define objc_msgSendSuper to_super
typedef void (*library_handler_t)(id library, id error);
static void (*waiting)(void *); static void *with; static int copies;
static void *copied(void *b) { copies++; return b; }
#define Block_copy(b) ((library_handler_t)copied((void *)(b)))
#define Block_release(b) ((void)(b), copies--)
static void dispatch_async_f(int q, void *c, void (*f)(void *)) { (void)q; assert(!waiting); waiting = f; with = c; }
#define dispatch_get_global_queue(a, b) 0
BODY
/* ---- */
static struct b2l_mtl_signature *kept(const struct b2l_mtl_signature *s) { struct b2l_mtl_signature *o = malloc(sizeof *o); *o = *s; return o; }
#define NONE B2L_MTL_NO_TYPE
static struct b2l_mtl_signature_type types[] = {
	{ .data_type = 19, .size = 8, .align = 8, .element = NONE }, { .data_type = 4, .size = 8, .align = 8, .element = NONE },
	{ .data_type = 16, .size = 2, .align = 2, .element = NONE }, { .data_type = 58, .size = 8, .align = 8, .element = 2, .texture_type = 2 },
	{ .data_type = 2, .size = 40, .align = 8, .element = 1, .count = 5 }, { .data_type = 1, .size = 48, .align = 8, .element = NONE, .num_fields = 2, .name = "Layer" },
	{ .data_type = 60, .size = 8, .align = 8, .element = 1 }, { .data_type = 59, .size = 8, .align = 8, .element = NONE },
	{ .data_type = 58, .size = 8, .align = 8, .element = 2, .texture_type = 5, .access = 2, .depth = 1 },
};
static struct b2l_mtl_signature_field fields[] = { { "tex", 0, 3 }, { "info", 8, 4 }, { "position", 0, 1 }, { "layer", 0, 5 }, { "params", 0, 6 }, { "smp", 0, 7 }, { "shadow", 0, 8 } };
static struct b2l_mtl_signature *full(char *why, size_t n) { (void)why; (void)n; return kept(&(struct b2l_mtl_signature){ types, fields, 9, 7, 2, 5, 0 }); }
static struct b2l_mtl_signature *empty(char *why, size_t n) { (void)why; (void)n; return kept(&(struct b2l_mtl_signature){ NULL, NULL, 0, 0, 0, 0, NONE }); }
static struct b2l_mtl_signature *strange(char *why, size_t n) { snprintf(why, n, "a type air.odd_type"); return NULL; }
static id a_library(void) { id l = new_object("library"); l->state = calloc(1, sizeof(struct library_state)); return l; }
static id a_function(struct b2l_mtl_function *mf, id library, const char *name, id values) {
	id f = new_object("function"); struct function_state *s = f->state = calloc(1, sizeof *s);
	s->mf = mf; s->name = nsstring(name); s->library = objc_retain(library); s->values = values ? objc_retain(values) : nil; return f;
}
static void gone(id o) { assert(o->held == 1); if (!strcmp(o->cls, "function")) function_free(o->state); else library_free(o->state); free(o->state); objc_release(o); }
static id got, got_error; static unsigned answers; static void handler(id l, id e) { answers++; got = l ? objc_retain(l) : nil; got_error = e; }
static const unsigned char LIB[] = { BYTES };
int main(void) {
	id device = new_object("device"), library = a_library(), second = a_library(), values = new_object("values");
	const unsigned base = alive;
	struct b2l_mtl_function mf = { "layered", -1, full, "bytes..", 7 };
	/* what it takes and gives back */
	id f = a_function(&mf, library, "layered", nil), r = function_returns(f, 0), a = function_takes(f, 0);
	assert(r && !strcmp(r->what, "19") && a && a->n == 5 && function_takes(f, 0) == a && said == 1 && strstr(last, "5 arguments"));
	assert(!strcmp(a->parts[0]->what, "position=18 4")); assert(!strcmp(a->parts[2]->what, "params=28 ptr(4 4 a8 s8)"));
	assert(!strcmp(a->parts[1]->what, "layer=29 Layer{ tex@0:58 tex(16 2 0 0) info@8:2 [5 x 4 4 /8] }"));
	assert(!strcmp(a->parts[3]->what, "smp=3")); assert(!strcmp(a->parts[4]->what, "shadow=2 tex(16 5 2 1)"));
	gone(f); drain(); assert(alive == base);
	/* a class this iOS does not have: nothing rather than a part */
	static const char *const classes[] = { "MTLTypeInternal", "MTLTextureReferenceTypeInternal", "MTLPointerTypeInternal", "MTLArrayTypeInternal", "MTLStructMemberInternal", "MTLStructTypeInternal", "MTLBindingInternal", "MTLTextureBindingInternal" };
	for (unsigned i = 0; i < 8; i++) { missing = classes[i]; f = a_function(&mf, library, "layered", nil); assert(!function_returns(f, 0) && !function_takes(f, 0) && strstr(last, "cannot be described")); gone(f); assert(alive == base); }
	missing = NULL; mf.signature = empty; f = a_function(&mf, library, "nothing", nil); r = function_returns(f, 0); a = function_takes(f, 0); assert(r && !strcmp(r->what, "61") && a && a->n == 0); gone(f);
	unsigned before = said; mf.signature = NULL; f = a_function(&mf, library, "plain", nil); assert(!function_returns(f, 0) && !function_takes(f, 0) && said == before); gone(f);
	mf.signature = strange; f = a_function(&mf, library, "odd", nil); assert(!function_returns(f, 0) && !function_takes(f, 0) && said == before + 1 && strstr(last, "air.odd_type")); gone(f);
	for (int i = 0; i < 50; i++) { f = a_function(&mf, library, "odd", nil); (void)function_takes(f, 0); gone(f); }
	assert(said <= 12 && alive == base);
	/* what it binds */
	f = a_function(&mf, library, "bound", nil); r = function_reflection(f, 0, 1); assert(r && !strcmp(r->what, "reflection of 5") && function_reflection_with(f, 0, 1, nil) == r && datas == 0);
	answers = 0; function_reflection_async(f, 0, 0, handler); assert(answers == 1 && got == r && !got_error); objc_release(got); gone(f); assert(alive == base);
	no_table = true; f = a_function(&mf, library, "bound", nil); answers = 0; function_reflection_async(f, 0, 0, handler); assert(answers == 1 && !got && got_error); gone(f); assert(alive == base);
	/* its attributes, from a library's own table; cut anywhere, nothing is read past the end */
	struct b2l_mtl_function v = { "plain_vert", 0, NULL, LIB, sizeof LIB }, none = { "no_inputs", 0, NULL, LIB, sizeof LIB }, frag = { "plain_vert", 4, NULL, LIB, sizeof LIB };
	f = a_function(&v, library, "v", nil); a = function_vertex_attributes(f, 0); assert(a->n == 3 && !strcmp(a->parts[0]->cls, "MTLVertexAttributeInternal"));
	assert(!strcmp(a->parts[0]->what, "position:0:5:1") && !strcmp(a->parts[1]->what, "uv:5:4:0") && !strcmp(a->parts[2]->what, "corner:2:6:5"));
	a = function_stage_attributes(f, 0); assert(a->n == 3 && !strcmp(a->parts[0]->cls, "MTLAttributeInternal")); gone(f);
	f = a_function(&none, library, "n", nil); assert(function_vertex_attributes(f, 0)->n == 0); gone(f);
	f = a_function(&frag, library, "f", nil); assert(function_vertex_attributes(f, 0)->n == 0); gone(f); drain(); assert(alive == base);
	struct b2l_attribute list[31];
	for (size_t n = 0; n < sizeof LIB; n++) { unsigned char *cut = malloc(n ? n : 1); memcpy(cut, LIB, n); (void)b2l_function_attributes(cut, n, "plain_vert", list, 31); free(cut); }
	for (size_t n = 0x18; n < sizeof LIB; n++) { unsigned char *bad = malloc(sizeof LIB); memcpy(bad, LIB, sizeof LIB); bad[n] ^= 0xff; const uint32_t c = b2l_function_attributes(bad, sizeof LIB, "plain_vert", list, 31); for (uint32_t i = 0; i < c; i++) assert(strlen(list[i].name) < sizeof LIB); free(bad); }
	assert(b2l_function_attributes(LIB, sizeof LIB, "plain_vert", list, 2) == 0);
	/* joined */
	struct b2l_mtl_function one = { "one", -1, NULL, "bytes..", 7 }, two = { "two", -1, NULL, "bytes..", 7 }, other = { "other", -1, NULL, "bytes....", 9 };
	id fs[3] = { a_function(&one, library, "one", nil), a_function(&two, library, "two_of_three", values), a_function(&other, second, "other", nil) };
	id descriptor = new_object("descriptor"), functions = new_object("array"), graphs = new_object("array"), archives = new_object("array");
	for (int i = 0; i < 3; i++) keep(functions, fs[i]); keep(archives, values); keep(descriptor, functions); keep(descriptor, graphs); keep(descriptor, archives);
	unsigned full_house = alive;
	for (int i = 0; i < 40; i++) {
		id e = nil, l = device_new_library_stitched(device, 0, descriptor, i & 1 ? &e : NULL); assert(l && !strcmp(l->cls, "ours") && !e && libraries == 2 && joins == (unsigned)i + 1); objc_release(l);
		assert(alive == full_house + 2 && descriptor->parts[0] == functions && descriptor->parts[2] == archives && functions->parts[0] == fs[0]);
	}
	assert(strstr(last, "a library of 3 functions joined by 0 graphs: compiled in") && strstr(last, "6 bytes, 1 functions")); assert(said <= 12 + 16); full_house += 2;
	before = said; unread = true; id e = nil; assert(!device_new_library_stitched(device, 0, descriptor, &e) && e && said == before + 1 && strstr(last, ": not read")); unread = false;
	refuses = true; e = nil; assert(!device_new_library_stitched(device, 0, descriptor, &e) && e && alive == full_house); refuses = false;
	unknown = true; e = nil; assert(!device_new_library_stitched(device, 0, descriptor, &e) && e && strstr(last, "no function one") && alive == full_house); unknown = false;
	off = true; joins = 0; e = nil; assert(!device_new_library_stitched(device, 0, descriptor, &e) && e && !joins && alive == full_house); off = false;
	keep(functions, device); e = nil; assert(!device_new_library_stitched(device, 0, descriptor, &e) && e && !joins && strstr(last, "not of this device") && alive == full_house); objc_release(functions->parts[--functions->n]);
	answers = 0; device_new_library_stitched_async(device, 0, descriptor, handler); assert(!answers && waiting && copies == 1 && device->held == 2);
	void (*run)(void *) = waiting; waiting = NULL; run(with); assert(answers == 1 && copies == 0 && got && !got_error && device->held == 1); objc_release(got); assert(alive == full_house);
	device_new_library_stitched_async(device, 0, descriptor, NULL); assert(!waiting);
	objc_release(descriptor); objc_release(functions); objc_release(graphs); objc_release(archives); for (int i = 0; i < 3; i++) gone(fs[i]);
	gone(library); gone(second); objc_release(values); objc_release(device); assert(alive == 0 && datas == 0);
	return 0;
}
"""
HEADER = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.h").read_text(encoding="utf-8")
types = HEADER[HEADER.index("#define B2L_MTL_NO_TYPE"):HEADER.index("/* Shader stages of the encoders' set* calls. */")]
READER = (ROOT / "userspace/b2l_reflection.h").read_text(encoding="utf-8")


def run(states, body, reader=READER):
    body = body.replace("void (^handler)(id reflection, id error)", "void (*handler)(id reflection, id error)")
    text = SRC.replace("TYPES", types, 1).replace("STATES", states, 1).replace("BODY", frees + theirs + body, 1).replace("BYTES", ",".join(map(str, library())), 1)
    text = text.replace("static struct b2l_mtl_signature *kept", "static struct b2l_mtl_signature *kept", 1)
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "b2l_reflection.h").write_text(reader, encoding="utf-8", newline="\n")
        # the frees use the driver's table, which is below them in the file as in b2l-metal.c
        (Path(d) / "t.c").write_text(text, encoding="utf-8", newline="\n")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-misleading-indentation", "-Wno-unused-variable",
                        "-Wno-unused-parameter", "-fsanitize=address,undefined", "-fno-sanitize=function", "-fno-sanitize-recover=all",   # one made-up message send stands for all
                        "-I", d, str(Path(d) / "t.c"), "-o", str(Path(d) / "t")], check=True)
        return subprocess.run([str(Path(d) / "t")], capture_output=True, text=True, timeout=60)


r = run(states, body)
assert r.returncode == 0, (r.stdout or "") + (r.stderr or "")
broken = [
    ("if (l->front == nil) {", "if (true) {"),
    ("		CFArrayAppendValue(functions, (const void *)one);\n		objc_release(one);\n", "		CFArrayAppendValue(functions, (const void *)one);\n"),
    ('			((void (*)(id, SEL, id))objc_msgSend)(copy, S("setBinaryArchives:"), (id)none);\n', "			;\n"),
    ("t->data_type == 1 ? 29 : t->data_type == 60 ? 28 : 18", "18"),
    ("of->align, of->size, NO, NO", "of->size + 1, of->size, NO, NO"),
    ("members != NULL && n == t->num_fields ? raw_object", "members != NULL ? raw_object"),
    ("			if (all != NULL) {\n				CFRelease(all);\n			}\n", ""),
    ("	if ((f->takes != nil || why[0] != 0) && told++ < 12) {", "	if (f->takes != nil || why[0] != 0) {"),
    ("(stage == 0 || stage == 5)", "true"),
    ("	const bool ready = copy != nil && functions != NULL && none != NULL && i == count;", "	const bool ready = true;"),
]
for old, new in broken:
    assert body.count(old) == 1, (body.count(old), old)
    assert run(states, body.replace(old, new)).returncode != 0, "not noticed: " + old
readers = [
    ("(word >> 14 & 1) << 2", "(word >> 14 & 1) << 1"),
    ("count > most || ", ""),
    (".index = word & 0x1fff", ".index = word"),
]
for old, new in readers:
    assert READER.count(old) == 1, old
    assert run(states, body, READER.replace(old, new)).returncode != 0, "not noticed: " + old
print("functions that say what they take, and functions joined by a graph; %d variants broken on purpose noticed: PASS" % (len(broken) + len(readers)))
