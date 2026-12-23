#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 142: a texture of two samples, which iOS's wallpapers ask for, is one of four for this GPU.

What the device says it can do (userspace/b2l-metal.c) and what a texture becomes (scripts/mesa/b2l-target/b2l_mtl.c)
must agree: every count said yes to is one Panfrost draws with, and the texture still says the count it was asked for.
"""
import os
from pathlib import Path
import re
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
metal = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')
mtl = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
start = metal.index('static bool\ndevice_supports_samples(')
says = metal[start:metal.index('\n}\n', start) + 3]
becomes = re.findall(r'\tt->nr_samples = (.*);\n', mtl)
assert len(becomes) == 1 and mtl.count('t->nr_storage_samples = t->nr_samples;') == 1
for name in ('supportsSampleCount:', 'supportsTextureSampleCount:'):
    assert re.search(re.escape('"' + name + '"') + r'\)?, \(IMP\)device_supports_samples', metal), name
assert 'TEXTURE_FIELD(texture_sample_count, ONE(s->desc.sample_count))' in metal
PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
typedef void *id;
typedef void *SEL;
struct desc { unsigned sample_count; };
SAYS
int
main(void)
{
	for (unsigned n = 0; n <= 32; n++) {
		const struct desc one = { n }, *d = &one;
		const unsigned samples = BECOMES;
		if (n && device_supports_samples(0, 0, n)) {
			assert(samples == 0 || samples == 4);
			assert(n == 1 ? samples == 0 : samples >= n);
		}
	}
	assert(device_supports_samples(0, 0, 2) && !device_supports_samples(0, 0, 3) && !device_supports_samples(0, 0, 8));
	puts("two samples are four: passed");
	return 0;
}
'''.replace('SAYS', says).replace('BECOMES', becomes[0])
with tempfile.TemporaryDirectory() as folder:
    source, binary = Path(folder, 'samples.c'), Path(folder, 'samples')
    source.write_text(PROGRAM)
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=gnu11', '-Wall', '-Wextra', '-Werror', str(source), '-o', str(binary)],
                   check=True)
    subprocess.run([str(binary)], check=True)
