#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 179: where each of a kernel's threadgroup buffers begins (exec_dispatch in scripts/mesa/b2l-target/b2l_mtl.c).

Their lengths come with the dispatch, so the shader reads from the runtime where the second and the later ones are. The runtime's
own lines are run here on lengths made at random: no buffer on another's bytes nor on the shader's static arrays, each at a multiple
of 16, all of them within what the dispatch asks for; and the variants in which one of those fails are noticed. Around them, as
text: what is bound there is forgotten before and after, since bytes at one address count as unchanged.
"""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
mtl = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
run = mtl[mtl.index('\nexec_dispatch('):]
start = run.index('\tunsigned shared = 0;\n')
LINES = run[start:run.index('\n\t}\n', start) + 4]
PROGRAM = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define B2L_MTL_MAX_BUFFERS 31
static uint32_t align(uint32_t v, uint32_t to) { return (v + to - 1) & ~(to - 1); }
struct air_shader_info { unsigned threadgroup_arg_base; };
struct device { uint32_t threadgroup_places[B2L_MTL_MAX_BUFFERS]; };
struct state { uint32_t threadgroup[B2L_MTL_MAX_BUFFERS]; };
static unsigned places(struct device *dev, const struct state *st, const struct air_shader_info *info)
{
LINES	return shared;
}
int main(void)
{
	uint32_t seed = 5;
	for (unsigned k = 0; k < 20000; k++) {
		struct device dev; struct state st; struct air_shader_info info;
		memset(&dev, 0xff, sizeof dev); memset(&st, 0, sizeof st);
		for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
			seed = seed * 1664525u + 1013904223u;
			st.threadgroup[i] = (seed >> 9) % 4 == 0 ? (seed >> 11) % 500 : 0;
		}
		seed = seed * 1664525u + 1013904223u;
		info.threadgroup_arg_base = 16 * ((seed >> 9) % 40);
		const uint32_t all = info.threadgroup_arg_base + places(&dev, &st, &info);
		for (unsigned i = 0; i < B2L_MTL_MAX_BUFFERS; i++) {
			const uint32_t at = dev.threadgroup_places[i], end = at + st.threadgroup[i];
			if (at % 16 != 0 || at < info.threadgroup_arg_base || end > all) { return 1; }
			for (unsigned j = 0; j < i; j++) {
				if (st.threadgroup[i] != 0 && at < dev.threadgroup_places[j] + st.threadgroup[j]) { return 2; }
			}
		}
	}
	return 0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    source, binary = pathlib.Path(tmp, 't.c'), pathlib.Path(tmp, 't')

    def passes(lines):
        source.write_text(PROGRAM.replace('LINES', lines), encoding='utf-8')
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-fsanitize=address,undefined', str(source), '-o', str(binary)],
                       check=True)
        return subprocess.run([str(binary)], capture_output=True).returncode == 0

    assert passes(LINES)
    for good, bad in (('info->threadgroup_arg_base + shared', 'shared + 0 * info->threadgroup_arg_base'),
                      ('align(st->threadgroup[i], 16)', 'st->threadgroup[i]'),
                      ('shared += align(st->threadgroup[i], 16);', 'shared = align(st->threadgroup[i], 16);')):
        assert LINES.count(good) == 1, good
        assert not passes(LINES.replace(good, bad)), f'not noticed: {bad}'
body = run[start:run.index('\n}\n')]
forget = 'dev->bound.cbuf[B2L_MTL_COMPUTE][i].set &= bk->ubo_slot[i] != info->threadgroup_places - 1;'
assert body.count(forget) == 2 and body.index(forget) < body.index('bind_stage(dev, st, PIPE_SHADER_COMPUTE') < body.rindex(forget)
assert '*own = kept;' in body and 'grid.variable_shared_mem = shared;' in body
print('test_threadgroup_places: ok')
