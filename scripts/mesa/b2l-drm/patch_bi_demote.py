#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: a discarded pixel is discarded.

Metal's discard_fragment() is NIR's demote (air_intrinsics.c, discard_op, says why): the pixel is dropped, and its lane goes
on for the neighbours' derivatives. Panfrost's Bifrost compiler has code for terminate alone, the word GL's frontend uses, and
let demote pass without one: every pixel an effect throws away was drawn (said since boot 154 by patch_bi_unhandled.py).

The hardware's DISCARD is a demote: a discarded lane goes on until a clause has its terminate_discarded_threads bit, which
bi_analyze_helper_terminate sets after the last instruction that needs the neighbours. So both words get the same code.

Usage: patch_bi_demote.py bifrost_compile.c   (src/panfrost/compiler)
"""
import sys

MARK = 'S10 port: demote too'
CASES = (
    ('''   case nir_intrinsic_terminate_if:
      bi_discard_b32(b, bi_src_index(&instr->src[0]));
''', '   case nir_intrinsic_demote_if: /* ' + MARK + ' (scripts/mesa/b2l-drm/patch_bi_demote.py) */\n'),
    ('''   case nir_intrinsic_terminate:
      bi_discard_f32(b, bi_zero(), bi_zero(), BI_CMPF_EQ);
''', '   case nir_intrinsic_demote:\n'),
)


def patch(text, name='bifrost_compile.c'):
    if MARK in text:
        return text
    for old, new in CASES:
        if text.count(old) != 1:
            sys.exit(f'{name}: expected code not found once:\n{old}')
        text = text.replace(old, new + old)
    for other in ('nir_intrinsic_demote:', 'nir_intrinsic_demote_if:'):
        if text.count(other) != 1:
            sys.exit(f'{name}: {other} has code of its own')
    return text


def main():
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    done = patch(text, path.replace('\\', '/').rsplit('/', 1)[-1])
    if done != text:
        open(path, 'w', encoding='utf-8', newline='').write(done)
    print('panfrost: demote discards the pixel, as terminate does')


if __name__ == '__main__':
    main()
