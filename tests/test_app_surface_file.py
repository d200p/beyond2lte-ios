#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/mesa/b2l-drm/b2l_drm.c, round 172: the file that stands for a picture is made where the program may make one: in
/private/var/tmp, or, for an app the owner installed, in the tmp of its own folder, and the refused place is asked once."""
import pathlib, re, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
source = (root / 'scripts/mesa/b2l-drm/b2l_drm.c').read_text(encoding='utf-8')
at = source.index('static int\nsurface_file(')
code = source[at:source.index('\n}\n', at) + 3]
MAIN = r'''
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#undef errno
#define errno errno_
static int errno_;
static const char *home_is;
static int shared_open, own_open, asked_shared, asked_own;
#define getenv(n) (assert(strcmp(n, "HOME") == 0), home_is)
#define HOME "/private/var/mobile/Containers/Data/Application/11111111-2222-3333-4444-555555555555"
static int mkstemp_(char *path)
{
	const size_t n = strlen(path);
	assert(n > 6 && strcmp(path + n - 6, "XXXXXX") == 0);
	if (strncmp(path, "/private/var/tmp/b2l-surface-", 29) == 0) { asked_shared++; errno = 1; return shared_open ? 5 : -1; }
	assert(strcmp(path, HOME "/tmp/b2l-surface-XXXXXX") == 0);
	asked_own++; errno = 2; return own_open ? 6 : -1;
}
#define mkstemp mkstemp_
CODE
int main(int argc, char **argv)
{
	char path[1024], small[64];
	(void)argc; (void)argv;
	/* one of iOS's own programs: as before, and its home is not looked at */
	shared_open = own_open = 1; home_is = HOME; assert(surface_file(path, sizeof(path)) == 5 && asked_own == 0);
	/* refused, and no folder of its own: the first refusal is what is told */
	shared_open = 0; home_is = NULL; assert(surface_file(path, sizeof(path)) == -1 && errno == 1);
	home_is = "/private/var/mobile"; assert(surface_file(path, sizeof(path)) == -1 && errno == 1 && asked_own == 0);
	home_is = HOME; own_open = 0; assert(surface_file(path, sizeof(path)) == -1 && errno == 1 && asked_own == 1);
	assert(surface_file(small, sizeof(small)) == -1 && asked_own == 1);    /* no room for the name */
	/* an app: its own, and from the second picture on nothing is refused any more */
	own_open = 1; assert(surface_file(path, sizeof(path)) == 6);
	const int before = asked_shared;
	for (int i = 0; i < 1000; i++) assert(surface_file(path, sizeof(path)) == 6);
	assert(asked_shared == before);
	puts("ok"); return 0;
}
'''
BROKEN = {'': (None, None), 'never its own': ('"%s/tmp/b2l-surface-XXXXXX"', '"%s/b2l-surface-XXXXXX"'),
          'asked each time': ('__atomic_store_n(&own, 1, __ATOMIC_RELAXED);', ''), 'the second refusal told': ('errno = why;', '')}
with tempfile.TemporaryDirectory(prefix='b2l-app-picture-') as tmp:
    for name, (old, new) in BROKEN.items():
        assert old is None or code.count(old) == 1, name
        src = pathlib.Path(tmp) / 'picture.c'
        src.write_text(MAIN.replace('CODE\n', code if old is None else code.replace(old, new)), encoding='utf-8')
        exe = pathlib.Path(tmp) / 'picture'
        subprocess.run(['clang', '-std=c11', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-unused', str(src), '-o', str(exe)], check=True)
        done = subprocess.run([str(exe)], capture_output=True, timeout=60)
        assert (done.returncode == 0) == (old is None), name or done
print(f'PASS: a picture for an app that is kept in its folder; {len(BROKEN) - 1} broken ones noticed')
