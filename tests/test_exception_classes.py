#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""patches/0008: the first exception of each class is traced, and the others write nothing.

The block runs on every system call and page fault; an atomic OR of a bit that is already there made every CPU take the
same cache line for itself each time. The patch's own lines are compiled here, with the atomics counted.
"""
import os, pathlib, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
patch = (root / 'patches/0008-b2l-userspace-progress-trace.patch').read_text(encoding='utf-8')
start = patch.index('+		static uint64_t seen_classes;')
block = '\n'.join(l[1:] for l in patch[start:patch.index('+#endif', start)].split('\n'))
body = r'''
#include <assert.h>
#include <stdint.h>
static unsigned writes, traces;
#define relaxed 0
#define os_atomic_load(p, m) (*(p))
static uint64_t or_orig(uint64_t *p, uint64_t v) { uint64_t was = *p; writes++; *p = was | v; return was; }
#define os_atomic_or_orig(p, v, m) or_orig(p, v)
#define b2l_early_trace(...) (traces++)
static void enter(unsigned class)
{
	{
@BLOCK@
}
int main(void)
{
    for (int n = 0; n < 1000; n++) { enter(0x15); enter(0x24); }
    assert(traces == 2);        /* one of each */
    assert(writes == 2);        /* and nothing written after them */
    enter(63); enter(63);
    assert(traces == 3 && writes == 3);
    return 0;
}
'''.replace('@BLOCK@', block)
with tempfile.TemporaryDirectory(prefix='b2l-ec-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body)
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    subprocess.run([*cc.split(), '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(p / 't.c'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('the first exception of each class, and no write after it PASS')
