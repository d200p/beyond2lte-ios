#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Programs an app compiles as it runs (round 172): -newLibraryWithSource:options:compilerTask:error: and its later-answering twin.

Metal's own method makes a library of its own class; ours takes the .metallib out of it. The methods as they are, with objects that
count who holds them: compiled or refused, without data, not read by our reader; every object is let go, and the answer comes once.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
start = m.index("static id\nlibrary_of_theirs(")
whole = m[start:m.index("static id\ndevice_new_default_library_bundle(", start)]
for need in ('S("newLibraryWithSource:options:compilerTask:error:"), (IMP)device_new_library_source, "@@:@@@^@")',
             '(IMP)device_new_library_source_async, "v@:@@@@?")'):
    assert need in m, need

SRC = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct object { int held; const char *what; const void *bytes; size_t size; struct object *data; };
typedef struct object *id; typedef const char *SEL; typedef struct class *Class; typedef void (*IMP)(void);
#define nil ((id)0)
#define S(x) (x)
#define _Atomic
struct objc_super { id receiver; Class super_class; };
struct b2l_mtl_library { int held; };
static Class gDeviceBase; static void *mdev;
static bool ready = true; static unsigned alive, answers, said; static int kind; static char last[400];
enum { GOOD, REFUSED, NO_DATA, NOT_READ };
static id new_object(const char *what) { id o = calloc(1, sizeof *o); o->held = 1; o->what = what; alive++; return o; }
static id objc_retain(id o) { assert(o && o->held > 0); o->held++; return o; }
static void objc_release(id o) { assert(o && o->held > 0); if (--o->held == 0) { alive--; if (o->data) objc_release(o->data); free(o); } }
static struct object an_error = { 1, "error", 0, 0, 0 };
static bool gpu_ready(const char *w) { (void)w; return ready; }
static uint64_t now_us(void) { static uint64_t t; return t += 1500; }
static void set_error(id *e, long c, const char *t) { (void)c; (void)t; if (e) *e = &an_error; }
static void say(const char *f, ...) { va_list v; va_start(v, f); vsnprintf(last, sizeof last, f, v); va_end(v); said++; }
static void cstring(id o, char *out, size_t n) { snprintf(out, n, "%s", o ? "line one\nline two" : ""); }
static id msg(id o, const char *sel) {
	if (!o) return nil;
	assert(o->held > 0);
	if (!strcmp(sel, "libraryDataContents")) return o->data ? objc_retain(o->data) : nil;
	if (!strcmp(sel, "bytes")) return (id)o->bytes;
	if (!strcmp(sel, "copy")) return objc_retain(o);
	assert(!strcmp(sel, "localizedDescription")); return o;
}
static unsigned long msg_u(id o, const char *sel) { assert(!strcmp(sel, "length")); return o ? o->size : 0; }
static id super_make(struct objc_super *up, SEL cmd, id source, id options, id task, id *error) {
	assert(up->super_class == gDeviceBase && !strcmp(cmd, "newLibraryWithSource:options:compilerTask:error:") && source && source->held > 0);
	assert((!options || options->held > 0) && (!task || task->held > 0));
	if (kind == REFUSED) { *error = &an_error; return nil; }
	id l = new_object("theirs"); static const char bytes[] = "MTLB....";
	if (kind != NO_DATA) { l->data = new_object("data"); l->data->bytes = bytes; l->data->size = 8; }
	return l;
}
#define objc_msgSendSuper super_make
static struct b2l_mtl_library *new_data(void *d, const void *b, size_t n, char *why, size_t room) {
	(void)d; assert(n == 8 && !memcmp(b, "MTLB", 4)); if (kind == NOT_READ) { snprintf(why, room, "not read"); return NULL; }
	struct b2l_mtl_library *l = calloc(1, sizeof *l); l->held = 1; return l;
}
static unsigned count_of(struct b2l_mtl_library *l) { return l->held + 6; }
static struct { struct b2l_mtl_library *(*library_new_data)(void *, const void *, size_t, char *, size_t); unsigned (*library_count)(struct b2l_mtl_library *); }
    table = { new_data, count_of }, *mtl = &table;
static id library_wrap(struct b2l_mtl_library *l, const char *w, uint64_t t0) { (void)w; (void)t0; free(l); return new_object("ours"); }
/* blocks are functions here */
struct handler { int held; void (*call)(id, id); };
#define DECLARED(x) x
static void (*waiting)(void *); static void *with; static int copies;
static void *copied(void *b) { copies++; return b; }
#define Block_copy(b) ((library_handler_t)copied((void *)(b)))
#define Block_release(b) ((void)(b), copies--)
static void dispatch_async_f(int q, void *c, void (*f)(void *)) { (void)q; assert(!waiting); waiting = f; with = c; }
#define QOS_CLASS_USER_INITIATED 0
#define dispatch_get_global_queue(a, b) 0
static void *objc_autoreleasePoolPush(void) { return &alive; }
static void objc_autoreleasePoolPop(void *p) { assert(p == &alive); }
WHOLE
static id got, got_error;
static void handler(id l, id e) { answers++; got = l ? objc_retain(l) : nil; got_error = e; }
int main(void) {
	id device = new_object("device"), source = new_object("source"), options = new_object("options"), task = new_object("task"); source->size = 40;
	for (kind = GOOD; kind <= NOT_READ; kind++) for (int with_them = 0; with_them < 2; with_them++) {
		id e = nil, o = with_them ? options : nil, t = with_them ? task : nil;
		id l = device_new_library_source(device, 0, source, o, t, with_them ? &e : NULL);
		assert((l != nil) == (kind == GOOD) && (!with_them || (e != nil) == (kind != GOOD)) && alive == 4 + (kind == GOOD));
		if (kind == GOOD) assert(!strcmp(l->what, "ours")); if (l) objc_release(l);
		if (kind == REFUSED) assert(strstr(last, "line one line two") && !strchr(last, '\n'));
		if (kind == NOT_READ) assert(strstr(last, "(40 characters): compiled in") && strstr(last, ": not read")); if (kind == NO_DATA) assert(strstr(last, "no data"));
		answers = 0; device_new_library_source_async(device, 0, source, o, t, handler);
		assert(answers == 0 && waiting && copies == 1 && source->held == 2 && device->held == 2 && (!with_them || (options->held == 2 && task->held == 2)));
		void (*f)(void *) = waiting; waiting = NULL; f(with);
		assert(answers == 1 && copies == 0 && (got != nil) == (kind == GOOD) && (got_error != nil) == (kind != GOOD)); if (got) objc_release(got);
		assert(alive == 4 && source->held == 1 && device->held == 1 && options->held == 1 && task->held == 1);
	}
	device_new_library_source_async(device, 0, source, nil, nil, NULL); assert(!waiting);
	ready = false; id e = nil; assert(device_new_library_source(device, 0, source, nil, nil, &e) == nil && e && alive == 4);
	ready = true; kind = GOOD; for (int i = 0; i < 100; i++) objc_release(device_new_library_source(device, 0, source, nil, nil, NULL));
	assert(said <= 17 + 8);
	const unsigned before = said; kind = NOT_READ; assert(device_new_library_source(device, 0, source, nil, nil, NULL) == nil && said == before + 1);
	return 0;
}
"""


def run(text):
    text = text.replace("typedef void (^library_handler_t)(id library, id error);", "typedef void (*library_handler_t)(id library, id error);")
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "t.c").write_text(SRC.replace("WHOLE", text), encoding="utf-8", newline="\n")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-misleading-indentation",
                        "-Wno-unused-parameter", "-fsanitize=address,undefined", "-fno-sanitize-recover=all", str(Path(d) / "t.c"), "-o", str(Path(d) / "t")], check=True)
        return subprocess.run([str(Path(d) / "t")], capture_output=True, text=True, timeout=60)


r = run(whole)
assert r.returncode == 0, (r.stdout or "") + (r.stderr or "")
broken = [
    ("	objc_release(theirs);\n", ""),
    ("		objc_release(data);\n", "		;\n"),
    ("		*error = theirs_error;\n", "		*error = nil;\n"),
    ("	c->handler(library, error);\n", "	c->handler(library, nil);\n"),
    ("	Block_release(c->handler);\n", ""),
    ("		objc_release(library);\n", "		;\n"),
    ("	c->device = objc_retain(self);\n", "	c->device = self;\n"),
    ("const bool tell = told++ < 16;", "const bool tell = true; (void)told;"),
    ("	if (tell || ml == NULL) {", "	if (tell) {"),
]
for old, new in broken:
    assert whole.count(old) == 1, old
    assert run(whole.replace(old, new)).returncode != 0, "not noticed: " + old
print("libraries from their source: compiled, refused, empty, unread, at once and later; %d variants broken on purpose noticed: PASS" % len(broken))
