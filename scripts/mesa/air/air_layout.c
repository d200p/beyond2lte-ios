/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

/*
 * Sizes and alignments from the module's datalayout string, by LLVM's rules
 * (LangRef, "Data Layout"). Every AIR module of iOS 16.5 has the same layout,
 * but it is read rather than assumed: GEP offsets are computed from it, and
 * a wrong offset is a wrong read.
 */

#include "air_module.h"

#include <stdlib.h>
#include <string.h>

#include "util/macros.h"
#include "util/u_math.h"

/* Calls fn for each i, f or v entry of the datalayout string, in order,
 * until it returns true. */
static void
layout_each(const char *s, bool (*fn)(void *data, char kind, unsigned bits, unsigned abi), void *data)
{
   while (s && *s) {
      const char *end = strchr(s, '-');
      size_t len = end ? (size_t)(end - s) : strlen(s);
      if (len > 1 && (s[0] == 'i' || s[0] == 'f' || s[0] == 'v') && s[1] >= '0' && s[1] <= '9') {
         char *q;
         unsigned b = strtoul(s + 1, &q, 10);
         unsigned abi = (*q == ':') ? strtoul(q + 1, NULL, 10) : b;
         if (fn(data, s[0], b, abi))
            return;
      }
      s += len + (end != NULL);
   }
}

static bool
layout_keep(void *data, char kind, unsigned bits, unsigned abi)
{
   struct air_module *m = data;
   if (m->num_layout == ARRAY_SIZE(m->layout)) {
      m->layout_overflow = true;
      return true;
   }
   m->layout[m->num_layout++] = (struct air_layout_entry){ kind, bits, abi };
   return false;
}

void
air_layout_read(struct air_module *m)
{
   m->num_layout = 0;
   m->layout_overflow = false;
   layout_each(m->datalayout, layout_keep, m);
}

struct layout_search {
   char kind;
   unsigned bits;
   bool found;
   unsigned abi, best_bigger, best_bigger_bits, largest, largest_bits;
};

static bool
layout_match(void *data, char kind, unsigned b, unsigned abi)
{
   struct layout_search *q = data;
   if (kind != q->kind)
      return false;
   if (b == q->bits) {
      q->found = true;
      q->abi = abi;
      return true;
   }
   if (b > q->bits && b < q->best_bigger_bits) {
      q->best_bigger_bits = b;
      q->best_bigger = abi;
   }
   if (b > q->largest_bits) {
      q->largest_bits = b;
      q->largest = abi;
   }
   return false;
}

static unsigned
layout_lookup(const struct air_module *m, char kind, unsigned bits, bool *found)
{
   struct layout_search q = { .kind = kind, .bits = bits, .best_bigger_bits = ~0u };
   if (m->layout_overflow) {
      layout_each(m->datalayout, layout_match, &q);
   } else {
      for (unsigned i = 0; i < m->num_layout; i++)
         if (layout_match(&q, m->layout[i].kind, m->layout[i].bits, m->layout[i].abi_bits))
            break;
   }
   *found = q.found;
   if (q.found)
      return q.abi;
   unsigned best_bigger = q.best_bigger, best_bigger_bits = q.best_bigger_bits;
   unsigned largest = q.largest, largest_bits = q.largest_bits;
   /* What the string leaves out has LLVM's own value (its reference, "Data Layout"). Metal's compiler writes all of
    * these; a clang told another target does not, and an i32 was as wide as the i64 the string did name. */
   if (kind == 'i' && (bits == 1 || bits == 8 || bits == 16 || bits == 32)) {
      *found = true;
      return MAX2(bits, 8);
   }
   if (kind == 'i') {
      /* the smallest wider integer's, or failing that the widest */
      if (best_bigger_bits != ~0u)
         return best_bigger;
      if (largest_bits)
         return largest;
   }
   return 0;
}

unsigned
air_type_bit_size(const struct air_type *t)
{
   switch (t->kind) {
   case AIR_TYPE_INT: return t->bits;
   case AIR_TYPE_HALF:
   case AIR_TYPE_BFLOAT: return 16;
   case AIR_TYPE_FLOAT: return 32;
   case AIR_TYPE_DOUBLE: return 64;
   case AIR_TYPE_POINTER: return 64;
   case AIR_TYPE_VECTOR: return air_type_bit_size(t->elem);
   default: return 0;
   }
}

static uint64_t
store_size(const struct air_module *m, const struct air_type *t)
{
   switch (t->kind) {
   case AIR_TYPE_VECTOR:
      return DIV_ROUND_UP(t->count * air_type_bit_size(t->elem), 8);
   case AIR_TYPE_ARRAY:
   case AIR_TYPE_STRUCT:
      return air_type_alloc_size(m, t);
   default:
      return DIV_ROUND_UP(air_type_bit_size(t), 8);
   }
}

unsigned
air_type_abi_align(const struct air_module *m, const struct air_type *t)
{
   bool found;
   switch (t->kind) {
   case AIR_TYPE_INT: {
      unsigned a = layout_lookup(m, 'i', t->bits, &found);
      return a ? a / 8 : MAX2(1, util_next_power_of_two(DIV_ROUND_UP(t->bits, 8)));
   }
   case AIR_TYPE_HALF:
   case AIR_TYPE_BFLOAT:
   case AIR_TYPE_FLOAT:
   case AIR_TYPE_DOUBLE: {
      unsigned bits = air_type_bit_size(t);
      unsigned a = layout_lookup(m, 'f', bits, &found);
      return found ? a / 8 : bits / 8;
   }
   case AIR_TYPE_POINTER:
      return 8; /* p:64:64:64 */
   case AIR_TYPE_VECTOR: {
      unsigned bits = t->count * air_type_bit_size(t->elem);
      unsigned a = layout_lookup(m, 'v', bits, &found);
      if (found)
         return a / 8;
      return MAX2(1, util_next_power_of_two64(store_size(m, t)));
   }
   case AIR_TYPE_ARRAY:
      return air_type_abi_align(m, t->elem);
   case AIR_TYPE_STRUCT: {
      if (t->packed)
         return 1;
      unsigned a = 1;
      for (unsigned i = 0; i < t->num_members; i++)
         a = MAX2(a, air_type_abi_align(m, t->members[i]));
      return a;
   }
   default:
      return 1;
   }
}

uint64_t
air_struct_member_offset(const struct air_module *m, const struct air_type *t, unsigned n)
{
   uint64_t off = 0;
   for (unsigned i = 0; i < t->num_members; i++) {
      const struct air_type *mt = t->members[i];
      if (!t->packed)
         off = ALIGN_NPOT(off, air_type_abi_align(m, mt));
      if (i == n)
         return off;
      off += air_type_alloc_size(m, mt);
   }
   return off;
}

uint64_t
air_type_alloc_size(const struct air_module *m, const struct air_type *t)
{
   switch (t->kind) {
   case AIR_TYPE_ARRAY:
      return t->count * air_type_alloc_size(m, t->elem);
   case AIR_TYPE_STRUCT: {
      uint64_t end = air_struct_member_offset(m, t, t->num_members);
      return ALIGN_NPOT(end, air_type_abi_align(m, t));
   }
   default:
      return ALIGN_NPOT(store_size(m, t), air_type_abi_align(m, t));
   }
}
