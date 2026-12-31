#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: the order of a large shader's instructions (bi_pressure_schedule) in a tenth of the time, the same order.

Round 177, Core Animation's generic fragment shader with groups and framebuffer fetch: 3,650 blocks, 29,900 values. Mesa
clears a table with a place for every value in front of each block (880 MB of zeros), and keeps two sets of all the values for
each block, copied for each way into it, to know what is live at its end. Here the table is cleared of what the block wrote,
and a value is followed from the blocks that read it back to the one that makes it: 74 ms become 9 on a PC.

What is live comes out as Mesa's, so the order and the code do too. (A destination that is none has the number 0, and Mesa
takes it for value 0: so does this.) B2L_RA_OLD=1 is Mesa's way for this and for the registers (patch_bi_ra.py), and
b2l-pass-check compares the code of the two. Like patch_bi_ra.py, not in the disk cache's name.

Usage: patch_bi_order.py bi_pressure_schedule.c   (src/panfrost/compiler)
"""
import sys

MARK = 'S10 port: patch_bi_order.py'
LIVE = '''
/* ''' + MARK + ''' */
extern int b2l_ra_mode; /* patch_bi_ra.py: 1: Mesa's way */

/* What a block has to do with a value: it reads it from before; it makes it, so nothing before it matters; and which values
 * are live at the end of which block. */
enum { B2L_READS = 1, B2L_MAKES = 2, B2L_AT_END = 4 };

struct b2l_say {
   unsigned value, block;
   uint8_t what;
};

struct b2l_says {
   struct b2l_say *one;
   unsigned count, room;
};

struct b2l_live {
   unsigned *at, *value; /* of block b: value[at[b]] to value[at[b + 1]] */
};

static void *
b2l_cleared(size_t count, size_t size)
{
   void *made = calloc(count ? count : 1, size);

   if (made == NULL)
      abort();
   return made;
}

static void
b2l_say(struct b2l_says *s, unsigned value, unsigned block, uint8_t what)
{
   if (s->count == s->room) {
      s->room = s->room ? 2 * s->room : 4096;
      s->one = realloc(s->one, s->room * sizeof(s->one[0]));
      if (s->one == NULL)
         abort();
   }
   s->one[s->count++] = (struct b2l_say){value, block, what};
}

/* bi_compute_liveness_ssa()'s live_out, as lists. */
static struct b2l_live
b2l_live_at_ends(bi_context *ctx)
{
   const unsigned values = ctx->ssa_alloc, blocks = ctx->num_blocks;
   struct b2l_says says = {0}, ends = {0};
   uint8_t *in_block = b2l_cleared(values, 1);
   bi_block **block_of = b2l_cleared(blocks, sizeof(*block_of));

   bi_foreach_block(ctx, block) {
      const unsigned first = says.count;

      block_of[block->index] = block;
      bi_foreach_instr_in_block_rev(block, I) {
         const bool phi = I->op == BI_OPCODE_PHI;

         bi_foreach_dest(I, d) {
            const unsigned v = I->dest[d].value;

            if (!in_block[v])
               b2l_say(&says, v, block->index, 0);
            /* (a phi's is made on the way in: also what the block itself reads of it does not come from before) */
            in_block[v] = (phi ? 0 : in_block[v] & ~B2L_READS) | B2L_MAKES;
         }
         if (phi) {
            bi_foreach_ssa_src(I, s)
               b2l_say(&says, I->src[s].value, (*util_dynarray_element(&block->predecessors, bi_block *, s))->index, B2L_AT_END);
            continue;
         }
         bi_foreach_ssa_src(I, s) {
            const unsigned v = I->src[s].value;

            if (!in_block[v])
               b2l_say(&says, v, block->index, 0);
            in_block[v] |= B2L_READS;
         }
      }
      for (unsigned i = first; i < says.count; ++i) {
         if (!(says.one[i].what & B2L_AT_END)) {
            says.one[i].what = in_block[says.one[i].value];
            in_block[says.one[i].value] = 0;
         }
      }
   }
   free(in_block);

   /* by value */
   unsigned *at = b2l_cleared((size_t)values + 2, sizeof(unsigned)), *which = b2l_cleared(says.count, sizeof(unsigned));

   for (unsigned i = 0; i < says.count; ++i)
      at[says.one[i].value + 2]++;
   for (unsigned v = 0; v < values; ++v)
      at[v + 2] += at[v + 1];
   for (unsigned i = 0; i < says.count; ++i)
      which[at[says.one[i].value + 1]++] = i;

   uint8_t *makes = b2l_cleared(blocks, 1), *at_end = b2l_cleared(blocks, 1);
   unsigned *todo = b2l_cleared(2 * (size_t)blocks + 1, sizeof(unsigned)), *met = b2l_cleared(blocks, sizeof(unsigned));

   for (unsigned v = 0; v < values; ++v) {
      unsigned waiting = 0, count = 0;

      /* todo: the blocks that want it from before */
      for (unsigned k = at[v]; k < at[v + 1]; ++k) {
         const struct b2l_say *s = &says.one[which[k]];

         if (s->what & B2L_MAKES)
            makes[s->block] = 1;
         if (s->what & B2L_READS)
            todo[waiting++] = s->block;
      }
      for (unsigned k = at[v]; k < at[v + 1]; ++k) {
         const struct b2l_say *s = &says.one[which[k]];

         if (!(s->what & B2L_AT_END) || at_end[s->block])
            continue;
         at_end[s->block] = 1;
         met[count++] = s->block;
         if (!makes[s->block])
            todo[waiting++] = s->block;
      }
      while (waiting) {
         bi_block *wants = block_of[todo[--waiting]];

         bi_foreach_predecessor(wants, before) {
            const unsigned p = (*before)->index;

            if (at_end[p])
               continue;
            at_end[p] = 1;
            met[count++] = p;
            if (!makes[p])
               todo[waiting++] = p;
         }
      }
      for (unsigned k = at[v]; k < at[v + 1]; ++k)
         makes[says.one[which[k]].block] = 0;
      while (count) {
         at_end[met[--count]] = 0;
         b2l_say(&ends, v, met[count], B2L_AT_END);
      }
   }
   free(makes);
   free(at_end);
   free(todo);
   free(met);
   free(at);
   free(which);
   free(says.one);
   free(block_of);

   /* by block */
   struct b2l_live live = {
      .at = b2l_cleared((size_t)blocks + 2, sizeof(unsigned)),
      .value = b2l_cleared(ends.count, sizeof(unsigned)),
   };

   for (unsigned i = 0; i < ends.count; ++i)
      live.at[ends.one[i].block + 2]++;
   for (unsigned b = 0; b < blocks; ++b)
      live.at[b + 2] += live.at[b + 1];
   for (unsigned i = 0; i < ends.count; ++i)
      live.value[live.at[ends.one[i].block + 1]++] = ends.one[i].value;
   free(ends.one);
   return live;
}

#ifndef NDEBUG
static void
b2l_live_compare(bi_context *ctx, const struct b2l_live *live)
{
   BITSET_WORD *mine = b2l_cleared(BITSET_WORDS(ctx->ssa_alloc), sizeof(BITSET_WORD));

   bi_compute_liveness_ssa(ctx);
   bi_foreach_block(ctx, block) {
      for (unsigned k = live->at[block->index]; k < live->at[block->index + 1]; ++k)
         BITSET_SET(mine, live->value[k]);
      if (memcmp(mine, block->ssa_live_out, BITSET_WORDS(ctx->ssa_alloc) * sizeof(BITSET_WORD)) != 0) {
         fprintf(stderr, "order: what is live at the end of block %u is not what Mesa finds\\n", block->index);
         abort();
      }
      for (unsigned k = live->at[block->index]; k < live->at[block->index + 1]; ++k)
         BITSET_CLEAR(mine, live->value[k]);
   }
   free(mine);
}
#endif

/* What is live at the end of the block, in s->live. */
static void
b2l_live_set(bi_context *ctx, const bi_block *block, struct sched_ctx *s)
{
   const struct b2l_live *ends = s->ends;

   if (ends == NULL) {
      memcpy(s->live, block->ssa_live_out, BITSET_WORDS(ctx->ssa_alloc) * sizeof(BITSET_WORD));
      return;
   }
   memset(s->live, 0, BITSET_WORDS(ctx->ssa_alloc) * sizeof(BITSET_WORD));
   for (unsigned k = ends->at[block->index]; k < ends->at[block->index + 1]; ++k)
      BITSET_SET(s->live, ends->value[k]);
}

'''
SET = '''   memcpy(s->live, block->ssa_live_out,
          BITSET_WORDS(ctx->ssa_alloc) * sizeof(BITSET_WORD));
'''
CASES = (
    ('   /* Live set */\n   BITSET_WORD *live;\n};\n',
     '   /* Live set */\n   BITSET_WORD *live;\n\n   const struct b2l_live *ends; /* ' + MARK + ': what is live at the ends of the blocks */\n};\n'),
    ('static void\nadd_dep(struct sched_node *a, struct sched_node *b)\n',
     LIVE.lstrip('\n') + 'static void\nadd_dep(struct sched_node *a, struct sched_node *b)\n'),
    ('create_dag(bi_context *ctx, bi_block *block, void *memctx)\n',
     'create_dag(bi_context *ctx, bi_block *block, void *memctx, struct sched_node **last_write)\n'),
    ('   struct sched_node **last_write =\n      calloc(ctx->ssa_alloc, sizeof(struct sched_node *));\n', ''),
    ('   free(last_write);\n\n   return dag;\n',
     '   /* (clear again for the next block) */\n   bi_foreach_instr_in_block(block, I) {\n      bi_foreach_dest(I, d)\n'
     '         last_write[I->dest[d].value] = NULL;\n   }\n\n   return dag;\n'),
    ('   signed orig_max_pressure = 0;\n   unsigned nr_ins = 0;\n\n' + SET,
     '   signed orig_max_pressure = 0;\n   unsigned nr_ins = 0;\n\n   b2l_live_set(ctx, block, s);\n'),
    ('   }\n\n' + SET, '   }\n\n   b2l_live_set(ctx, block, s);\n'),
    ('   bi_compute_liveness_ssa(ctx);\n   void *memctx = ralloc_context(ctx);\n',
     '   struct b2l_live ends = {0};\n   struct sched_node **last_write = b2l_cleared(ctx->ssa_alloc, sizeof(*last_write));\n\n'
     '   if (b2l_ra_mode < 0)\n      b2l_ra_mode = getenv("B2L_RA_OLD") != NULL;\n'
     '   if (b2l_ra_mode == 1)\n      bi_compute_liveness_ssa(ctx);\n   else\n      ends = b2l_live_at_ends(ctx);\n'
     '#ifndef NDEBUG\n   if (b2l_ra_mode == 2)\n      b2l_live_compare(ctx, &ends);\n#endif\n'
     '   void *memctx = ralloc_context(ctx);\n'),
    ('{.dag = create_dag(ctx, block, memctx),\n                               .live = live};\n',
     '{.dag = create_dag(ctx, block, memctx, last_write),\n                               .live = live,\n'
     '                               .ends = ends.at ? &ends : NULL};\n'),
    ('   ralloc_free(memctx);\n}\n', '   ralloc_free(memctx);\n   free(last_write);\n   free(ends.at);\n   free(ends.value);\n}\n'),
)


def patch(text, name='bi_pressure_schedule.c'):
    if MARK in text:
        return text
    for old, new in CASES:
        if text.count(old) != 1:
            sys.exit(f'{name}: expected code not found once ({text.count(old)} times):\n{old}')
        text = text.replace(old, new)
    return text


def main():
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    done = patch(text, path.replace('\\', '/').rsplit('/', 1)[-1])
    if done != text:
        open(path, 'w', encoding='utf-8', newline='').write(done)
    print('panfrost: order: what is live is followed value by value')


if __name__ == '__main__':
    main()
