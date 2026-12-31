/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

/*
 * S10 port, round 177: what a [[stitchable]] function takes and returns, as its
 * source said it.
 *
 * MTLFunction's -returnType and -arguments are asked of such functions before
 * they are joined into one (newLibraryWithStitchedDescriptor:): SwiftUI's
 * drawing engine looks at each argument of an app's own shader, and Core Image
 * stops the program when a kernel answers neither. Apple's compiler service
 * works both out when it compiles for a GPU of Apple's; the same facts are in
 * the module's metadata, where the front end wrote them:
 *
 *    !air.visible = !{ !{ function, outputs, inputs, stitching }, ... }
 *    stitching:  !{ !"air.stitching_info", <type of the result, or null>, <argument>... }
 *    argument:   !{ !"air.stitching_argument", <type>, !"name" }     (no name: made by stitching)
 *    type:       !{ !"air.stitching_type", <description>, <four helper functions> }
 *    description, always with size and alignment first:
 *       !{ !"air.float_type", i32 4, i32 4, x }
 *       !{ !"air.vector_type", size, align, x, element, count }
 *       !{ !"air.matrix_type", size, align, x, element, columns, rows }
 *       !{ !"air.array_type", size, align, x, element, count }
 *       !{ !"air.pointer_type", size, align, x, element }      (a reference: air.lvalue_reference_type)
 *       !{ !"air.struct_type", size, align, x, !"its name", !{ field... } }
 *       !{ !"air.texture_2d_type", size, align, x, texel, !"sample" }
 *    field:      !{ !"air.record_field", offset, align, description, !"name", x }
 *
 * `inputs` is not this: there the compiler has already taken the structs apart.
 * The shapes are those HakiOS found (tools/ios27/metal2/AirReflect.h, MIT);
 * air.void_type is RenderBox's.
 *
 * What is not one of these is refused with its name: a wrong type would be
 * believed.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "air_module.h"
#include "nir_air.h"
#include "util/macros.h"
#include "util/ralloc.h"

#define MOST_TYPES 4096   /* of one function: a node may be used many times over */
#define MOST_DEEP  16

struct reading {
   struct air_signature *s;
   unsigned cap_types, cap_fields;
   const char *error;
};

static uint32_t PRINTFLIKE(2, 3)
refuse(struct reading *r, const char *fmt, ...)
{
   if (!r->error) {
      va_list ap;
      va_start(ap, fmt);
      r->error = ralloc_vasprintf(r->s, fmt, ap);
      va_end(ap);
   }
   return AIR_NO_TYPE;
}

static const struct air_md *
operand(const struct air_md *n, unsigned i)
{
   return n && n->kind == AIR_MD_NODE && i < n->num_ops ? n->ops[i] : NULL;
}

static const char *
text(const struct air_md *n, unsigned i)
{
   const struct air_md *d = operand(n, i);
   return d && d->kind == AIR_MD_STRING ? air_md_string(d) : NULL;
}

static bool
number(const struct air_md *n, unsigned i, uint32_t *out)
{
   const struct air_md *d = operand(n, i);
   uint64_t v;
   if (!d || d->kind != AIR_MD_VALUE || !air_const_uint(d->value, &v) || v > UINT32_MAX)
      return false;
   *out = v;
   return true;
}

static bool
is(const struct air_md *n, const char *tag)
{
   const char *s = text(n, 0);
   return s && !strcmp(s, tag);
}

/* room for `n` more fields in a row, and where they begin */
static uint32_t
fields(struct reading *r, unsigned n)
{
   struct air_signature *s = r->s;
   if (n == 0)
      return s->num_fields;
   if (n > MOST_TYPES || s->num_fields + n > MOST_TYPES)
      return refuse(r, "more than %u fields", MOST_TYPES);
   if (s->num_fields + n > r->cap_fields) {
      r->cap_fields = MAX2(r->cap_fields * 2, s->num_fields + n);
      s->fields = reralloc(s, s->fields, struct air_signature_field, r->cap_fields);
   }
   memset(&s->fields[s->num_fields], 0, n * sizeof(s->fields[0]));
   s->num_fields += n;
   return s->num_fields - n;
}

static uint32_t
add(struct reading *r, const struct air_signature_type *t)
{
   struct air_signature *s = r->s;
   if (s->num_types == MOST_TYPES)
      return refuse(r, "more than %u types", MOST_TYPES);
   if (s->num_types == r->cap_types) {
      r->cap_types = MAX2(r->cap_types * 2, 16);
      s->types = reralloc(s, s->types, struct air_signature_type, r->cap_types);
   }
   s->types[s->num_types] = *t;
   return s->num_types++;
}

/* Metal's numbers for its types (MTLDataType); a vector's follow its element's */
static const struct { const char *name; uint32_t type; } numbers[] = {
   { "float", 3 }, { "half", 16 }, { "int", 29 }, { "uint", 33 }, { "short", 37 }, { "ushort", 41 },
   { "char", 45 }, { "uchar", 49 }, { "bool", 53 }, { "long", 81 }, { "ulong", 85 }, { "void", 61 },
};

/* MTLTextureType */
static const struct { const char *name; uint32_t type; } shapes[] = {
   { "1d", 0 }, { "1d_array", 1 }, { "2d", 2 }, { "2d_array", 3 }, { "2d_ms", 4 }, { "cube", 5 },
   { "cube_array", 6 }, { "3d", 7 }, { "2d_ms_array", 8 }, { "buffer", 9 },
};

static uint32_t
type_of(struct reading *r, const struct air_md *n, unsigned deep)
{
   struct air_signature_type t = { .element = AIR_NO_TYPE };
   const char *whole = text(n, 0);
   char kind[48];

   if (deep > MOST_DEEP)
      return refuse(r, "types inside types inside types");
   if (!whole || strncmp(whole, "air.", 4) || !number(n, 1, &t.size) || !number(n, 2, &t.align))
      return refuse(r, "a type without a name or a size");
   const size_t length = strlen(whole);
   if (length < 4 + 5 + 1 || length - 9 >= sizeof(kind) || strcmp(whole + length - 5, "_type"))
      return refuse(r, "a type %s", whole);
   memcpy(kind, whole + 4, length - 9);
   kind[length - 9] = 0;

   for (unsigned i = 0; i < ARRAY_SIZE(numbers); i++) {
      if (!strcmp(kind, numbers[i].name)) {
         t.data_type = numbers[i].type;
         return add(r, &t);
      }
   }
   if (!strcmp(kind, "vector") || !strcmp(kind, "matrix")) {
      const char *element = text(operand(n, 4), 0);
      uint32_t base = 0, count = 0, rows = 0;
      for (unsigned i = 0; element && i < ARRAY_SIZE(numbers) - 1; i++) {
         const size_t l = strlen(numbers[i].name);
         if (!strncmp(element, "air.", 4) && !strncmp(element + 4, numbers[i].name, l) && !strcmp(element + 4 + l, "_type"))
            base = numbers[i].type;
      }
      if (!base || !number(n, 5, &count) || count < 2 || count > 4)
         return refuse(r, "a %s of %s", kind, element ? element : "nothing");
      if (!strcmp(kind, "vector")) {
         t.data_type = base + count - 1;
         return add(r, &t);
      }
      if ((base != 3 && base != 16) || !number(n, 6, &rows) || rows < 2 || rows > 4)
         return refuse(r, "a matrix of %s", element);
      t.data_type = (base == 3 ? 7 : 20) + (count - 2) * 3 + rows - 2;
      return add(r, &t);
   }
   if (!strcmp(kind, "sampler")) {
      t.data_type = 59;
      return add(r, &t);
   }
   if (!strcmp(kind, "array") || !strcmp(kind, "pointer") || !strcmp(kind, "lvalue_reference")) {
      t.data_type = kind[0] == 'a' ? 2 : 60;
      if (t.data_type == 2 && !number(n, 5, &t.count))
         return refuse(r, "an array without a length");
      t.element = type_of(r, operand(n, 4), deep + 1);
      return t.element != AIR_NO_TYPE ? add(r, &t) : AIR_NO_TYPE;
   }
   if (!strcmp(kind, "struct")) {
      const struct air_md *list = operand(n, 5);
      t.data_type = 1;
      t.name = ralloc_strdup(r->s, text(n, 4) ? text(n, 4) : "");
      if (!list || list->kind != AIR_MD_NODE)
         return refuse(r, "a struct %s without fields", t.name);
      /* (its fields in a row, before those of the structs inside it) */
      t.num_fields = list->num_ops;
      t.first_field = fields(r, list->num_ops);
      for (unsigned i = 0; t.first_field != AIR_NO_TYPE && i < list->num_ops; i++) {
         const struct air_md *f = list->ops[i];
         struct air_signature_field field = { .name = ralloc_strdup(r->s, text(f, 4) ? text(f, 4) : "") };
         if (!is(f, "air.record_field") || !number(f, 1, &field.offset))
            return refuse(r, "a field of %s", t.name);
         field.type = type_of(r, operand(f, 3), deep + 1);
         if (field.type == AIR_NO_TYPE)
            return AIR_NO_TYPE;
         r->s->fields[t.first_field + i] = field;
      }
      return t.first_field != AIR_NO_TYPE ? add(r, &t) : AIR_NO_TYPE;
   }
   if (!strncmp(kind, "texture_", 8) || !strncmp(kind, "depth_", 6)) {
      const char *access = text(n, 5);
      bool known = false;
      t.data_type = 58;
      t.depth = kind[0] == 'd';
      for (unsigned i = 0; i < ARRAY_SIZE(shapes); i++) {
         if (!strcmp(kind + (t.depth ? 6 : 8), shapes[i].name)) {
            t.texture_type = shapes[i].type;
            known = true;
         }
      }
      if (!known || !access)
         return refuse(r, "a texture %s", kind);
      /* MTLBindingAccess: read (and sample), both, write */
      t.access = !strcmp(access, "write") ? 2 : !strcmp(access, "read_write") ? 1 : 0;
      t.element = type_of(r, operand(n, 4), deep + 1);
      return t.element != AIR_NO_TYPE ? add(r, &t) : AIR_NO_TYPE;
   }
   return refuse(r, "a type %s", whole);
}

static uint32_t
stitching_type(struct reading *r, const struct air_md *n)
{
   return is(n, "air.stitching_type") ? type_of(r, operand(n, 1), 0) : refuse(r, "an argument without a type");
}

const struct air_signature *
air_module_signature_of(void *mem_ctx, const struct air_module *m, const char *name, const char **error)
{
   const struct air_md *info = NULL;

   *error = NULL;
   for (unsigned i = 0; i < m->num_named_md; i++) {
      const struct air_named_md *list = &m->named_md[i];
      if (strcmp(list->name, "air.visible"))
         continue;
      for (unsigned k = 0; k < list->num_ops; k++) {
         const struct air_md *fn = operand(list->ops[k], 0);
         const char *is_name = fn && fn->kind == AIR_MD_VALUE && fn->value ? fn->value->name : NULL;
         /* (a library's entry may have another name than its module's only function) */
         if (list->num_ops == 1 || (is_name && name && !strcmp(is_name, name)))
            info = operand(list->ops[k], 3);
      }
   }
   if (!is(info, "air.stitching_info"))
      return NULL;   /* not a stitchable function: nothing to say, and no fault */

   struct reading r = { .s = rzalloc(mem_ctx, struct air_signature) };
   struct air_signature *s = r.s;
   s->returns = AIR_NO_TYPE;
   s->num_arguments = info->num_ops > 2 ? info->num_ops - 2 : 0;
   s->first_argument = fields(&r, s->num_arguments);
   if (operand(info, 1))
      s->returns = stitching_type(&r, info->ops[1]);
   for (unsigned i = 0; !r.error && i < s->num_arguments; i++) {
      const struct air_md *a = operand(info, i + 2);
      struct air_signature_field f = { .name = ralloc_strdup(s, text(a, 2) ? text(a, 2) : "") };
      f.type = is(a, "air.stitching_argument") ? stitching_type(&r, operand(a, 1)) : refuse(&r, "argument %u", i);
      s->fields[s->first_argument + i] = f;
   }
   if (r.error) {
      *error = ralloc_strdup(mem_ctx, r.error);
      ralloc_free(s);
      return NULL;
   }
   return s;
}
