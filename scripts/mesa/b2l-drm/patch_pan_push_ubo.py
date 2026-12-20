#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: Panfrost copies uniform buffer 0 into the draw only for OpenGL.

Boot 127: every widget black, Maps stopped after a few tiles, over a thousand
failed GPU jobs (addresses 0, 8 and 16 read, 0x5a "address out of range").

Panfrost puts the words a shader reads at fixed places of uniform buffer 0
into the draw's push constants, read by the CPU when the draw is made. It may,
because in OpenGL buffer 0 is the default uniform block, which the frontend
always hands over as bytes of its own ("only user buffers use this path", an
assert a release build does not have). With a real buffer there the user
pointer is NULL, and panfrost_emit_const_buf() returns 0 half way: the draw
gets no table of uniform buffers at all, and what was left of the push
constants is whatever the memory held before.

In Metal [[buffer(0)]] is a buffer like any other: RenderBox (the widgets) and
VectorKit (Maps) bind real ones, with offsets. nir_shader::info has a bit that
says which case it is, first_ubo_is_default_ubo, which Panfrost only asserts.
Now it decides: without it buffer 0 is read through the table, as 1, 2, 3...
are. The system values, which are always the driver's own bytes, are pushed as
before. b2l_mtl.c leaves the bit clear, Mesa's OpenGL frontend sets it.

Usage: patch_pan_push_ubo.py src/gallium/drivers/panfrost/pan_shader.c
"""
import sys

MARK = 'S10 port: buffer 0 is pushed only'
OLD = ('   assert(s->info.first_ubo_is_default_ubo);\n'
       '   inputs.pushable_ubos = BITFIELD_BIT(0);\n')
NEW = ('   /* ' + MARK + ' when it is OpenGL\'s default uniform\n'
       '    * block: see scripts/mesa/b2l-drm/patch_pan_push_ubo.py. */\n'
       '   inputs.pushable_ubos =\n'
       '      s->info.first_ubo_is_default_ubo ? BITFIELD_BIT(0) : 0;\n')


def patch(text):
    """The text with the edit made; None when it is there already."""
    if MARK in text:
        return None
    if text.count(OLD) != 1:
        sys.exit('pan_shader.c: not found once:\n' + OLD)
    return text.replace(OLD, NEW)


if __name__ == '__main__':
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    path = sys.argv[1]
    out = patch(open(path, encoding='utf-8', newline='').read())
    if out is None:
        print('%s: already patched' % path)
    else:
        open(path, 'w', encoding='utf-8', newline='').write(out)
        print('%s: buffer 0 pushed only as the default uniform block' % path)
