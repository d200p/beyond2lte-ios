#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 175: the notice that the processors are slowed because the cell is about to give way. The rule for when
(iokit/Kernel/arm/b2l_weak_notice.h) over a day; then userspace/b2l-weak-cell.h as it is, with a made-up SpringBoard: what is
shown, in which language, and nothing where a class or a method is not there. Then both broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
RULE = (ROOT / "xnu-overlay/iokit/Kernel/arm/b2l_weak_notice.h").read_text(encoding="utf-8")
SHOW = (ROOT / "userspace/b2l-weak-cell.h").read_text(encoding="utf-8")
LIBRARY = (ROOT / "userspace/b2l-kbd.c").read_text(encoding="utf-8")
TALK = (ROOT / "xnu-overlay/bsd/dev/b2l_home_screen.c").read_text(encoding="utf-8")
WHEN = r"""
#include <stdio.h>
#include "b2l_weak_notice.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
#define MIN (60ull * 1000 * 1000)
int main(void)
{
	struct b2l_weak_notice n = { 0, false, false };
	NEED(!b2l_weak_notice_due(&n, false, 5 * MIN));
	b2l_weak_notice_level(&n, 1); NEED(!b2l_weak_notice_due(&n, false, 6 * MIN));                 /* under 15 %: iOS has its own */
	b2l_weak_notice_level(&n, 2); NEED(!b2l_weak_notice_due(&n, true, 7 * MIN));                  /* in the dark: waits */
	NEED(b2l_weak_notice_due(&n, false, 8 * MIN) && !b2l_weak_notice_due(&n, false, 8 * MIN));    /* the display on: once */
	for (unsigned m = 9; m < 300; m++) { b2l_weak_notice_level(&n, 2); NEED(!b2l_weak_notice_due(&n, false, m * MIN)); }
	b2l_weak_notice_level(&n, 0); NEED(!b2l_weak_notice_due(&n, false, 300 * MIN));
	b2l_weak_notice_level(&n, 2); NEED(b2l_weak_notice_due(&n, false, 301 * MIN));                /* again, hours later */
	b2l_weak_notice_level(&n, 0); b2l_weak_notice_level(&n, 2);
	NEED(!b2l_weak_notice_due(&n, false, 310 * MIN) && !b2l_weak_notice_due(&n, false, 330 * MIN) && b2l_weak_notice_due(&n, false, 331 * MIN));
	b2l_weak_notice_level(&n, 2); b2l_weak_notice_level(&n, 1); NEED(!b2l_weak_notice_due(&n, false, 900 * MIN));
	/* a cell that comes and goes with every reading, all day long */
	struct b2l_weak_notice d = { 0, false, false }; unsigned said = 0;
	for (unsigned r = 0; r < 3 * 60 * 24; r++) { b2l_weak_notice_level(&d, r % 2 ? 2 : 0); said += b2l_weak_notice_due(&d, false, r * MIN / 3); }
	NEED(said >= 40 && said <= 48);
	struct b2l_weak_notice z = { 0, false, false }; b2l_weak_notice_level(&z, 2); NEED(b2l_weak_notice_due(&z, false, 0));
	b2l_weak_notice_level(&z, 0); b2l_weak_notice_level(&z, 2); NEED(!b2l_weak_notice_due(&z, false, 1 * MIN));      /* (said at zero is said) */
	printf("ok\n");
	return 0;
}
"""
WHAT = r"""
#include <errno.h>

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
typedef const char *SEL; typedef struct obj { int kind; } *id; typedef struct obj *Class; typedef void *Method;
typedef const void *CFStringRef, *CFArrayRef, *CFTypeRef; typedef void *dispatch_queue_t; typedef int pthread_t;
#undef errno
#define errno test_errno
static int test_errno;
#define Nil ((Class)0)
#define CFSTR(x) ((CFStringRef)(x))
typedef id (*taps_id_fn)(id, SEL);
static struct obj plain = { 1 }, all = { 2 }, board = { 3 }, room = { 4 };
static int without, made, shown, freed, logged, threads, waits; static const char *title, *text, *language = "it-IT";
static id shared_instance(id s, SEL c) { return s == &all && !strcmp(c, "sharedInstance") ? &board : 0; }
static id init_words(id s, SEL c, CFStringRef t, CFStringRef b) { if (s != &room || strcmp(c, "initWithTitle:body:")) return 0; title = t; text = b; return s; }
static void activate(id s, SEL c, id n) { if (s == &board && n == &room && !strcmp(c, "activateAlertItem:") && !freed) shown++; }
static void *ask(id o, const char *n) { if (!o) { printf("nobody was asked for %s\n", n); exit(1); } return !strcmp(n, "sharedInstance") ? (void *)shared_instance : !strcmp(n, "initWithTitle:body:") ? (void *)init_words : (void *)activate; }
#define TAPS_ASK(t, o, n) ((t)ask(o, n))
static Class objc_lookUpClass(const char *n) { return !strcmp(n, "SBDismissOnlyAlertItem") && without != 1 ? &plain : !strcmp(n, "SBAlertItemsController") && without != 2 ? &all : Nil; }
static SEL sel_registerName(const char *n) { return n; }
static Method class_getInstanceMethod(Class c, SEL s) { return (c == &plain && !strcmp(s, "initWithTitle:body:") && without != 3) || (c == &all && !strcmp(s, "activateAlertItem:") && without != 4) ? &room : 0; }
static Method class_getClassMethod(Class c, SEL s) { return c == &all && !strcmp(s, "sharedInstance") && without != 5 ? &room : 0; }
static id class_createInstance(Class c, size_t n) { made++; return c == &plain && n == 0 && without != 6 ? &room : 0; }
static CFArrayRef CFLocaleCopyPreferredLanguages(void) { return language ? &language : 0; }
static long CFArrayGetCount(CFArrayRef a) { (void)a; return *language != 0; }
static const void *CFArrayGetValueAtIndex(CFArrayRef a, long i) { return i == 0 ? *(const char *const *)a : 0; }
static bool CFStringHasPrefix(CFStringRef s, CFStringRef p) { return !strncmp(s, p, strlen(p)); }
static void CFRelease(CFTypeRef o) { freed += o == &room; }
static int log_handle;
#define os_log(h, ...) ((void)(h), logged++)
static const char *prog = "SpringBoard"; static const char *test_progname(void) { return prog; }
#define getprogname test_progname
static int boot_number(const char *a, const char *n, int d) { return a && !strcmp(n, "b2l_weak_notice") ? 0 : d; }
static void pthread_setname_np(const char *n) { (void)n; }
static void *(*thread_main)(void *);
static int pthread_create(pthread_t *t, void *a, void *(*f)(void *), void *c) { *t = 1; (void)a; (void)c; threads++; thread_main = f; return 0; }
static void pthread_detach(pthread_t t) { (void)t; }
static dispatch_queue_t dispatch_get_main_queue(void) { return &room; }
static int queued; static void dispatch_async_f(dispatch_queue_t q, void *c, void (*f)(void *)) { if (q == &room && !c) { queued++; f(0); } }
/* the kernel: a signal in between, twice weak, then no such name */
static int sysctlbyname(const char *n, void *o, size_t *os, void *v, size_t s) { if (strcmp(n, "kern.b2l_weak_cell") || !o || *os != 4 || v || s) { waits = 99; }
 freed = 0; switch (waits++) { case 0: errno = EINTR; return -1; case 1: case 2: *(int *)o = 2; return 0; default: errno = ENOENT; return -1; } }
#include "b2l-weak-cell.h"
int main(void)
{
	prog = "Preferences"; weak_install(0); NEED(threads == 0);
	prog = "SpringBoard"; weak_install("b2l_weak_notice=0"); NEED(threads == 0);
	weak_install(0); NEED(threads == 1 && shown == 0);
	thread_main(0); NEED(waits == 4 && queued == 2 && shown == 2 && logged == 1 && freed == 0);
	NEED(!strcmp(title, "Prestazioni ridotte") && strstr(text, "caricabatterie"));
	weak_show(0); NEED(shown == 3 && freed == 1); freed = 0;
	language = "en-US"; weak_show(0); NEED(shown == 4 && !strcmp(title, "Performance Reduced") && strstr(text, "charger")); freed = 0;
	language = ""; weak_show(0); NEED(shown == 5 && !strcmp(title, "Performance Reduced")); freed = 0;
	language = 0; weak_show(0); NEED(shown == 6); freed = 0;
	for (without = 1; without <= 6; without++) { made = 0; weak_show(0); NEED(shown == 6 && (without == 6 || made == 0)); }
	NEED(freed == 0);
	printf("ok\n");
	return 0;
}
"""


def run(source, name, text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / name).write_text(text, encoding="utf-8")
        (d / "t.c").write_text(source, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unused-parameter", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, errors="replace", timeout=20)


BROKEN = [
    (WHEN, "b2l_weak_notice.h", RULE, [("|| dark ||", "||"), ("n->told || ", ""), ("n->holds = level >= 2;", "n->holds = level >= 1;"),
        ("n->told = n->told && n->holds;", ""), ("(n->told_at != 0 && now_us - n->told_at < B2L_WEAK_NOTICE_EVERY_US)", "false"), ("now_us != 0 ? now_us : 1", "now_us")]),
    (WHAT, "b2l-weak-cell.h", SHOW, [('strcmp(getprogname(), "SpringBoard") == 0 && ', ""), ("class_getClassMethod(all, shared) == NULL", "false"),
        ("class_getInstanceMethod(plain, words) == NULL || ", ""), ("room == NULL ? NULL : ", ""), ("\t\tCFRelease((CFTypeRef)notice);\n", ""),
        ("errno == EINTR", "false"), ("CFArrayGetCount(languages) > 0", "CFArrayGetCount(languages) == 0")]),
]
seen = 0
for source, name, text, ways in BROKEN:
    r = run(source, name, text)
    assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
    for old, new in ways:
        assert text.count(old) == 1, old
        assert run(source, name, text.replace(old, new)).returncode != 0, f"not noticed: {old!r}"
        seen += 1
# who may wait, and that the wait ends when the display comes on and at a reading
part = TALK[TALK.index("\nsysctl_weak_cell SYSCTL"):TALK.index("SYSCTL_PROC(_kern, OID_AUTO, b2l_weak_cell")]
assert part.index("!from_springboard()") < part.index("req->oldlen < sizeof(level)") < part.index("lck_mtx_lock(") < part.index("PCATCH") < part.index("lck_mtx_unlock(") < part.index("SYSCTL_OUT(")
assert TALK.count("wakeup(&weak);") == 2 and "b2l_weak_notice_due(&weak, home.dark, now_us())" in part
assert LIBRARY.index('#include "b2l-low-power.h"\n') < LIBRARY.index('#include "b2l-weak-cell.h"\n') and LIBRARY.count("\t\tweak_install(args);\n") == 1
battery = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LBattery.cpp").read_text(encoding="utf-8")
assert battery.count("\t\t\tb2l_home_screen_weak(weak);\n") == 1 and "if (weak == 2 || before == 2) {" in battery
print(f"test_weak_notice: once, with the display on, half an hour apart; {seen} broken variants noticed: PASS")
