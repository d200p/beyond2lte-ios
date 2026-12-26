#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Who used the processors and who wrote the most (osfmk/arm64/b2l_persistent_log.c, b2l_top_put()).

The greatest few of a made-up list of tasks, in whatever order they come, beside the same list sorted.
"""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'xnu-overlay/osfmk/arm64/b2l_persistent_log.c').read_text(encoding='utf-8')
start = source.index('struct b2l_top_task {')
put = source[start:source.index('\n}\n', start) + 3]
TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct proc { char name[32]; };
typedef struct task { struct proc *p; } *task_t;
static struct task kernel, *kernel_task = &kernel;
static void *get_bsdtask_info(task_t t) { return t->p; }
static char *proc_name_address(struct proc *p) { return p->name; }
static void copy_name(char *to, const char *from, size_t most) { size_t i = 0; for (; i + 1 < most && from[i]; i++) to[i] = from[i]; to[i] = 0; }
#undef strlcpy                 /* (a macro of the Macs' own) */
#define strlcpy copy_name
''' + put + r'''
int main(void)
{
	static struct proc p[40]; static struct task t[40]; unsigned seed = 7;
	for (int i = 0; i < 40; i++) { for (int k = 0; k < 30; k++) p[i].name[k] = (char)('a' + (i + k) % 26); t[i].p = &p[i]; }
	t[13].p = NULL;                 /* one that is going */
	for (unsigned round = 0; round < 500; round++) for (unsigned most = 1; most <= 8; most++) {
		struct b2l_top_task top[9]; uint64_t d[40], left[40]; unsigned shown = 0, n = round % 41;
		memset(top, 0x5a, sizeof(top));
		for (unsigned i = 0; i < n; i++) { seed = seed * 1103515245u + 12345u; d[i] = left[i] = seed >> 16 & (round & 1 ? 7 : 1023); }
		for (unsigned i = 0; i < n; i++) shown = b2l_top_put(top, shown, most, i == 5 ? kernel_task : &t[i], (int)i, d[i]);
		for (unsigned i = 0; i < most; i++) {
			uint64_t best = 0; for (unsigned k = 0; k < n; k++) best = left[k] > best ? left[k] : best;
			if (best == 0) { assert(shown == i); break; }
			assert(i < shown && top[i].delta == best && d[top[i].pid] == best && left[top[i].pid] == best); left[top[i].pid] = 0;
			const char *name = top[i].pid == 5 ? "kernel_task" : t[top[i].pid].p ? p[top[i].pid].name : "?";
			assert(strncmp(top[i].name, name, 19) == 0 && strlen(top[i].name) <= 19);
		}
		assert(shown <= most); for (unsigned i = 0; i < sizeof(top[0]); i++) assert(((unsigned char *)&top[most])[i] == 0x5a);
	}
	puts("the greatest few of the tasks: PASS");
	return 0;
}
'''
if __name__ == '__main__':
    assert source.count('b2l_top_put(') == 3 and 'b2l_top_put(writers, writing, B2L_WRITERS_SHOW, task, pid, wrote_now >> 20)' in source
    with tempfile.TemporaryDirectory() as tmp:
        c, exe = Path(tmp) / 't.c', Path(tmp) / 't'
        c.write_text(TEST)
        subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', str(c), '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
