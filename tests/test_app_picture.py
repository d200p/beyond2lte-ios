#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 162: the picture of an app that opens, unpacked on another processor (userspace/b2l-picture.h, as it is, with a small
made-up Objective-C, CoreGraphics, IOSurface and dispatch). The view gets an image on a surface; when the transaction goes out
the picture is in it, once, whoever drew it: the queue before, the main thread itself, or the queue while the main thread waits.
Whatever is not as expected leaves Apple's image. Every object is counted: nothing is left behind and nothing freed twice."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
PART = (ROOT / 'userspace/b2l-picture.h').read_text(encoding='utf-8')
assert (ROOT / 'userspace/b2l-kbd.c').read_text(encoding='utf-8').count('\t\tpicture_install(args);\n') == 1
BEFORE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#ifndef __APPLE__
void *_NSConcreteStackBlock[32], *_NSConcreteGlobalBlock[32];
#endif
/* a Mac's headers have their own */
#define getprogname made_up_progname
#define pthread_main_np made_up_main_np
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
/* one kind of object for all: counted */
typedef struct cls *Class; typedef struct obj { Class isa; int refs; int kind; void *of; double scale; long turned; bool opaque;
  size_t w, h, depth, row; struct obj *space; int model; struct obj *colors, *made_list; int drawn, black, copied, locked, coarse; unsigned char *base; int count; const char *name; } *id;
typedef const char *SEL; typedef void (*IMP)(void); typedef struct meth { const char *name, *types; IMP imp; } *Method; struct cls { struct obj self; const char *name; struct meth *m; int n; Class meta; };
#define Nil ((Class)0)
typedef const void *CFTypeRef; typedef const char *CFStringRef; typedef struct obj *CFMutableDictionaryRef; typedef const struct obj *CFDictionaryRef; typedef struct obj *CFNumberRef; typedef void *dispatch_queue_t;
#define CFSTR(x) x
#define RTLD_DEFAULT ((void *)-2)
#define kCFAllocatorDefault 0
#define kCFNumberLongType 10
static int kCFTypeDictionaryKeyCallBacks, kCFTypeDictionaryValueCallBacks;
#define QOS_CLASS_USER_INTERACTIVE 0x21
#define DISPATCH_TIME_NOW 0
static int alive; static pthread_mutex_t count_lock;
static id make(int kind) { id o = calloc(1, sizeof(*o)); o->refs = 1; o->kind = kind; __atomic_add_fetch(&alive, 1, __ATOMIC_ACQ_REL); return o; }
static id surfaces[8]; static int surface_next;       /* the ones that live */
static CFTypeRef CFRetain(CFTypeRef t) { CHECK(__atomic_fetch_add(&((id)t)->refs, 1, __ATOMIC_ACQ_REL) > 0); return t; }
static void CFRelease(CFTypeRef t) { id o = (id)t; const int left = __atomic_sub_fetch(&o->refs, 1, __ATOMIC_ACQ_REL); CHECK(left >= 0); if (left) return;
  if (o->kind == 'S') { CHECK(!o->locked); for (int i = 0; i < 8; i++) if (surfaces[i] == o) surfaces[i] = NULL; } if (o->of) CFRelease(o->of); if (o->colors) CFRelease(o->colors); free(o->base); __atomic_sub_fetch(&alive, 1, __ATOMIC_ACQ_REL); free(o); }
enum { WIDTH, HEIGHT, ELEMENT, ROW, FORMAT }; static long given[5]; static int told;
static CFMutableDictionaryRef CFDictionaryCreateMutable(int a, int n, const void *k, const void *v) { (void)a; (void)n; CHECK(k == &kCFTypeDictionaryKeyCallBacks && v == &kCFTypeDictionaryValueCallBacks); told = 0; return make('D'); }
static CFNumberRef CFNumberCreate(int a, int t, const void *v) { (void)a; CHECK(t == kCFNumberLongType); id n = make('N'); n->turned = *(const long *)v; return n; }
static void CFDictionarySetValue(CFMutableDictionaryRef d, const void *key, const void *v) { static const char *const names[] = { "IOSurfaceWidth", "IOSurfaceHeight", "IOSurfaceBytesPerElement", "IOSurfaceBytesPerRow", "IOSurfacePixelFormat" };
  CHECK(d->kind == 'D'); for (int i = 0; i < 5; i++) if (!strcmp(names[i], key)) { given[i] = ((id)v)->turned; told |= 1 << i; } }
/* what may go wrong */
static const char *missing; static int no_surface, no_lock, no_context, no_init, refuse; static bool on_main = true; static int hold_drawing, drawing;
static size_t f_width(void *i) { return ((id)i)->w; } static size_t f_height(void *i) { return ((id)i)->h; } static size_t f_depth(void *i) { return ((id)i)->depth; }
static void *f_space(void *i) { return ((id)i)->space; } static int f_model(void *s) { return ((id)s)->model; }
static void *f_named(CFStringRef n) { CHECK(!strcmp(n, "kCGColorSpaceSRGB")); id s = make('C'); s->model = 1; s->name = "srgb"; return s; }
static CFTypeRef f_list(void *s) { id l = make('L'); l->name = ((id)s)->name; return l; }
static void *f_surface(CFDictionaryRef d) { CHECK(d->kind == 'D' && told == 31 && given[ELEMENT] == 4 && given[FORMAT] == 0x42475241 && given[ROW] % 64 == 0 && given[ROW] >= given[WIDTH] * 4);
  if (no_surface) return NULL; id s = make('S'); s->w = given[WIDTH]; s->h = given[HEIGHT]; s->row = given[ROW]; s->base = calloc(1, 64); return s; }
static int f_lock(void *s, unsigned o, unsigned *seed) { CHECK(!o && !seed); if (no_lock) return 1; ((id)s)->locked++; return 0; }
static int f_unlock(void *s, unsigned o, unsigned *seed) { CHECK(!o && !seed); CHECK(((id)s)->locked-- == 1); return 0; }
static void *f_base(void *s) { CHECK(((id)s)->locked == 1); return ((id)s)->base; } static size_t f_row(void *s) { return ((id)s)->row; }
static void f_set(void *s, CFStringRef k, CFTypeRef v) { CHECK(!strcmp(k, "IOSurfaceColorSpace") && ((id)v)->kind == 'L'); ((id)s)->name = ((id)v)->name; }
static id last_surface(void *base);
static void *f_context(void *b, size_t w, size_t h, size_t d, size_t row, void *s, unsigned k) { CHECK(b && d == 8 && row >= w * 4 && ((id)s)->model == 1 && k == 0x2002); if (no_context) return NULL;
  id c = make('X'); c->w = w; c->h = h; c->made_list = last_surface(b); return c; }
struct picture_box;
'''
AFTER = r'''
static id last_surface(void *base) { for (int i = 0; i < 8; i++) if (surfaces[i] && surfaces[i]->base == base) return surfaces[i]; CHECK(!"a surface"); return NULL; }
static void *note_surface(CFDictionaryRef d) { id s = f_surface(d); if (s) surfaces[surface_next++ & 7] = s; return s; }
static id on(void *c) { CHECK(((id)c)->kind == 'X'); id s = ((id)c)->made_list; CHECK(s->locked == 1); return s; }
static void f_blend(void *c, int m) { CHECK(m == 17); on(c)->copied = 1; } static void f_quality(void *c, int q) { CHECK(q == 1); on(c)->coarse = 1; }
static void f_color(void *c, double r, double g, double b, double a) { (void)on(c); CHECK(r == 0 && g == 0 && b == 0 && a == 1); }
static void f_fill(void *c, struct picture_box b) { CHECK(b.x == 0 && b.y == 0 && b.w == ((id)c)->w && b.h == ((id)c)->h && !on(c)->drawn); on(c)->black = 1; }
static void f_draw(void *c, struct picture_box b, void *i) { CHECK(b.x == 0 && b.y == 0 && b.w == ((id)i)->w && b.h == ((id)i)->h && ((id)i)->kind == 'I' && on(c)->coarse);
  __atomic_store_n(&drawing, 1, __ATOMIC_RELEASE); while (__atomic_load_n(&hold_drawing, __ATOMIC_ACQUIRE)) sched_yield(); on(c)->drawn++; }
static id pool[16]; static int pooled; static id f_autorelease(id o) { CHECK(pooled < 16); return pool[pooled++] = o; } static void drain(void) { while (pooled) CFRelease(pool[--pooled]); }
static void *dlsym(void *h, const char *n) { (void)h; if (missing && !strcmp(missing, n)) return NULL;
  static const struct { const char *n; void *f; } all[] = { {"CGImageGetWidth", f_width}, {"CGImageGetHeight", f_height}, {"CGImageGetBitsPerComponent", f_depth}, {"CGImageGetColorSpace", f_space}, {"CGColorSpaceGetModel", f_model},
   {"CGColorSpaceCreateWithName", f_named}, {"CGColorSpaceCopyPropertyList", f_list}, {"CGBitmapContextCreate", f_context}, {"CGContextSetBlendMode", f_blend}, {"CGContextSetInterpolationQuality", f_quality},
   {"CGContextSetRGBFillColor", f_color}, {"CGContextFillRect", f_fill}, {"CGContextDrawImage", f_draw}, {"IOSurfaceCreate", note_surface}, {"IOSurfaceLock", f_lock}, {"IOSurfaceUnlock", f_unlock}, {"IOSurfaceGetBaseAddress", f_base},
   {"IOSurfaceGetBytesPerRow", f_row}, {"IOSurfaceSetValue", f_set}, {"objc_autorelease", f_autorelease} };
  for (unsigned i = 0; i < sizeof(all) / sizeof(all[0]); i++) if (!strcmp(all[i].n, n)) return all[i].f; CHECK(!"a function"); return NULL; }
/* the block a transaction keeps, and runs once */
struct block { void *isa; int flags, reserved; void (*invoke)(void *); struct { unsigned long reserved, size; } *about; };
static struct block *handler; static int handler_phase;
static id apples;       /* what SplashBoard answers */
static id o_image(id s, SEL c, long o, unsigned long n) { (void)s; (void)c; CHECK(o == 3); (void)n; return apples; }
static bool o_opaque(id s, SEL c) { (void)c; return s->opaque; }
static void *o_cg(id s, SEL c) { (void)c; return s->of; } static double o_scale(id s, SEL c) { (void)c; return s->scale; } static long o_turned(id s, SEL c) { (void)c; return s->turned; }
static struct cls ui;
static id o_alloc(id s, SEL c) { (void)c; CHECK(s == (id)&ui); id o = make('U'); o->isa = &ui; return o; }
static id o_init(id s, SEL c, void *surface, double scale, long turned) { (void)c; if (no_init) { CFRelease(s); return NULL; } s->of = (void *)CFRetain(surface); s->scale = scale; s->turned = turned; return s; }
static bool o_handler(id s, SEL c, void (^b)(void), int phase) { (void)s; (void)c; if (refuse) return false; CHECK(!handler); struct block *from = (struct block *)b; handler = malloc(from->about->size); memcpy(handler, from, from->about->size); handler_phase = phase; return true; }
static struct meth snap_m[2] = {{"imageForInterfaceOrientation:generationOptions:", "@32@0:8q16Q24", (IMP)o_image}, {"isImageOpaque", "B16@0:8", (IMP)o_opaque}},
 ui_m[4] = {{"_initWithIOSurface:scale:orientation:", "@40@0:8^{__IOSurface=}16d24q32", (IMP)o_init}, {"CGImage", "^{CGImage=}16@0:8", (IMP)o_cg}, {"scale", "d16@0:8", (IMP)o_scale}, {"imageOrientation", "q16@0:8", (IMP)o_turned}},
 ui_c[1] = {{"alloc", "@16@0:8", (IMP)o_alloc}}, tr_c[1] = {{"addCommitHandler:forPhase:", "B28@0:8@?16i24", (IMP)o_handler}};
static struct cls ui_meta = {.name = "UIImage meta", .m = ui_c, .n = 1}, tr_meta = {.name = "CATransaction meta", .m = tr_c, .n = 1};
static struct cls snap = {.name = "XBApplicationSnapshot", .m = snap_m, .n = 2}, ui = {.self = {.isa = &ui_meta}, .name = "UIImage", .m = ui_m, .n = 4}, tr = {.self = {.isa = &tr_meta}, .name = "CATransaction"};
static const char *hidden = ""; static Class objc_lookUpClass(const char *n) { Class all[] = { &snap, &ui, &tr }; for (int i = 0; i < 3; i++) if (!strcmp(all[i]->name, n) && strcmp(n, hidden)) return all[i]; return Nil; }
'''
FAKES = r'''
static SEL sel_registerName(const char *n) { return n; } static Class object_getClass(id o) { return o->isa; }
static Method class_getInstanceMethod(Class c, SEL s) { for (int i = 0; i < c->n; i++) if (!strcmp(c->m[i].name, s)) return &c->m[i]; return NULL; }
static IMP class_getMethodImplementation(Class c, SEL s) { Method m = class_getInstanceMethod(c, s); CHECK(m); return m->imp; }
static const char *method_getTypeEncoding(Method m) { return m->types; } static IMP method_getImplementation(Method m) { return m->imp; } static void method_setImplementation(Method m, IMP i) { m->imp = i; }
static void *dlsym(void *h, const char *n); static Class objc_lookUpClass(const char *n);
static const char *prog = "SpringBoard"; static const char *getprogname(void) { return prog; }
static long boot_number(const char *a, const char *n, long o) { const char *p = a ? strstr(a, n) : 0; return p ? p[strlen(n) + 1] - '0' : o; }
static char said[400]; static int lines; static void console_line(const char *l) { strcpy(said, l); lines++; }
static uint64_t now_ns(void) { static uint64_t t; return __atomic_add_fetch(&t, 1000000, __ATOMIC_RELAXED); }
static int pthread_main_np(void) { return on_main; }
/* dispatch: jobs kept in a slot, or on a thread of their own */
typedef struct sem { int count; } *dispatch_semaphore_t; static int sems, impatient;
static dispatch_semaphore_t dispatch_semaphore_create(long n) { CHECK(n == 0); __atomic_add_fetch(&sems, 1, __ATOMIC_ACQ_REL); return calloc(1, sizeof(struct sem)); }
static void dispatch_release(dispatch_semaphore_t s) { CHECK(s->count >= 0); __atomic_sub_fetch(&sems, 1, __ATOMIC_ACQ_REL); free(s); }
static void dispatch_semaphore_signal(dispatch_semaphore_t s) { __atomic_add_fetch(&s->count, 1, __ATOMIC_ACQ_REL); }
static uint64_t dispatch_time(uint64_t from, long long ns) { CHECK(from == DISPATCH_TIME_NOW && ns == 1000000000ll); return 7; }
static long dispatch_semaphore_wait(dispatch_semaphore_t s, uint64_t until) { CHECK(until == 7); for (;;) { int c = __atomic_load_n(&s->count, __ATOMIC_ACQUIRE); if (c > 0 && __atomic_compare_exchange_n(&s->count, &c, c - 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) return 0; if (impatient) return 1; sched_yield(); } }
static dispatch_queue_t dispatch_get_global_queue(int q, unsigned long f) { CHECK(q == QOS_CLASS_USER_INTERACTIVE && !f); return (void *)1; }
static void (*job)(void *); static void *job_of; static int threads; static pthread_t thread; static int thread_on;
static void *job_thread(void *p) { (void)p; job(job_of); return NULL; }
static void dispatch_async_f(dispatch_queue_t q, void *c, void (*f)(void *)) { CHECK(q == (void *)1 && !job); job = f; job_of = c; if (threads) { CHECK(!pthread_create(&thread, NULL, job_thread, NULL)); thread_on = 1; } }
'''
MAIN = r'''
static void work(void) { if (thread_on) { pthread_join(thread, NULL); thread_on = 0; } else if (job) job(job_of); job = NULL; }
static void commit(void) { struct block *b = handler; handler = NULL; if (b) { CHECK(handler_phase == 1); b->invoke(b); free(b); } }
static void again(void) { snap_m[0].imp = (IMP)o_image; said[0] = 0; }
static id ask(id s, unsigned long options) { return ((picture_fn)snap_m[0].imp)(s, "imageForInterfaceOrientation:generationOptions:", 3, options); }
static id picture(size_t w, size_t h, size_t depth, int model) { id i = make('I'); i->w = w; i->h = h; i->depth = depth; if (model >= 0) { i->space = i->colors = make('C'); i->space->model = model; i->space->name = "own"; }
  id u = make('A'); u->isa = &ui; u->of = i; u->scale = 3; u->turned = 6; return apples = u; }
static void end(id a) { CFRelease(a); drain(); if (alive || sems || job || handler) { printf("left: %d objects, %d semaphores\n", alive, sems); exit(1); } }
static void left(id s, size_t w, size_t h, size_t depth, int model) { id a = picture(w, h, depth, model); CHECK(ask(s, 1) == a && !handler && !job); end(a); }

int main(void) {
 struct obj s = {.isa = &snap, .opaque = true}, clear = {.isa = &snap};
 prog = "Preferences"; picture_install(""); CHECK(snap_m[0].imp == (IMP)o_image && !said[0]); prog = "SpringBoard";
 picture_install("b2l_sb_picture=0"); CHECK(snap_m[0].imp == (IMP)o_image && !said[0]);
 static const char *const need[] = {"XBApplicationSnapshot", "UIImage", "CATransaction"};
 for (int i = 0; i < 3; i++) { again(); hidden = need[i]; picture_install(""); CHECK(snap_m[0].imp == (IMP)o_image && strstr(said, "not as known")); } hidden = "";
 for (unsigned i = 0; i < sizeof(picture_names) / sizeof(picture_names[0]); i++) { again(); missing = picture_names[i]; picture_install(""); CHECK(snap_m[0].imp == (IMP)o_image && strstr(said, "not as known")); } missing = NULL;
 struct meth *shape[] = {&snap_m[0], &snap_m[1], &ui_m[0], &tr_c[0]};
 for (int i = 0; i < 4; i++) { const char *was = shape[i]->types; again(); shape[i]->types = "v16@0:8"; picture_install(""); CHECK(snap_m[0].imp == (IMP)o_image && strstr(said, "not as known")); shape[i]->types = was; }
 again(); picture_install(""); CHECK(snap_m[0].imp != (IMP)o_image && strstr(said, "on another processor"));
 for (int opaque = 0; opaque < 2; opaque++) for (int order = 0; order < 2; order++) {
  id a = picture(1179, 2556, 8, 1), u = ask(opaque ? &s : &clear, 1); CHECK(u != a && u->isa == &ui && u->scale == 3 && u->turned == 6); id f = u->of;
  CHECK(f->kind == 'S' && f->w == 1179 && f->h == 2556 && f->row == 4736 && !strcmp(f->name, "own") && !f->drawn && job && handler);
  if (order) { work(); CHECK(f->drawn == 1 && !f->locked); commit(); CHECK(strstr(said, "1179x2556 unpacked in") && strstr(said, "waited for it")); }
  else { commit(); CHECK(f->drawn == 1 && !f->locked && strstr(said, "did it itself")); work(); }
  CHECK(f->drawn == 1 && f->black == opaque && f->copied == !opaque); end(a); }
 { id a = picture(1179, 2556, 8, 5); id u = ask(&s, 1); CHECK(!strcmp(((id)u->of)->name, "srgb")); work(); commit(); end(a); }     /* a table of colors */
 { id a = picture(1179, 2556, 8, 1); CHECK(ask(&s, 0) == a && !job); on_main = false; CHECK(ask(&s, 1) == a && !job); on_main = true; end(a); }
 apples = NULL; CHECK(ask(&s, 1) == NULL);
 { id a = make('A'); a->isa = &ui; apples = a; CHECK(ask(&s, 1) == a); end(a); }          /* an image without a CGImage */
 left(&s, 100, 100, 8, 1); left(&s, 0, 0, 8, 1); left(&s, 20000, 2000, 8, 1); left(&s, 8000, 8000, 8, 1); left(&s, 1179, 2556, 16, 1); left(&s, 1179, 2556, 8, -1);
 no_surface = 1; left(&s, 1179, 2556, 8, 1); no_surface = 0; no_lock = 1; left(&s, 1179, 2556, 8, 1); no_lock = 0; no_context = 1; left(&s, 1179, 2556, 8, 1); left(&s, 1179, 2556, 8, 0); no_context = 0;
 no_init = 1; left(&s, 1179, 2556, 8, 1); no_init = 0;
 refuse = 1; { id a = picture(1179, 2556, 8, 1), u = ask(&s, 1); CHECK(u != a && ((id)u->of)->drawn == 1 && !job); end(a); } refuse = 0;
 /* the queue in the middle of it when the transaction goes out, and one that never ends */
 threads = 1;
 { id a = picture(1179, 2556, 8, 1); hold_drawing = 1; drawing = 0; id u = ask(&s, 1); while (!__atomic_load_n(&drawing, __ATOMIC_ACQUIRE)) sched_yield(); impatient = 1; commit(); impatient = 0;
   CHECK(strstr(said, "is not unpacked") && ((id)u->of)->drawn == 0); __atomic_store_n(&hold_drawing, 0, __ATOMIC_RELEASE); work(); end(a); }
 lines = 0;
 for (int i = 0; i < ROUNDS; i++) { id a = picture(1179, 2556, 8, 1), u = ask(i & 1 ? &s : &clear, 1); for (int n = i % 64 * (i % 7); n-- > 0; ) sched_yield(); commit(); id f = u->of;
  CHECK(__atomic_load_n(&f->drawn, __ATOMIC_ACQUIRE) == 1 && !__atomic_load_n(&f->locked, __ATOMIC_ACQUIRE)); work(); CHECK(f->drawn == 1); end(a); }
 CHECK(lines <= 12);
 puts("PASS: an app's picture is ready when it goes out, whoever drew it, and nothing is left behind"); return 0; }
'''
def run(part, rounds=2000):
    with tempfile.TemporaryDirectory() as directory:
        d = pathlib.Path(directory)
        (d / 't.c').write_text(BEFORE + FAKES + part + AFTER + MAIN, encoding='utf-8', newline='\n')
        subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-pointer-to-int-cast', '-fblocks',
                        f'-DROUNDS={rounds}', '-o', str(d / 't'), str(d / 't.c'), '-lpthread'], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=120)
good = run(PART)
assert good.returncode == 0, good.stdout + good.stderr
print(good.stdout.strip())
for of, by in (('if (__atomic_exchange_n(&p->begun, 1, __ATOMIC_ACQ_REL) == 0) {', 'if (1) {'),         # drawn twice
               ('options == 1 && ', ''), (' && pthread_main_np() != 0', ''),
               ('p->owners = 2;', 'p->owners = 1;'),                                                     # freed under the other
               ('\tpicture_do.unlock(p->surface, 0, NULL);\n\tCFRelease(p->image);', '\tCFRelease(p->image);'),
               ('\t\tCFRelease(p->surface);\n\t\tp->surface = NULL;', '\t\tp->surface = NULL;'),
               ('picture_do.depth(image) > 8', 'picture_do.depth(image) > 16')):
    assert PART.count(of) == 1, (PART.count(of), of)
    assert run(PART.replace(of, by), 20).returncode != 0, of
print('PASS: and the broken ones are told')
