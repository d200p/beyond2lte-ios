#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: Low Power Mode told to the kernel (userspace/b2l-low-power.h as it is, with a made-up NSProcessInfo): only in SpringBoard,
only when it changed, again when the first word came before the new value, and after a refusal at the next occasion. Then that the
kernel hears nobody else, and the file broken in each way that matters. What the mode does to the clocks: test_clusters.py, test_mali_ask.py."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "userspace/b2l-low-power.h").read_text(encoding="utf-8")
LIBRARY = (ROOT / "userspace/b2l-kbd.c").read_text(encoding="utf-8")
assert LIBRARY.index('#include "b2l-always-on.h"\n') < LIBRARY.index('#include "b2l-low-power.h"\n') and LIBRARY.count("\t\tlpm_install();\n") == 1
SRC = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
typedef const char *SEL; typedef struct obj { int kind; } *id; typedef struct obj *Class; typedef void *Method;
#define Nil ((Class)0)
typedef id (*taps_id_fn)(id, SEL); typedef bool (*taps_bool_fn)(id, SEL);
static struct obj info_class = { 1 }, info = { 2 }; static bool on, old_system;
static id process_info(id s, SEL c) { (void)s; (void)c; return &info; } static bool is_on(id s, SEL c) { (void)s; (void)c; return on; }
#define TAPS_ASK(t, o, n) ((t)(strcmp(n, "processInfo") == 0 ? (void *)process_info : (void *)is_on))
static Class objc_lookUpClass(const char *n) { return strcmp(n, "NSProcessInfo") == 0 ? &info_class : Nil; }
static SEL sel_registerName(const char *n) { return n; } static Class object_getClass(id o) { (void)o; return &info_class; }
static Method class_getInstanceMethod(Class c, SEL s) { (void)c; return old_system || strcmp(s, "isLowPowerModeEnabled") ? 0 : &info; }
static const char *prog = "SpringBoard"; static const char *test_progname(void) { return prog; }
#define getprogname test_progname
static int kernel, told, refuse; static int sysctlbyname(const char *n, void *o, size_t *os, void *v, size_t s) { if (strcmp(n, "kern.b2l_low_power") || o || os || s != 4) return -1; told++; if (refuse) return -1; kernel = *(int *)v; return 0; }
typedef const void *CFStringRef, *CFDictionaryRef, *CFNotificationCenterRef; typedef int64_t dispatch_time_t; typedef void *dispatch_queue_t;
#define CFSTR(x) ((CFStringRef)(x))
#define NSEC_PER_SEC 1000000000ull
#define DISPATCH_TIME_NOW 0
enum { CFNotificationSuspensionBehaviorDeliverImmediately = 4 };
static CFNotificationCenterRef CFNotificationCenterGetDarwinNotifyCenter(void) { return &info; }
typedef void (*heard_fn)(CFNotificationCenterRef, void *, CFStringRef, const void *, CFDictionaryRef); static heard_fn heard; static int watching;
static void CFNotificationCenterAddObserver(CFNotificationCenterRef c, const void *w, heard_fn f, CFStringRef n, const void *o, int b) { if (c == (void *)&info && w && !o && b == 4 && !strcmp(n, "com.apple.system.lowpowermode")) { heard = f; watching++; } }
static dispatch_time_t dispatch_time(dispatch_time_t from, int64_t ns) { return from + ns; } static dispatch_queue_t dispatch_get_main_queue(void) { return &info; }
static struct { int64_t at; void (*f)(void *); } later[8]; static int laters;
static void dispatch_after_f(dispatch_time_t t, dispatch_queue_t q, void *c, void (*f)(void *)) { if (q == &info && !c && laters < 8) { later[laters].at = t; later[laters++].f = f; } }
static void dispatch_async_f(dispatch_queue_t q, void *c, void (*f)(void *)) { dispatch_after_f(0, q, c, f); }
static void run(int64_t until) { for (int i = 0; i < laters; i++) if (later[i].f && later[i].at <= until) { void (*f)(void *) = later[i].f; later[i].f = 0; f(0); } }
#include "b2l-low-power.h"
static void word(void) { laters = 0; heard(&info, &lpm_told, CFSTR(""), 0, 0); }
int main(void)
{
	prog = "Preferences"; lpm_install(); NEED(!watching && !laters);
	prog = "SpringBoard"; on = true; lpm_install(); NEED(watching == 1 && laters == 1 && later[0].at == 20000000000ll && told == 0);
	run(20000000000ll); NEED(told == 1 && kernel == 1);              /* on since before */
	word(); run(1000000000); NEED(told == 1);                        /* nothing new */
	word(); run(0); NEED(told == 1); on = false; run(1000000000); NEED(told == 2 && kernel == 0);    /* the word came first */
	on = true; refuse = 1; word(); run(1000000000); NEED(told == 4 && kernel == 0); refuse = 0; word(); run(0); NEED(told == 5 && kernel == 1); run(1000000000); NEED(told == 5);
	old_system = true; on = false; word(); run(1000000000); NEED(told == 5);
	printf("ok\n");
	return 0;
}
"""
BROKEN = [("on != lpm_told && ", ""), ("\t\tlpm_told = on;\n", ""), ('if (strcmp(getprogname(), "SpringBoard") != 0) {', "if (false) {"),
          ("\tdispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)NSEC_PER_SEC), dispatch_get_main_queue(), NULL, lpm_tell);\n", ""),
          ("== NULL || class_getInstanceMethod(object_getClass(self), saving) == NULL", "== NULL")]


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l-low-power.h").write_text(header, encoding="utf-8")
        (d / "t.c").write_text(SRC)
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, errors="replace", timeout=20)


r = run(HEADER)
assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
for old, new in BROKEN:
    assert HEADER.count(old) == 1, old
    assert run(HEADER.replace(old, new)).returncode != 0, f"not noticed: {old!r}"
talk = (ROOT / "xnu-overlay/bsd/dev/b2l_home_screen.c").read_text(encoding="utf-8")
part = talk[talk.index("\nsysctl_low_power SYSCTL"):talk.index("SYSCTL_PROC(_kern, OID_AUTO, b2l_low_power")]
assert part.index("SYSCTL_OUT(") < part.index("!from_springboard()") < part.index("SYSCTL_IN(") < part.index("return EINVAL;") < part.index("b2l_low_power_set(on);")
print(f"test_low_power: told once for each change, {len(BROKEN)} broken variants noticed: PASS")
