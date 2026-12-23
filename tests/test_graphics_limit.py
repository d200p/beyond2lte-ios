#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the graphics library's room in a memory limit never turns "no limit" into a limit below zero.

The function is taken out of patches/0091 as it is there; the two places that use it are looked for.
"""
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
text = (ROOT / 'patches/0091-b2l-memory-and-names.patch').read_text(encoding='utf-8')
added = '\n'.join(line[1:] for line in text.splitlines() if line.startswith('+') and not line.startswith('+++'))
size = re.search(r'#define B2L_GRAPHICS_MB \d+', added).group(0)
function = re.search(r'static int\nb2l_graphics_limit_mb\(int mb\)\n\{.*?\n\}\n', added, re.S).group(0)
assert 'new_limit_mb = b2l_graphics_limit_mb(new_limit_mb);' in added and 'new_limit_mb +=' not in added
assert '(now >> 20) <= 0x7fffffff - B2L_GRAPHICS_MB' in added

with tempfile.TemporaryDirectory() as folder:
    source, program = Path(folder) / 't.c', Path(folder) / 't'
    source.write_text('''#include <assert.h>
#include <stdio.h>
%s
%s
int main(void)
{
	const int most = 0x7fffffff;
	assert(b2l_graphics_limit_mb(14) == 110 && b2l_graphics_limit_mb(215) == 311 && b2l_graphics_limit_mb(1) == 97);
	assert(b2l_graphics_limit_mb(most - 96) == most && b2l_graphics_limit_mb(most - 95) == most - 95);
	assert(b2l_graphics_limit_mb(most) == most && b2l_graphics_limit_mb(-1) == -1 && b2l_graphics_limit_mb(0) == 0);
	puts("graphics memory limit: passed");
	return 0;
}
''' % (size, function), encoding='utf-8')
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', str(source), '-o', str(program)], check=True)
    subprocess.run([str(program)], check=True)
