#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: Panfrost answers a texture's number of mip levels.

iOS 27's QuartzCore asks it (variable_blur_frag_lpf and _lph,
air.get_num_mip_levels_texture_2d, nir_texop_query_levels); iOS 26's never did.
Nothing in Panfrost lowers that query, since the GL extension for it is not
offered on Bifrost, and bifrost_compile.c ends in unreachable(): undefined
behaviour in a release build, in backboardd.

Round 177: the number of a multisampled texture's samples (a kernel that resolves
one asks for it) had the same end. Such a texture has one level, so the same word
says the samples of one that has more than one.

The texture's size already arrives as a system value whose fourth word is
never used (three dimensions, or two and the layers): the view's levels go
there, and the query reads them.

Usage: patch_pan_query_levels.py pan_nir_lower_sysvals.c pan_cmdstream.c
(both in src/gallium/drivers/panfrost)
"""
import sys

MARK = 'S10 port: the number of mip levels'

LOWER = (
    ('      if (tex->op != nir_texop_txs)\n'
     '         return false;\n'
     '\n'
     '      /* XXX: This is broken for dynamic indexing */\n'
     '      sysval = PAN_SYSVAL(TEXTURE_SIZE,\n'
     '                          PAN_TXS_SYSVAL_ID(tex->texture_index,\n'
     '                                            nir_tex_instr_dest_size(tex) -\n'
     '                                               (tex->is_array ? 1 : 0),\n'
     '                                            tex->is_array));\n',
     '      if (tex->op == nir_texop_query_levels || tex->op == nir_texop_texture_samples) {\n'
     '         /* ' + MARK + ', the fourth word of the 2D size */\n'
     '         sysval = PAN_SYSVAL(TEXTURE_SIZE,\n'
     '                             PAN_TXS_SYSVAL_ID(tex->texture_index, 2, false));\n'
     '         offset = 12;\n'
     '      } else if (tex->op != nir_texop_txs) {\n'
     '         return false;\n'
     '      } else {\n'
     '      /* XXX: This is broken for dynamic indexing */\n'
     '      sysval = PAN_SYSVAL(TEXTURE_SIZE,\n'
     '                          PAN_TXS_SYSVAL_ID(tex->texture_index,\n'
     '                                            nir_tex_instr_dest_size(tex) -\n'
     '                                               (tex->is_array ? 1 : 0),\n'
     '                                            tex->is_array));\n'
     '      }\n'),
)
UPLOAD = (
    ('   uniform->i[0] = u_minify(tex->texture->width0, tex->u.tex.first_level);\n',
     '   /* ' + MARK + ' (pan_nir_lower_sysvals.c) */\n'
     '   uniform->i[3] = tex->texture->nr_samples > 1 ? tex->texture->nr_samples\n'
     '                                                : tex->u.tex.last_level - tex->u.tex.first_level + 1;\n'
     '   uniform->i[0] = u_minify(tex->texture->width0, tex->u.tex.first_level);\n'),
)


def patch(text, edits, name):
    if MARK in text:
        return text
    for old, new in edits:
        if text.count(old) != 1:
            sys.exit(f'{name}: expected code not found:\n{old}')
        text = text.replace(old, new)
    return text


def main():
    for path, edits in zip(sys.argv[1:3], (LOWER, UPLOAD), strict=True):
        text = open(path, encoding='utf-8', newline='').read()
        done = patch(text, edits, path.replace('\\', '/').rsplit('/', 1)[-1])
        if done != text:
            open(path, 'w', encoding='utf-8', newline='').write(done)
    print('panfrost: nir_texop_query_levels answered from the texture size system value')


if __name__ == '__main__':
    main()
