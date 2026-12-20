#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: a shader's sampler count is not its texture count.

Boot 129: every job of the widgets' renderer failed on its first draw with
0x5a ("address out of range"), no MMU fault, in the fragment job.

Panfrost writes one number into the draw's state for both counts, the highest
texture the shader uses. OpenGL has combined samplers: sampler n goes with
texture n and the two counts are the same. Metal has not. RenderBox's
uber_fragment reads four textures (0 to 3) through sixteen samplers, fourteen
of them written into the shader (constexpr), numbered up to 15; the state said
4 and the first fragment that used sampler 4 or above was out of range. It was
the only pipeline of the whole boot with a sampler above its textures, and the
only one with that fault.

nir_shader::info has a set for each, textures_used and samplers_used; Panfrost
read only the first. Now the sampler count is the higher of the two.
air_to_nir.c fills samplers_used from the function's sampler arguments;
Mesa's OpenGL frontend numbers samplers as textures, so nothing changes there.

Usage: patch_pan_sampler_count.py src/panfrost/lib/pan_shader.c
"""
import sys

MARK = 'S10 port: samplers are counted on their own'
OLD = ('   info->sampler_count = info->texture_count =\n'
       '      BITSET_LAST_BIT(s->info.textures_used);\n')
NEW = ('   /* ' + MARK + ': see\n'
       '    * scripts/mesa/b2l-drm/patch_pan_sampler_count.py. */\n'
       '   info->texture_count = BITSET_LAST_BIT(s->info.textures_used);\n'
       '   info->sampler_count =\n'
       '      MAX2(info->texture_count, BITSET_LAST_BIT(s->info.samplers_used));\n')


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
        print('%s: the sampler count covers the samplers used' % path)
