#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: a large shader gets its registers in a fraction of the time, and the same registers.

Boot 156, the first with a new compiler: Core Animation's generic fragment shader (fixed_frag_lph_cpf, 28,500 NIR
instructions) took Panfrost 37 s, and its second variant 24 s. backboardd made them before it answered anybody: the screen
stood still, and four programs that asked it which displays there are gave up after a minute and ended (callservicesd, chronod,
contextstored, replicatord). A shader with a quarter of the instructions takes half a second: the cost grows with the square.

Two reasons, both in bi_ra.c, neither in what it decides:

  - for every instruction all the program's values are looked at to find the few that are live just then. Now those are kept
    in a list;
  - when a value finds no register it is moved to memory and everything is worked out again, for each such value. Now what
    was found is kept, the value is taken out of it, and only the blocks in which the move put instructions are gone through
    again. Moving a value cannot make two others meet that did not, nor part two that did: what is found stays true.

And a value's register is found by gathering the places that are taken in one look at its neighbours, not in one look for each
register tried: the first free one is the same.

So the code that comes out is Mesa's to the bit, and what the phone has compiled stays good (build-panfrost-ios.sh leaves this
script out of the disk cache's name). `b2l-pass-check registers` compiles shaders both ways, compares what is known after every
value moved and then the code. B2L_RA_OLD=1 is Mesa's way.

Usage: patch_bi_ra.py bi_ra.c   (src/panfrost/compiler)
"""
import sys

MARK = 'S10 port: patch_bi_ra.py'

STATE = '''
/* ---- ''' + MARK + ''' ---- */

int b2l_ra_mode = -1;                   /* 0: what this script says; 1: Mesa's way; 2: both, compared after every round */
struct b2l_ra_count {
   unsigned nodes, spilled;
} b2l_ra_last;                          /* of the last shader: values, and how many went to memory */

struct b2l_ra {
   struct lcra_state *l;                /* what is known, less the values that went to memory */
   uint64_t *half, *full;               /* the registers a node may have: of half the file, of all of it */
   unsigned known;                      /* how many nodes the blocks' live_in and live_out tell of */
   uint8_t *live;                       /* what is live, by node */
   unsigned *list, *place, count;       /* the nodes that are, and where in the list a node is, plus one */
};

/* The registers that node i's neighbours have, or would take a part of: bit r, node i cannot start at r. */
static uint64_t
b2l_lcra_taken(const struct lcra_state *l, unsigned i)
{
   const nodearray *row = &l->linear[i];
   uint64_t taken = 0;

   if (nodearray_is_sparse(row)) {
      nodearray_sparse_foreach(row, elem) {
         const unsigned at = l->solutions[nodearray_sparse_key(elem)];
         const uint64_t constraint = nodearray_sparse_value(elem);

         if (at != ~0)
            taken |= at >= 7 ? constraint << (at - 7) : constraint >> (7 - at);
      }
      return taken;
   }

   for (unsigned j = 0; j < l->node_count; j += 4) {
      uint64_t four;

      memcpy(&four, row->dense + j, sizeof(four));     /* (its length is a multiple of 16) */
      if (four == 0)
         continue;
      for (unsigned k = j; k < MIN2(j + 4, l->node_count); ++k) {
         const unsigned at = l->solutions[k];
         const uint64_t constraint = row->dense[k];

         if (at != ~0)
            taken |= at >= 7 ? constraint << (at - 7) : constraint >> (7 - at);
      }
   }
   return taken;
}

/* lcra_solve(), a node's registers in one look */
static bool
b2l_lcra_solve(struct lcra_state *l)
{
   for (unsigned step = 0; step < l->node_count; ++step) {
      if (l->solutions[step] != ~0 || l->affinity[step] == 0)
         continue;

      const uint64_t left = l->affinity[step] & ~b2l_lcra_taken(l, step);

      if (left == 0) {
         l->spill_node = step;
         return false;
      }
      l->solutions[step] = ffsll(left) - 1;
   }
   return true;
}

/* What bi_allocate_registers() starts from: the constraints there are, nobody with a register. */
static struct lcra_state *
b2l_ra_start(struct b2l_ra *r, bool full_regs)
{
   r->l->affinity = full_regs ? r->full : r->half;
   memset(r->l->solutions, ~0, sizeof(r->l->solutions[0]) * r->l->node_count);
   return r->l;
}
/* ---- */

'''

ROUNDS = '''
/* ---- ''' + MARK + ''', second part ---- */

static void
b2l_live_note(struct b2l_ra *r, unsigned node)
{
   if ((r->live[node] != 0) == (r->place[node] != 0))
      return;
   if (r->live[node]) {
      r->list[r->count] = node;
      r->place[node] = ++r->count;
   } else {
      const unsigned last = r->list[--r->count];

      r->list[r->place[node] - 1] = last;
      r->place[last] = r->place[node];
      r->place[node] = 0;
   }
}

/* bi_mark_interference(), with a list of what is live; the registers allowed, for both sizes of the file */
static void
b2l_ra_mark(bi_context *ctx, struct b2l_ra *r, bi_block *block)
{
   struct lcra_state *l = r->l;
   const bool aligned_sr = ctx->arch >= 9;
   uint64_t preload_live = block->reg_live_out;

   for (unsigned i = 0; i < r->known; ++i) {
      if (block->live_out[i]) {
         r->live[i] = block->live_out[i];
         b2l_live_note(r, i);
      }
   }

   bi_foreach_instr_in_block_rev(block, ins) {
      bi_foreach_dest(ins, d) {
         const unsigned node = ins->dest[d].value, mask = bi_writemask(ins, d);
         const unsigned count = bi_count_write_registers(ins, d), offset = ins->dest[d].offset;
         const uint64_t pairs = aligned_sr && (count >= 2 || offset) ? EVEN_BITS_MASK : ~0ull;

         r->half[node] &= (bi_make_affinity(preload_live, count, true) >> offset) & pairs;
         r->full[node] &= (bi_make_affinity(preload_live, count, false) >> offset) & pairs;

         for (unsigned n = 0; n < r->count; ++n) {
            const unsigned i = r->list[n];
            uint8_t with = r->live[i];

            /* A move's source is the same value as its destination: they may share. */
            if (ins->op == BI_OPCODE_MOV_I32 && bi_is_ssa(ins->src[0]) && i == ins->src[0].value)
               with &= ~BITFIELD_BIT(ins->src[0].offset);
            if (with)
               lcra_add_node_interference(l, node, mask, i, with);
         }
         if (d == 1)
            lcra_add_node_interference(l, node, mask, ins->dest[0].value, bi_writemask(ins, 0));
      }

      if (aligned_sr) {
         bi_foreach_ssa_src(ins, s) {
            if (bi_count_read_registers(ins, s) >= 2) {
               r->half[ins->src[s].value] &= EVEN_BITS_MASK;
               r->full[ins->src[s].value] &= EVEN_BITS_MASK;
            }
         }
      }

      if (!ctx->inputs->is_blend && ins->op == BI_OPCODE_BLEND) {
         /* Blend shaders might clobber r0-r15, r48. */
         const uint64_t clobber = BITFIELD64_MASK(16) | BITFIELD64_BIT(48);

         for (unsigned n = 0; n < r->count; ++n) {
            r->half[r->list[n]] &= ~clobber;
            r->full[r->list[n]] &= ~clobber;
         }
      }

      preload_live = bi_postra_liveness_ins(preload_live, ins);
      bi_liveness_ins_update_ra(r->live, ins);
      bi_foreach_dest(ins, d)
         b2l_live_note(r, ins->dest[d].value);
      bi_foreach_ssa_src(ins, s)
         b2l_live_note(r, ins->src[s].value);
   }

   block->reg_live_in = preload_live;
   while (r->count) {
      const unsigned node = r->list[--r->count];

      r->live[node] = 0;
      r->place[node] = 0;
   }
}

static void *
b2l_more(void *old, size_t had, size_t want)
{
   char *more = realloc(old, want);

   if (more == NULL)
      abort();
   memset(more + had, 0, want - had);
   return more;
}

/* Room for `nodes` nodes and those of the next rounds. */
static void
b2l_ra_room(struct b2l_ra *r, unsigned nodes)
{
   struct lcra_state *l = r->l;
   const unsigned had = l->space, want = ALIGN_POT(nodes + nodes / 4 + 1024, 16);

   if (nodes <= had)
      return;
   l->linear = b2l_more(l->linear, had * sizeof(l->linear[0]), want * sizeof(l->linear[0]));
   l->solutions = b2l_more(l->solutions, had * sizeof(l->solutions[0]), want * sizeof(l->solutions[0]));
   r->half = b2l_more(r->half, had * sizeof(r->half[0]), want * sizeof(r->half[0]));
   r->full = b2l_more(r->full, had * sizeof(r->full[0]), want * sizeof(r->full[0]));
   r->live = b2l_more(r->live, had, want);
   r->list = b2l_more(r->list, had * sizeof(r->list[0]), want * sizeof(r->list[0]));
   r->place = b2l_more(r->place, had * sizeof(r->place[0]), want * sizeof(r->place[0]));
   for (unsigned i = 0; i < had; ++i) {
      nodearray *row = &l->linear[i];

      if (!nodearray_is_sparse(row)) {
         row->dense = b2l_more(row->dense, had * sizeof(nodearray_value), want * sizeof(nodearray_value));
         row->size = want;
      }
   }
   l->space = want;
}

static void
b2l_ra_end(struct b2l_ra *r)
{
   if (r->l != NULL) {
      r->l->affinity = NULL;
      lcra_free(r->l);
   }
   free(r->half);
   free(r->full);
   free(r->live);
   free(r->list);
   free(r->place);
   memset(r, 0, sizeof(*r));
}

/* What a node may have before anything is known of it (bi_allocate_registers()'s). */
static void
b2l_ra_allowed(bi_context *ctx, struct b2l_ra *r, unsigned node)
{
   uint64_t some = ~0ull;

   if (bifrost_debug & BIFROST_DBG_SPILL && !ctx->inputs->is_blend)
      some = BITFIELD64_MASK(48) << 8;
   r->half[node] = some & (ctx->inputs->is_blend ? BITFIELD64_MASK(16) : BITFIELD64_MASK(16) | (BITFIELD64_MASK(16) << 48));
   r->full[node] = some & (ctx->inputs->is_blend ? BITFIELD64_MASK(16) : BITFIELD64_MASK(64));
}

/* Everything, from nothing. */
static void
b2l_ra_begin(bi_context *ctx, struct b2l_ra *r)
{
   b2l_ra_end(r);
   r->l = lcra_alloc_equations(0);
   free(r->l->affinity);
   r->l->affinity = NULL;
   b2l_ra_room(r, ctx->ssa_alloc);
   r->l->node_count = r->known = ctx->ssa_alloc;

   bi_foreach_instr_global(ctx, ins) {
      bi_foreach_dest(ins, d)
         b2l_ra_allowed(ctx, r, ins->dest[d].value);
   }
   bi_compute_liveness_ra(ctx);
   bi_postra_liveness(ctx);
   bi_foreach_block_rev(ctx, block)
      b2l_ra_mark(ctx, r, block);
}

/* Node j met `spilled`, which is out of the program now. */
static void
b2l_ra_part(struct lcra_state *l, unsigned j, unsigned spilled)
{
   nodearray *other = &l->linear[j];
   nodearray_sparse *there;

   if (!nodearray_is_sparse(other)) {
      other->dense[spilled] = 0;
      return;
   }
   nodearray_sparse_search(other, spilled, &there);
   if (nodearray_sparse_key(there) == spilled)
      *there = nodearray_encode(spilled, 0);
}

/* `spilled` meets nobody. A neighbour that went before it has left a zero here and has an empty row, which cannot be
 * searched: it is passed over. */
static void
b2l_ra_forget(struct lcra_state *l, unsigned spilled)
{
   nodearray *row = &l->linear[spilled];

   if (nodearray_is_sparse(row)) {
      nodearray_sparse_foreach(row, elem) {
         if (nodearray_sparse_value(elem))
            b2l_ra_part(l, nodearray_sparse_key(elem), spilled);
      }
   } else {
      for (unsigned j = 0; j < l->node_count; ++j) {
         if (row->dense[j])
            b2l_ra_part(l, j, spilled);
      }
   }
   nodearray_reset(row);
}

/*
 * `spilled` went to memory. What replaced it are new nodes, each written and read next to one instruction, so between blocks
 * nothing else changed; they are in blocks that are gone through again, as are those with a tied instruction, which
 * bi_coalesce_tied() gives its moves once more each time.
 */
static void
b2l_ra_spilled(bi_context *ctx, struct b2l_ra *r, unsigned spilled)
{
   struct lcra_state *l = r->l;
   const unsigned first = l->node_count;

   bi_foreach_instr_global(ctx, ins) {
      bool named = false;

      /* (a destination that is none has a number too, which may be a node's: then nothing is taken for granted) */
      bi_foreach_dest(ins, d)
         named |= ins->dest[d].value == spilled;
      bi_foreach_ssa_src(ins, s)
         named |= ins->src[s].value == spilled;
      if (named || spilled >= r->known) {
         b2l_ra_begin(ctx, r);
         return;
      }
   }

   b2l_ra_forget(l, spilled);
   r->half[spilled] = r->full[spilled] = 0;

   b2l_ra_room(r, ctx->ssa_alloc);
   l->node_count = ctx->ssa_alloc;
   bi_foreach_instr_global(ctx, ins) {
      bi_foreach_dest(ins, d) {
         if (ins->dest[d].value >= first)
            b2l_ra_allowed(ctx, r, ins->dest[d].value);
      }
   }

   bi_foreach_block_rev(ctx, block) {
      bool changed = false;

      block->live_in[spilled] = 0;
      block->live_out[spilled] = 0;
      bi_foreach_instr_in_block(block, ins) {
         bi_foreach_dest(ins, d)
            changed |= ins->dest[d].value >= first;
         bi_foreach_ssa_src(ins, s)
            changed |= ins->src[s].value >= first;
         if (changed || bi_is_tied(ins)) {
            changed = true;
            break;
         }
      }
      if (changed)
         b2l_ra_mark(ctx, r, block);
   }
}

#ifndef NDEBUG
/* The next neighbour of a row from place *at on, as its number and constraint; ~0: there is none. */
static uint64_t
b2l_row_next(const nodearray *row, unsigned *at)
{
   while (*at < row->size) {
      const unsigned i = (*at)++;
      const uint64_t elem = nodearray_is_sparse(row) ? row->sparse[i] : nodearray_encode(i, row->dense[i]);

      if (nodearray_sparse_value(&elem))
         return elem;
   }
   return ~0ull;
}

/* The same round Mesa's way: everything known and everything decided must be equal. */
static void
b2l_ra_compare(bi_context *ctx, struct b2l_ra *r, bool success, bool full_regs)
{
   const unsigned nodes = ctx->ssa_alloc;
   uint8_t *mine = calloc(ctx->num_blocks + 1, 2 * (size_t)nodes);
   unsigned b = 0;
   bool theirs = false;

   bi_foreach_block(ctx, block) {
      memcpy(mine + 2 * (size_t)b * nodes, block->live_in, r->known);
      memcpy(mine + (2 * (size_t)b + 1) * nodes, block->live_out, r->known);
      b++;
   }

   struct lcra_state *l = bi_allocate_registers(ctx, &theirs, full_regs, NULL);
   const char *wrong = NULL;
   unsigned at = 0;

   b = 0;
   bi_foreach_block(ctx, block) {
      if (memcmp(mine + 2 * (size_t)b * nodes, block->live_in, nodes) ||
          memcmp(mine + (2 * (size_t)b + 1) * nodes, block->live_out, nodes)) {
         wrong = "what is live between blocks";
         at = b;
      }
      b++;
   }
   free(mine);
   if (l->node_count != r->l->node_count)
      wrong = "how many nodes";
   for (unsigned i = 0; i < nodes && !wrong; ++i) {
      unsigned here = 0, there = 0;
      uint64_t v;

      at = i;
      if (l->affinity[i] != r->l->affinity[i])
         wrong = "the registers allowed";
      do {
         v = b2l_row_next(&l->linear[i], &there);
         if (v != b2l_row_next(&r->l->linear[i], &here))
            wrong = "who meets whom";
      } while (v != ~0ull && !wrong);
   }
   if (theirs != success)
      wrong = "whether there are registers enough";
   else if (!wrong && !success && l->spill_node != r->l->spill_node)
      wrong = "who has none";
   for (unsigned i = 0; success && i < nodes && !wrong; ++i) {
      at = i;
      if (l->solutions[i] != r->l->solutions[i])
         wrong = "the registers";
   }
   if (wrong) {
      fprintf(stderr, "registers: %s, at %u of %u, after %u spilled\\n", wrong, at, nodes, b2l_ra_last.spilled);
      abort();
   }
   lcra_free(l);
}
#endif

/* bi_register_allocate()'s rounds. False: not in 2000 of them (or Mesa's way is wanted). */
static bool
b2l_ra_rounds(bi_context *ctx, struct b2l_ra *r, unsigned *spill_count)
{
   if (b2l_ra_mode < 0)
      b2l_ra_mode = getenv("B2L_RA_OLD") != NULL;
   b2l_ra_last.nodes = ctx->ssa_alloc;
   b2l_ra_last.spilled = 0;
   if (b2l_ra_mode == 1)
      return false;

   b2l_ra_begin(ctx, r);
   /* half the registers first: twice the threads (from the G71's successors on); then all of them, and memory */
   for (unsigned round = ctx->arch >= 7 ? 0 : 1; round <= 2000; ++round) {
      const bool full_regs = round != 0;
      bool success = false;

      bi_allocate_registers(ctx, &success, full_regs, r);
#ifndef NDEBUG
      if (b2l_ra_mode == 2)
         b2l_ra_compare(ctx, r, success, full_regs);
#endif
      if (success) {
         ctx->info.work_reg_count = full_regs ? 64 : 32;
         return true;
      }
      if (!full_regs)
         continue;

      const signed spill_node = bi_choose_spill_node(ctx, r->l);

      if (spill_node == -1)
         unreachable("Failed to choose spill node\\n");
      if (ctx->inputs->is_blend)
         unreachable("Blend shaders may not spill");
      if (ctx->arch >= 9)
         *spill_count = ALIGN_POT(*spill_count, 16);
      *spill_count += bi_spill_register(ctx, bi_get_index(spill_node), *spill_count);
      bi_coalesce_tied(ctx);
      b2l_ra_last.spilled++;
      b2l_ra_spilled(ctx, r, spill_node);
   }
   return false;
}
/* ---- */

'''

CASES = (
    ('   unsigned node_count;\n   uint64_t *affinity;\n',
     '   unsigned node_count;\n   unsigned space; /* ' + MARK + ': how many there is room for */\n   uint64_t *affinity;\n'),
    ('   l->node_count = node_count;\n', '   l->node_count = node_count;\n   l->space = node_count;\n'),
    ('   nodearray_orr(&l->linear[j], i, constraint_fw, 256, l->node_count);\n'
     '   nodearray_orr(&l->linear[i], j, constraint_bw, 256, l->node_count);\n',
     '   nodearray_orr(&l->linear[j], i, constraint_fw, 256, l->space);\n'
     '   nodearray_orr(&l->linear[i], j, constraint_bw, 256, l->space);\n'),
    ('static struct lcra_state *\nbi_allocate_registers(bi_context *ctx, bool *success, bool full_regs)\n{\n'
     '   struct lcra_state *l = lcra_alloc_equations(ctx->ssa_alloc);\n',
     STATE.lstrip('\n') +
     'static struct lcra_state *\nbi_allocate_registers(bi_context *ctx, bool *success, bool full_regs,\n'
     '                      struct b2l_ra *kept)\n{\n'
     '   struct lcra_state *l = kept ? b2l_ra_start(kept, full_regs)\n'
     '                               : lcra_alloc_equations(ctx->ssa_alloc);\n'),
    ('      bi_foreach_dest(ins, d)\n         l->affinity[ins->dest[d].value] = default_affinity;\n',
     '      bi_foreach_dest(ins, d) {\n         if (!kept)\n'
     '            l->affinity[ins->dest[d].value] = default_affinity;\n      }\n'),
    ('   bi_compute_interference(ctx, l, full_regs);\n',
     '   if (!kept)\n      bi_compute_interference(ctx, l, full_regs);\n'),
    ('   *success = lcra_solve(l);\n', '   *success = kept ? b2l_lcra_solve(l) : lcra_solve(l);\n'),
    ('void\nbi_register_allocate(bi_context *ctx)\n{\n',
     ROUNDS.lstrip('\n') + 'void\nbi_register_allocate(bi_context *ctx)\n{\n   struct b2l_ra kept = {0}; /* ' + MARK + ' */\n'),
    ('   /* Try with reduced register pressure to improve thread count */\n   if (ctx->arch >= 7) {\n'
     '      l = bi_allocate_registers(ctx, &success, false);\n',
     '   success = b2l_ra_rounds(ctx, &kept, &spill_count); /* ' + MARK + ' */\n   l = kept.l;\n\n'
     '   /* Try with reduced register pressure to improve thread count */\n   if (!success && ctx->arch >= 7) {\n'
     '      l = bi_allocate_registers(ctx, &success, false, NULL);\n'),
    ('      l = bi_allocate_registers(ctx, &success, true);\n',
     '      l = bi_allocate_registers(ctx, &success, true, NULL);\n'),
    ('         spill_count +=\n            bi_spill_register(ctx, bi_get_index(spill_node), spill_count);\n',
     '         b2l_ra_last.spilled++;\n         spill_count +=\n'
     '            bi_spill_register(ctx, bi_get_index(spill_node), spill_count);\n'),
    ('   bi_install_registers(ctx, l);\n\n   lcra_free(l);\n}\n',
     '   bi_install_registers(ctx, l);\n\n   if (l == kept.l) {\n      b2l_ra_end(&kept);\n      return;\n   }\n'
     '   b2l_ra_end(&kept);\n   lcra_free(l);\n}\n'),
)


def patch(text, name='bi_ra.c'):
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
    print('panfrost: registers: what is found is kept from one spilled value to the next')


if __name__ == '__main__':
    main()
