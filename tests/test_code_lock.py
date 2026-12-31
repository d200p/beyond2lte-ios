#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: SpringBoard with an unlock code (userspace/b2l-code-lock.h, as it is, with a small made-up Objective-C runtime).
The key store's count instead of SpringBoard's own; the unlock taken back once the display is off with the lock screen up, asked
first and then told; nothing on a call with the display at an ear, without a code, or where a class is not as known. Then the
file broken in each way that matters."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = (ROOT / 'userspace/b2l-code-lock.h').read_text(encoding='utf-8')
LIBRARY = (ROOT / 'userspace/b2l-kbd.c').read_text(encoding='utf-8')
assert LIBRARY.count('#include "b2l-code-lock.h"\n') == 1 and LIBRARY.count('\t\tcode_install(args);\n') == 1
SRC = r"""
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include <stdint.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef const char *SEL; typedef void (*IMP)(void);
struct meth { const char *name, *types; IMP imp; }; typedef struct meth *Method;
typedef struct cls { struct obj *isa_; const char *name; struct cls *up; struct meth m[8]; int n; const char *ivar; } *Class;
typedef struct obj { Class isa; struct obj *bag, *model; int kept; } *id; typedef const char *Ivar;
#define Nil ((Class)0)
static const char *prog = "SpringBoard"; static const char *test_progname(void) { return prog; }
#define getprogname test_progname        /* a Mac has its own */
static long boot_number(const char *a, const char *n, long o) { const char *p = strstr(a, n); return p ? p[strlen(n) + 1] - '0' : o; }
static char said[300]; static int lines; static void console_line(const char *l) { strcpy(said, l); lines++; }
static struct cls made[20]; static int classes; static char names[60][90]; static int texts;
static SEL sel_registerName(const char *n) { for (int i = 0; i < texts; i++) if (!strcmp(names[i], n)) return names[i]; NEED(texts < 60); return strcpy(names[texts++], n); }
static Class cls(const char *n, Class up) { Class c = &made[classes++]; memset(c, 0, sizeof(*c)); c->name = n; c->up = up; return c; }
static Class objc_lookUpClass(const char *n) { for (int i = 0; i < classes; i++) if (!strcmp(made[i].name, n)) return &made[i]; return Nil; }
static Class object_getClass(id o) { for (int i = 0; i < classes; i++) if ((Class)o == &made[i]) return objc_lookUpClass("(class of classes)"); return o->isa; }
static const char *class_getName(Class c) { return c->name; }
static Method class_getInstanceMethod(Class c, SEL s) { for (; c; c = c->up) for (int i = 0; i < c->n; i++) if (!strcmp(c->m[i].name, s)) return &c->m[i]; return 0; }
static IMP class_getMethodImplementation(Class c, SEL s) { Method m = class_getInstanceMethod(c, s); if (!m) printf("%s has no %s\n", c->name, s); NEED(m); return m->imp; }
static const char *method_getTypeEncoding(Method m) { return m->types; } static IMP method_getImplementation(Method m) { return m->imp; } static void method_setImplementation(Method m, IMP i) { m->imp = i; }
static Ivar class_getInstanceVariable(Class c, const char *n) { return c->ivar && !strcmp(c->ivar, n) ? c->ivar : 0; } static id object_getIvar(id o, Ivar i) { NEED(!strcmp(i, "_keybag")); return o->bag; }
/* the queue, the notice, CoreFoundation */
typedef void (*later_fn)(void *); static struct { long long at; void *with; later_fn f; } later[8]; static int laters;
#define CFSTR(s) ((const void *)(s))
#define DISPATCH_TIME_NOW 0
#define dispatch_time(from, ns) (ns)
#define dispatch_get_main_queue() 0
static void dispatch_after_f(long long at, int queue, void *with, later_fn f) { (void)queue; NEED(laters < 8); later[laters].at = at; later[laters].with = with; later[laters++].f = f; }
#define NOTIFY_STATUS_OK 0
static uint64_t blank; static int broken_notice, registered; static int notify_get_state(int t, uint64_t *s) { NEED(t == 77); *s = blank; return broken_notice; }
#define notify_register_dispatch(name, token, queue, ...) (NEED_NAME(name), *(token) = 77, registered++)
static int need_name(const char *n) { NEED(!strcmp(n, "com.apple.springboard.hasBlankedScreen")); return 0; }
#define NEED_NAME(n) need_name(n)
#include "b2l-code-lock.h"
/* SpringBoard */
static struct obj heap[40]; static int objects; static id thing(Class c) { NEED(objects < 40); id o = &heap[objects++]; memset(o, 0, sizeof(*o)); o->isa = c; o->kept = 1; return o; }
static bool code_there, authenticated, screen, stubborn; static int asked, told; static id manager;
static id k_alloc(id s, SEL c) { (void)c; return thing((Class)s); } static id k_init(id s, SEL c, id bag) { (void)c; s->bag = bag; return s; } static void k_release(id s, SEL c) { (void)c; s->kept--; }
static void k_set(id s, SEL c, id m) { NEED(!strcmp(c, "_setModel:")); m->kept++; s->model = m; }
static bool k_code(id s, SEL c) { (void)s; (void)c; return code_there; } static bool k_auth(id s, SEL c) { (void)s; (void)c; return authenticated; } static bool k_screen(id s, SEL c) { NEED(s == manager); (void)c; return screen; }
static void k_ask(id s, SEL c, const void *why) { (void)s; (void)c; NEED(why); asked++; authenticated = authenticated && stubborn; } static void k_tell(id s, SEL c, const void *why) { (void)s; (void)c; NEED(why); told++; authenticated = false; }
static id k_manager(id s, SEL c) { (void)s; (void)c; return manager; }
#define ADD(to, called, typed, does) ((to)->m[(to)->n++] = (struct meth){ sel_registerName(called), typed, (IMP)(does) })
static Class controller, own, enclave, other_model;
static void world(void)
{
	classes = objects = laters = lines = registered = asked = told = 0; code_controller = 0; code_said = 0; code_there = authenticated = screen = true; stubborn = false; blank = 0; broken_notice = 0;
	Class object = cls("NSObject", 0), meta = cls("(class of classes)", 0); ADD(meta, "alloc", "@16@0:8", k_alloc); ADD(meta, "sharedInstanceForMainDisplayIfExists", "@16@0:8", k_manager); ADD(object, "release", "v16@0:8", k_release);
	controller = cls("SBFUserAuthenticationController", object); controller->ivar = "_keybag"; ADD(controller, "_setModel:", "v24@0:8@16", k_set); ADD(controller, "hasPasscodeSet", "B16@0:8", k_code); ADD(controller, "isAuthenticated", "B16@0:8", k_auth);
	ADD(controller, "revokeAuthenticationImmediatelyIfNecessaryForPublicReason:", "v24@0:8@16", k_ask); ADD(controller, "revokeAuthenticationImmediatelyForPublicReason:", "v24@0:8@16", k_tell);
	own = cls("SBFUserAuthenticationModelJournaledDefaults", object); enclave = cls("SBFUserAuthenticationModelSEP", object); ADD(enclave, "initWithKeyBag:", "@24@0:8@16", k_init); other_model = cls("SBFUserAuthenticationModelEducationalMode", object);
	Class m = cls("SBLockScreenManager", object); ADD(m, "isUILocked", "B16@0:8", k_screen); manager = thing(m);
}
static id begin(Class model_class)
{
	id c = thing(controller), m = thing(model_class); c->bag = thing(objc_lookUpClass("NSObject"));
	((void (*)(id, SEL, id))class_getMethodImplementation(controller, "_setModel:"))(c, "_setModel:", m); NEED(m->kept == (c->model == m ? 2 : 1)); return c;
}
static void goes(uint64_t to) { blank = to; code_went_blank(); }
static void run(int i) { later[i].f(later[i].with); }
int main(void)
{
	world(); prog = "Preferences"; code_install(""); NEED(!lines && !registered); prog = "SpringBoard"; code_install("b2l_code=0"); NEED(!lines && !registered && controller->m[0].imp == (IMP)k_set);
	code_install(""); NEED(registered == 1 && !lines); id c = begin(own); NEED(c->model->isa == enclave && c->model->bag == c->bag && c->model->kept == 1 && strstr(said, "are the key store's"));
	/* the display goes off: asked after a second, and that is enough */
	goes(1); NEED(laters == 2 && later[0].at == 1000000000ll && later[1].at == 4000000000ll); run(0); NEED(asked == 1 && !told && !authenticated && strstr(said, ": locked\n")); run(1); NEED(asked == 1 && !told);
	/* it does not listen: told */
	laters = 0; authenticated = stubborn = true; goes(1); run(0); NEED(asked == 2 && !told && authenticated); run(1); NEED(told == 1 && !authenticated && strstr(said, "firmly"));
	/* on again before the second is over; at an ear, on a call, with no lock screen; no code; nobody knows whether it is off */
	laters = 0; authenticated = true; goes(1); blank = 0; run(0); run(1); NEED(asked == 2 && told == 1); laters = 0; goes(0); NEED(!laters);
	goes(1); screen = false; run(0); run(1); NEED(asked == 2 && told == 1); screen = true; code_there = false; run(0); run(1); NEED(asked == 2 && told == 1); code_there = true;
	broken_notice = 1; run(0); run(1); NEED(asked == 2 && told == 1); laters = 0; goes(1); NEED(!laters); broken_notice = 0; id was = manager; manager = 0; goes(1); run(0); NEED(asked == 2); manager = was;
	for (int i = 0; i < 20; i++) { laters = 0; authenticated = true; goes(1); run(0); } NEED(asked == 22 && lines == 1 + 4);
	/* another object than those two is SpringBoard's own business */
	world(); code_install(""); NEED(begin(other_model)->model->isa == other_model);
	world(); enclave->m[0].types = "@16@0:8"; code_install(""); NEED(begin(own)->model->isa == own && strstr(said, "not as known"));
	world(); controller->ivar = "_bag"; code_install(""); NEED(begin(own)->model->isa == own);
	world(); controller->m[0].types = "v32@0:8@16@24"; code_install(""); NEED(strstr(said, "left alone") && !registered && controller->m[0].imp == (IMP)k_set);
	world(); controller->m[2].types = "@16@0:8"; code_install(""); (void)begin(own); goes(1); run(0); run(1); NEED(!asked && !told);
	world(); code_install(""); goes(1); run(0); NEED(!asked);        /* before there is a controller */
	puts("SpringBoard with an unlock code: ok"); return 0;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'b2l-code-lock.h').write_text(header.replace('#include <notify.h>\n', ''), encoding='utf-8')
        (d / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wno-unused-function', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
for old, new in [
    ('other != NULL ? other : model)', 'model)'),
    ('\t\tCODE_ASK(code_void_fn, other, "release")(other, sel_registerName("release"));', '\t\t(void)0;'),
    ('!code_blank() || ', ''),
    (' || !code_lock_screen()', ''),
    ('!CODE_ASK(code_bool_fn, c, "hasPasscodeSet")(c, sel_registerName("hasPasscodeSet")) || ', ''),
    ('firmly != NULL ? "revoke', 'firmly == NULL ? "revoke'),
    ('code_said < 4', 'true'),
    ('&code_controller, code_look', 'NULL, code_look'),
    ('!code_class_has(c, "_setModel:", "v24@0:8@16")', 'false'),
]:
    assert HEADER.count(old) == 1, old
    assert run(HEADER.replace(old, new)).returncode != 0, 'not noticed: ' + old
print(r.stdout.strip())
