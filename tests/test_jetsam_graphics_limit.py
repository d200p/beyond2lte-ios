#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""patches/0091: what the graphics library adds to a process's memory limit is added wherever the limit is looked at.

The ledger's limit was raised and jetsam's own copy of it was not: a process between the two was "over its limit" for
the high-water killer, and read too little from os_proc_available_memory(). The patch's own lines are compiled here.
"""
import os, pathlib, re, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
patch = (root / 'patches/0091-b2l-memory-and-names.patch').read_text(encoding='utf-8')
files = {m[1]: m[2] for m in re.finditer(r'^\+\+\+ b/(\S+)\n(.*?)(?=^--- a/|\Z)', patch, re.M | re.S)}


def added(name):
    return '\n'.join(l[1:] for l in files.get(name, '').split('\n') if l.startswith('+'))


task, jetsam = added('osfmk/kern/task.c'), added('bsd/kern/kern_memorystatus.c')
flag = re.search(r'#define TF_B2L_GRAPHICS\s+\w+', added('osfmk/kern/task.h'))[0]
functions = task[task.index('#define B2L_GRAPHICS_MB'):task.index('#endif /* ARM64_BOARD_CONFIG_B2L */')]
assert jetsam, 'jetsam compares with a number of its own: the same must be added to it'
macro = jetsam[jetsam.index('extern int b2l_task_graphics_mb'):jetsam.index('#else')]
lines = [l.strip() for l in jetsam.split('\n') if 'MEMLIMIT_MB(p)' in l and '#define' not in l]
assert len(lines) == 3, 'the kill, the second look after a purge, os_proc_available_memory'
kill = [l for l in lines if l.startswith('memlimit_in_bytes')][0]
again = [l for l in lines if l.startswith('uint64_t memlimit_in_bytes')][0]
left = [l for l in lines if l.startswith('memlimit_mb')][0]
body = r'''
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
typedef int64_t ledger_amount_t;
typedef struct { ledger_amount_t limit; } *ledger_t;
typedef struct task { uint32_t t_flags; ledger_t ledger; } *task_t;
typedef struct proc { int32_t p_memstat_memlimit; task_t task; } *proc_t;
static struct { int phys_footprint; } task_ledgers;
#define KERN_SUCCESS 0
#define LEDGER_LIMIT_INFINITY INT64_MAX
#define PHYS_FOOTPRINT_WARNING_LEVEL 80
static void task_lock(task_t t) { (void)t; }
static void task_unlock(task_t t) { (void)t; }
static task_t proc_task(proc_t p) { return p->task; }
static int ledger_get_limit(ledger_t l, int e, ledger_amount_t *v) { (void)e; *v = l->limit; return 0; }
static int ledger_set_limit(ledger_t l, int e, ledger_amount_t v, uint8_t w) { (void)e; (void)w; l->limit = v; return 0; }
@FLAG@
@TASK@
@MACRO@
static uint64_t kill_over(proc_t p) { uint64_t memlimit_in_bytes; @KILL@ return memlimit_in_bytes; }
static uint64_t kill_over_again(proc_t p) { @AGAIN@ return memlimit_in_bytes; }
static uint64_t room(proc_t p) { int32_t memlimit_mb; @LEFT@ return (uint64_t)memlimit_mb << 20; }
int main(void)
{
    struct { ledger_amount_t limit; } l = { (ledger_amount_t)14 << 20 };
    struct task t = { 0, (ledger_t)&l };
    struct proc p = { 14, &t };
    assert(kill_over(&p) == 14u << 20 && kill_over_again(&p) == 14u << 20 && room(&p) == 14u << 20);
    b2l_task_graphics_memory(&t);
    b2l_task_graphics_memory(&t);          /* once, however many times it opens the GPU */
    assert(l.limit == (ledger_amount_t)(14 + B2L_GRAPHICS_MB) << 20);
    assert(kill_over(&p) == (uint64_t)l.limit && kill_over_again(&p) == (uint64_t)l.limit && room(&p) == (uint64_t)l.limit);
    /* none stays none in the ledger */
    l.limit = LEDGER_LIMIT_INFINITY; t.t_flags = 0;
    b2l_task_graphics_memory(&t);
    assert(l.limit == LEDGER_LIMIT_INFINITY);
    /* runningboardd's way of saying none, the largest number of MB, stays what it is: no room for the sum */
    p.p_memstat_memlimit = INT32_MAX;
    assert(kill_over(&p) == (uint64_t)INT32_MAX << 20 && room(&p) == (uint64_t)INT32_MAX << 20);
    return 0;
}
'''
for name, text in (('FLAG', flag), ('TASK', functions), ('MACRO', macro), ('KILL', kill), ('AGAIN', again), ('LEFT', left)):
    body = body.replace('@' + name + '@', text)
with tempfile.TemporaryDirectory(prefix='b2l-limit-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body)
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    subprocess.run([*cc.split(), '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(p / 't.c'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('a limit with the graphics library: the same for the ledger and for jetsam PASS')
