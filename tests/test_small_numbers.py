#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: halves and bytes taken from where they are (scripts/mesa/b2l-drm/patch_bi_swizzle.py).

The patched function is run on every instruction it names, with every place its operands can be said to be in: afterwards the packer
has bits for what is left (its tables, written here from the instruction set), and every operand still is the number it was. The
stand-in below has the shape of Mesa's function and the passages the patch looks for, nothing more; without the patch, and with one
of its conditions left out, the test must fail. And CLPER keeps its operand in a register, whichever pass runs."""
import importlib.util, pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('p', ROOT / 'scripts/mesa/b2l-drm/patch_bi_swizzle.py')
p = importlib.util.module_from_spec(spec)
spec.loader.exec_module(p)
OPS = ('IADD_V2S16 IADD_V2U16 ISUB_V2S16 ISUB_V2U16 IADD_V4S8 IADD_V4U8 ISUB_V4S8 ISUB_V4U8 IMUL_V4I8 ICMP_V4I8 ICMP_V4U8 ICMP_V4S8 '
       'ARSHIFT_V2I16 LSHIFT_AND_V2I16 ARSHIFT_V4I8 LSHIFT_AND_V4I8 MUX_I32 CLPER_I32 CLPER_OLD_I32').split()
MESA = r"""
static void lower_swizzle(bi_context *ctx, bi_instr *ins, unsigned src)
{
   switch (ins->op) {
   case BI_OPCODE_CLPER_I32:
   case BI_OPCODE_CLPER_OLD_I32:
      if (src == 0)
         break;
      else
         return;
   case BI_OPCODE_MUX_I32:
      break;
   case BI_OPCODE_IADD_V2S16:
   case BI_OPCODE_IADD_V2U16:
   case BI_OPCODE_ISUB_V2S16:
   case BI_OPCODE_ISUB_V2U16:
      if (src == 0 && ins->src[src].swizzle != BI_SWIZZLE_H10)
         break;
      else
         return;
   case BI_OPCODE_LSHIFT_AND_V2I16:
      if (src == 2)
         return;
      else
         break;
   case BI_OPCODE_ICMP_V4I8:
   case BI_OPCODE_ICMP_V4U8:
      break;
   case BI_OPCODE_LSHIFT_AND_V4I8:
      if (src == 2 && bi_swizzle_replicates_8(ins->src[src].swizzle))
         return;
      break;
   default:
      return;
   }
   bi_builder b = bi_init_builder(ctx, bi_before_instr(ins));

   bool is_8 = (bi_opcode_props[ins->op].size == BI_SIZE_8) ||
               (bi_opcode_props[ins->op].size == BI_SIZE_32 &&
                ins->src[src].swizzle >= BI_SWIZZLE_B0000);

   bi_index stripped = ins->src[src];
   bi_index swz = is_8 ? bi_swz_v4i8(&b, stripped) : bi_swz_v2i16(&b, stripped);
   ins->src[src] = swz;
   ins->src[src].swizzle = BI_SWIZZLE_H01;
}

static void bi_lower_swizzle(bi_context *ctx)
{
   bi_foreach_instr_global_safe(ctx, ins) {
      bi_foreach_src(ins, s) {
         if (bi_is_null(ins->src[s]))
            continue;
         if (ins->src[s].swizzle == BI_SWIZZLE_H01)
            continue;

         lower_swizzle(ctx, ins, s);
      }
   }
}
"""
COPY = r"""
static void copies(bi_instr *ins, bi_index repl)
{
   bi_foreach_src(ins, s) {
         if (ins->src[s].type != BI_INDEX_NORMAL)
            continue;
         if (!bi_is_null(repl))
            bi_replace_src(ins, s, repl);
   }
}
"""
HEAD = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
enum bi_swizzle { BI_SWIZZLE_H00, BI_SWIZZLE_H01, BI_SWIZZLE_H10, BI_SWIZZLE_H11, BI_SWIZZLE_B0000, BI_SWIZZLE_B1111, BI_SWIZZLE_B2222, BI_SWIZZLE_B3333 };
enum { BI_INDEX_NULL, BI_INDEX_NORMAL, BI_INDEX_CONSTANT, BI_INDEX_FAU };
enum { BI_SIZE_8, BI_SIZE_16, BI_SIZE_32 };
typedef struct { uint32_t value; enum bi_swizzle swizzle; int type; } bi_index;
typedef struct { int op; bi_index src[3]; } bi_instr;
typedef struct { bi_instr *ins; } bi_context;
typedef int bi_builder;
#define bi_init_builder(ctx, at) 0
#define bi_foreach_instr_global_safe(ctx, i) for (bi_instr *i = (ctx)->ins; i; i = NULL)
#define bi_foreach_src(i, s) for (unsigned s = 0; s < 3; s++)
#define bi_is_null(x) ((x).type == BI_INDEX_NULL)
#define bi_is_ssa(x) ((x).type == BI_INDEX_NORMAL)
static bool wrong;
static uint32_t taken(bi_index x)
{
   static const uint8_t from[8][4] = { {0, 1, 0, 1}, {0, 1, 2, 3}, {2, 3, 0, 1}, {2, 3, 2, 3}, {0, 0, 0, 0}, {1, 1, 1, 1}, {2, 2, 2, 2}, {3, 3, 3, 3} };
   uint32_t v = 0;
   for (unsigned k = 0; k < 4; k++)
      v |= ((x.value >> (8 * from[x.swizzle][k])) & 0xff) << (8 * k);
   return v;
}
static bi_index made(bi_index x) { return (bi_index) { taken(x), BI_SWIZZLE_H01, BI_INDEX_NORMAL }; }
/* what the two have bits for */
static bi_index bi_swz_v4i8(bi_builder *b, bi_index x) { wrong |= x.swizzle < BI_SWIZZLE_B0000; return made(x); }
static bi_index bi_swz_v2i16(bi_builder *b, bi_index x) { wrong |= x.swizzle >= BI_SWIZZLE_B0000; return made(x); }
static bi_index bi_mov_i32(bi_builder *b, bi_index x) { return made(x); }
static void bi_replace_src(bi_instr *i, unsigned s, bi_index x) { x.swizzle = i->src[s].swizzle; i->src[s] = x; }
static bool bi_swizzle_replicates_8(enum bi_swizzle s) { return s >= BI_SWIZZLE_B0000; }
"""
MAIN = r"""
#define ONE(s) ((s) == BI_SWIZZLE_H01)
#define BYTE(s) (ONE(s) || bi_swizzle_replicates_8(s))
#define SWAP(s) (ONE(s) || (s) == BI_SWIZZLE_H10)
/* the tables of the packer */
static bool has_bits(const bi_instr *i)
{
   const enum bi_swizzle a = i->src[0].swizzle, b = i->src[1].swizzle, c = i->src[2].swizzle;
   switch (i->op) {
   case BI_OPCODE_IADD_V2S16: case BI_OPCODE_IADD_V2U16: case BI_OPCODE_ISUB_V2S16: case BI_OPCODE_ISUB_V2U16:
      return (SWAP(a) && SWAP(b)) || (ONE(a) && b <= BI_SWIZZLE_H11);
   case BI_OPCODE_IADD_V4S8: case BI_OPCODE_IADD_V4U8: case BI_OPCODE_ISUB_V4S8: case BI_OPCODE_ISUB_V4U8: case BI_OPCODE_IMUL_V4I8:
      return ONE(a) && BYTE(b);
   case BI_OPCODE_ARSHIFT_V2I16: case BI_OPCODE_LSHIFT_AND_V2I16: case BI_OPCODE_ARSHIFT_V4I8: case BI_OPCODE_LSHIFT_AND_V4I8:
      return ONE(a) && ONE(b) && BYTE(c);
   case BI_OPCODE_CLPER_I32: case BI_OPCODE_CLPER_OLD_I32:
      return ONE(a) && i->src[0].type == BI_INDEX_NORMAL;
   default:
      return ONE(a) && ONE(b) && ONE(c);
   }
}
int main(void)
{
   unsigned tried = 0;
   for (int op = 0; op < OPS; op++)
      for (int k = 0; k < 8 * 8 * 8 * 3; k++) {
         bi_instr i = { op, { { 0x44332211, k % 8, BI_INDEX_NORMAL }, { 0x88776655, k / 8 % 8, BI_INDEX_NORMAL }, { 0x0c0b0a09, k / 64 % 8, BI_INDEX_NORMAL } } };
         const bool halves = bi_opcode_props[op].size == BI_SIZE_16, shift = op == BI_OPCODE_ARSHIFT_V2I16 || op == BI_OPCODE_LSHIFT_AND_V2I16 ||
            op == BI_OPCODE_ARSHIFT_V4I8 || op == BI_OPCODE_LSHIFT_AND_V4I8, clper = op == BI_OPCODE_CLPER_I32 || op == BI_OPCODE_CLPER_OLD_I32;
         /* what the code generator does not ask for: a byte in an operation on halves, but for how far to shift; a half there */
         if ((halves && (k % 8 > 3 || k / 8 % 8 > 3 || (!shift && k / 64 % 8 > 3))) || (shift && k / 64 % 8 < 4 && k / 64 % 8 != 1) || (clper && (k / 8 % 8 != 1 || k / 64 % 8 != 1)))
            continue;
         if (clper)
            i.src[0].type = k / 512 ? k / 512 + 1 : BI_INDEX_NORMAL;
         else if (k / 512)
            continue;
         const uint32_t want[3] = { taken(i.src[0]), taken(i.src[1]), taken(i.src[2]) };
         bi_context c = { &i };
         wrong = false;
         bi_lower_swizzle(&c);
         for (unsigned s = 0; s < 3; s++)
            wrong |= taken(i.src[s]) != want[s];
         if (clper) {      /* a copy of the thread's number, followed to where it comes from */
            const uint32_t v = i.src[0].value;
            copies(&i, (bi_index) { v, BI_SWIZZLE_H01, BI_INDEX_FAU });
         }
         if (wrong || !has_bits(&i)) { printf("operation %d, places %d\n", op, k); return 1; }
         tried++;
      }
   printf("%u operations with their operands\n", tried);
   return 0;
}
"""


def program(lower, copy):
    size = {o: 'BI_SIZE_8' if '8' in o else 'BI_SIZE_16' if '16' in o else 'BI_SIZE_32' for o in OPS}
    return (HEAD + 'enum { ' + ', '.join('BI_OPCODE_' + o for o in OPS) + ', OPS };\nstatic const struct { int size; } bi_opcode_props[] = { ' +
            ', '.join('{ %s }' % size[o] for o in OPS) + ' };\n' + lower + copy + MAIN)


good, copy = p.patch(MESA), p.patch(COPY, 'bi_opt_copy_prop.c', p.COPIES)
assert p.patch(good) == good and p.patch(copy, '', p.COPIES) == copy
swap = '''(ins->src[src].swizzle != BI_SWIZZLE_H10 ||
                       (ins->src[1].swizzle != BI_SWIZZLE_H01 &&
                        ins->src[1].swizzle != BI_SWIZZLE_H10))'''
assert good.count(swap) == 1 and good.count('   case BI_OPCODE_ARSHIFT_V2I16:\n') == 1
with tempfile.TemporaryDirectory() as folder:
    for name, text, ok in (('good', program(good, copy), True), ('1', program(MESA, copy), False), ('2', program(good, COPY), False),
                           ('3', program(good.replace(swap, 'ins->src[src].swizzle != BI_SWIZZLE_H10'), copy), False),
                           ('4', program(good.replace('   case BI_OPCODE_ARSHIFT_V2I16:\n', ''), copy), False),
                           ('5', program(good.replace('bool is_8 = ', 'bool is_8 = bi_opcode_props[ins->op].size == BI_SIZE_8 || '), copy), False)):
        d = pathlib.Path(folder) / name
        d.mkdir()
        (d / 'test.c').write_text(text, newline='\n')
        subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wno-unused', str(d / 'test.c'), '-o', str(d / 'test')], check=True)
        r = subprocess.run([str(d / 'test')], capture_output=True, text=True)
        assert (r.returncode == 0) == ok, (name, r.returncode, r.stdout)
        if ok:
            print(r.stdout, end='')
print('small numbers: taken from where they are, the five broken variants are told: PASS')
