#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""What a process has its memory for, by tag (osfmk/arm64/b2l_task_memory.h): added up by name, the greatest first."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
header = (ROOT / 'xnu-overlay/osfmk/arm64/b2l_task_memory.h').read_text(encoding='utf-8')

TEST = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define B2L_TASK_MEMORY_TEST
#include "b2l_task_memory.h"

static struct b2l_memory m;
int
main(void)
{
	char line[320], tight[24];

	b2l_memory_line(&m, 64, line, sizeof(line));
	assert(line[0] == 0);
	/* malloc's sizes are one; what is compressed counts, and is said; a tag nobody named goes by its number */
	m.pages[2] = 64 * 100; m.pages[3] = 64 * 50; m.out[7] = 64 * 20;
	m.pages[100] = 64 * 40; m.pages[243] = 64 * 60;
	b2l_memory_line(&m, 64, line, sizeof(line));
	assert(strcmp(line, " malloc 170 MB (20 compressed), tag 243 60 MB, GPU 40 MB") == 0);
	/* more than there is room for: the eight greatest, in order */
	memset(&m, 0, sizeof(m));
	for (unsigned t = 200; t < 220; t++) {
		m.pages[t] = 64 * (t * 7 % 23 + 1);
	}
	unsigned order[B2L_MEMORY_SHOW];
	assert(b2l_memory_order(&m, order) == B2L_MEMORY_SHOW);
	for (unsigned i = 1; i < B2L_MEMORY_SHOW; i++) {
		assert(m.pages[order[i - 1]] >= m.pages[order[i]]);
	}
	for (unsigned t = 200; t < 220; t++) {
		int in = 0;
		for (unsigned i = 0; i < B2L_MEMORY_SHOW; i++) in |= order[i] == t;
		assert(in || m.pages[t] <= m.pages[order[B2L_MEMORY_SHOW - 1]]);
	}
	/* a short line ends where it ends */
	memset(tight, 'x', sizeof(tight));
	b2l_memory_line(&m, 64, tight, 20);
	assert(strlen(tight) < 20 && tight[20] == 'x');
	puts("whose memory: ok");
	return 0;
}
'''

with tempfile.TemporaryDirectory() as folder:
    source = Path(folder, 'test.c')
    source.write_text(TEST)
    Path(folder, 'b2l_task_memory.h').write_text(header, encoding='utf-8')
    program = str(Path(folder, 'test'))
    subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', f'-I{folder}', str(source), '-o', program], check=True)
    subprocess.run([program], check=True)

patch = (ROOT / 'patches/0111-b2l-whose-memory.patch').read_text(encoding='utf-8')
assert 'b2l_task_memory(task, procname, pid);' in patch
