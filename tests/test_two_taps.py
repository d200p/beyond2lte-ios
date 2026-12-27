#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 167: two taps on an empty place turn the display off (userspace/b2l-two-taps.h, as it is, with a small made-up
Objective-C runtime and UIKit). One recognizer for each view, which takes nothing from anybody; on the wallpaper and on the page
between the icons, not on what stands there, not in a folder, not while icons are arranged; nothing outside SpringBoard, with
b2l_tap_sleep=0, or where a class is not as known. Then the file broken in each way that matters."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = (ROOT / 'userspace/b2l-two-taps.h').read_text(encoding='utf-8')
LIBRARY = (ROOT / 'userspace/b2l-kbd.c').read_text(encoding='utf-8')
assert LIBRARY.count('#include "b2l-two-taps.h"\n') == 1 and LIBRARY.count('\t\ttaps_install(args);\n') == 1
SRC = r"""
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef const char *SEL; typedef void (*IMP)(void);
struct meth { const char *name, *types; IMP imp; }; typedef struct meth *Method;
typedef struct cls { struct obj *isa_; const char *name; struct cls *up; struct meth m[12]; int n; } *Class;
typedef struct obj { Class isa; struct obj *up, *view, *delegate, *target; SEL action; unsigned long taps; int cancels, begins, ends, editing, kept, seen; double height; } *id;
#define Nil ((Class)0)
static const char *prog = "SpringBoard"; static const char *test_progname(void) { return prog; }
#define getprogname test_progname        /* a Mac has its own */
static long boot_number(const char *a, const char *n, long o) { const char *p = strstr(a, n); return p ? p[strlen(n) + 1] - '0' : o; }
static char said[300]; static int lines; static void console_line(const char *l) { strcpy(said, l); lines++; }
static int pressed, refused; static int sysctlbyname(const char *n, void *o, size_t *os, void *v, size_t s) { NEED(!strcmp(n, "kern.b2l_side_key") && !o && !os && s == 4 && *(int *)v == 1); pressed++; return refused; }
/* the runtime */
static struct cls made[60]; static int classes; static char names[200][90]; static int texts;
static SEL sel_registerName(const char *n) { for (int i = 0; i < texts; i++) if (!strcmp(names[i], n)) return names[i]; NEED(texts < 200); return strcpy(names[texts++], n); }
static Class cls(const char *n, Class up) { NEED(classes < 60); Class c = &made[classes++]; c->name = n; c->up = up; return c; }
static Class objc_lookUpClass(const char *n) { for (int i = 0; i < classes; i++) if (made[i].name && !strcmp(made[i].name, n)) return &made[i]; return Nil; }
static Class object_getClass(id o) { for (int i = 0; i < classes; i++) if ((Class)o == &made[i]) return objc_lookUpClass("(class of classes)"); return o->isa; }
static const char *class_getName(Class c) { return c->name; } static Class class_getSuperclass(Class c) { return c->up; }
static Method class_getInstanceMethod(Class c, SEL s) { for (; c; c = c->up) for (int i = 0; i < c->n; i++) if (!strcmp(c->m[i].name, s)) return &c->m[i]; return 0; }
static IMP class_getMethodImplementation(Class c, SEL s) { Method m = class_getInstanceMethod(c, s); if (!m) printf("%s has no %s\n", c->name, s); NEED(m); return m->imp; }
static bool class_addMethod(Class c, SEL s, IMP i, const char *t) { for (int k = 0; k < c->n; k++) if (!strcmp(c->m[k].name, s)) return false; NEED(c->n < 12); c->m[c->n++] = (struct meth){ s, t, i }; return true; }
static const char *method_getTypeEncoding(Method m) { return m->types; } static IMP method_getImplementation(Method m) { return m->imp; }
static void method_setImplementation(Method m, IMP i) { m->imp = i; }
static Class objc_allocateClassPair(Class up, const char *n, size_t e) { NEED(e == 0); return objc_lookUpClass(n) ? Nil : cls(n, up); } static void objc_registerClassPair(Class c) { (void)c; }
static struct obj heap[80]; static int objects; static id thing(Class c, id up) { NEED(objects < 80); id o = &heap[objects++]; memset(o, 0, sizeof(*o)); o->isa = c; o->up = up; o->height = 852; return o; }
static id class_createInstance(Class c, size_t e) { NEED(e == 0); return thing(c, 0); }
/* UIKit, as far as it is asked */
static id k_view(id s, SEL c) { (void)c; return s->view; } static id k_up(id s, SEL c) { (void)c; return s->up; } static bool k_editing(id s, SEL c) { (void)c; return s->editing; }
static id k_alloc(id s, SEL c) { (void)c; return thing((Class)s, 0); } static id k_init(id s, SEL c, id t, SEL a) { (void)c; s->target = t; s->action = a; s->cancels = s->begins = s->ends = 1; s->kept = 1; return s; }
static void k_taps(id s, SEL c, unsigned long n) { (void)c; s->taps = n; } static void k_cancels(id s, SEL c, bool y) { (void)c; s->cancels = y; }
static void k_begins(id s, SEL c, bool y) { (void)c; s->begins = y; } static void k_ends(id s, SEL c, bool y) { (void)c; s->ends = y; } static void k_delegate(id s, SEL c, id d) { (void)c; s->delegate = d; }
static id tap_of[8]; static int taps; static void k_add(id s, SEL c, id t) { (void)c; t->view = s; t->kept++; NEED(taps < 8); tap_of[taps++] = t; } static void k_release(id s, SEL c) { (void)c; s->kept--; }
static int base_laid, home_laid; static void k_laid(id s, SEL c) { (void)c; s->seen++; base_laid++; } static void home_laid_out(id s, SEL c) { NEED(!strcmp(c, "viewDidLayoutSubviews")); s->seen++; home_laid++; }
#include "b2l-two-taps.h"
static struct taps_rect k_bounds(id s, SEL c) { NEED(!strcmp(c, "bounds")); return (struct taps_rect){ 0, 0, 393, s->height }; }
#define ADD(c, n, t, f) class_addMethod(c, sel_registerName(n), (IMP)(f), t)
static Class view, control, home, cover, other;
static void world(int own)
{
	memset(made, 0, sizeof(made)); classes = objects = taps = base_laid = home_laid = lines = pressed = 0; said[0] = 0; taps_target = 0; taps_said = 0;
	for (unsigned i = 0; i < TAPS_PLACES; i++) { taps_places[i].original = 0; taps_places[i].on = 0; }
	Class object = cls("NSObject", 0), meta = cls("(class of classes)", 0); ADD(meta, "alloc", "@16@0:8", k_alloc);
	view = cls("UIView", object); ADD(view, "superview", "@16@0:8", k_up); ADD(view, "bounds", "{CGRect={CGPoint=dd}{CGSize=dd}}16@0:8", k_bounds); ADD(view, "addGestureRecognizer:", "v24@0:8@16", k_add);
	control = cls("UIControl", view);
	Class tap = cls("UITapGestureRecognizer", object); ADD(tap, "view", "@16@0:8", k_view); ADD(tap, "initWithTarget:action:", "@32@0:8@16:24", k_init); ADD(tap, "release", "v16@0:8", k_release);
	ADD(tap, "setNumberOfTapsRequired:", "v24@0:8Q16", k_taps); ADD(tap, "setCancelsTouchesInView:", "v20@0:8B16", k_cancels); ADD(tap, "setDelaysTouchesBegan:", "v20@0:8B16", k_begins);
	ADD(tap, "setDelaysTouchesEnded:", "v20@0:8B16", k_ends); ADD(tap, "setDelegate:", "v24@0:8@16", k_delegate);
	Class touch = cls("UITouch", object); ADD(touch, "view", "@16@0:8", k_view);
	Class controller = cls("UIViewController", object); ADD(controller, "viewDidLayoutSubviews", "v16@0:8", k_laid); ADD(controller, "view", "@16@0:8", k_view);
	home = cls("SBHomeScreenViewController", controller); cover = cls("CSCoverSheetViewController", controller); other = cls("SomeOtherController", controller);
	ADD(home, "viewDidLayoutSubviews", "v16@0:8", home_laid_out); if (own) ADD(cover, "viewDidLayoutSubviews", "v16@0:8", home_laid_out);
}
static void laid_out(id c) { ((void (*)(id, SEL))class_getMethodImplementation(c->isa, "viewDidLayoutSubviews"))(c, sel_registerName("viewDidLayoutSubviews")); }
static bool hears(id tap, id at) { id t = thing(objc_lookUpClass("UITouch"), 0); t->view = at; bool r = ((bool (*)(id, SEL, id, id))class_getMethodImplementation(tap->delegate->isa, "gestureRecognizer:shouldReceiveTouch:"))(tap->delegate, "x", tap, t); objects--; return r; }
static bool on(id tap, const char *const *chain, int n, int control_at)
{	/* the views from the recognizer's own to the one touched; a star: as large as the display */
	const int c0 = classes, o0 = objects; id v = tap->view;
	for (int i = 0; i < n; i++) { const bool large = chain[i][0] == '*'; const char *n = chain[i] + large; Class c = objc_lookUpClass(n); if (!c) c = cls(n, i == control_at ? control : view); v = thing(c, v); if (!large) v->height = 170; }
	const bool r = hears(tap, v); memset(&made[c0], 0, sizeof(made[0]) * (classes - c0)); classes = c0; objects = o0; return r;
}
#define ON(tap, at, ...) on(tap, (const char *const[]){ __VA_ARGS__ }, sizeof((const char *const[]){ __VA_ARGS__ }) / sizeof(char *), at)
int main(void)
{
	world(1); prog = "Preferences"; taps_install(""); NEED(!lines && !objc_lookUpClass("B2LTwoTaps")); prog = "SpringBoard";
	taps_install("b2l_tap_sleep=0"); NEED(!lines && !objc_lookUpClass("B2LTwoTaps"));
	for (int own = 0; own < 2; own++) {
		world(own); taps_install(""); NEED(lines == 1 && strstr(said, "Home Screen and lock screen"));
		id h = thing(home, 0), c = thing(cover, 0), o = thing(other, 0); laid_out(h); NEED(home_laid == 1 && h->seen == 1 && !taps);   /* no view yet */
		h->view = thing(view, 0); c->view = thing(view, 0); o->view = thing(view, 0);
		for (int i = 0; i < 3; i++) { laid_out(h); laid_out(c); laid_out(o); } NEED(taps == 2 && h->seen == 4 && c->seen == 3 && o->seen == 3 && home_laid == (own ? 7 : 4) && base_laid == (own ? 3 : 6));
		id t = tap_of[0], u = tap_of[1]; NEED(t->view == h->view && u->view == c->view);
		for (int i = 0; i < 2; i++) { id x = tap_of[i]; NEED(x->taps == 2 && !x->cancels && !x->begins && !x->ends && x->kept == 1 && x->target == taps_target && x->delegate == taps_target);
			NEED(((bool (*)(id, SEL, id, id))class_getMethodImplementation(x->delegate->isa, "gestureRecognizer:shouldRecognizeSimultaneouslyWithGestureRecognizer:"))(x->delegate, "x", x, t)); }
		h->view = thing(view, 0); laid_out(h); NEED(taps == 3 && tap_of[2]->view == h->view); t = tap_of[2];
		NEED(hears(t, h->view) && ON(t, -1, "*SBIconContentView", "*SBFolderContainerView", "*SBRootFolderView", "*SBIconScrollView", "*SBIconListView") && ON(t, -1, "*SomethingWithAnIconInIt") && lines == 1);
		NEED(!ON(t, -1, "*SBRootFolderView", "*SBIconListView", "SBIconView") && lines == 2 && strstr(said, "a finger on SBIconView: not an empty place"));
		NEED(!ON(t, -1, "*SBRootFolderView", "*SBIconListView", "SBIconView", "UIImageView") && !ON(t, -1, "*SBRootFolderView", "SBFloatyFolderView", "SBSomeList"));
		NEED(!ON(t, -1, "SBHSearchPillView") && !ON(t, -1, "*SBHLibraryView") && !ON(t, -1, "*SBSpotlightView", "*SomeView") && !ON(t, -1, "SBHWidgetContainerView", "SomeView"));
		NEED(!ON(t, 1, "*SBRootFolderView", "SBSomethingToPush", "UILabel") && !ON(t, 1, "*SBRootFolderView", "*SBLargeThingToPush") && !hears(t, 0) && !hears(t, u->view) && lines == 7); lines = 1;
		Class folder = cls("SBRootFolderView", view); ADD(folder, "isEditing", "B16@0:8", k_editing); id f = thing(folder, h->view), l = thing(cls("SBListOfThem", view), f);
		NEED(hears(t, l)); f->editing = 1; NEED(!hears(t, l)); f->editing = 0;
		NEED(ON(u, -1, "*CSMainPageView", "*NCNotificationStructuredListRootView") && !ON(u, -1, "*CSMainPageView", "*NCNotificationListView", "NCNotificationListCell", "UILabel") && !ON(u, -1, "*CSPasscodeView"));
		NEED(!ON(u, -1, "*CSQuickActionsView", "CSQuickActionsButton") && ON(u, -1, "*CSQuickActionsView"));
		void (*done)(id, SEL, id) = (void (*)(id, SEL, id))class_getMethodImplementation(t->target->isa, t->action); done(t->target, t->action, t); NEED(pressed == 1 && lines == 1);
		refused = -1; done(t->target, t->action, t); refused = 0; NEED(pressed == 2 && lines == 2);
		id deep = h->view; for (int i = 0; i < 63; i++) { if (objects > 74) objects = 10 + 40; deep = thing(view, deep); if (i > 20) break; } NEED(hears(t, deep));
	}
	world(1); home->m[0].types = "v24@0:8@16"; taps_install(""); NEED(strstr(said, "one of the two")); id h = thing(home, 0); h->view = thing(view, 0); laid_out(h); NEED(!taps && home_laid == 1);
	world(1); home->name = cover->name = "X"; taps_install(""); NEED(strstr(said, "neither"));
	puts("two taps on an empty place: ok"); return 0;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'b2l-two-taps.h').write_text(header, encoding='utf-8')
        (d / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wno-unused-function', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
for old, new in [
    ('view != place->on', 'true'),
    ('\t\tplace->on = view;\n', ''),
    ('\tplace->original(self, cmd);\n', ''),
    ('height * 2 < whole && ', ''),
    ('height * 2 < whole', 'height * 9 < whole'),
    ('"Spotlight", ', ''),
    ('taps_said < 6', 'true'),
    ('"Floaty", ', ''),
    ('\t\t\tif (up == control) {\n\t\t\t\treturn taps_in_the_way(class_getName(c));\n\t\t\t}\n', ''),
    ('"isEditing")(view, editing))', '"isEditing")(view, editing) && false)'),
    ('return false;                           /* not from below', 'return true;                           /* not from below'),
    ('"setCancelsTouchesInView:"), false', '"setCancelsTouchesInView:"), true'),
    ('strcmp(types, "v16@0:8") != 0', 'false'),
    ('if (!class_addMethod(at, sel, (IMP)taps_laid_out, types)) {', 'if (true) {'),
]:
    assert HEADER.count(old) == 1, old
    assert run(HEADER.replace(old, new)).returncode != 0, 'not noticed: ' + old
print(r.stdout.strip())
