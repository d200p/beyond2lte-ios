/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

/* A pointer CHOSEN while the shader runs: `select` between two of them. A pointer in this frontend is a binding and an offset, so
 * the choice is kept as the two and the condition, and what is done through it is done through both.
 *
 * But a texture or a sampler has no bytes to be offset by, and is a number in a table: a chosen one is a number that is chosen.
 * It is what its `offset` counts, on from `binding`, and what NIR calls a texture_offset. So a chosen texture is one pointer like
 * any other, which a phi or a call can carry, and not both of them looked at.
 *
 * S10 port, round 177: from HakiOS (scion-kernel ee0035d47, tools/mesa/air/air_choice.c). Before that a choice of textures was
 * refused, and so was a call of a function chosen at run time. The GPU wants one number for the four pixels it samples for: see
 * chosen_textures() in b2l_mtl.c. */

#include "air_private.h"

#include "nir_builder.h"

struct air_val *
air_val_ptr_select(struct air_ctx *c, nir_def *cond, struct air_val *a, struct air_val *b)
{
   struct air_val *v = rzalloc(c->mem_ctx, struct air_val);
   v->kind = AIR_VAL_PTR_SELECT;
   v->def = cond;
   v->num_elems = 2;
   v->elems = rzalloc_array(c->mem_ctx, struct air_val *, 2);
   v->elems[0] = a;
   v->elems[1] = b;
   return v;
}

/* Is this value a pointer in any of the two senses? */
bool
air_is_pointer(const struct air_val *v)
{
   return v && (v->kind == AIR_VAL_PTR || v->kind == AIR_VAL_PTR_SELECT);
}

struct air_val *
air_retype_pointer(struct air_ctx *c, const struct air_val *v, const struct air_type *pointee)
{
   if (v->kind == AIR_VAL_PTR) {
      struct air_ptr p = v->ptr;
      p.pointee = pointee;
      return air_val_ptr(c, p);
   }
   return air_val_ptr_select(c, v->def, air_retype_pointer(c, v->elems[0], pointee), air_retype_pointer(c, v->elems[1], pointee));
}

/* does it name a place in the table of textures, or of samplers? (an argument that is an array of them names a place in bytes) */
bool
air_in_table(const struct air_ptr *p)
{
   /* (an argument that is one texture says so: one handle, no bytes further) */
   return (p->class == AIR_PTR_TEXTURE || p->class == AIR_PTR_SAMPLER) && (!p->handles || (p->handles == 1 && !p->offset)) &&
          p->binding != ~0u;
}

/* which one of the table */
nir_def *
air_table_index(struct air_ctx *c, const struct air_ptr *p)
{
   return p->offset ? nir_iadd_imm(&c->b, p->offset, p->binding) : nir_imm_int(&c->b, p->binding);
}

/* the same place said as a number alone, which another one can take the place of */
struct air_ptr
air_table_place(struct air_ctx *c, struct air_ptr p)
{
   p.offset = air_table_index(c, &p);
   p.binding = 0;
   p.handles = 0;
   return p;
}

/* A where COND, and B; NULL: they are not two textures, nor two samplers */
struct air_val *
air_choose_in_table(struct air_ctx *c, nir_def *cond, const struct air_val *a, const struct air_val *b)
{
   if (a->kind != AIR_VAL_PTR || b->kind != AIR_VAL_PTR || !air_in_table(&a->ptr) || !air_in_table(&b->ptr) ||
       a->ptr.class != b->ptr.class || a->ptr.is_image != b->ptr.is_image)
      return NULL;
   struct air_ptr p = air_table_place(c, a->ptr);
   p.offset = nir_bcsel(&c->b, cond, p.offset, air_table_index(c, &b->ptr));
   return air_val_ptr(c, p);
}

/* A where COND, and B: numbers are selected, textures and samplers become one, and other pointers stay a choice */
struct air_val *
air_choose(struct air_ctx *c, nir_def *cond, struct air_val *a, struct air_val *b)
{
   struct air_val *one = air_choose_in_table(c, cond, a, b);
   if (one)
      return one;
   if (air_is_pointer(a) && air_is_pointer(b))
      return air_val_ptr_select(c, cond, a, b);
   if (a->kind == AIR_VAL_SSA && b->kind == AIR_VAL_SSA && a->def->num_components == b->def->num_components &&
       a->def->bit_size == b->def->bit_size)
      return air_val_ssa(c, nir_bcsel(&c->b, cond, a->def, b->def));
   return air_error(c, "instruction: two values chosen at run time that are not of one shape"), NULL;
}

/* A load through a pointer this frontend could not resolve: load through BOTH
 * sides of the choice and select the values. That is the only form NIR has --
 * there is no select of pointers in the 32bit_index_offset model -- and it is
 * not free of consequence, so it is said out loud: both sides are read, so a
 * side that is not a valid place to read from is read anyway. In the shaders
 * that need this one side is a module constant array and the other a buffer
 * the pipeline binds, so both are readable; a pipeline that bound neither
 * would read a descriptor it did not set up.
 *
 * A side in an argument buffer loads as it would alone: a member's descriptor
 * becomes the binding it names, and a number is read.
 */
struct air_val *
air_load_choice(struct air_ctx *c, const struct air_val *v, const struct air_type *t, unsigned align)
{
   if (v->kind == AIR_VAL_PTR && v->ptr.class == AIR_PTR_ARGBUF)
      return air_argbuf_load(c, v->ptr, t, align);
   if (v->kind == AIR_VAL_PTR) {
      nir_def *d = air_load_ptr(c, v->ptr, t, align);
      return d ? air_val_ssa(c, d) : NULL;
   }
   if (v->kind != AIR_VAL_PTR_SELECT)
      return air_error(c, "instruction: a load through something that is not a pointer"), NULL;
   struct air_val *a = air_load_choice(c, v->elems[0], t, align);
   struct air_val *b = a ? air_load_choice(c, v->elems[1], t, align) : NULL;
   if (!a || !b)
      return NULL;
   air_note(c, "a pointer chosen at run time (`select` between two buffers): both sides "
               "are LOADED and the values selected, because NIR has no select of "
               "pointers -- so a side the pipeline left unbound is read anyway, and its "
               "value discarded");
   return air_choose(c, v->def, a, b);
}

/* -- each side on a way of its own -- */

static nir_block *
new_block(struct air_ctx *c)
{
   nir_block *block = nir_block_create(c->nir);
   exec_list_push_tail(&c->b.impl->body, &block->cf_node.node);
   block->cf_node.parent = &c->b.impl->cf_node;
   return block;
}

/* a store cannot be made to both: a branch for each */
static bool
store_each(struct air_ctx *c, const struct air_val *v, nir_def *value, unsigned align, nir_block *after)
{
   if (v->kind == AIR_VAL_PTR_SELECT) {
      nir_block *a = new_block(c), *b = new_block(c);
      nir_goto_if(&c->b, a, v->def, b);
      c->b.cursor = nir_after_block(a);
      if (!store_each(c, v->elems[0], value, align, after))
         return false;
      c->b.cursor = nir_after_block(b);
      return store_each(c, v->elems[1], value, align, after);
   }
   if (v->kind != AIR_VAL_PTR)
      return air_error(c, "instruction: a store to something that is not a pointer");
   if (!air_store_ptr(c, v->ptr, value, align))
      return false;
   nir_goto(&c->b, after);
   return true;
}

bool
air_store_choice(struct air_ctx *c, const struct air_val *v, nir_def *value, unsigned align)
{
   nir_block *after = new_block(c);
   if (!store_each(c, v, value, align, after))
      return false;
   c->b.cursor = nir_after_block(after);
   return true;
}

/* A call that is handed one of two pointers, as operand `operand`: a function is translated for the resources it is handed, so
 * there are two calls. More than four such arguments, sixteen calls, are refused. */
bool
air_call_sides(struct air_ctx *c, const struct air_inst *in, const char *name, unsigned operand, const struct air_val *v)
{
   if (c->sides == 4)
      return air_error(c, "intrinsic: a call passing a pointer chosen at run time as argument %u, and four others", operand - 1);
   const struct air_type *t = in->base.type;
   const bool returns = t && t->kind != AIR_TYPE_VOID;
   struct air_val *regs = returns ? air_phi_regs(c, t) : NULL;
   if (returns && !regs)
      return false;
   nir_block *way[2] = { new_block(c), new_block(c) }, *after = new_block(c);
   nir_goto_if(&c->b, way[0], v->def, way[1]);
   c->sides++;
   for (unsigned i = 0; i < 2; i++) {
      c->b.cursor = nir_after_block(way[i]);
      air_set(c, in->operands[operand], v->elems[i]);
      if (!air_translate_call(c, in, name) || (regs && !air_phi_store(c, regs, air_get(c, &in->base))))
         return false;
      nir_goto(&c->b, after);
   }
   c->sides--;
   air_set(c, in->operands[operand], (struct air_val *)v);
   c->b.cursor = nir_after_block(after);
   if (returns)
      air_set(c, &in->base, air_phi_load(c, regs));
   return true;
}

/* the function that `v` is, or each of those it is chosen from behind a branch of its own; what it returns goes into `regs` */
static bool
call_each(struct air_ctx *c, const struct air_inst *in, const struct air_val *v, const struct air_val *regs, nir_block *after)
{
   if (v->kind == AIR_VAL_PTR_SELECT) {
      nir_block *a = new_block(c), *b = new_block(c);
      nir_goto_if(&c->b, a, v->def, b);
      c->b.cursor = nir_after_block(a);
      if (!call_each(c, in, v->elems[0], regs, after))
         return false;
      c->b.cursor = nir_after_block(b);
      return call_each(c, in, v->elems[1], regs, after);
   }
   if (v->kind != AIR_VAL_PTR || v->ptr.class != AIR_PTR_FUNCTION || !v->ptr.function->base.name)
      return air_error(c, "instruction: a call through a pointer that is not to a function of this module");
   if (!air_translate_call(c, in, v->ptr.function->base.name) || (regs && !air_phi_store(c, regs, air_get(c, &in->base))))
      return false;
   if (after)
      nir_goto(&c->b, after);
   return true;
}

/* A function out of a table that a caller made (the four materials of a picture in Mercury's posters, chosen by a number in a
 * buffer). There is no jump to an address here, and none is needed: every function that can be meant was met on the way. */
bool
air_call_pointer(struct air_ctx *c, const struct air_inst *in, const struct air_val *v)
{
   if (v->kind != AIR_VAL_PTR_SELECT)
      return call_each(c, in, v, NULL, NULL);
   const struct air_type *t = in->base.type;
   const bool returns = t && t->kind != AIR_TYPE_VOID;
   struct air_val *regs = returns ? air_phi_regs(c, t) : NULL;
   if (returns && !regs)
      return false;
   nir_block *after = new_block(c);
   if (!call_each(c, in, v, regs, after))
      return false;
   c->b.cursor = nir_after_block(after);
   if (returns)
      air_set(c, &in->base, air_phi_load(c, regs));
   return true;
}
