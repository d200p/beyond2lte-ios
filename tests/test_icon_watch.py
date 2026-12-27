#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 170: what the icon service draws is said, and given back as it came (userspace/b2l-icon-watch.h, as it is, with a made-up
Objective-C runtime and a made-up CoreGraphics)."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "userspace/b2l-icon-watch.h").read_text(encoding="utf-8")
SRC = r"""
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <stdatomic.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef const char *SEL; typedef void (*IMP)(void);
struct meth { const char *name; IMP imp; }; typedef struct meth *Method;
typedef struct cls { const char *name; struct cls *up; struct meth m[8]; int n; } *Class;
typedef struct obj { Class isa; const char *text; const void *picture; struct obj *in[8]; int count; double seen; unsigned long way; } *id;
#define Nil ((Class)0)
static char said[400][300]; static int lines;
static void say(const char *f, ...) { va_list a; va_start(a, f); NEED(lines < 400); vsnprintf(said[lines++], 300, f, a); va_end(a); }
static struct cls made[10]; static int classes;
static Class cls(const char *n, Class up) { Class c = &made[classes++]; NEED(classes <= 10); c->name = n; c->up = up; c->n = 0; return c; }
static SEL sel_registerName(const char *n) { return n; }
static Class objc_lookUpClass(const char *n) { for (int i = 0; i < classes; i++) if (!strcmp(made[i].name, n)) return &made[i]; return Nil; }
static Class object_getClass(id o) { return o->isa; } static const char *class_getName(Class c) { return c->name; } static Class class_getSuperclass(Class c) { return c->up; }
static Method class_getInstanceMethod(Class c, SEL s) { for (; c; c = c->up) for (int i = 0; i < c->n; i++) if (!strcmp(c->m[i].name, s)) return &c->m[i]; return 0; }
static IMP class_getMethodImplementation(Class c, SEL s) { Method m = class_getInstanceMethod(c, s); if (!m) printf("%s has no %s\n", c->name, s); NEED(m); return m->imp; }
static IMP method_getImplementation(Method m) { return m->imp; } static IMP method_setImplementation(Method m, IMP i) { IMP was = m->imp; m->imp = i; return was; }
static void add(Class c, const char *n, IMP i) { NEED(c->n < 8); c->m[c->n++] = (struct meth){ n, i }; }
/* CoreGraphics: a picture is a number, so many points of 256 */
#define RTLD_DEFAULT 0
static int alive; static uint8_t *paper_at; static bool no_paper;
struct icon_rect;
static void *g_space(void) { alive++; return &alive; }
static void *g_paper(void *p, size_t w, size_t h, size_t bits, size_t row, void *space, uint32_t info) { NEED(w == 16 && h == 16 && bits == 8 && row == 64 && space && info == 1); if (no_paper) return NULL; alive++; paper_at = p; return p; }
static void g_release(void *o) { NEED(o); alive--; }
static void g_draw_at(void *on, double x, double y, double w, double h, const int *picture) { NEED(on == paper_at && x == 0 && y == 0 && w == 16 && h == 16); for (int i = 0; i < *picture; i++) paper_at[4 * i + 3] = 255; if (*picture < 256) paper_at[4 * *picture + 3] = 3; }
static const int strange = 256; static unsigned long g_kind(const void *p) { NEED(p); return p == &strange ? 1 : 7; } static unsigned long g_picture(void) { return 7; }
static void *find(int where, const char *n);
#define dlsym find
#include "b2l-icon-watch.h"
static void g_draw(void *on, struct icon_rect r, const void *picture) { g_draw_at(on, r.x, r.y, r.width, r.height, picture); }
static void *find(int where, const char *n) { NEED(where == 0); return !strcmp(n, "CGColorSpaceCreateDeviceRGB") ? (void *)g_space : !strcmp(n, "CGBitmapContextCreate") ? (void *)g_paper : !strcmp(n, "CGContextDrawImage") ? (void *)g_draw : !strcmp(n, "CFRelease") ? (void *)g_release : !strcmp(n, "CFGetTypeID") ? (void *)g_kind : !strcmp(n, "CGImageGetTypeID") ? (void *)g_picture : NULL; }
static struct obj words[8]; static int word; static Class string;
static id text_of(id s, SEL c) { (void)c; id w = &words[word++ % 8]; w->isa = string; w->text = s->text; return s->text ? w : NULL; }
static const char *utf(id s, SEL c) { (void)c; return s->text; } static const void *picture(id s, SEL c) { (void)c; return s->picture; } static unsigned long way(id s, SEL c) { (void)c; return s->way; }
static unsigned long count(id s, SEL c) { (void)c; return (unsigned long)s->count; } static id at(id s, SEL c, unsigned long i) { (void)c; NEED(i < (unsigned long)s->count && i < 5); return s->in[i]; }
static double opacity(id s, SEL c) { (void)c; return s->seen; } static id first(id s, SEL c) { (void)c; return s->in[0]; }
static int calls; static id answer(id s, SEL c, id d) { (void)d; NEED(strstr(c, "Descriptor:")); calls++; return s->in[1]; } static id answer2(id s, SEL c, id d) { (void)d; (void)c; calls++; return s->in[2]; }
static id drawn(id s, SEL c, id *out) { (void)c; calls++; if (out) *out = s; return s->in[1]; }
#define SEND1(o, n, a) ((id (*)(id, SEL, id))class_getMethodImplementation((o)->isa, n))(o, n, a)
int main(void)
{
	static const int full = 200, none = 0, half = 90;
	Class object = cls("NSObject", 0), symbol = cls("IFSymbol", object), request = cls("ISGenerationRequest", object), image = cls("IFImage", object), layer = cls("CUINamedLayerImage", object), stack = cls("Stack", object), array = cls("Array", object), descriptor = cls("Descriptor", object);
	string = cls("String", object); add(string, "UTF8String", (IMP)utf); add(object, "description", (IMP)text_of);
	add(symbol, "name", (IMP)text_of); add(symbol, "imageForGraphicSymbolDescriptor:", (IMP)answer); add(symbol, "_iconStackForGraphicSymbolDescriptor:", (IMP)answer2);
	add(request, "icon", (IMP)first); add(request, "generateImageReturningRecordIdentifiers:", (IMP)drawn); add(image, "CGImage", (IMP)picture);
	add(layer, "image", (IMP)picture); add(layer, "opacity", (IMP)opacity); add(stack, "layers", (IMP)first); add(array, "count", (IMP)count); add(array, "objectAtIndex:", (IMP)at); add(descriptor, "renderingMode", (IMP)way);
	icon_watch(); icon_watch(); NEED(lines == 1 && strstr(said[0], "(3 of 3 places)"));
	struct obj good = { image, 0, &full, { 0 }, 0, 0, 0 }, blank = { image, 0, &none, { 0 }, 0, 0, 0 }, one = { layer, 0, &full, { 0 }, 0, 1, 0 }, two = { layer, 0, &half, { 0 }, 0, 0.5, 0 }, gone = { layer, 0, NULL, { 0 }, 0, 1, 0 };
	struct obj list = { array, 0, 0, { &one, &two }, 2, 0, 0 }, pile = { stack, 0, 0, { &list }, 0, 0, 0 }, what = { descriptor, 0, 0, { 0 }, 0, 0, 2 };
	struct obj s = { symbol, "battery.100percent", 0, { 0, &good, &pile }, 0, 0, 0 };
	/* the answer is iOS's, and asked for once */
	NEED(SEND1(&s, "imageForGraphicSymbolDescriptor:", &what) == &good && calls == 1 && !strcmp(said[1], "ICONS: symbol battery.100percent, way 2: IFImage, 200 of 256 points"));
	NEED(SEND1(&s, "_iconStackForGraphicSymbolDescriptor:", &what) == &pile && calls == 2 && !strcmp(said[2], "ICONS: symbol battery.100percent, way 2, in 2 layers: CUINamedLayerImage 200 (100%) CUINamedLayerImage 90 (50%)"));
	list.in[1] = &gone; list.count = 7; for (int i = 2; i < 7; i++) list.in[i] = &one;
	NEED(SEND1(&s, "_iconStackForGraphicSymbolDescriptor:", &what) == &pile && strstr(said[3], "in 7 layers: CUINamedLayerImage 200 (100%) CUINamedLayerImage -1 (100%)"));
	/* none at all, no words, nothing to ask */
	s.in[1] = s.in[2] = NULL; s.text = NULL;
	NEED(SEND1(&s, "imageForGraphicSymbolDescriptor:", NULL) == NULL && !strcmp(said[4], "ICONS: symbol ?, way 99: none, -1 of 256 points"));
	NEED(SEND1(&s, "_iconStackForGraphicSymbolDescriptor:", NULL) == NULL && !strcmp(said[5], "ICONS: symbol ?, way 99, in 0 layers:"));
	struct obj icon = { object, "<ISTypeIcon: com.apple.graphic-icon.battery>", 0, { 0 }, 0, 0, 0 }, r = { request, 0, 0, { &icon, &blank }, 0, 0, 0 }; id told = NULL;
	NEED(((id (*)(id, SEL, id *))class_getMethodImplementation(request, "generateImageReturningRecordIdentifiers:"))(&r, "generateImageReturningRecordIdentifiers:", &told) == &blank && told == &r);
	NEED(!strcmp(said[6], "ICONS: drawn, 0 of 256 points: <ISTypeIcon: com.apple.graphic-icon.battery>")); NEED(alive == 0);
	no_paper = true; NEED(icon_covered(&full) == -2 && alive == 0); no_paper = false; NEED(icon_covered(&strange) == -2 && alive == 0);
	/* not for ever */
	r.in[1] = &good; for (int i = 0; i < 100; i++) ((id (*)(id, SEL, id *))class_getMethodImplementation(request, "generateImageReturningRecordIdentifiers:"))(&r, "generateImageReturningRecordIdentifiers:", NULL);
	NEED(lines == 1 + 5 + 1 + 58); r.in[1] = &blank; for (int i = 0; i < 300; i++) ((id (*)(id, SEL, id *))class_getMethodImplementation(request, "generateImageReturningRecordIdentifiers:"))(&r, "generateImageReturningRecordIdentifiers:", NULL);
	NEED(lines == 1 + ICON_GOOD_LINES + ICON_EMPTY_LINES && alive == 0);
	puts("the icon service's own words: ok"); return 0;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l-icon-watch.h").write_text(header, encoding="utf-8")
        (d / "t.c").write_text(SRC, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Wno-unused-function", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=30)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
for was, now in (("	return image;\n}\n\nstatic id\nicon_layers", "	return descriptor;\n}\n\nstatic id\nicon_layers"), ("	return stack;", "	return layers;"), ("		let_go(on);\n", ""),
                 (" ||\n\t    kind_of(picture) != picture_kind()", ""), ("points[i] > 8", "points[i] > 0"), ("i < count && i < 5", "i < count"), ("if (atomic_flag_test_and_set(&begun)) {", "if (0) {"), ("*places[i].was = method_getImplementation(m);", "")):
    assert HEADER.count(was) == 1, was
    assert run(HEADER.replace(was, now)).returncode != 0, "not noticed: " + was
METAL = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
assert METAL.count("\t\ticon_watch();\n") == 1 and METAL.index('strcmp(name, "iconservicesagent") == 0') < METAL.index("\t\ticon_watch();\n")
assert "python3 tests/test_icon_watch.py" in (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")
print(r.stdout.strip())
