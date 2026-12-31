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

Round 177: still 3.3 of that shader's 6.7 s on the phone, longer than the same programs wait for backboardd after a build that
changed the translator. What was left were walks over everything too: two bytes for each value and block (220 MB, cleared and
gone through) to know the 144,000 pairs that are live between blocks, and five passes over all the instructions for each value
that went to memory. Now each value is followed from where it is read back to where it is made, and a list says which blocks
name a value, so only those are gone through: 694 ms are 90 on a PC.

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

/* Round 177: some of something for each of many: the `n`th's are at[n] to at[n + 1]. */
struct b2l_some {
   unsigned *at, *which;
   uint8_t *what, *also;
};

struct b2l_ra {
   struct lcra_state *l;                /* what is known, less the values that went to memory */
   uint64_t *half, *full;               /* the registers a node may have: of half the file, of all of it */
   unsigned known;                      /* how many nodes the two lists below tell of */
   uint8_t *live;                       /* what is live, by node */
   unsigned *list, *place, count;       /* the nodes that are, and where in the list a node is, plus one */
   uint8_t *stays;                      /* a node that may not go to memory */
   bi_block **block;                    /* the blocks in the program's order, */
   unsigned blocks, *order;             /* how many, and by their index which of them */
   uint8_t *kind;                       /* B2L_TIED, B2L_FIXED */
   struct b2l_some alive;               /* by block: the nodes live at its end, and which words of them */
   struct b2l_some named;               /* by node: the blocks that name it, what they write of it, what they read from before */
};

enum { B2L_TIED = 1, B2L_FIXED = 2 };   /* a block with a tied instruction; with one that wants registers of its own */

static bool
b2l_ra_fixed(const struct b2l_ra *r, const bi_block *block)
{
   return r == NULL || (r->kind[r->order[block->index]] & B2L_FIXED);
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

static void *
b2l_zeros(size_t count, size_t size)
{
   void *made = calloc(count ? count : 1, size);

   if (made == NULL)
      abort();
   return made;
}

/* What is found one by one, before it is put in order. */
struct b2l_found {
   struct b2l_one {
      unsigned of, which;
      uint8_t what, also;
   } *one;
   unsigned count, room;
};

static void
b2l_find(struct b2l_found *f, unsigned of, unsigned which, uint8_t what, uint8_t also)
{
   if (f->count == f->room) {
      f->room = f->room ? 2 * f->room : 4096;
      f->one = realloc(f->one, f->room * sizeof(f->one[0]));
      if (f->one == NULL)
         abort();
   }
   f->one[f->count++] = (struct b2l_one){of, which, what, also};
}

/* By `of`, those of one in the order they were found. */
static struct b2l_some
b2l_sorted(struct b2l_found *f, unsigned many)
{
   struct b2l_some s = {
      .at = b2l_zeros(many + 2, sizeof(unsigned)),
      .which = b2l_zeros(f->count, sizeof(unsigned)),
      .what = b2l_zeros(f->count, 1),
      .also = b2l_zeros(f->count, 1),
   };

   for (unsigned i = 0; i < f->count; ++i)
      s.at[f->one[i].of + 2]++;
   for (unsigned i = 0; i < many; ++i)
      s.at[i + 2] += s.at[i + 1];
   for (unsigned i = 0; i < f->count; ++i) {
      const unsigned to = s.at[f->one[i].of + 1]++;

      s.which[to] = f->one[i].which;
      s.what[to] = f->one[i].what;
      s.also[to] = f->one[i].also;
   }
   free(f->one);
   memset(f, 0, sizeof(*f));
   return s;
}

static void
b2l_some_end(struct b2l_some *s)
{
   free(s->at);
   free(s->which);
   free(s->what);
   free(s->also);
   memset(s, 0, sizeof(*s));
}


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

/* Which nodes a block names: what it writes of each, and what it reads of what comes from before (going up through it, a write
 * takes words away and a read puts them there, as bi_liveness_ins_update_ra() does). */
static void
b2l_ra_names(struct b2l_ra *r, unsigned at, uint8_t *writes, struct b2l_found *names)
{
   bi_foreach_instr_in_block_rev(r->block[at], ins) {
      bi_foreach_dest(ins, d) {
         const unsigned node = ins->dest[d].value;

         if (!r->place[node]) {
            r->list[r->count] = node;
            r->place[node] = ++r->count;
         }
         writes[node] |= bi_writemask(ins, d);
         r->live[node] &= ~bi_writemask(ins, d);
      }
      bi_foreach_ssa_src(ins, s) {
         const unsigned node = ins->src[s].value;

         if (!r->place[node]) {
            r->list[r->count] = node;
            r->place[node] = ++r->count;
         }
         r->live[node] |= BITFIELD_MASK(bi_count_read_registers(ins, s)) << ins->src[s].offset;
      }
   }
   for (unsigned n = 0; n < r->count; ++n) {
      const unsigned node = r->list[n];

      b2l_find(names, node, at, writes[node], r->live[node]);
      writes[node] = r->live[node] = 0;
      r->place[node] = 0;
   }
   r->count = 0;
}

/*
 * Round 177: what is live at the end of each block, or at its beginning. Mesa keeps a byte for each node and block, twice, and goes through them all
 * until nothing changes: 220 MB for Core Animation's generic shader (3,650 blocks, 29,900 nodes), a third of the time its
 * registers took, and only 144,000 of those bytes said something. Here a node is followed from the blocks that read it back to
 * those that write it.
 */
static struct b2l_some
b2l_ra_liveness(struct b2l_ra *r, bool beginning)
{
   uint8_t *writes = b2l_zeros(r->blocks, 1), *in = b2l_zeros(r->blocks, 1), *out = b2l_zeros(r->blocks, 1);
   unsigned *met_in = b2l_zeros(r->blocks, sizeof(unsigned)), *met_out = b2l_zeros(r->blocks, sizeof(unsigned));
   struct b2l_one *todo = b2l_zeros(8 * (size_t)r->blocks + 1, sizeof(*todo));         /* a block is put there for a new word */
   const struct b2l_some *names = &r->named;
   struct b2l_found alive = {0};

   for (unsigned node = 0; node < r->known; ++node) {
      const unsigned from = names->at[node], to = names->at[node + 1];
      unsigned ends = 0, begins = 0, waiting = 0;

      for (unsigned k = from; k < to; ++k) {
         writes[names->which[k]] = names->what[k];
         if (names->also[k]) {
            in[names->which[k]] = names->also[k];
            met_in[begins++] = names->which[k];
            todo[waiting++] = (struct b2l_one){.which = names->which[k], .what = names->also[k]};
         }
      }
      while (waiting) {
         const struct b2l_one next = todo[--waiting];

         bi_foreach_predecessor(r->block[next.which], before) {
            const unsigned p = r->order[(*before)->index];
            const uint8_t more = next.what & ~out[p], through = more & ~writes[p] & ~in[p];

            if (!more)
               continue;
            if (!out[p])
               met_out[ends++] = p;
            out[p] |= more;
            if (through) {
               if (!in[p])
                  met_in[begins++] = p;
               in[p] |= through;
               todo[waiting++] = (struct b2l_one){.which = p, .what = through};
            }
         }
      }
      if (beginning) {
         for (unsigned n = 0; n < begins; ++n)
            b2l_find(&alive, met_in[n], node, in[met_in[n]], 0);
      } else {
         for (unsigned n = 0; n < ends; ++n)
            b2l_find(&alive, met_out[n], node, out[met_out[n]], 0);
      }
      for (unsigned k = from; k < to; ++k)
         writes[names->which[k]] = 0;
      while (ends)
         out[met_out[--ends]] = 0;
      while (begins)
         in[met_in[--begins]] = 0;
   }
   free(writes);
   free(in);
   free(out);
   free(met_in);
   free(met_out);
   free(todo);
   return b2l_sorted(&alive, r->blocks);
}

/* The blocks in the program's order, and by node those that name it; `known` nodes, for which there are live, list and place. */
static void
b2l_ra_program(bi_context *ctx, struct b2l_ra *r)
{
   struct b2l_found names = {0};
   uint8_t *writes = b2l_zeros(r->known, 1);

   r->order = b2l_zeros(ctx->num_blocks, sizeof(r->order[0]));
   r->block = b2l_zeros(ctx->num_blocks, sizeof(r->block[0]));
   r->kind = b2l_zeros(ctx->num_blocks, 1);
   bi_foreach_block(ctx, block) {
      r->order[block->index] = r->blocks;
      r->block[r->blocks++] = block;
   }
   for (unsigned at = 0; at < r->blocks; ++at)
      b2l_ra_names(r, at, writes, &names);
   free(writes);
   r->named = b2l_sorted(&names, r->known);
}

static void
b2l_ra_program_end(struct b2l_ra *r)
{
   free(r->live);
   free(r->list);
   free(r->place);
   free(r->block);
   free(r->order);
   free(r->kind);
   b2l_some_end(&r->alive);
   b2l_some_end(&r->named);
}

/* The end of bi_lower_vector(): what nobody reads goes. Each block is looked at after those behind it, with what they still
 * want; one that comes again (a loop's) as it was before anything went. */
static void
b2l_unread(bi_context *ctx)
{
   struct b2l_ra r = {.known = ctx->ssa_alloc};

   r.live = b2l_zeros(r.known, 1);
   r.list = b2l_zeros(r.known, sizeof(r.list[0]));
   r.place = b2l_zeros(r.known, sizeof(r.place[0]));
   b2l_ra_program(ctx, &r);

   const struct b2l_some first = b2l_ra_liveness(&r, true);
   unsigned *at_now = b2l_zeros(r.blocks, sizeof(unsigned)), *many = b2l_zeros(r.blocks, sizeof(unsigned));
   struct b2l_found now = {0};

   for (unsigned at = r.blocks; at-- > 0;) {
      bi_foreach_successor(r.block[at], next) {
         const unsigned n = r.order[next->index], behind = n > at;

         for (unsigned k = 0; k < (behind ? many[n] : first.at[n + 1] - first.at[n]); ++k) {
            const unsigned node = behind ? now.one[at_now[n] + k].which : first.which[first.at[n] + k];

            r.live[node] |= behind ? now.one[at_now[n] + k].what : first.what[first.at[n] + k];
            b2l_live_note(&r, node);
         }
      }

      bi_foreach_instr_in_block_safe_rev(r.block[at], ins) {
         bool unread = true;

         bi_foreach_dest(ins, d) {
            if (r.live[ins->dest[d].value] & bi_writemask(ins, d))
               unread = false;
         }
         if (unread && !bi_side_effects(ins)) {
            bi_remove_instruction(ins);
            continue;
         }
         bi_liveness_ins_update_ra(r.live, ins);
         bi_foreach_dest(ins, d)
            b2l_live_note(&r, ins->dest[d].value);
         bi_foreach_ssa_src(ins, s)
            b2l_live_note(&r, ins->src[s].value);
      }

      at_now[at] = now.count;
      many[at] = r.count;
      while (r.count) {
         const unsigned node = r.list[--r.count];

         b2l_find(&now, at, node, r.live[node], 0);
         r.live[node] = 0;
         r.place[node] = 0;
      }
   }
   struct b2l_some gone = first;

   b2l_some_end(&gone);
   free(now.one);
   free(at_now);
   free(many);
   b2l_ra_program_end(&r);
}

/* B2L_RA_OLD=1: Mesa's way. */
static bool
b2l_ra_ours(void)
{
   if (b2l_ra_mode < 0)
      b2l_ra_mode = getenv("B2L_RA_OLD") != NULL;
   return b2l_ra_mode != 1;
}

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

/* bi_mark_interference(), with a list of what is live; the registers allowed, for both sizes of the file */
static void
b2l_ra_mark(bi_context *ctx, struct b2l_ra *r, unsigned at)
{
   struct lcra_state *l = r->l;
   bi_block *block = r->block[at];
   const bool aligned_sr = ctx->arch >= 9;
   uint64_t preload_live = block->reg_live_out;

   for (unsigned k = r->alive.at[at]; k < r->alive.at[at + 1]; ++k) {
      if (r->alive.what[k]) {
         r->live[r->alive.which[k]] = r->alive.what[k];
         b2l_live_note(r, r->alive.which[k]);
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
   r->stays = b2l_more(r->stays, had, want);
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
   free(r->stays);
   b2l_ra_program_end(r);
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

/* Whether the instruction's destinations may go to memory (bi_choose_spill_node()'s). */
static bool
b2l_ra_stays(const bi_instr *ins)
{
   return ins->no_spill || ins->op == BI_OPCODE_ATEST || ins->op == BI_OPCODE_ZS_EMIT ||
          (ins->op == BI_OPCODE_MOV_I32 && ins->src[0].type == BI_INDEX_REGISTER && ins->src[0].value == 60);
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

   b2l_ra_program(ctx, r);
   for (unsigned at = 0; at < r->blocks; ++at) {
      bi_foreach_instr_in_block(r->block[at], ins) {
         bi_foreach_dest(ins, d) {
            b2l_ra_allowed(ctx, r, ins->dest[d].value);
            r->stays[ins->dest[d].value] |= b2l_ra_stays(ins);
         }
         if (bi_is_tied(ins))
            r->kind[at] |= B2L_TIED;
         if (ins->op == BI_OPCODE_BLEND || ins->op == BI_OPCODE_ATEST || ins->op == BI_OPCODE_ZS_EMIT ||
             (ins->op == BI_OPCODE_MOV_I32 && ins->src[0].type == BI_INDEX_REGISTER))
            r->kind[at] |= B2L_FIXED;
      }
   }
   r->alive = b2l_ra_liveness(r, false);
   bi_postra_liveness(ctx);
   for (unsigned at = r->blocks; at-- > 0;)
      b2l_ra_mark(ctx, r, at);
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

/* bi_choose_spill_node(): of those that meet the node without a register, the one that meets the most. */
static signed
b2l_ra_choose(const struct b2l_ra *r)
{
   struct lcra_state *l = r->l;
   const nodearray *row = &l->linear[l->spill_node];
   unsigned at = 0, best = 0;
   signed node = -1;
   uint64_t next;

   while ((next = b2l_row_next(row, &at)) != ~0ull) {
      const unsigned i = nodearray_sparse_key(&next);

      if (r->stays[i])
         continue;

      const unsigned meets = lcra_count_constraints(l, i);

      if (meets > best) {
         best = meets;
         node = i;
      }
   }
   return node;
}

/* bi_spill_register() and bi_coalesce_tied(), in the blocks that name the node and in those with a tied instruction. */
static unsigned
b2l_ra_spill(bi_context *ctx, struct b2l_ra *r, unsigned node, uint32_t offset)
{
   const bi_index index = bi_get_index(node);
   bi_builder b = {.shader = ctx};
   unsigned channels = 0;

   for (unsigned k = r->named.at[node]; k < r->named.at[node + 1]; ++k) {
      bi_foreach_instr_in_block_safe(r->block[r->named.which[k]], I) {
         bi_foreach_dest(I, d) {
            if (!bi_is_equiv(I->dest[d], index))
               continue;

            const unsigned extra = I->dest[d].offset, count = bi_count_write_registers(I, d);
            const bi_index tmp = bi_temp(ctx);

            I->dest[d] = bi_replace_index(I->dest[d], tmp);
            I->no_spill = true;
            b.cursor = bi_after_instr(I);
            bi_store_tl(&b, count * 32, tmp, offset + 4 * extra);
            ctx->spills++;
            channels = MAX2(channels, extra + count);
         }

         if (bi_has_arg(I, index)) {
            const bi_index tmp = bi_temp(ctx);
            const unsigned bits = bi_count_read_index(I, index) * 32;

            b.cursor = bi_before_instr(I);
            bi_rewrite_index_src_single(I, index, tmp);
            bi_load_tl(&b, bits, tmp, offset)->no_spill = true;
            ctx->fills++;
         }
      }
   }
   for (unsigned at = 0; at < r->blocks; ++at) {
      if (r->kind[at] & B2L_TIED)
         bi_coalesce_tied(ctx, r->block[at]);
   }
   return channels * 4;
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
   const unsigned first = l->node_count, from = r->named.at[spilled], to = r->named.at[spilled + 1];
   unsigned k = to;

   for (unsigned n = from; n < to; ++n) {
      bi_foreach_instr_in_block(r->block[r->named.which[n]], ins) {
         bool named = false;

         /* (a destination that is none has a number too, which may be a node's: then nothing is taken for granted) */
         bi_foreach_dest(ins, d)
            named |= ins->dest[d].value == spilled;
         bi_foreach_ssa_src(ins, s)
            named |= ins->src[s].value == spilled;
         if (named) {
            b2l_ra_begin(ctx, r);
            return;
         }
      }
   }

   b2l_ra_forget(l, spilled);
   r->half[spilled] = r->full[spilled] = 0;
   for (unsigned at = 0; at < r->blocks; ++at) {
      const unsigned *low = r->alive.which + r->alive.at[at], *high = r->alive.which + r->alive.at[at + 1];

      while (low < high) {
         const unsigned *middle = low + (high - low) / 2;

         if (*middle < spilled)
            low = middle + 1;
         else
            high = middle;
      }
      if (low < r->alive.which + r->alive.at[at + 1] && *low == spilled)
         r->alive.what[low - r->alive.which] = 0;
   }

   b2l_ra_room(r, ctx->ssa_alloc);
   l->node_count = ctx->ssa_alloc;
   for (unsigned at = r->blocks; at-- > 0;) {
      /* (both go down: the blocks that named it are in the program's order) */
      const bool named = k > from && r->named.which[k - 1] == at;

      k -= named;
      if (!named && !(r->kind[at] & B2L_TIED))
         continue;
      bi_foreach_instr_in_block(r->block[at], ins) {
         bi_foreach_dest(ins, d) {
            if (ins->dest[d].value >= first)
               b2l_ra_allowed(ctx, r, ins->dest[d].value);
            r->stays[ins->dest[d].value] |= b2l_ra_stays(ins);
         }
      }
      b2l_ra_mark(ctx, r, at);
   }
}

#ifndef NDEBUG
/* The same round Mesa's way: everything known and everything decided must be equal. */
static void
b2l_ra_compare(bi_context *ctx, struct b2l_ra *r, bool success, bool full_regs)
{
   const unsigned nodes = ctx->ssa_alloc;
   uint8_t *mine = b2l_zeros(nodes, 1);
   bool theirs = false;

   struct lcra_state *l = bi_allocate_registers(ctx, &theirs, full_regs, NULL);
   const char *wrong = NULL;
   unsigned at = 0;

   for (unsigned b = 0; b < r->blocks && !wrong; ++b) {
      for (unsigned k = r->alive.at[b]; k < r->alive.at[b + 1]; ++k)
         mine[r->alive.which[k]] = r->alive.what[k];
      if (memcmp(mine, r->block[b]->live_out, nodes)) {
         wrong = "what is live between blocks";
         at = b;
      }
      for (unsigned k = r->alive.at[b]; k < r->alive.at[b + 1]; ++k)
         mine[r->alive.which[k]] = 0;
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
   b2l_ra_last.nodes = ctx->ssa_alloc;
   b2l_ra_last.spilled = 0;
   if (!b2l_ra_ours())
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

      const signed spill_node = b2l_ra_choose(r);

      if (spill_node == -1)
         unreachable("Failed to choose spill node\\n");
      if (ctx->inputs->is_blend)
         unreachable("Blend shaders may not spill");
      if (ctx->arch >= 9)
         *spill_count = ALIGN_POT(*spill_count, 16);
      if ((unsigned)spill_node >= r->known) {
         /* (a node of an earlier round, which the lists do not know: none is offered today) */
         *spill_count += bi_spill_register(ctx, bi_get_index(spill_node), *spill_count);
         bi_coalesce_tied(ctx, NULL);
         b2l_ra_last.spilled++;
         b2l_ra_begin(ctx, r);
         continue;
      }
      *spill_count += b2l_ra_spill(ctx, r, spill_node, *spill_count);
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
    ('   bi_foreach_instr_global(ctx, ins) {\n      bi_foreach_dest(ins, d)\n         l->affinity[ins->dest[d].value] = default_affinity;\n',
     '   bi_foreach_block(ctx, of)\n   if (b2l_ra_fixed(kept, of))\n   bi_foreach_instr_in_block(of, ins) {\n'
     '      bi_foreach_dest(ins, d) {\n         if (!kept)\n'
     '            l->affinity[ins->dest[d].value] = default_affinity;\n      }\n'),
    ('   bi_foreach_instr_global(ctx, I) {\n      if (I->op != BI_OPCODE_MOV_I32)\n         continue;\n'
     '      if (I->src[0].type != BI_INDEX_REGISTER)\n',
     '   bi_foreach_block(ctx, of)\n   if (b2l_ra_fixed(kept, of))\n   bi_foreach_instr_in_block(of, I) {\n'
     '      if (I->op != BI_OPCODE_MOV_I32)\n         continue;\n'
     '      if (I->src[0].type != BI_INDEX_REGISTER)\n'),
    ('   /* After generating a pile of moves, clean up */\n   bi_compute_liveness_ra(ctx);\n',
     '   /* After generating a pile of moves, clean up */\n   if (b2l_ra_ours()) {\n      b2l_unread(ctx);\n      return;\n   }\n'
     '   bi_compute_liveness_ra(ctx);\n'),
    ('bi_coalesce_tied(bi_context *ctx)\n{\n   bi_foreach_instr_global(ctx, I) {\n',
     'bi_coalesce_tied(bi_context *ctx, bi_block *only)\n{\n'
     '   for (struct list_head *of = only ? &only->link : ctx->blocks.next; of != &ctx->blocks;\n'
     '        of = only ? &ctx->blocks : of->next)\n'
     '   bi_foreach_instr_in_block(list_entry(of, bi_block, link), I) {\n'),
    ('   bi_coalesce_tied(ctx);\n   squeeze_index(ctx);\n', '   bi_coalesce_tied(ctx, NULL);\n   squeeze_index(ctx);\n'),
    ('         bi_coalesce_tied(ctx);\n', '         bi_coalesce_tied(ctx, NULL);\n'),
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
