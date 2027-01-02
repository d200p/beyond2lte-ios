#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 182 (boot 200): who hears that this GPU is of Apple's second family (userspace/b2l-metal.c, device_supports_family as it is).

Metal Performance Shaders and VectorKit do, as it means no more to them than what the Mali does; everyone else hears what Metal's own
class says. dyld is asked once for each caller. Then the file broken in each way that matters."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
TEXT = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')
first = TEXT.index('static bool\napple2_is_enough_for(const void *caller)')
CODE = TEXT[first:TEXT.index('\n}\n', TEXT.index('\ndevice_supports_family(id self, SEL _cmd, long family)')) + 3]
SRC = r"""
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
typedef struct thing *id; typedef const char *SEL; typedef struct cls *Class; struct objc_super { id receiver; Class super_class; };
#define Nil ((Class)0)
typedef struct { const char *dli_fname; } Dl_info;
static int asked, told_lines; static const char *image; static const void *caller_now;
static int test_dladdr(const void *p, Dl_info *i) { NEED(p == caller_now); asked++; i->dli_fname = image; return image != 0; }
#define dladdr test_dladdr
static Class test_class(const char *n) { NEED(!strcmp(n, "B2LMetalDevice")); return (Class)8; } static Class test_up(Class c) { NEED(c == (Class)8); return (Class)16; }
#define objc_getClass test_class
#define class_getSuperclass test_up
static bool metals_own(struct objc_super *u, SEL s, long f) { (void)s; NEED(u->super_class == (Class)16); return f == 1001 || f == 3001; }
static void *test_send = (void *)metals_own;
#define objc_msgSendSuper test_send
static void trace(const char *f, long v) { (void)f; (void)v; told_lines++; }
#define __builtin_return_address(n) caller_now
#include "code.h"
static bool ask(const void *who, const char *from, long family) { caller_now = who; image = from; return device_supports_family((id)4, "supportsFamily:", family); }
int main(void)
{
	static const char kit[] = "/System/Library/PrivateFrameworks/VectorKit.framework/VectorKit", mps[] = "/System/Library/Frameworks/MetalPerformanceShaders.framework/Frameworks/MPSCore.framework/MPSCore",
	    ca[] = "/System/Library/Frameworks/QuartzCore.framework/QuartzCore";

	NEED(ask((void *)100, kit, 1001) && !ask((void *)101, kit, 1003) && !ask((void *)102, kit, 1005) && asked == 0);        /* the lowest is so for all, those above for nobody */
	NEED(ask((void *)103, kit, 1002) && asked == 1); for (int i = 0; i < 9; i++) NEED(ask((void *)103, kit, 1002)); NEED(asked == 1);
	NEED(ask((void *)104, mps, 1002) && asked == 2); NEED(!ask((void *)105, ca, 1002) && asked == 3); for (int i = 0; i < 9; i++) NEED(!ask((void *)105, ca, 1002) && ask((void *)104, mps, 1002)); NEED(asked == 3);
	NEED(!ask((void *)106, 0, 1002) && !ask((void *)107, mps, 1004) && told_lines == 8);
	puts("who hears of the second family: ok"); return 0;
}
"""


def run(code):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'code.h').write_text(code, encoding='utf-8')
        (d / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)


r = run(CODE)
assert r.returncode == 0, r.stdout + r.stderr
print(r.stdout.strip())
for old, new in [
    (' || strstr(info.dli_fname, "/VectorKit") != NULL', ''),
    ('strstr(info.dli_fname, "MetalPerformanceShaders") != NULL || ', ''),
    ('!yes && family == 1002', '!yes'),
    ('\t\tone = caller;\n', ''),
    ('\t\tother = caller;\n', ''),
    ('told < 8', 'true'),
]:
    assert CODE.count(old) == 1, (CODE.count(old), old)
    assert run(CODE.replace(old, new)).returncode != 0, 'not noticed: ' + old
print('broken in each way that matters: noticed')
