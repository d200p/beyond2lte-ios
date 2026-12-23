#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: an operation Panfrost's compiler does not know is said, and reads as 0.

bi_emit_intrinsic's last case writes the operation's name to stderr and stops
in an assertion. A release build has no assertions, and on this phone nobody
sees a service's stderr: the shader went on with a value nothing had made, and
a vector of it ended the process a few instructions later, far from the cause
(boot 153: the Pride wallpaper's extension, load_constant; b2l_const_table.h
has the cure for that one). Now b2l_compiler_says, which b2l_mtl.c sets, is told
the name, and the value is 0 in every part.

Usage: patch_bi_unhandled.py bifrost_compile.c   (src/panfrost/compiler)
"""
import sys

MARK = 'S10 port: an operation this compiler does not know'
OLD = '''   default:
      fprintf(stderr, "Unhandled intrinsic %s\\n",
              nir_intrinsic_infos[instr->intrinsic].name);
      assert(0);
   }
}
'''
NEW = '''   default: {
      /* ''' + MARK + ''' (scripts/mesa/b2l-drm/patch_bi_unhandled.py) */
      if (b2l_compiler_says)
         b2l_compiler_says(nir_intrinsic_infos[instr->intrinsic].name);
      else
         fprintf(stderr, "Unhandled intrinsic %s\\n",
                 nir_intrinsic_infos[instr->intrinsic].name);
      if (!bi_is_null(dst)) {
         bi_index zero[4] = {bi_zero(), bi_zero(), bi_zero(), bi_zero()};
         bi_emit_collect_to(
            b, dst, zero,
            CLAMP(DIV_ROUND_UP(instr->def.num_components * instr->def.bit_size, 32), 1, 4));
      }
      break;
   }
   }
}
'''
HEAD = '''static void
bi_emit_intrinsic(bi_builder *b, nir_intrinsic_instr *instr)
{
'''
DECLARED = '''/* Told the name of an operation bi_emit_intrinsic has no code for. */
void (*b2l_compiler_says)(const char *name);

'''


def patch(text, name='bifrost_compile.c'):
    if MARK in text:
        return text
    for need in (OLD, HEAD):
        if text.count(need) != 1:
            sys.exit(f'{name}: expected code not found once:\n{need}')
    return text.replace(OLD, NEW).replace(HEAD, DECLARED + HEAD)


def main():
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    done = patch(text, path.replace('\\', '/').rsplit('/', 1)[-1])
    if done != text:
        open(path, 'w', encoding='utf-8', newline='').write(done)
    print('panfrost: an operation the compiler does not know is said, and reads as 0')


if __name__ == '__main__':
    main()
