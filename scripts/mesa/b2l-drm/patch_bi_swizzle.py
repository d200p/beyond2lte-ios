#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port, round 177: small numbers taken from the half, or the byte, that was asked for.

A Bifrost instruction on halves or bytes can take its operands from other places of the register than it writes, but not all can,
and not all combinations. bi_lower_swizzle() puts an instruction of its own before those that cannot, from a list written by hand;
the packer after it only asserts, which a release build leaves out. Three things were wrong, found with the assertions in on all the
shaders at hand (Core Animation's general one and VFX's among them):

- an operand of an instruction on bytes, or on words, whose place is said in halves was moved by SWZ.v4i8, which has no word for
  that: the bits of the instruction next to it were written over;
- IADD.v2s16 and ISUB.v2s16 can swap the halves of the first operand only if the second is not one half for both;
- ISUB, IADD, IMUL and ICMP.s of bytes, and the shift that keeps the sign, were not in the list: a place they have no field for was
  forgotten without a word (the shift of the upper half gave the lower one's), or did the same to the bits as above.

And CLPER, which reads another thread's register, was handed what is in no register, a constant or the thread's own number, when a
sum over the threads begins with one: the copies are followed to where they come from, and this one instruction cannot go there
(QuartzCore's compute_apl_fast, sixteen times). It gets the copy.

What none of this touches comes out as before, to the bit.

Usage: patch_bi_swizzle.py bi_lower_swizzle.c bi_opt_copy_prop.c   (src/panfrost/compiler)
"""
import sys

MARK = 'S10 port, round 177'
CASES = (
    ('''      if (src == 0 && ins->src[src].swizzle != BI_SWIZZLE_H10)
         break;
      else
         return;
''', '''      /* ''' + MARK + ''' (scripts/mesa/b2l-drm/patch_bi_swizzle.py): the halves swapped only beside an operand taken as it is or swapped */
      if (src == 0 && (ins->src[src].swizzle != BI_SWIZZLE_H10 ||
                       (ins->src[1].swizzle != BI_SWIZZLE_H01 &&
                        ins->src[1].swizzle != BI_SWIZZLE_H10)))
         break;
      else
         return;

   case BI_OPCODE_IADD_V4S8:
   case BI_OPCODE_IADD_V4U8:
   case BI_OPCODE_ISUB_V4S8:
   case BI_OPCODE_ISUB_V4U8:
   case BI_OPCODE_IMUL_V4I8:
      if (src == 1 && bi_swizzle_replicates_8(ins->src[src].swizzle))
         return;
      break;
   case BI_OPCODE_ARSHIFT_V2I16:
'''),
    ('''   case BI_OPCODE_ICMP_V4U8:
''', '''   case BI_OPCODE_ICMP_V4U8:
   case BI_OPCODE_ICMP_V4S8:
'''),
    ('''   case BI_OPCODE_LSHIFT_AND_V4I8:
''', '''   case BI_OPCODE_ARSHIFT_V4I8:
   case BI_OPCODE_LSHIFT_AND_V4I8:
'''),
    ('''   bool is_8 = (bi_opcode_props[ins->op].size == BI_SIZE_8) ||
               (bi_opcode_props[ins->op].size == BI_SIZE_32 &&
                ins->src[src].swizzle >= BI_SWIZZLE_B0000);
''', '''   /* the word it is said in, not the instruction it is for */
   bool is_8 = ins->src[src].swizzle >= BI_SWIZZLE_B0000;
'''),
    ('''   bi_foreach_instr_global_safe(ctx, ins) {
      bi_foreach_src(ins, s) {
         if (bi_is_null(ins->src[s]))
            continue;
''', '''   bi_foreach_instr_global_safe(ctx, ins) {
      /* another thread's register is read, so there must be one */
      if ((ins->op == BI_OPCODE_CLPER_I32 || ins->op == BI_OPCODE_CLPER_OLD_I32) &&
          (ins->src[0].type == BI_INDEX_CONSTANT || ins->src[0].type == BI_INDEX_FAU)) {
         bi_builder b = bi_init_builder(ctx, bi_before_instr(ins));
         bi_index kept = ins->src[0];
         const enum bi_swizzle swizzle = kept.swizzle;
         kept.swizzle = BI_SWIZZLE_H01;
         ins->src[0] = bi_mov_i32(&b, kept);
         ins->src[0].swizzle = swizzle;
      }

      bi_foreach_src(ins, s) {
         if (bi_is_null(ins->src[s]))
            continue;
'''),
)
COPIES = (
    ('''         if (!bi_is_null(repl))
            bi_replace_src(ins, s, repl);
''', '''         /* ''' + MARK + ''' (scripts/mesa/b2l-drm/patch_bi_swizzle.py): of another thread, which has it in a register only */
         if (s == 0 && !bi_is_ssa(repl) &&
             (ins->op == BI_OPCODE_CLPER_I32 || ins->op == BI_OPCODE_CLPER_OLD_I32))
            continue;

         if (!bi_is_null(repl))
            bi_replace_src(ins, s, repl);
'''),
)


def patch(text, name='bi_lower_swizzle.c', cases=CASES):
    if MARK in text:
        return text
    for old, new in cases:
        if text.count(old) != 1:
            sys.exit(f'{name}: expected code not found once:\n{old}')
        text = text.replace(old, new)
    return text


def main():
    for path, cases in zip(sys.argv[1:3], (CASES, COPIES), strict=True):
        text = open(path, encoding='utf-8', newline='').read()
        done = patch(text, path.replace('\\', '/').rsplit('/', 1)[-1], cases)
        if done != text:
            open(path, 'w', encoding='utf-8', newline='').write(done)
    print('panfrost: small numbers are taken from where they are')


if __name__ == '__main__':
    main()
