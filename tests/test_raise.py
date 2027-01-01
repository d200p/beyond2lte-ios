#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: raise to wake. First the rule (bsd/dev/ssp/b2l_raise.h): which of the hub's gestures are listened to, when, and which of
its reports count; then userspace/b2l-raise.h as it is, with a small made-up Objective-C runtime and a SpringBoard that uses the
manager as iOS 27's does. Both broken in each way that matters. (The driver around the rule: tests/test_shub.py, the "raise" scenes.)"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
RULE = (ROOT / "xnu-overlay/bsd/dev/ssp/b2l_raise.h").read_text(encoding="utf-8")
USER = (ROOT / "userspace/b2l-raise.h").read_text(encoding="utf-8")
LIBRARY = (ROOT / "userspace/b2l-kbd.c").read_text(encoding="utf-8")
TALK = (ROOT / "xnu-overlay/bsd/dev/b2l_home_screen.c").read_text(encoding="utf-8")

WHEN = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_raise.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define G 65536
static struct b2l_raise r;
static uint64_t now;
static void ask(bool asked, bool dark) { const uint32_t w = b2l_raise_wants(&r, asked, dark, now); for (unsigned k = 0; k < 2; k++) if ((w >> k & 1) != (r.on >> k & 1)) b2l_raise_told(&r, k, w >> k & 1, now); }
static bool pose(int x, int y, int z) { const int32_t v[3] = { x * (G / 100), y * (G / 100), z * (G / 100) }; now += 50; return b2l_raise_pose(&r, v, now); }
static bool taken_up(void) { now += 5000; ask(true, true); now += 5000; NEED(r.on == 3); const bool b = b2l_raise_event(&r, 1, 1, true, now); NEED(!b); ask(true, true); return b2l_raise_looks(&r, true, now); }
int main(void)
{
	NEED(b2l_raise_ssp[0] == 36 && b2l_raise_ssp[1] == 27);
	now = 100000;
	ask(true, true); NEED(r.on == 0);                                       /* a hub that has neither */
	r.may = 3;
	ask(false, true); NEED(r.on == 0); ask(true, false); NEED(r.on == 0);   /* the switch off; the display on */
	ask(true, true); NEED(r.on == 3);
	now += 60000;
	NEED(!b2l_raise_event(&r, 0, 0, true, now) && !b2l_raise_event(&r, 2, 1, true, now) && !b2l_raise_event(&r, 0, 1, false, now) && r.quiet_until_ms == 0);
	NEED(b2l_raise_event(&r, 0, 1, true, now) && !r.pose_ms);
	ask(true, true); NEED(r.on == 0);                                       /* told once, then off */
	NEED(!b2l_raise_event(&r, 0, 1, true, now + 5) && !b2l_raise_event(&r, 1, 1, true, now + 5) && !r.pose_ms);
	now += 2900; ask(true, true); NEED(r.on == 0); now += 200; ask(true, true); NEED(r.on == 3);
	/* taken up: how is it held? */
	NEED(taken_up() && r.on == 0 && !pose(0, -70, -70) && pose(0, -70, -70) && !r.pose_ms);        /* before the eyes */
	NEED(!pose(0, -70, -70));
	NEED(taken_up() && !pose(20, -98, 0) && pose(20, -98, 0));               /* upright */
	NEED(taken_up() && !pose(0, -40, -90) && pose(0, -40, -90));             /* nearly flat, on the knees */
	static const int no[][3] = { { 0, 0, -100 }, { 0, 98, 10 }, { 90, -40, 0 }, { -90, -40, 0 }, { 0, -60, 80 }, { 0, -20, -97 } };
	for (unsigned i = 0; i < 6; i++) {                                       /* on the table; upside down; on its sides; over the head; hardly lifted */
		NEED(taken_up());
		for (int n = 0; n < 25; n++) NEED(!pose(no[i][0], no[i][1], no[i][2]));
		NEED(!r.pose_ms);
	}
	NEED(taken_up() && !pose(0, -70, -70) && !pose(0, 0, -100) && !pose(0, -70, -70) && pose(0, -70, -70));        /* one reading alone does not count */
	NEED(taken_up() && !b2l_raise_looks(&r, false, now) && !pose(0, -70, -70) && !pose(0, -70, -70));      /* the display came on meanwhile */
	NEED(taken_up()); now += 1100; NEED(!b2l_raise_looks(&r, true, now));     /* an accelerometer that says nothing: not for ever */
	NEED(taken_up()); b2l_raise_forget(&r); NEED(!r.on && !r.pose_ms);
	/* a hub that tells what is, and not what happened */
	now += 5000;
	for (int i = 0; i < 3; i++) { ask(true, true); NEED(r.on == 3); now += 20; NEED(!b2l_raise_event(&r, 0, 1, true, now) && !r.given_up); ask(true, true); NEED(!r.on); now += 3100; }
	ask(true, true); now += 5000; NEED(b2l_raise_event(&r, 0, 1, true, now));       /* a real one between them: counted from the start */
	for (int i = 0; i < 4; i++) { ask(true, true); now += 3100; ask(true, true); NEED(r.on == 3); now += 20; NEED(!b2l_raise_event(&r, 0, 1, true, now)); }
	NEED(r.given_up == 1); now += 4000; ask(true, true); NEED(r.on == 2);
	puts("ok");
	return 0;
}
"""

WHAT = r"""
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#include <errno.h>
#ifndef EPERM
#define EPERM 1
#endif
#ifndef EINTR
#define EINTR 4
#endif
#ifndef ENOENT
#define ENOENT 2
#endif
static int test_errno;
#undef errno
#define errno test_errno
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef const char *SEL; typedef void (*IMP)(void);
struct meth { const char *name, *types; IMP imp; int of_class; }; typedef struct meth *Method;
typedef struct cls { const char *name; struct cls *up; struct meth m[16]; int n; } *Class;
typedef struct obj { Class isa; int kept; long long state, type; int orientation; double at; } *id;
#define Nil ((Class)0)
static const char *prog; static const char *test_progname(void) { return prog; }
#define getprogname test_progname
static int lines; static char said[200]; static void console_line(const char *l) { lines++; strcpy(said, l); }
static int log_handle, logged;
#define os_log(h, ...) ((void)(h), logged++)
static uint64_t now_ns(void) { return 12345678900ull; }
static struct cls made[8]; static int classes;
static Class cls(const char *n, Class up) { NEED(classes < 8); Class c = &made[classes++]; memset(c, 0, sizeof(*c)); c->name = n; c->up = up; return c; }
static bool coremotion = true; static int loads;       /* is it loaded yet */
#define RTLD_NOW 2
static void *dlopen(const char *p, int how) { NEED(!strcmp(p, "/System/Library/Frameworks/CoreMotion.framework/CoreMotion") && how == RTLD_NOW); loads++; coremotion = true; return &loads; }
static Class objc_lookUpClass(const char *n) { if (!coremotion && !strncmp(n, "CM", 2)) return Nil; for (int i = 0; i < classes; i++) if (!strcmp(made[i].name, n)) return &made[i]; return Nil; }
static SEL sel_registerName(const char *n) { return n; }
static Method find(Class c, SEL s, int of_class) { for (; c; c = c->up) for (int i = 0; i < c->n; i++) if (c->m[i].of_class == of_class && !strcmp(c->m[i].name, s)) return &c->m[i]; return 0; }
static Method class_getInstanceMethod(Class c, SEL s) { return find(c, s, 0); }
static Method class_getClassMethod(Class c, SEL s) { return find(c, s, 1); }
static Class object_getClass(id o) { NEED(o); return o->isa; }
static IMP class_getMethodImplementation(Class c, SEL s) { Method m = find(c, s, 0); if (!m) printf("%s has no %s\n", c->name, s); NEED(m); return m->imp; }
static const char *method_getTypeEncoding(Method m) { return m->types; }
static void method_setImplementation(Method m, IMP i) { m->imp = i; }
static bool add(Class c, SEL s, IMP i, const char *t, int of_class) { NEED(c->n < 16); c->m[c->n++] = (struct meth){ s, t, i, of_class }; return true; }
static bool class_addMethod(Class c, SEL s, IMP i, const char *t) { Method m = find(c->up, s, 0); NEED(m && !strcmp(m->types, t)); return add(c, s, i, t, 0); }        /* only what Apple's has, of its kind */
static Class objc_allocateClassPair(Class up, const char *n, size_t e) { NEED(e == 0 && up); return cls(n, up); } static void objc_registerClassPair(Class c) { (void)c; }
static struct obj heap[20]; static int objects; static int no_room;
static id class_createInstance(Class c, size_t e) { NEED(e == 0 && objects < 20); if (no_room) return 0; id o = &heap[objects++]; memset(o, 0, sizeof(*o)); o->isa = c; o->kept = 1; return o; }
#define TAPS_ASK(t, object, name) ((t)class_getMethodImplementation(object_getClass(object), sel_registerName(name)))
/* CoreFoundation */
typedef const void *CFTypeRef, *CFPropertyListRef, *CFStringRef;
#define CFSTR(x) ((CFStringRef)(x))
#define kCFPreferencesCurrentUser CFSTR("me")
#define kCFPreferencesAnyHost CFSTR("any")
static const char no_[] = "no", yes_[] = "yes";
#define kCFBooleanFalse ((CFTypeRef)no_)
static CFPropertyListRef stored; static int written, synced, let_go;
static void where(CFStringRef k, CFStringRef a, CFStringRef u, CFStringRef h) { NEED((!k || !strcmp(k, "SBSupportLiftToWake")) && !strcmp(a, "com.apple.springboard") && !strcmp(u, "me") && !strcmp(h, "any")); }
static bool up;  /* Foundation is ready: once the main queue runs, not while a library is loaded (boot 194) */
static CFPropertyListRef CFPreferencesCopyValue(CFStringRef k, CFStringRef a, CFStringRef u, CFStringRef h) { NEED(up); where(k, a, u, h); return stored; }
static void CFPreferencesSetValue(CFStringRef k, CFPropertyListRef v, CFStringRef a, CFStringRef u, CFStringRef h) { NEED(up); where(k, a, u, h); stored = v; written++; }
static bool CFPreferencesSynchronize(CFStringRef a, CFStringRef u, CFStringRef h) { where(0, a, u, h); synced++; return true; }
static void CFRelease(CFTypeRef o) { if (o == stored) let_go++; else ((id)(size_t)o)->kept--; }
/* threads and the kernel */
typedef int pthread_t; typedef void *dispatch_queue_t; static int threads, queued; static void *(*thread_main)(void *);
static void pthread_setname_np(const char *n) { (void)n; }
static int pthread_create(pthread_t *t, void *a, void *(*f)(void *), void *c) { *t = 1; (void)a; (void)c; threads++; thread_main = f; return 0; }
static void pthread_detach(pthread_t t) { (void)t; }
static dispatch_queue_t dispatch_get_main_queue(void) { return heap; }
static void dispatch_async_f(dispatch_queue_t q, void *c, void (*f)(void *)) { NEED(q == heap && !c); queued++; up = true; f(0); up = false; }
static int can = 1, deaf, told_kernel = -1, tells, reads;
static int sysctlbyname(const char *n, void *o, size_t *os, void *v, size_t s)
{
	if (!strcmp(n, "kern.b2l_raise_can")) { NEED(o && *os == 4 && !v); if (can < 0) { errno = ENOENT; return -1; } *(int *)o = can; return 0; }
	NEED(!strcmp(n, "kern.b2l_raise"));
	if (v) { NEED(!o && !os && s == 4); if (deaf) { errno = EPERM; return -1; } told_kernel = *(int *)v; tells++; return 0; }
	NEED(o && *os == 4);
	switch (reads++) { case 0: errno = EINTR; return -1; case 1: case 2: *(int *)o = reads; return 0; default: errno = ENOENT; return -1; }
}
#include "b2l-raise.h"
/* CoreMotion */
static int apples; static bool apple_can(id s, SEL c) { (void)s; (void)c; apples++; return false; } static id apple_shared(id s, SEL c) { (void)s; (void)c; apples++; return 0; }
static void apple_any(id s, SEL c) { (void)s; printf("CoreMotion's own %s\n", c); exit(1); }
static id event_init(id s, SEL c, long long state, long long type, int orientation, double at) { (void)c; s->state = state; s->type = type; s->orientation = orientation; s->at = at; return s; }
static struct obj board, seen; static int events; static id from;
static void board_told(id s, SEL c, id manager, id event) { NEED(s == &board && !strcmp(c, "wakeGestureManager:didUpdateWakeGestureEvent:") && event->kept == 1); from = manager; seen = *event; events++; }
static const char *shared_types = "@16@0:8";
static Class apple;
static void world(const char *name)
{
	prog = name; classes = objects = events = written = synced = let_go = tells = reads = threads = queued = lines = logged = apples = deaf = no_room = 0; told_kernel = -1; stored = 0; can = 1;
	raise_manager = raise_delegate = 0; raise_on = raise_thread = false; thread_main = 0; said[0] = 0;
	Class object = cls("NSObject", 0); apple = cls("CMWakeGestureManager", object);
	add(apple, "isWakeGestureAvailable", (IMP)apple_can, "B16@0:8", 1); add(apple, "sharedManager", (IMP)apple_shared, shared_types, 1);
	static const char *const own[][2] = { { "setDelegate:", "v24@0:8@16" }, { "delegate", "@16@0:8" }, { "startWakeGestureUpdates", "v16@0:8" }, { "stopWakeGestureUpdates", "v16@0:8" },
	    { "startWakeGestureService", "v16@0:8" }, { "stopWakeGestureService", "v16@0:8" }, { "reenableDetectedStateRecognition", "v16@0:8" }, { "forceDetected", "v16@0:8" },
	    { "setBacklightState:", "v24@0:8q16" }, { "setNightStandWakeEnabled:withConfiguration:", "B28@0:8B16q20" } };
	for (unsigned i = 0; i < 10; i++) add(apple, own[i][0], (IMP)apple_any, own[i][1], 0);
	Class event = cls("CMWakeGestureEvent", object); add(event, "initWithState:type:orientation:timestamp:", (IMP)event_init, "@44@0:8q16q24i32d36", 0);
	Class sb = cls("SBLiftToWakeController", object); add(sb, "wakeGestureManager:didUpdateWakeGestureEvent:", (IMP)board_told, "v32@0:8@16@24", 0);
	board = (struct obj){ .isa = sb, .kept = 1 };
}
static bool available(void) { return ((bool (*)(id, SEL))find(apple, "isWakeGestureAvailable", 1)->imp)(0, "isWakeGestureAvailable"); }
static id shared(void) { return ((id (*)(id, SEL))find(apple, "sharedManager", 1)->imp)(0, "sharedManager"); }
static void ask(id m, const char *name) { TAPS_ASK(void (*)(id, SEL), m, name)(m, name); }
int main(void)
{
	/* another app, and a phone whose hub does not tell: as if this were not there */
	world("MobileNotes"); raise_install(); NEED(!available() && !shared() && apples == 2 && !tells && !written);
	world("SpringBoard"); can = 0; raise_install(); NEED(!available() && !shared() && apples == 2 && !tells && !written);
	world("SpringBoard"); can = -1; raise_install(); NEED(!available() && apples == 1 && !tells && !written);
	NEED(!loads);
	/* Settings: the row, and nothing else; CoreMotion is not there when Settings starts */
	world("Preferences"); coremotion = false; raise_install(); NEED(loads == 1 && queued == 1); NEED(available() && !shared() && apples == 1 && !tells && !written); can = 0; NEED(!available());
	/* SpringBoard: off at first, written once */
	world("SpringBoard"); raise_install(); NEED(available() && stored == no_ && written == 1 && synced == 1 && told_kernel == 0 && !threads);
	world("SpringBoard"); stored = yes_; raise_install(); NEED(stored == yes_ && !written && let_go == 1);
	/* as SBLiftToWakeController does */
	const id m = shared(); NEED(m && m == shared() && m->isa->up == apple && !apples);
	TAPS_ASK(void (*)(id, SEL, id), m, "setDelegate:")(m, "setDelegate:", &board);
	NEED(TAPS_ASK(id (*)(id, SEL), m, "delegate")(m, "delegate") == &board);
	ask(m, "startWakeGestureUpdates"); ask(m, "startWakeGestureUpdates"); NEED(told_kernel == 1 && tells == 2 && threads == 1 && !events);
	thread_main(0); NEED(reads == 4 && queued == 3 && events == 2 && logged == 1 && from == m && lines == 2);
	NEED(seen.state == 1 && seen.type == 2 && seen.at > 12.34 && seen.at < 12.35 && heap[objects - 1].kept == 0);
	NEED(!TAPS_ASK(bool (*)(id, SEL, bool, long long), m, "setNightStandWakeEnabled:withConfiguration:")(m, "setNightStandWakeEnabled:withConfiguration:", true, 1));
	TAPS_ASK(void (*)(id, SEL, long long), m, "setBacklightState:")(m, "setBacklightState:", 1);
	ask(m, "startWakeGestureService"); ask(m, "stopWakeGestureService"); ask(m, "reenableDetectedStateRecognition"); ask(m, "forceDetected");
	ask(m, "stopWakeGestureUpdates"); NEED(told_kernel == 0); raise_tell(0); NEED(events == 2);
	ask(m, "stopWakeGestureUpdates"); NEED(tells == 3);
	ask(m, "startWakeGestureUpdates"); NEED(told_kernel == 1 && threads == 1);
	for (int i = 0; i < 9; i++) raise_tell(0);
	NEED(events == 11 && lines == 3);
	no_room = 1; raise_tell(0); NEED(events == 11); no_room = 0;
	TAPS_ASK(void (*)(id, SEL, id), m, "setDelegate:")(m, "setDelegate:", 0); raise_tell(0); NEED(events == 11);
	/* a kernel that does not hear, and a CoreMotion that is another */
	world("SpringBoard"); raise_install(); deaf = 1; ask(shared(), "startWakeGestureUpdates"); NEED(lines == 1 && !threads && !raise_on);
	world("SpringBoard"); shared_types = "@24@0:8@16"; world("SpringBoard"); raise_install(); NEED(!available() && apples == 1 && lines == 1 && !written);
	puts("ok");
	return 0;
}
"""


def run(source, name, text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / name).write_text(text, encoding="utf-8")
        (d / "t.c").write_text(source, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-Wno-unused-function", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, errors="replace", timeout=20)


BROKEN = [
    (WHEN, "b2l_raise.h", RULE, [("asked && dark && r->pose_ms", "dark && r->pose_ms"), ("asked && dark && r->pose_ms", "asked && r->pose_ms"), ("now_ms >= r->quiet_until_ms ?", "true ?"),
        (" & ~r->given_up", ""), ("(r->on & (1u << kind)) == 0 || ", ""), (" || value == 0", ""), (" || !dark || r->pose_ms != 0) {", " || r->pose_ms != 0) {"),
        ("\tr->hasty[kind] = 0;\n", ""), ("now_ms - r->on_ms[kind] < B2L_RAISE_HASTY_MS", "false"), ("(!dark || now_ms - r->pose_ms > B2L_RAISE_POSE_LASTS_MS)", "!dark"),
        ("(!dark || now_ms", "(now_ms"), ("v[1] <= -65536 * 32 / 100 && ", ""), (" && v[2] < 65536 * 3 / 10", ""), ("v[0] < 65536 * 7 / 10 && ", ""), ("v[0] > -65536 * 7 / 10 && ", ""),
        ("held ? r->poses + 1 : 0", "r->poses + held"), ("#define B2L_RAISE_POSES         2u", "#define B2L_RAISE_POSES         1u"), ("\tif (kind == 0) {\n\t\treturn true;\n\t}\n", "")]),
    (WHAT, "b2l-raise.h", USER, [('(!board && strcmp(getprogname(), "Preferences") != 0) || ', ""), (" || !raise_can()) {", ") {"), ("\t(void)raise_want(0);            /*", "\t/*"),
        ("\tdispatch_async_f(dispatch_get_main_queue(), NULL, raise_off_at_first);\n", ""), ("dispatch_async_f(dispatch_get_main_queue(), NULL, raise_settings)", "(void)raise_settings"), ("dlopen(", "(const char *)("), ("\t\tdispatch_async_f(dispatch_get_main_queue(), NULL, raise_settings);\n\t\treturn;\n", "\t\tdispatch_async_f(dispatch_get_main_queue(), NULL, raise_settings);\n"), ("dispatch_async_f(dispatch_get_main_queue(), NULL, raise_off_at_first)", "raise_off_at_first(NULL)"), ("\tif (is != NULL) {\n\t\tCFRelease(is);\n\t\treturn;\n\t}\n", ""), ("\t(void)CFPreferencesSynchronize(", "\tif (0) CFPreferencesSynchronize("),
        ("\tmethod_setImplementation(shared, (IMP)raise_shared);\n", ""), ("!raise_thread && ", ""), ("errno == EINTR", "false"), ("!raise_on || raise_delegate", "raise_delegate"),
        (" || raise_delegate == NULL", ""), ("\tif (raise_on) {\n\t\treturn;\n\t}\n", ""), ("\t\traise_want(0);\n", ""), ("\tCFRelease((CFTypeRef)event);\n", ""), ("said < RAISE_LINES", "true"),
        ("room == NULL ? NULL :", "room == (id)1 ? NULL :"), ("init, 1, 2, 0,", "init, 2, 2, 0,"), ("(double)now_ns() / 1e9", "(double)now_ns()"), ("strcmp(has, types) == 0 ? m", "types ? m"),
        ('\tclass_addMethod(c, sel_registerName("setBacklightState:"), (IMP)raise_nothing_of, "v24@0:8q16");\n', "")]),
]
seen = 0
for source, name, text, ways in BROKEN:
    r = run(source, name, text)
    assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
    for old, new in ways:
        assert text.count(old) == 1, old
        assert run(source, name, text.replace(old, new)).returncode != 0, f"not noticed: {old!r}"
        seen += 1
# who may ask and wait; and the library has it in it
part = TALK[TALK.index("\nsysctl_raise SYSCTL"):TALK.index("SYSCTL_PROC(_kern, OID_AUTO, b2l_raise,")]
assert part.index("!from_springboard()") < part.index("b2l_shub_raise_want(on)") < part.index("req->oldlen < sizeof(number)") < part.index("b2l_shub_raise_wait(&number)")
assert LIBRARY.index('#include "b2l-two-taps.h"\n') < LIBRARY.index('#include "b2l-raise.h"\n') and LIBRARY.count("\t\traise_install();\n") == 1
print(f"test_raise: the rule and SpringBoard's side; {seen} broken variants noticed: PASS")
