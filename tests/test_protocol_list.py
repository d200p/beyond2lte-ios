#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The protocols our Metal classes declare (round 177): as many as there are, each once, and none declared that is not listed: from the
list comes what a method that is not made answers, and without it the message ends the process. And the "not implemented" lines: each
selector once, and none at all when their list is full."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")


def cut(a, b):
    i = m.index(a)
    return m[i:m.index(b, i)]


code = cut("static Protocol **gProtocols;", "typedef id (*send0_t)") + cut("static void\nremember_protocol(", "/* Every protocol of this process whose name") + \
    cut("#define SEEN_MAX", "static void\nobject_forward(")
SRC = r"""
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
typedef struct { int declared; } Protocol; typedef void *Class; typedef const void *SEL;
typedef struct { int x; } pthread_mutex_t;
#define PTHREAD_MUTEX_INITIALIZER { 0 }
#define pthread_mutex_lock(l) ((void)(l))
#define pthread_mutex_unlock(l) ((void)(l))
static bool poor;
static void *some(void *p, size_t n) { return poor ? NULL : realloc(p, n); }
#define realloc some
static void class_addProtocol(Class c, Protocol *p) { (void)c; p->declared++; }
CODE
int main(void)
{
	static Protocol all[300]; int cls;
	for (int round = 0; round < 2; round++) for (int i = 0; i < 300; i++) remember_protocol(&cls, &all[i]);
	remember_protocol(&cls, NULL);
	assert(gProtocolCount == 300);
	for (int i = 0; i < 300; i++) assert(gProtocols[i] == &all[i] && all[i].declared == 2);
	static Protocol more[400]; poor = true;
	for (int i = 0; i < 400; i++) remember_protocol(&cls, &more[i]);
	for (int i = 0; i < 400; i++) { bool listed = false; for (unsigned k = 0; k < gProtocolCount; k++) listed |= gProtocols[k] == &more[i]; assert(listed == (more[i].declared != 0)); }
	assert(gProtocolCount > 300 && gProtocolCount < 700);
	static char names[600]; unsigned said = 0;
	for (int round = 0; round < 3; round++) for (int i = 0; i < 600; i++) said += first_time(&names[i]);
	assert(said == SEEN_MAX);
	return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "t.c").write_text(SRC.replace("CODE", text), encoding="utf-8", newline="\n")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                        str(Path(d) / "t.c"), "-o", str(Path(d) / "t")], check=True)
        return subprocess.run([str(Path(d) / "t")], capture_output=True, text=True, timeout=60)


r = run(code)
assert r.returncode == 0, (r.stdout or "") + (r.stderr or "")
broken = [
    ("		if (more == NULL) {\n			return;\n		}\n", "		if (more == NULL) {\n			class_addProtocol(cls, protocol);\n			return;\n		}\n"),
    ("listed = gProtocols[i] == protocol;", "listed = false;"),
    ("bool first = seen_count < SEEN_MAX;", "bool first = true; if (seen_count == SEEN_MAX) seen_count--;"),
]
for old, new in broken:
    assert code.count(old) == 1, old
    assert run(code.replace(old, new)).returncode != 0, "not noticed: " + old
print("300 protocols, each listed once and declared; %d variants broken on purpose noticed: PASS" % len(broken))
