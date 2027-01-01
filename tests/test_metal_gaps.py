#!/usr/bin/env python3
"""Round 179: what every method of Metal was held against ours for, and was not there.

- a compute pipeline asked for with a handler, by descriptor or with options: the base class gave it to a compiler that is not
  there, and the handler was never called;
- buffers over an IOSurface and by descriptor; copies of several slices and levels, of whole textures, and with options;
- the library: between two encoders, a buffer over a surface and the textures of that surface see each other's bytes.

And of every method the library adds: its type string has as many arguments as its name and as its function.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
lib = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
PROGRAM = "cc"


def cut(text, start, end="\n}\n"):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


def fn(name, text=m):
    return cut(text, "static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", text)[1] + "\n" + name + "(")


# ---- names, types and functions ----
defines = {k: "".join(re.findall(r'"([^"]*)"', v)) for k, v in re.findall(r'#define (REGION|ORIGIN|SIZE)\s+((?:"[^"]*"\s*)+)', m)}
assert len(defines) == 3, defines


def arguments(types):
    """how many arguments a method's type string names after the result, self and the selector"""
    at, n = 0, 0
    while at < len(types):
        while types[at] in "rnNoORV^":
            at += 1
        if types[at] in "{[(":
            depth, start = 0, at
            while True:
                depth += (types[at] in "{[(") - (types[at] in "}])")
                at += 1
                if depth == 0:
                    break
        else:
            at += 2 if types[at:at + 2] == "@?" else 1
        n += 1
    return n - 3


wrong, count = [], 0
for name, function, types in re.findall(r'class_(?:add|replace)Method\(\w+,\s*S\(((?:\s*"[^"]*")+)\),\s*\(IMP\)(\w+),\s*((?:"[^"]*"|REGION|ORIGIN|SIZE|\s)+)\)', m):
    name = "".join(re.findall(r'"([^"]*)"', name))
    types = "".join(t.strip('"') if t.startswith('"') else defines[t] for t in re.findall(r'"[^"]*"|\w+', types))
    found = re.search(r"\n" + function + r"\(([^{;]*)\)\n\{", m)
    count += 1
    declared = None
    if found:
        text, depth, declared = found[1], 0, 1
        for c in text:
            depth += (c == "(") - (c == ")")
            declared += c == "," and depth == 0
    if name.count(":") != arguments(types) or (declared is not None and declared != name.count(":") + 2):
        wrong.append((name, types, arguments(types), declared))
# the two that take no deadline leave it where it is
assert {w[0] for w in wrong} == {"commitWithDeadline:", "commitAndWaitUntilSubmittedWithDeadline:"}, wrong
assert count > 400, count

for name in ("newComputePipelineStateWithFunction:options:completionHandler:", "newComputePipelineStateWithDescriptor:completionHandler:",
             "newComputePipelineStateWithDescriptor:options:completionHandler:", "newBufferWithIOSurface:", "newBufferWithDescriptor:",
             "newTextureWithDescriptor:iosurface:plane:slice:", "setColorStoreAction:atIndex:", "setDepthStoreAction:",
             "setStencilStoreAction:", "bufferBytesPerRow", "bufferOffset"):
    assert m.count('S("' + name + '")') == 1, name

# ---- what they do ----
plugin = r"""#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_mtl.h"
typedef struct object { const char *isa; void *state; int count; unsigned long length, options, pinned; void *contents, *surface, *gone; bool no_copy; } *id;
typedef const char *SEL;
typedef struct surface { uint8_t *start; size_t size; int count; } *IOSurfaceRef;
#define nil NULL
#define S(x) (x)
#define ONE(x) ((x) != 0 ? (x) : 1)
#define say(...) ((void)0)
typedef struct { unsigned long x, y, z; } mtl_origin;
typedef struct { unsigned long width, height, depth; } mtl_size;
static bool first_time(SEL s) { (void)s; return true; }
static bool trace_wanted(void) { return true; }
static bool gpu_ready(const char *what) { (void)what; return true; }
static void *state_of(id o) { return o != NULL ? o->state : NULL; }
static id objc_retain(id o) { if (o != NULL) o->count++; return o; }
static void objc_release(id o) { assert(o->count > 0); o->count--; }
static IOSurfaceRef CFRetain(IOSurfaceRef s) { s->count++; return s; }
static void CFRelease(void *s) { ((IOSurfaceRef)s)->count--; }
static uint32_t IOSurfaceGetID(IOSurfaceRef s) { (void)s; return 7; }
static size_t IOSurfaceGetAllocSize(IOSurfaceRef s) { return s->size; }
static const uint8_t *b2l_surface_start(IOSurfaceRef s) { return s->start; }
static id msg(id o, const char *s)
{
	if (strcmp(s, "computeFunction") == 0) return (id)o->contents;
	if (strcmp(s, "iosurface") == 0) return (id)o->surface;
	if (strcmp(s, "contents") == 0) return (id)o->contents;
	assert(strcmp(s, "deallocator") == 0); return (id)o->gone;
}
static unsigned long msg_u(id o, const char *s)
{ return strcmp(s, "length") == 0 ? o->length : strcmp(s, "resourceOptions") == 0 ? o->options : strcmp(s, "pinnedGPUAddress") == 0 ? o->pinned : 0; }
static bool msg_b(id o, const char *s) { assert(strcmp(s, "noCopy") == 0); return o->no_copy; }

/* pipelines */
static struct object pipeline = { "pipeline", NULL, 0, 0, 0, 0, NULL, NULL, NULL, false }, why_not = pipeline_error, reflected = pipeline_error;
static bool refuse; static id made_of, made_by;
static id compute_make(id device, id function, id descriptor, id *reflection, id *error)
{
	(void)device; made_of = function; made_by = descriptor;
	if (refuse) { *error = &why_not; return nil; }
	if (reflection != NULL) *reflection = &reflected;
	pipeline.count = 1;
	return &pipeline;
}
static unsigned told; static id got[3];
static void two(id p, id e) { told++; got[0] = p; got[1] = NULL; got[2] = e; assert(p == NULL || p->count == 1); }
static void three(id p, id r, id e) { told++; got[0] = p; got[1] = r; got[2] = e; assert(p == NULL || p->count == 1); }

/* buffers */
struct buffer_state { struct b2l_mtl_buffer *mb; uint64_t length; unsigned long options; };
struct b2l_mtl_buffer { const void *bytes; bool on_surface; void (*over)(void *); void *context; };
static struct { char how; const void *bytes; unsigned long length, options; void *gone; } last;
static struct b2l_mtl_buffer one_buffer; static struct buffer_state one_state = { &one_buffer, 0, 0 };
static struct object one_object = { "buffer", &one_state, 1, 0, 0, 0, NULL, NULL, NULL, false };
static id buffer_make_as(unsigned long length, const void *bytes, unsigned long options, const char *what, bool shared)
{ (void)what; assert(shared); last.how = 's'; last.bytes = bytes; last.length = length; last.options = options; return &one_object; }
static id device_new_buffer(id self, SEL c, unsigned long length, unsigned long options)
{ (void)self; (void)c; last.how = 'l'; last.bytes = NULL; last.length = length; last.options = options; return &one_object; }
static id device_new_buffer_bytes(id self, SEL c, const void *bytes, unsigned long length, unsigned long options)
{ (void)self; (void)c; last.how = 'b'; last.bytes = bytes; last.length = length; last.options = options; return &one_object; }
static id device_new_buffer_nocopy(id self, SEL c, void *bytes, unsigned long length, unsigned long options, void (^gone)(void *, unsigned long))
{ (void)self; (void)c; last.how = 'n'; last.bytes = bytes; last.length = length; last.options = options; last.gone = (void *)(uintptr_t)gone; return &one_object; }
static void on_release(struct b2l_mtl_buffer *b, void (*over)(void *), void *context) { b->over = over; b->context = context; }
static void on_surface(struct b2l_mtl_buffer *b) { b->on_surface = true; }

/* copies */
struct texture_state { struct b2l_mtl_texture_desc desc; };
static struct { uint32_t fs, fl, ts, tl, w, h, d; } copies[400]; static unsigned ncopies, refused, rows;
static struct b2l_mtl_cmdbuf { int x; } *const open_one = (void *)&ncopies;
static struct b2l_mtl_cmdbuf *recording(id self) { (void)self; return open_one; }
static void *mesa_texture(id o) { return o != NULL && strcmp(o->isa, "texture") == 0 ? o : NULL; }
static void unsupported(struct b2l_mtl_cmdbuf *c, const char *why) { (void)c; (void)why; refused++; }
static struct { void (*cmdbuf_unsupported)(struct b2l_mtl_cmdbuf *, const char *); void (*buffer_on_release)(struct b2l_mtl_buffer *, void (*)(void *), void *);
	void (*buffer_on_surface)(struct b2l_mtl_buffer *); } table = { unsupported, on_release, on_surface }, *mtl = &table;
static void blit_copy_texture(id self, SEL c, id from, unsigned long fs, unsigned long fl, mtl_origin fo, mtl_size size, id to, unsigned long ts,
    unsigned long tl, mtl_origin o)
{
	(void)self; (void)c; (void)from; (void)to;
	assert(fo.x + fo.y + fo.z + o.x + o.y + o.z == 0 && ncopies < 400);
	copies[ncopies].fs = (uint32_t)fs; copies[ncopies].fl = (uint32_t)fl; copies[ncopies].ts = (uint32_t)ts; copies[ncopies].tl = (uint32_t)tl;
	copies[ncopies].w = (uint32_t)size.width; copies[ncopies].h = (uint32_t)size.height; copies[ncopies].d = (uint32_t)size.depth;
	ncopies++;
}
static void blit_buffer_to_texture(id self, SEL c, id from, unsigned long offset, unsigned long row, unsigned long image, mtl_size size, id to,
    unsigned long slice, unsigned long level, mtl_origin o)
{ (void)self; (void)c; (void)from; (void)to; (void)o; assert(offset == 1 && row == 2 && image == 3 && size.width == 4 && slice == 5 && level == 6); rows++; }
static void blit_texture_to_buffer(id self, SEL c, id from, unsigned long slice, unsigned long level, mtl_origin o, mtl_size size, id to,
    unsigned long offset, unsigned long row, unsigned long image)
{ (void)self; (void)c; (void)from; (void)to; (void)o; assert(offset == 1 && row == 2 && image == 3 && size.width == 4 && slice == 5 && level == 6); rows++; }
""".replace("pipeline_error", '{ "error", NULL, 0, 0, 0, 0, NULL, NULL, NULL, false }') + "".join(fn(n) for n in (
    "device_new_compute_descriptor_async", "compute_make_told", "device_new_compute_options_async", "device_new_compute_descriptor_options_async",
    "surface_over", "device_new_buffer_iosurface", "device_new_buffer_descriptor")) + \
    cut(m, "/* b2l_texture_shape (", "/* b2l_texture_shape end */\n") + "".join(fn(n) for n in (
    "blit_copy_texture_slices", "blit_copy_texture_whole", "blit_options_plain", "blit_buffer_to_texture_options",
    "blit_texture_to_buffer_options")) + r"""
static struct texture_state ts[2]; static struct object tex[2] = { { "texture", &ts[0], 1, 0, 0, 0, NULL, NULL, NULL, false }, { "texture", &ts[1], 1, 0, 0, 0, NULL, NULL, NULL, false } };
static void shape(unsigned i, uint32_t type, uint32_t w, uint32_t h, uint32_t d, uint32_t levels, uint32_t slices, uint32_t format)
{ memset(&ts[i], 0, sizeof(ts[i])); ts[i].desc.type = type; ts[i].desc.width = w; ts[i].desc.height = h; ts[i].desc.depth = d;
	ts[i].desc.mip_levels = levels; ts[i].desc.array_length = slices; ts[i].desc.pixel_format = format; }
static unsigned whole(void) { ncopies = refused = 0; blit_copy_texture_whole(NULL, "x", &tex[0], &tex[1]); return ncopies; }
int main(void)
{
	struct object f = { "function", NULL, 1, 0, 0, 0, NULL, NULL, NULL, false }, d = { "descriptor", NULL, 1, 0, 0, 0, &f, NULL, NULL, false };
	for (int no = 0; no < 2; no++) {
		refuse = no != 0;
		for (int k = 0; k < 4; k++) {
			told = 0;
			if (k == 0) device_new_compute_descriptor_async(NULL, "x", &d, two);
			if (k == 1) device_new_compute_options_async(NULL, "x", &f, 1, three);
			if (k == 2) device_new_compute_descriptor_options_async(NULL, "x", &d, 1, three);
			if (k == 3) device_new_compute_descriptor_options_async(NULL, "x", &d, 0, three);
			assert(told == 1 && made_of == &f && made_by == (k == 1 ? NULL : &d));
			assert(got[0] == (no ? NULL : &pipeline) && got[2] == (no ? &why_not : NULL));
			assert(got[1] == (no || k == 0 || k == 3 ? NULL : &reflected));
			assert(no || pipeline.count == 0);      /* the caller's now, if it kept it */
			device_new_compute_descriptor_options_async(NULL, "x", &d, 0, NULL);
		}
	}
	/* a surface's memory, kept while the buffer's is used */
	uint8_t memory[64]; struct surface s = { memory, 64, 1 }, away = { NULL, 64, 1 };
	assert(device_new_buffer_iosurface(NULL, "x", &s) == &one_object && last.how == 's' && last.bytes == memory && last.length == 64);
	assert(one_buffer.on_surface && s.count == 2 && one_buffer.over != NULL);
	one_buffer.over(one_buffer.context);
	assert(s.count == 1 && device_new_buffer_iosurface(NULL, "x", NULL) == nil && device_new_buffer_iosurface(NULL, "x", &away) == nil);
	struct object b = { "descriptor", NULL, 1, 100, 32, 0, NULL, NULL, NULL, false };
	assert(device_new_buffer_descriptor(NULL, "x", &b) != nil && last.how == 'l' && last.length == 100 && last.options == 32);
	b.contents = memory; b.gone = &memory[3];
	assert(device_new_buffer_descriptor(NULL, "x", &b) != nil && last.how == 'b' && last.bytes == memory);
	b.no_copy = true;
	assert(device_new_buffer_descriptor(NULL, "x", &b) != nil && last.how == 'n' && last.gone == &memory[3]);
	b.surface = &s;
	assert(device_new_buffer_descriptor(NULL, "x", &b) != nil && last.how == 's' && last.length == 64);
	one_buffer.over(one_buffer.context);
	b.pinned = 4096;
	assert(device_new_buffer_descriptor(NULL, "x", &b) == nil && s.count == 1);

	/* a cube with its levels */
	shape(0, 5, 16, 16, 1, 5, 1, 70); shape(1, 5, 16, 16, 1, 5, 1, 70);
	assert(whole() == 30 && refused == 0);
	for (unsigned i = 0; i < 30; i++) {
		assert(copies[i].fs == i / 5 && copies[i].ts == i / 5 && copies[i].fl == i % 5 && copies[i].tl == i % 5 && copies[i].w == 16u >> i % 5 &&
		    copies[i].h == copies[i].w && copies[i].d == 1);
	}
	/* the smaller one's largest level, either way; what only one has stays */
	shape(1, 3, 4, 4, 1, 2, 9, 70);
	assert(whole() == 12 && copies[0].fl == 2 && copies[0].tl == 0 && copies[1].fl == 3 && copies[1].w == 2);
	shape(0, 2, 8, 2, 1, 1, 1, 70); shape(1, 2, 32, 8, 1, 6, 1, 70);
	assert(whole() == 1 && copies[0].fl == 0 && copies[0].tl == 2 && copies[0].w == 8 && copies[0].h == 2);
	shape(0, 2, 30, 7, 1, 1, 1, 70);
	assert(whole() == 0 && refused == 1);
	shape(0, 7, 8, 8, 8, 4, 1, 70); shape(1, 7, 8, 8, 8, 4, 1, 70);
	assert(whole() == 4 && copies[1].d == 4 && copies[3].d == 1);
	shape(0, 6, 8, 8, 1, 1, 2, 70); shape(1, 6, 8, 8, 1, 1, 2, 70);
	assert(whole() == 12);
	/* asked for by number */
	ncopies = refused = 0;
	blit_copy_texture_slices(NULL, "x", &tex[0], 3, 0, &tex[1], 5, 0, 7, 1);
	assert(ncopies == 7 && copies[6].fs == 9 && copies[6].ts == 11 && refused == 0);
	blit_copy_texture_slices(NULL, "x", &tex[0], 3, 0, &tex[1], 6, 0, 7, 1);
	blit_copy_texture_slices(NULL, "x", &tex[0], 0, 0, &tex[1], 0, 0, 1, 2);
	blit_copy_texture_slices(NULL, "x", &f, 0, 0, &tex[1], 0, 0, 1, 1);
	assert(ncopies == 7 && refused == 3);
	/* with options */
	refused = 0;
	const mtl_origin o = { 0, 0, 0 }; const mtl_size z = { 4, 1, 1 };
	static const struct { uint32_t format; unsigned long options; bool goes; } cases[] = { { 70, 0, true }, { 252, 1, true }, { 253, 2, true },
	    { 260, 0, true }, { 260, 1, false }, { 260, 2, false }, { 255, 1, false }, { 160, 4, true } };
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		ts[0].desc.pixel_format = cases[i].format;
		rows = refused = 0;
		blit_buffer_to_texture_options(NULL, "x", &f, 1, 2, 3, z, &tex[0], 5, 6, o, cases[i].options);
		blit_texture_to_buffer_options(NULL, "x", &tex[0], 5, 6, o, z, &f, 1, 2, 3, cases[i].options);
		assert(rows == (cases[i].goes ? 2u : 0u) && refused == 2 - rows);
	}
	puts("metal gaps: the methods: ok");
	return 0;
}
"""
library = r"""#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct b2l_mtl_device { bool pending; struct b2l_mtl_buffer *wrote; };
struct b2l_mtl_buffer { struct b2l_mtl_device *dev; const uint8_t *source; uint8_t *map; uint64_t length, wrote_from, wrote_to; bool on_surface; struct b2l_mtl_buffer *wrote_next; };
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define b2l_drm_note(...) ((void)0)
static void (*gpu)(void);               /* what it has not finished */
static unsigned settled;
static void settle(struct b2l_mtl_device *dev) { if (gpu != NULL) gpu(); gpu = NULL; dev->pending = false; settled++; }
static uint8_t *buffer_cpu(const struct b2l_mtl_buffer *b) { return (uint8_t *)(uintptr_t)b->source; }
static bool buffer_ready(struct b2l_mtl_buffer *b) { (void)b; assert(0); return false; }
static unsigned shared_refreshes, shared_unchanged;
""" + fn("buffers_give_back", lib) + fn("buffer_refresh", lib) + cut(lib, "#define SURFACE_BUFFERS", "\n") + fn("surface_buffers_meet", lib) + r"""
static uint8_t surface[8192], copy[8192];
static void texture_drawn(void) { memset(surface, 2, 4096); }           /* a texture over the surface's first half */
static void kernel_ran(void) { memset(copy + 4096, 3, 4096); }          /* a kernel wrote the buffer's second half */
int main(void)
{
	struct b2l_mtl_device dev = { false, NULL };
	struct b2l_mtl_buffer b = { &dev, surface, copy, 8192, 0, 0, true, NULL }, *all[1] = { &b };
	memset(surface, 1, sizeof(surface));
	buffer_refresh(&b);
	assert(copy[0] == 1 && copy[8191] == 1 && settled == 0);
	surface_buffers_meet(&dev, all, 1);
	assert(settled == 0);                   /* nothing drawn since: nothing to wait for */
	gpu = texture_drawn; dev.pending = true;
	surface_buffers_meet(&dev, all, 1);
	assert(settled == 1 && copy[0] == 2 && copy[4096] == 1);
	gpu = kernel_ran; dev.pending = true;
	b.wrote_from = 4096; b.wrote_to = 8192; dev.wrote = &b;
	surface_buffers_meet(&dev, all, 1);
	assert(settled == 2 && surface[0] == 2 && surface[4096] == 3 && surface[8191] == 3 && copy[8191] == 3 && dev.wrote == NULL && b.wrote_to == 0);
	gpu = texture_drawn; dev.pending = true; surface[0] = 9;
	buffer_refresh(&b);                     /* the next command buffer, the GPU still at the one before */
	assert(settled == 3 && copy[0] == 2);
	surface_buffers_meet(&dev, all, 0);
	gpu = texture_drawn; dev.pending = true;
	surface_buffers_meet(&dev, all, 0);
	assert(settled == 3);                   /* a command buffer without such buffers waits for nothing */
	puts("metal gaps: the library: ok");
	return 0;
}
"""


def run(source, broken=False):
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / "t.c"
        c.write_text(source.replace("(^", "(*"), encoding="utf-8", newline="\n")
        subprocess.run([PROGRAM, "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined",
                        "-I", str(ROOT / "scripts/mesa/b2l-target"), str(c), "-o", str(Path(d) / "t")], check=True)
        return subprocess.run([str(Path(d) / "t")], check=not broken, **(dict(stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL) if broken else {})).returncode


run(plugin)
run(library)
for source, old, new in (
        (plugin, "compute_make_told(self, function, nil, options, handler);", "(void)handler; (void)options; (void)self; (void)function;"),
        (plugin, "handler(p, reflection, error);", "handler(p, error, reflection);"),
        (plugin, "mtl->buffer_on_surface(s->mb);", ""),
        (plugin, "(void *)CFRetain(surface)", "(void *)surface"),
        (plugin, "d->type == 5 ? 6 :", "d->type == 5 ? 1 :"),
        (plugin, "return la - *from < lb - *to ? la - *from : lb - *to;", "return la;"),
        (plugin, "to_slice + slices > shape_slices(&b->desc)", "false"),
        (plugin, "(format == 255 || format == 260)", "(format == 255)"),
        (library, "if (b->on_surface && b->dev->pending) {", "if (false) {"),
        (library, "	settle(dev);\n	buffers_give_back(dev);", "	buffers_give_back(dev);\n	settle(dev);"),
        (library, "	buffers_give_back(dev);\n	for", "	for")):
    assert source.count(old) == 1, (source.count(old), old)
    assert run(source.replace(old, new), broken=True) != 0, "not noticed: " + old

# where the library calls them
execute = lib[lib.index("	struct b2l_mtl_buffer *on_surfaces[SURFACE_BUFFERS];"):]
for start in ("		case OP_PASS_BEGIN:\n", "		case OP_COMPUTE_BEGIN:\n"):
    assert execute[execute.index(start) + len(start):].startswith("			surface_buffers_meet(dev, on_surfaces, surfaces);\n"), start
print("metal gaps: %d methods' types, the methods and the library: ok" % count)
