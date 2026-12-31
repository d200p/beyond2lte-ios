#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The name of what our Metal layer makes of a shader before Mesa compiles it (B2L_LAYER_ID, in the keys of the phone's disk cache).

It was the SHA-1 of every file under scripts/mesa: a line of the log changed, and at the next start each program translated its
shaders again, a tenth to a third of a second for each one on the first screen that uses it (boot 190: 800 ms for the twelve of
the icons' program, and SpringBoard waited 267 ms for a picture at the first wake). Now it is that of what decides the result: the
translator (air/) and the layer's passes (b2l-target/), their code without comments, without the lines they say and without the
blanks between. What compiles afterwards has a name of its own (cache_id in build-panfrost-ios.sh).

Usage: layer_id.py [ROOT OF THE REPOSITORY]"""
import hashlib
from pathlib import Path
import re
import sys

# of b2l-target/, what is not about a shader: the screen, OpenGL ES, tools and checks (and this)
APART = {'b2l_mesa.c', 'b2l_eagl.c', 'b2l_memset.c', 'b2l_mtl_sweep.c', 'b2l_pass_check.c', 'b2l_pass_clock.h', 'gen-gli-dispatch.py',
         'take_passes.py', 'meson.build'}
# of air/, the tool for a computer
TOOL = {'air2nir.c', 'nir_run.h'}
SAYS = re.compile(r'\bb2l_drm_(?:note|detail)\s*\(')
TOKEN = re.compile(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*|\s+|[A-Za-z_0-9]+|.', re.S)


def code(text):
    """TEXT's tokens, one blank between two, comments and what is only said left out."""
    out, depth, saying = [], 0, False
    text = SAYS.sub('b2l_says(', text)
    for t in TOKEN.findall(text):
        if t[0].isspace() or t.startswith(('/*', '//')):
            continue
        if saying:
            depth += (t == '(') - (t == ')')
            saying = depth > 0
            continue
        if t == '(' and out and out[-1] == 'b2l_says':
            depth, saying = 1, True
            continue
        out.append(t)
    return ' '.join(out)


def files(root):
    layer = root / 'scripts/mesa'
    found = [p for p in (layer / 'air').iterdir() if p.suffix in ('.c', '.h', '.build') and p.name not in TOOL]
    found += [p for p in (layer / 'b2l-target').iterdir() if p.suffix in ('.c', '.h') and p.name not in APART]
    return sorted(found, key=lambda p: p.as_posix())


def name(root):
    sha = hashlib.sha1()
    for p in files(root):
        text = code(p.read_text(encoding='utf-8')) if p.suffix in ('.c', '.h') else p.read_text(encoding='utf-8')
        sha.update(('%s\n%s\n' % (p.name, text)).encode())
    return sha.hexdigest()


if __name__ == '__main__':
    print(name(Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parents[2]))
