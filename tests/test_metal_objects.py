#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the state behind the Metal library's objects (userspace/b2l-metal.c), as it is.

- an object's ivar: the Objective-C runtime is asked its place once for each class of ours, not at every message;
  a class that is not ours, and one made from ours, are still answered right, from many threads at once;
- a heap gets back what its buffers and textures took, once, when they go or are made aliasable: it used to be full
  for good after its size had been given out once;
- newBufferWithBytesNoCopy: nil, not a NULL read, without a Panfrost device; the caller's memory is given back when
  libb2l-mesa says that nobody uses the buffer, not when the object goes.
Blocks are functions here.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")


def cut(start, end="\n}\n"):
    at = m.index(start)
    return m[at:m.index(end, at) + len(end)]


def fn(name):
    return cut("static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", m)[1] + "\n" + name + "(")


assert m.count('S("makeAliasable"), (IMP)resource_make_aliasable') == 2        # buffers and textures

src = r"""#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct cls { char name[40]; const struct cls *super; ptrdiff_t offset; };
typedef const struct cls *Class;
typedef struct object { Class isa; char room[56]; int count; } *id;
typedef const char *SEL;
typedef const ptrdiff_t *Ivar;
#define nil NULL
#define Nil NULL
#define S(x) (x)
static _Atomic unsigned asked;
static Class object_getClass(id o) { return o->isa; }
static const char *class_getName(Class c) { return c->name; }
static Ivar class_getInstanceVariable(Class c, const char *name)
{
	assert(strcmp(name, "_b2l") == 0);
	asked++;
	for (; c != NULL; c = c->super) {
		if (c->offset != 0) {
			return &c->offset;
		}
	}
	return NULL;
}
static ptrdiff_t ivar_getOffset(Ivar i) { return *i; }
static id objc_retain(id o) { o->count++; return o; }
static unsigned freed_heaps;
static void objc_release(id o) { assert(o->count > 0); if (--o->count == 0) freed_heaps++; }
static id class_createInstance(Class c, size_t extra) { (void)extra; id o = calloc(1, sizeof(*o)); o->isa = c; o->count = 1; return o; }
struct objc_super { id receiver; Class super; };
static Class objc_getClass(const char *n) { (void)n; return NULL; }
static void objc_msgSendSuper(struct objc_super *s, SEL x) { (void)x; free(s->receiver); }
static bool first_time(SEL s) { (void)s; return true; }
#define say(...) ((void)0)
static bool trace_wanted(void) { return true; }
struct b2l_mtl_buffer { void (*over)(void *); void *context; const void *bytes; };
struct b2l_mtl_texture { unsigned long size; };
static unsigned released;
static struct b2l_mtl_buffer *buffer_new(void *d, uint64_t n, const void *b, char *w, size_t z)
{ (void)d; (void)n; (void)w; (void)z; struct b2l_mtl_buffer *x = calloc(1, sizeof(*x)); x->bytes = b; return x; }
static struct b2l_mtl_buffer *last;
static void buffer_release(struct b2l_mtl_buffer *b) { released++; if (b->bytes == NULL) free(b); else last = b; }   /* a texture on it may stay */
static void buffer_share(struct b2l_mtl_buffer *b, const void *x) { b->bytes = x; }
static void buffer_on_release(struct b2l_mtl_buffer *b, void (*f)(void *), void *c) { b->over = f; b->context = c; }
static unsigned long texture_allocated_size(struct b2l_mtl_texture *t) { return t->size; }
struct table { unsigned version; __typeof(&buffer_new) buffer_new, buffer_new_shared; __typeof(&buffer_release) buffer_release;
	__typeof(&buffer_share) buffer_share; __typeof(&buffer_on_release) buffer_on_release;
	__typeof(&texture_allocated_size) texture_allocated_size; };
static struct table table = { 12, buffer_new, buffer_new, buffer_release, buffer_share, buffer_on_release, texture_allocated_size };
static struct table *mtl;
static int copied;
#define Block_copy(b) (copied++, (b))
#define Block_release(b) (copied--)
static int device_, *mdev;
static const struct cls buffer_class = { "B2LMetalBuffer", NULL, 8 }, texture_class = { "B2LMetalTexture", NULL, 8 },
    heap_class = { "B2LMetalHeap", NULL, 8 }, other = { "NSObject", NULL, 0 },
    layout = { "B2LMetalArgumentLayout", &other, 40 }, kvo = { "NSKVONotifying_B2LMetalHeap", &heap_class, 0 };
static Class gBufferClass = &buffer_class;
static id gDevice;
""" + cut("struct base {", "\n};\n") + cut("#define MET_CLASSES", "\n") + fn("slot_of") + fn("state_of") + fn("make_object") + \
    "static void heap_give_back(struct base *b);\n" + fn("dealloc_with") + fn("gpu_ready") + \
    cut("struct buffer_state {", "\n};\n") + fn("buffer_free") + fn("buffer_make_as") + fn("buffer_make") + \
    cut("struct nocopy {", "\n};\n") + fn("nocopy_over") + fn("device_new_buffer_nocopy") + r"""
struct texture_state { struct base b; struct b2l_mtl_texture *mt; struct b2l_mtl_texture one; };
static id device_new_texture(id self, SEL _cmd, id d)
{ (void)self; (void)_cmd; (void)d; struct texture_state *s = calloc(1, sizeof(*s)); s->mt = &s->one; s->one.size = 5000; return make_object(&texture_class, s); }
""" + cut("struct heap_state {", "\n};\n") + fn("heap_charge") + fn("heap_give_back") + fn("resource_make_aliasable") + \
    fn("heap_available") + fn("heap_new_buffer") + fn("heap_new_buffer_offset") + fn("heap_new_texture") + r"""
static unsigned given_back;
static void mine_again(void *bytes, unsigned long length) { assert(strcmp(bytes, "caller") == 0 && length == 7); given_back++; }
static struct object objects[3] = { { &buffer_class, { 0 }, 1 }, { &layout, { 0 }, 1 }, { &kvo, { 0 }, 1 } };
static void *many(void *x)
{
	(void)x;
	for (unsigned i = 0; i < 20000; i++) {
		assert((char *)slot_of(&objects[0]) == (char *)&objects[0] + 8 && (char *)slot_of(&objects[1]) == (char *)&objects[1] + 40);
	}
	return NULL;
}
int main(void)
{
	/* without a device */
	assert(device_new_buffer_nocopy(NULL, "x", "caller", 7, 0, mine_again) == nil && given_back == 0);
	mtl = &table;
	mdev = &device_;
	/* where the state is */
	struct object foreign = { &other, { 0 }, 1 };
	pthread_t t[4];
	asked = 0;
	for (unsigned i = 0; i < 4; i++) assert(pthread_create(&t[i], NULL, many, NULL) == 0);
	for (unsigned i = 0; i < 4; i++) pthread_join(t[i], NULL);
	assert(asked <= 8 * 4);                 /* 160,000 messages */
	const unsigned before = asked;
	assert(slot_of(NULL) == NULL && slot_of(&foreign) == NULL && slot_of(&foreign) == NULL && asked == before + 2);
	assert((char *)slot_of(&objects[2]) == (char *)&objects[2] + 8 && (char *)slot_of(&objects[2]) == (char *)&objects[2] + 8);
	assert(asked == before + 4);            /* made by others from ours: always asked */
	/* a heap of two pages, used for a thousand frames */
	struct heap_state *h = calloc(1, sizeof(*h));
	h->size = 12288;
	id heap = make_object(&heap_class, h);
	for (unsigned i = 0; i < 1000; i++) {
		id b = heap_new_buffer(heap, "x", 4000, 0);
		id c = heap_new_texture(heap, "x", nil);
		assert(b != nil && c != nil && h->used == 4096 + 8192 && heap_available(heap, "x", 0) == 0 && heap->count == 3);
		assert(heap_new_buffer(heap, "x", 1, 0) == nil);
		resource_make_aliasable(b, "x");
		resource_make_aliasable(b, "x");
		assert(h->used == 8192 && heap->count == 3);
		dealloc_with(b, buffer_free);
		dealloc_with(c, NULL);
		assert(h->used == 0 && heap->count == 1 && heap_available(heap, "x", 0) == 12288);
	}
	assert(released == 1000);
	/* a placement heap: one over another, inside it */
	h->type = 1;
	for (unsigned i = 0; i < 9; i++) {
		id b = heap_new_buffer_offset(heap, "x", 8192, 0, 4096);
		assert(b != nil);
		dealloc_with(b, buffer_free);
	}
	assert(h->used == 0);
	/* the object goes, a texture on the buffer stays: the memory is not given back yet */
	id b = device_new_buffer_nocopy(NULL, "x", "caller", 7, 0, mine_again);
	assert(b != nil && copied == 1);
	dealloc_with(b, buffer_free);
	assert(given_back == 0 && copied == 1 && last != NULL && last->over != NULL);
	last->over(last->context);              /* libb2l-mesa: the last user is gone (tests/test_shared_buffer.py) */
	assert(given_back == 1 && copied == 0);
	free(last);
	b = device_new_buffer_nocopy(NULL, "x", "caller", 7, 0, NULL);
	dealloc_with(b, buffer_free);
	assert(last->over == NULL);
	free(last);
	dealloc_with(heap, NULL);
	puts("metal objects: ok");
	return 0;
}
"""
src = src.replace("(^", "(*")
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(src, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined", str(c),
                    "-o", str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)
