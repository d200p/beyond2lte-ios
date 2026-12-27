#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 166: what a pass draws into and does not keep is not written to memory (b2l_mtl.c, exec_discard): not an IOSurface,
not the memory of a buffer, and not a texture that another place of the same pass keeps."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
MTL = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
START = MTL.index('static unsigned targets_dropped;')
PART = MTL[START:MTL.index('static void\nexec_pass_end(', START)]
assert MTL.count('{\n\texec_discard(dev, pass);') == 1
SRC = r'''
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define B2L_MTL_MAX_COLORS 8
struct pipe_resource { int n; };
struct pipe_context { void (*invalidate_resource)(struct pipe_context *, struct pipe_resource *); };
struct b2l_mtl_device { struct pipe_context *pipe; };
struct b2l_mtl_texture { struct pipe_resource *res; void *surface, *linear_buffer; };
struct b2l_mtl_attachment { struct b2l_mtl_texture *texture; uint32_t store; };
struct b2l_mtl_pass_desc { struct b2l_mtl_attachment color[B2L_MTL_MAX_COLORS], depth, stencil; };
static bool switched_off(const char *what) { return strcmp(what, "b2l_gpu_drop=0") != 0; }
@PART@
static struct pipe_resource *dropped[16], res[5]; static unsigned n;
static void invalidate(struct pipe_context *c, struct pipe_resource *r) { (void)c; dropped[n++] = r; }
static struct pipe_context pipe = { invalidate }; static struct b2l_mtl_device dev = { &pipe };
#define MUST(x) do { if (!(x)) { printf("line %d: %s\\n", __LINE__, #x); return 1; } } while (0)
#define DRAWN(want) do { n = 0; exec_discard(&dev, &p); MUST(n == (want)); } while (0)
int main(void)
{
	struct b2l_mtl_texture tex[5]; struct b2l_mtl_pass_desc p; int one = 1;
	memset(tex, 0, sizeof(tex)); memset(&p, 0, sizeof(p));
	for (int i = 0; i < 5; i++) tex[i].res = &res[i];
	p.color[0] = (struct b2l_mtl_attachment){ &tex[0], 1 }; p.color[1] = (struct b2l_mtl_attachment){ &tex[1], 0 };
	p.color[2] = (struct b2l_mtl_attachment){ &tex[2], 2 }; p.color[3] = (struct b2l_mtl_attachment){ &tex[3], 4 };
	p.depth = (struct b2l_mtl_attachment){ &tex[4], 0 }; p.stencil = (struct b2l_mtl_attachment){ &tex[4], 0 };
	DRAWN(2); MUST(dropped[0] == &res[1] && dropped[1] == &res[4] && targets_dropped == 2);
	p.stencil.store = 1; DRAWN(1); MUST(dropped[0] == &res[1]);     /* depth and stencil are one texture: kept for the one */
	p.depth.texture = NULL; p.stencil.store = 0; DRAWN(2); MUST(dropped[1] == &res[4]);
	p.stencil.texture = NULL; tex[1].surface = &one; DRAWN(0);      /* another process may look at it */
	tex[1].surface = NULL; tex[1].linear_buffer = &one; DRAWN(0);
	tex[1].linear_buffer = NULL; DRAWN(1);
	struct b2l_mtl_texture view = tex[1]; p.color[4] = (struct b2l_mtl_attachment){ &view, 1 }; DRAWN(0);
	puts("PASS: only what nobody keeps is not written");
	return 0;
}
'''


def run(part, name):
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / 't.c'
        c.write_text(SRC.replace('@PART@', part), encoding='utf-8')
        subprocess.run(['clang', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', str(c), '-o', str(Path(d) / 't')], check=True)
        r = subprocess.run([str(Path(d) / 't')], capture_output=True, text=True)
        assert (r.returncode == 0) == (name is None), (name, r.stdout, r.stderr)
        if name is None:
            print(r.stdout.strip())


run(PART, None)
for old, new in (('all[i]->store != 0', 'all[i]->store == 1'), ('all[i]->texture->surface != NULL', 'false'), ('all[i]->texture->linear_buffer != NULL', 'false'),
                 ('i <= B2L_MTL_MAX_COLORS && !off', 'i < B2L_MTL_MAX_COLORS && !off'), ('{ &pass->depth, &pass->stencil }', '{ &pass->depth, &pass->depth }'),
                 ('all[i]->texture->res == res', 'all[i]->texture->res != res')):
    assert PART.count(old) == 1, (PART.count(old), old)
    run(PART.replace(old, new), old)
print('PASS: and six broken ones are told')
