#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 178: a SpringBoard that fell over as soon as it had started starts again without the island's place, and one that fell twice without all that is ours (userspace/b2l-safe-start.h), and
the kernel's count of the starts (bsd/dev/b2l_home_screen.c, sysctl_home_start). Both as they are, one asking the other; broken variants."""
from pathlib import Path
import subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
USER = (ROOT / "userspace/b2l-safe-start.h").read_text(encoding="utf-8")
LIBRARY = (ROOT / "userspace/b2l-kbd.c").read_text(encoding="utf-8")
TALK = (ROOT / "xnu-overlay/bsd/dev/b2l_home_screen.c").read_text(encoding="utf-8")
at = TALK.index("static int home_starts;")
KERNEL = TALK[at:TALK.index("\n}\n", at) + 3]
assert "SYSCTL_PROC(_kern, OID_AUTO, b2l_home_start, CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_ANYBODY | CTLFLAG_LOCKED, 0, 0, sysctl_home_start," in TALK

# before anything of ours, and nothing after it
start = LIBRARY[LIBRARY.index("\nb2l_kbd_start(void)\n"):]
assert start.index("const int without = safe_start(args);\n\n\t\tif (without > 1) {\n\t\t\treturn;\n\t\t}\n") < start.index("gamut_install()") < start.index("rate_install(args)") < start.index("raise_install()")
assert start.count("island_install(args)") == 1 and "if (without == 0) {\n\t\t\tisland_install(args);\n\t\t}\n" in start
# while a library is loaded Foundation is not ready: no preference is touched there (boot 194)
assert "CFPreferences" not in start

PROGRAM = r"""
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define TEST_EPERM 1
#define TEST_EINVAL 22
#undef EPERM
#undef EINVAL
#define EPERM TEST_EPERM
#define EINVAL TEST_EINVAL
static const char *prog = "SpringBoard"; static bool deaf;
/* the kernel */
struct sysctl_req { const int *newptr; int *oldptr; };
#undef USER_ADDR_NULL
#define USER_ADDR_NULL NULL
#define SYSCTL_HANDLER_ARGS (void *oidp, void *arg1, int arg2, struct sysctl_req *req)
#define SYSCTL_IN(req, p, n) ((void)(oidp), (void)(arg1), (void)(arg2), memcpy(p, (req)->newptr, n), 0)
#define SYSCTL_OUT(req, p, n) ((req)->oldptr != NULL ? (memcpy((req)->oldptr, p, n), 0) : 0)
static bool from_springboard(void) { return strcmp(prog, "SpringBoard") == 0; }
@KERNEL@
/* the library */
static const char *test_progname(void) { return prog; }
#define getprogname test_progname
static int lines; static char said[200];
static void console_line(const char *l) { lines++; snprintf(said, sizeof(said), "%s", l); }
static long boot_number(const char *args, const char *name, long otherwise) { const char *p = strstr(args, name); return p != NULL ? p[strlen(name) + 1] - '0' : otherwise; }
static int asked;
static int sysctlbyname(const char *n, void *o, size_t *os, void *v, size_t s)
{
	NEED(!strcmp(n, "kern.b2l_home_start") && (!o || *os == 4) && (!v || s == 4));
	asked++;
	if (deaf) return -1;
	struct sysctl_req r = { v, o };
	return sysctl_home_start(NULL, NULL, 0, &r) == 0 ? 0 : -1;
}
typedef void *dispatch_queue_t; typedef long long dispatch_time_t;
#define DISPATCH_TIME_NOW 0
static dispatch_time_t dispatch_time(long long from, long long by) { return from + by; }
static dispatch_queue_t dispatch_get_main_queue(void) { return &lines; }
static void (*later)(void *); static int laters;
static void dispatch_after_f(dispatch_time_t t, dispatch_queue_t q, void *c, void (*f)(void *)) { NEED(t == 30000000000ll && q == &lines && !c); laters++; later = f; }
#include "b2l-safe-start.h"
static int kernel(int v, bool write) { int o = -1; struct sysctl_req r = { write ? &v : NULL, &o }; const int e = sysctl_home_start(NULL, NULL, 0, &r); return e != 0 ? -e : o; }
int main(void)
{
	/* a start that goes well, and the next one after it: ours is there both times */
	NEED(!safe_start("") && laters == 1 && lines == 0 && kernel(0, false) == 1);
	later(NULL);
	NEED(kernel(0, false) == 0);
	NEED(!safe_start("") && laters == 2 && lines == 0);
	/* that one falls: the next does without the island's place, and says so; that falls too: without all of it, and so on */
	NEED(safe_start("") == 1 && laters == 3 && lines == 1 && strstr(said, "fell 1 times") && strstr(said, "the island's place\n"));
	NEED(safe_start("") == 2 && lines == 2 && strstr(said, "fell 2 times") && strstr(said, "what is ours\n"));
	NEED(safe_start("") == 2 && lines == 3);
	later(NULL);                                    /* it stands: the next has ours again */
	NEED(!safe_start("") && lines == 3);
	/* asked not to look: nothing is counted */
	const int is = kernel(0, false);
	NEED(!safe_start("b2l_sb_safe=0") && kernel(0, false) == is);
	/* a kernel without it, and other programs: as ever */
	deaf = true; const int l = laters; NEED(!safe_start("") && laters == l); deaf = false;
	prog = "Preferences"; asked = 0; NEED(!safe_start("") && asked == 0 && laters == l && kernel(1, true) == -EPERM && kernel(0, true) == -EPERM && kernel(0, false) == is);
	prog = "SpringBoard"; NEED(kernel(2, true) == -EINVAL && kernel(-1, true) == -EINVAL && kernel(0, false) == is);
	for (int i = 0; i < 2000; i++) (void)kernel(1, true);
	NEED(kernel(0, false) == 1000);
	puts("ok");
	return 0;
}
"""


def works(user, kernel):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l-safe-start.h").write_text(user, encoding="utf-8")
        (d / "t.c").write_text(PROGRAM.replace("@KERNEL@", kernel), encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Wno-unknown-pragmas", "-Wno-unused-parameter", "-I", str(d), str(d / "t.c"),
                        "-o", str(d / "t")], check=True)
        r = subprocess.run([str(d / "t")], capture_output=True, text=True, errors="replace", timeout=20)
        return r.returncode == 0 and "ok" in r.stdout, r.stdout


good, text = works(USER, KERNEL)
assert good, text
BROKEN = [
    (0, "before <= 0", "before < 0"), (0, "before <= 0", "before <= 1"), (0, "int before = 0, starts = 1;", "int before = 0, starts = 0;"),
    (0, "int well = 0;", "int well = 1;"), (0, 'strcmp(getprogname(), "SpringBoard") != 0 || ', ""), (0, 'boot_number(args, "b2l_sb_safe", 1) == 0 ||\n', ""),
    (0, "\tdispatch_after_f(", "\tif (0) dispatch_after_f("), (0, "\tconsole_line(line);\n", ""), (0, "return before == 1 ? 1 : 2;", "return 1;"), (0, "return before == 1 ? 1 : 2;", "return 2;"),
    (1, "\tif (!from_springboard()) {\n\t\treturn EPERM;\n\t}\n", ""), (1, "starts != 0 && starts != 1", "starts < 0"), (1, "before < 1000 ?", "true ?"),
    (1, "starts == 0 ? 0 : before < 1000", "before < 1000"),
]
for which, old, new in BROKEN:
    both = [USER, KERNEL]
    assert both[which].count(old) == 1, old
    both[which] = both[which].replace(old, new)
    assert not works(*both)[0], f"not noticed: {old!r}"
print(f"test_safe_start: ours stays out after a SpringBoard that fell as it started; {len(BROKEN)} broken variants noticed: PASS")
