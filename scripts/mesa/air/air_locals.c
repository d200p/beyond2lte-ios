/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

/* A LOCAL THAT HOLDS POINTERS, KEPT IN MEMORY.
 *
 * A pointer in this frontend is a place found while translating, and has no bytes. So a local that holds one is a slot, a tree of
 * values the translator keeps for itself (AIR_PTR_SLOT). That is enough for a sampler or a texture put down and picked up again, and
 * for not much more: a slot cannot be written by a function that was handed it, nor in pieces that are not its members, and what a
 * branch wrote last is what everything after it reads.
 *
 * AvatarKit's fragment functions (a Memoji's skin, hair and eyes) carry one large struct of numbers, textures and buffers through a
 * dozen functions that all write it. For those the shader is translated once more with such locals as what they are, scratch memory.
 * The numbers in them then need nothing special. For a pointer there is a table beside the memory, by address: which kind of memory
 * and which binding the pointer stored there is into, facts of the translation; its byte offset, or which one of the textures, is a
 * number that can be in the memory itself where it is not one constant.
 *
 * An address is a constant: a local's place is one for the whole shader, a callee's local too (nothing here calls itself), and a
 * member of a struct is a constant further.
 *
 * What a load at an address gives must hold however the blocks come to run. Within one block the stores are in order. A second store
 * from ANOTHER block that puts something else there makes the address one that is asked at run time, from the first load on: the
 * shader is translated again with that known (air_locals.learned).
 *
 * S10 port, round 177: from HakiOS (scion-kernel 0d2854505, tools/mesa/air/air_locals.c). Here a function that is called gets its own
 * translation for each place it is called from, so the addresses are constants in it too. And what is learned of an address is every
 * buffer a pointer into was stored there, so that two of them can be told apart: the memory has eight bytes for a pointer, of which
 * the first four are its offset and the others which of the buffers. A load gives a pointer chosen at run time (air_choice.c). A
 * load at an address only known when the shader runs is one from a list common to all addresses. A phi of pointers that go into one
 * buffer over one edge and into another over the next is the same case, with registers for the two numbers (resolve_pointer_phi). */

#include "air_private.h"

#include "nir_builder.h"

/* a shader is translated again for what it was found to need at run time: more often than this and it is refused */
#define AIR_LOCAL_ATTEMPTS 12
/* how many buffers one address may hold pointers into */
#define AIR_LOCAL_PLACES 8
/* the address of the list that stands for all the locals; a phi has a key of its own above these (air_phi_key) */
#define EVERYWHERE UINT32_MAX

struct air_local_pointer {
   uint32_t at;
   struct air_ptr ptr;     /* its offset is a constant's def, or anything where run_time */
   uint32_t offset;        /* not run_time: the constant */
   bool run_time;          /* the offset is the number in memory */
   nir_block *block;       /* the only one that stored here, or NULL: several did */
};

/* what was learned of an address: the pointers stored there are into one of these. A place whose binding a later attempt numbers
 * otherwise is one more here, that nothing chooses */
struct air_learned {
   uint64_t at;
   unsigned num;
   struct air_ptr place[AIR_LOCAL_PLACES];
};

static struct air_learned *
learned_of(const struct air_ctx *c, uint64_t at)
{
   struct air_learned *all = NULL;
   for (unsigned i = 0; i < c->locals->num_learned; i++) {
      if (c->locals->learned[i].at == EVERYWHERE && at <= EVERYWHERE)
         all = &c->locals->learned[i];
      else if (c->locals->learned[i].at == at && !all)
         all = &c->locals->learned[i];
   }
   return all;
}

/* one binding, or two textures of the table, which a number tells apart */
static bool
one_place(const struct air_ptr *a, const struct air_ptr *b)
{
   if (a->class != b->class || a->is_image != b->is_image)
      return false;
   if (a->class == AIR_PTR_TEXTURE || a->class == AIR_PTR_SAMPLER)
      return air_in_table(a) && air_in_table(b);
   return a->binding == b->binding && a->function == b->function;
}

/* which of the places P is into; one that is new is learned, and then this translation is not the last. (EARLY: nothing was loaded
 * from there yet, and it may be.) */
static unsigned
place_of(struct air_ctx *c, uint64_t at, const struct air_ptr *p, bool early)
{
   struct air_locals *l = c->locals;
   struct air_learned *k = learned_of(c, at);
   if (!k) {
      l->learned = reralloc(l->mem_ctx, l->learned, struct air_learned, l->num_learned + 1);
      k = &l->learned[l->num_learned++];
      *k = (struct air_learned) { .at = at };
   }
   for (unsigned i = 0; i < k->num; i++)
      if (one_place(&k->place[i], p))
         return i;
   if (k->num == AIR_LOCAL_PLACES) {
      air_error(c, "instruction: a local or a phi with pointers into more than %u buffers", AIR_LOCAL_PLACES);
      return 0;
   }
   k->place[k->num] = *p;
   k->place[k->num].offset = NULL;   /* of this translation, which is thrown away */
   k->place[k->num].table = k->place[k->num].table_size = 0;   /* the next that is into the same data may be in another table */
   l->again |= !early;
   return k->num++;
}

static struct air_local_pointer *
pointer_at(struct air_ctx *c, uint32_t at)
{
   for (unsigned i = 0; i < c->num_local_pointers; i++)
      if (c->local_pointers[i].at == at)
         return &c->local_pointers[i];
   return NULL;
}

static struct air_local_pointer *
new_pointer_at(struct air_ctx *c, uint32_t at)
{
   c->local_pointers = reralloc(c->mem_ctx, c->local_pointers, struct air_local_pointer, c->num_local_pointers + 1);
   struct air_local_pointer *l = &c->local_pointers[c->num_local_pointers++];
   *l = (struct air_local_pointer) { .at = at };
   return l;
}

static bool
constant_offset(const struct air_ptr *p, uint32_t *offset)
{
   *offset = 0;
   if (!p->offset)
      return true;
   if (!nir_src_is_const(nir_src_for_ssa(p->offset)))
      return false;
   *offset = nir_src_as_uint(nir_src_for_ssa(p->offset));
   return true;
}

/* the two numbers of a pointer: which of the places learned of AT, and how far into it (or which texture) */
bool
air_learned_numbers(struct air_ctx *c, uint64_t at, const struct air_val *v, nir_def **which, nir_def **offset)
{
   if (v->kind == AIR_VAL_PTR_SELECT) {
      nir_def *w[2], *o[2];
      if (!air_learned_numbers(c, at, v->elems[0], &w[0], &o[0]) || !air_learned_numbers(c, at, v->elems[1], &w[1], &o[1]))
         return false;
      *which = nir_bcsel(&c->b, v->def, w[0], w[1]);
      *offset = nir_bcsel(&c->b, v->def, o[0], o[1]);
      return true;
   }
   if (v->kind != AIR_VAL_PTR || v->ptr.class == AIR_PTR_NONE) {   /* nothing may be read through it: any will do */
      *which = *offset = nir_imm_int(&c->b, 0);
      return true;
   }
   struct air_ptr p = v->ptr;
   if (p.class == AIR_PTR_TEXTURE || p.class == AIR_PTR_SAMPLER) {
      /* (an argument that is an array of textures, the handle read() is given: no number says which) */
      if (!air_in_table(&p))
         return air_error(c, "instruction: a pointer that is an array of textures on one path and another on the next");
      p = air_table_place(c, p);
   }
   *which = nir_imm_int(&c->b, place_of(c, at, &p, false));
   *offset = p.offset ? nir_u2u32(&c->b, p.offset) : nir_imm_int(&c->b, 0);
   return !c->error[0];
}

/* V, which is a pointer or nothing at all, put at the address AT, which TO is a pointer to */
static bool
store_pointer(struct air_ctx *c, struct air_ptr to, uint32_t at, const struct air_val *v)
{
   struct air_local_pointer *l = pointer_at(c, at);
   const bool nothing = v->kind != AIR_VAL_PTR_SELECT && (v->kind != AIR_VAL_PTR || v->ptr.class == AIR_PTR_NONE);
   /* nothing may be read through a null pointer or one that was never made: whatever is there already is as good */
   if (l && nothing)
      return true;

   if (!learned_of(c, at) && v->kind != AIR_VAL_PTR_SELECT) {
      struct air_ptr p = nothing ? (struct air_ptr) { .class = AIR_PTR_NONE } : v->ptr;
      nir_block *here = nir_cursor_current_block(c->b.cursor);
      uint32_t offset;
      const bool constant = constant_offset(&p, &offset);
      const bool same = l && !l->run_time && constant && l->offset == offset && l->ptr.class == p.class &&
                        l->ptr.binding == p.binding && l->ptr.is_image == p.is_image && l->ptr.function == p.function;
      if (!l || l->ptr.class == AIR_PTR_NONE || l->block == here || same) {
         if (l && l->ptr.class != AIR_PTR_NONE && l->block != here)
            here = NULL;
         l = l ? l : new_pointer_at(c, at);
         *l = (struct air_local_pointer) { .at = at, .ptr = p, .offset = offset, .run_time = !constant, .block = here };
         if (constant)
            return true;
         nir_def *which, *number;
         if (air_in_table(&p))
            l->ptr = p = air_table_place(c, p);
         else if (p.class == AIR_PTR_TEXTURE || p.class == AIR_PTR_SAMPLER)
            return air_learned_numbers(c, at, v, &which, &number);   /* which says why not */
         return air_store_ptr(c, to, nir_u2u32(&c->b, p.offset), 4);
      }
      /* another block's, and another place: what was loaded from here so far is wrong */
      struct air_val before = { .kind = AIR_VAL_PTR, .ptr = l->ptr };
      nir_def *which, *number;
      if (!l->run_time)
         before.ptr.offset = nir_imm_int(&c->b, l->offset);
      if (!air_learned_numbers(c, at, &before, &which, &number))
         return false;
   }
   nir_def *which, *number;
   if (!air_learned_numbers(c, at, v, &which, &number))
      return false;
   if (!l)
      l = new_pointer_at(c, at);
   l->run_time = true;
   l->block = NULL;
   const struct air_learned *k = learned_of(c, at);
   if (k && k->num)
      l->ptr = k->place[0];
   return air_store_ptr(c, to, number, 4) &&
          (!k || k->num < 2 || air_store_ptr(c, air_ptr_add(c, to, nir_imm_int(&c->b, 4)), which, 4));
}

/* the pointer of those two numbers; WHICH may be NULL where there is one place */
struct air_val *
air_learned_pointer(struct air_ctx *c, uint64_t at, nir_def *which, nir_def *offset)
{
   const struct air_learned *k = learned_of(c, at);
   if (!k || !k->num)
      return air_val_ptr(c, (struct air_ptr) { .class = AIR_PTR_NONE });
   struct air_val *v = NULL;
   for (unsigned i = k->num; i-- > 0;) {
      struct air_ptr p = k->place[i];
      if (k->num > 1 && (p.class == AIR_PTR_TEXTURE || p.class == AIR_PTR_SAMPLER))
         return air_error(c, "instruction: a pointer that is a texture on one path and something else on the next"), NULL;
      p.offset = p.class == AIR_PTR_FUNCTION ? NULL : offset;
      struct air_val *one = air_val_ptr(c, p);
      v = v ? air_val_ptr_select(c, nir_ieq_imm(&c->b, which, i), one, v) : one;
   }
   return v;
}

unsigned
air_learned_places(const struct air_ctx *c, uint64_t at, const struct air_ptr **place)
{
   const struct air_learned *k = learned_of(c, at);
   if (place)
      *place = k ? k->place : NULL;
   return k ? k->num : 0;
}

/* the places V, which comes in over an edge already seen, is into */
bool
air_learn_early(struct air_ctx *c, uint64_t at, const struct air_val *v)
{
   if (v->kind == AIR_VAL_PTR_SELECT)
      return air_learn_early(c, at, v->elems[0]) && air_learn_early(c, at, v->elems[1]);
   if (v->kind == AIR_VAL_PTR && v->ptr.class != AIR_PTR_NONE)
      place_of(c, at, &v->ptr, true);
   return !c->error[0];
}

/* the pointer in the memory FROM, into one of the places learned */
static struct air_val *
load_learned(struct air_ctx *c, struct air_ptr from, uint64_t at)
{
   static const struct air_type u32 = { .kind = AIR_TYPE_INT, .bits = 32 };
   nir_def *offset = air_load_ptr(c, from, &u32, 4);
   nir_def *which = air_learned_places(c, at, NULL) > 1 ? air_load_ptr(c, air_ptr_add(c, from, nir_imm_int(&c->b, 4)), &u32, 4) : NULL;
   return air_learned_pointer(c, at, which, offset);
}

static struct air_val *
load_pointer(struct air_ctx *c, struct air_ptr from, uint32_t at)
{
   if (learned_of(c, at))
      return load_learned(c, from, at);
   static const struct air_type u32 = { .kind = AIR_TYPE_INT, .bits = 32 };
   struct air_local_pointer *l = pointer_at(c, at);
   if (!l)
      return air_error(c, "instruction: a load from a local that holds a pointer and has not been written"), NULL;
   struct air_ptr p = l->ptr;
   if (p.class != AIR_PTR_NONE)
      p.offset = l->run_time ? air_load_ptr(c, from, &u32, 4) : nir_imm_int(&c->b, l->offset);
   return air_val_ptr(c, p);
}

/* A pointer loaded from, or stored at, an address only known when the shader runs (an array of textures put into a local, and read
 * by number): from now on every pointer in a local is one of a common list, with its numbers in memory. */
static void
learn_everywhere(struct air_ctx *c)
{
   const struct air_learned *k = learned_of(c, EVERYWHERE);
   if (k)
      return;
   struct air_locals *l = c->locals;
   l->learned = reralloc(l->mem_ctx, l->learned, struct air_learned, l->num_learned + 1);
   l->learned[l->num_learned++] = (struct air_learned) { .at = EVERYWHERE };
   for (unsigned i = 0; i < c->num_local_pointers; i++)
      if (c->local_pointers[i].ptr.class != AIR_PTR_NONE)
         place_of(c, EVERYWHERE, &c->local_pointers[i].ptr, false);
   l->again = true;
}

/* the members of a struct or the elements of an array, one after another */
static unsigned
parts_of(const struct air_type *t)
{
   return t->kind == AIR_TYPE_STRUCT ? t->num_members :
          t->kind == AIR_TYPE_ARRAY && t->count <= UINT16_MAX ? (unsigned)t->count : 0;
}

static const struct air_type *
part_of(struct air_ctx *c, const struct air_type *t, unsigned i, uint64_t *offset)
{
   if (t->kind == AIR_TYPE_STRUCT) {
      *offset = air_struct_member_offset(c->m, t, i);
      return t->members[i];
   }
   *offset = i * air_type_alloc_size(c->m, t->elem);
   return t->elem;
}

static bool
as_wide_as_a_pointer(const struct air_type *t)
{
   return t->kind == AIR_TYPE_INT && t->bits == 64;
}

/* one known about the whole aligns each part no better than its place in it */
static unsigned
align_of_part(unsigned align, uint64_t offset)
{
   return offset ? MIN2(align, (unsigned)(offset & -offset)) : align;
}

struct air_val *
air_local_load(struct air_ctx *c, struct air_ptr from, const struct air_type *type, unsigned align)
{
   uint32_t at;
   if (type->kind == AIR_TYPE_POINTER)
      return constant_offset(&from, &at) ? load_pointer(c, from, at) : (learn_everywhere(c), load_learned(c, from, EVERYWHERE));
   if (from.class == AIR_PTR_SCRATCH && as_wide_as_a_pointer(type) && constant_offset(&from, &at) && pointer_at(c, at))
      return load_pointer(c, from, at);   /* as a number of its width, which it was stored as or will be a pointer again */
   if (type->kind != AIR_TYPE_STRUCT && type->kind != AIR_TYPE_ARRAY) {
      nir_def *def = air_load_ptr(c, from, type, align);
      return def ? air_val_ssa(c, def) : NULL;
   }
   align = align ? align : air_type_abi_align(c->m, type);
   struct air_val *v = air_val_agg(c, parts_of(type));
   for (unsigned i = 0; i < v->num_elems; i++) {
      uint64_t offset;
      const struct air_type *part = part_of(c, type, i, &offset);
      v->elems[i] = air_local_load(c, air_ptr_add(c, from, nir_imm_int(&c->b, offset)), part, align_of_part(align, offset));
      if (!v->elems[i])
         return NULL;
   }
   return v;
}

bool
air_local_store(struct air_ctx *c, struct air_ptr to, const struct air_val *v, const struct air_type *type, unsigned align)
{
   uint32_t at;
   if (type->kind == AIR_TYPE_POINTER || air_is_pointer(v))
      return constant_offset(&to, &at) ? store_pointer(c, to, at, v) : (learn_everywhere(c), store_pointer(c, to, EVERYWHERE, v));
   if (to.class == AIR_PTR_SCRATCH && as_wide_as_a_pointer(type) && constant_offset(&to, &at) && pointer_at(c, at))
      return air_error(c, "instruction: a number stored into a local where it holds a pointer");
   if (v->kind == AIR_VAL_NONE)
      return true;   /* undefined: whatever is there */
   if (v->kind == AIR_VAL_SSA)
      return air_store_ptr(c, to, v->def, align);
   if (v->kind != AIR_VAL_AGG || v->num_elems != parts_of(type))
      return air_error(c, "instruction: a store of a value whose parts are not its type's");
   align = align ? align : air_type_abi_align(c->m, type);
   for (unsigned i = 0; i < v->num_elems; i++) {
      uint64_t offset;
      const struct air_type *part = part_of(c, type, i, &offset);
      if (v->elems[i] && !air_local_store(c, air_ptr_add(c, to, nir_imm_int(&c->b, offset)), v->elems[i], part,
                                          align_of_part(align, offset)))
         return false;
   }
   return true;
}

/* BYTES copied from one local to another: the numbers go with the bytes, and here goes what the table says of them */
bool
air_local_copy(struct air_ctx *c, struct air_ptr to, struct air_ptr from, uint64_t bytes)
{
   uint32_t src, dst;
   if (!c->num_local_pointers || to.class != AIR_PTR_SCRATCH || from.class != AIR_PTR_SCRATCH)
      return true;
   const bool from_known = constant_offset(&from, &src), to_known = constant_offset(&to, &dst);
   if (!from_known || !to_known) {
      /* a pointer goes to, or is written over from, a place only known when the shader runs */
      const uint32_t at = from_known ? src : dst;
      for (unsigned i = 0; i < c->num_local_pointers && (from_known || to_known); i++)
         if (c->local_pointers[i].at >= at && c->local_pointers[i].at - at < bytes)
            learn_everywhere(c);
      return true;
   }
   for (unsigned i = 0, known = c->num_local_pointers; i < known; i++) {
      const uint32_t at = c->local_pointers[i].at;
      if (at < src || at - src >= bytes)
         continue;
      nir_def *further = nir_imm_int(&c->b, at - src);
      struct air_val *v = load_pointer(c, air_ptr_add(c, from, further), at);
      if (!v || !store_pointer(c, air_ptr_add(c, to, further), dst + (at - src), v))
         return false;
   }
   return true;
}

/* Slots first, which cost a shader nothing. Memory where they refuse, and where they would have given a wrong answer; and memory
 * once more for whatever was learned of an address. */
nir_shader *
air_to_nir(void *mem_ctx, const void *bitcode, size_t size, const char *entry_point,
           const struct air_to_nir_options *options,
           const nir_shader_compiler_options *nir_options,
           struct air_shader_info *info, const char **error)
{
   struct air_locals locals = { .mem_ctx = ralloc_context(NULL) };
   const char *why = NULL;   /* the slots' refusal, and the memory's last */
   nir_shader *nir = NULL;
   for (unsigned attempt = 0; attempt < AIR_LOCAL_ATTEMPTS; attempt++) {
      const char *refusal = NULL;
      nir = air_translate_module(mem_ctx, bitcode, size, entry_point, options, nir_options, info, &refusal, &locals);
      const bool memory = !locals.again && !locals.in_memory && locals.met && (!nir || locals.crossed);
      if (refusal && !locals.again)
         why = why && strcmp(why, refusal) ? ralloc_asprintf(mem_ctx, "%s; and with it in memory: %s", why, refusal) : refusal;
      if (!locals.again && !memory)
         break;
      locals.in_memory |= memory;
      locals.again = false;
      ralloc_free(nir);
      nir = NULL;
   }
   if (!nir && !why)
      why = ralloc_strdup(mem_ctx, "instruction: a local whose pointers never settled");
   if (error)
      *error = nir ? NULL : why;
   ralloc_free(locals.mem_ctx);
   return nir;
}
