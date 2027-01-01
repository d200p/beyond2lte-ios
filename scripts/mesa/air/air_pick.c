/* SPDX-License-Identifier: MIT
 *
 * S10 port, round 179: which of an array of descriptors, when the instance alone decides it.
 *
 * Maps draws the cities of Flyover from four arrays of 16,384 buffers and textures in one argument buffer; the vertex function
 * takes `argBuffer.positionsBuffers[shared.meshConstants[iid].meshID]`, the fragment function the textures, by the instance
 * the vertex function hands on. Bifrost has nowhere to keep 16,384 textures and one draw reads three, so nothing of it is done
 * on the GPU: what is followed here, from the offset the shader computed back to the instance, is written down for the runtime
 * (struct air_argbuf_pick), which reads the same number in the program's memory before each draw (b2l_argbuf.h).
 *
 * Anything else that chooses a descriptor is no business of this file and is refused as it was.
 */
#include "air_private.h"

/* x = base + scale * of, in 32 bits */
struct straight {
   uint32_t base, scale;
   nir_scalar of;
   bool has;
};

static enum air_pick_by
same_for_an_instance(const struct air_ctx *c, nir_scalar s, const char **link)
{
   if (c->instance_id && s.def == c->instance_id)
      return AIR_PICK_INSTANCE;
   for (unsigned i = 0; i < c->num_flat_inputs; i++) {
      if (s.def == c->flat_inputs[i].def) {
         *link = c->flat_inputs[i].link;
         return AIR_PICK_INPUT;
      }
   }
   return AIR_PICK_NONE;
}

/* Widening and cutting back to 32 bits change nothing of a sum's low 32, which are all a set's offset has; a number that has
 * fewer bits than that is another matter, and stays what it is. */
static bool
straight_line(const struct air_ctx *c, nir_scalar s, unsigned depth, struct straight *out)
{
   struct straight x, y;
   const char *link;
   memset(out, 0, sizeof(*out));
   s = nir_scalar_chase_movs(s);
   if (nir_scalar_is_const(s)) {
      out->base = (uint32_t)nir_scalar_as_uint(s);
      return true;
   }
   if (depth < 16 && nir_scalar_is_alu(s) && !same_for_an_instance(c, s, &link)) {
      const nir_op op = nir_scalar_alu_op(s);
      switch (op) {
      case nir_op_iadd:
         if (!straight_line(c, nir_scalar_chase_alu_src(s, 0), depth + 1, &x) ||
             !straight_line(c, nir_scalar_chase_alu_src(s, 1), depth + 1, &y) || (x.has && y.has))
            return false;
         *out = x.has ? x : y;
         out->base = x.base + y.base;
         return true;
      case nir_op_imul:
      case nir_op_ishl:
         if (!straight_line(c, nir_scalar_chase_alu_src(s, 0), depth + 1, &x) ||
             !straight_line(c, nir_scalar_chase_alu_src(s, 1), depth + 1, &y))
            return false;
         if (op == nir_op_ishl) {
            if (y.has || y.base >= 32)
               return false;
            y.base = 1u << y.base;
         } else if (x.has && y.has) {
            return false;
         } else if (y.has) {
            const struct straight z = x;
            x = y;
            y = z;
         }
         *out = x;
         out->base = x.base * y.base;
         out->scale = x.scale * y.base;
         return true;
      case nir_op_i2i64:
      case nir_op_u2u64:
      case nir_op_i2i32:
      case nir_op_u2u32:
         if (nir_scalar_chase_alu_src(s, 0).def->bit_size >= 32)
            return straight_line(c, nir_scalar_chase_alu_src(s, 0), depth + 1, out);
         break;
      default:
         break;
      }
   }
   out->of = s;
   out->scale = 1;
   out->has = true;
   return true;
}

void
air_pick_flat_input(struct air_ctx *c, nir_def *def, const char *link)
{
   if (!link || def->num_components != 1 || def->bit_size != 32)
      return;
   c->flat_inputs = reralloc(c->mem_ctx, c->flat_inputs, struct air_flat_input, c->num_flat_inputs + 1);
   c->flat_inputs[c->num_flat_inputs++] = (struct air_flat_input){ .def = def, .link = link };
}

bool
air_same_pick(const struct air_argbuf_pick *a, const struct air_argbuf_pick *b)
{
   return a->by == b->by && (a->by == AIR_PICK_NONE ||
          (a->set == b->set && a->steps == b->steps && !memcmp(a->path, b->path, a->steps * sizeof(a->path[0])) &&
           a->offset == b->offset && a->stride == b->stride && a->scale == b->scale && a->first == b->first &&
           a->end == b->end && (a->by != AIR_PICK_INPUT || !strcmp(a->link, b->link))));
}

/* `offset`, a byte of a set, as `*base` plus what `*pick` says of the instance; false: it is not of that shape.
 * (.first and .end are the caller's, who knows the array.) */
bool
air_pick(const struct air_ctx *c, nir_def *offset, uint64_t *base, struct air_argbuf_pick *pick)
{
   struct straight at, word;
   memset(pick, 0, sizeof(*pick));
   if (!straight_line(c, nir_get_scalar(offset, 0), 0, &at) || !at.has || !at.scale || at.of.def->bit_size != 32 ||
       at.of.def->parent_instr->type != nir_instr_type_intrinsic)
      return false;
   const nir_intrinsic_instr *load = nir_instr_as_intrinsic(at.of.def->parent_instr);
   const bool device = load->intrinsic == nir_intrinsic_load_ssbo;
   if ((!device && load->intrinsic != nir_intrinsic_load_ubo) || !nir_src_is_const(load->src[0]) ||
       !straight_line(c, nir_get_scalar(load->src[1].ssa, 0), 0, &word) || !word.has)
      return false;
   pick->by = same_for_an_instance(c, word.of, &pick->link);
   if (!pick->by)
      return false;

   /* the buffer the number is in; one the shader may write has the number only when it has run */
   const uint64_t binding = nir_src_as_uint(load->src[0]);
   const struct air_resource *from = NULL;
   for (unsigned i = 0; i < c->info->num_resources && !from; i++) {
      const struct air_resource *r = &c->info->resources[i];
      if (r->kind == (device ? AIR_RESOURCE_DEVICE_BUFFER : AIR_RESOURCE_CONSTANT_BUFFER) && r->index == binding)
         from = r;
   }
   if (!from || from->write || from->pick.by) {
      pick->by = AIR_PICK_NONE;
      return false;
   }
   pick->set = from->argbuf_set != ~0u ? from->argbuf_set : from->index;
   pick->steps = from->argbuf_set != ~0u ? from->argbuf_steps : 0;
   memcpy(pick->path, from->argbuf_path, pick->steps * sizeof(pick->path[0]));
   pick->offset = word.base + 4 * at.of.comp;
   pick->stride = word.scale;
   pick->scale = at.scale;
   *base = at.base;
   return true;
}
