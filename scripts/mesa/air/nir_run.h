/* SPDX-License-Identifier: MIT
 *
 * S10 port, round 177: runs a compute shader's NIR, one thread, with memory. NIR's own constant folding (air2nir --eval) follows no
 * number through a buffer, a local kept in scratch or a loop of unknown length, which is where the translation of pointers shows.
 * Every operation is NIR's own (nir_eval_const_opcode); this only walks the blocks. A buffer has NIR_RUN_BYTES bytes, byte k of
 * buffer b being (7k + 13 + 31b) mod 256 before; a texture that is read or sampled gives (100 + its index, the first two numbers of
 * the place asked for, 1 + the level or sample of a read by texel), an image the texel the shader wrote or (200 + its unit, ..., 1).
 * The thread is the first of everything; a texture is 16 in every direction, of 4 levels (round 179).
 */
#pragma once
#include "nir.h"
#include "nir_builder.h"
#include "nir_constant_expressions.h"

#define NIR_RUN_BYTES 4096
#define NIR_RUN_BUFFERS 32

struct run_texel {
   uint64_t unit, x, y;             /* the unit's number + 1 */
   unsigned bits;
   nir_const_value value[4];
};

struct nir_run {
   struct run_texel texels[256];    /* the last ones written */
   unsigned num_texels;
   uint8_t buffer[NIR_RUN_BUFFERS][NIR_RUN_BYTES], scratch[65536], shared[65536];
   uint32_t size[NIR_RUN_BUFFERS];
   uint32_t workgroup[3];           /* of the one thread */
   const uint8_t *constants;        /* the shader's own table */
   unsigned constant_bytes;
   char why[200];
   unsigned steps;
};

/* Told before a run, of a shader with several threadgroup buffers (air_shader_info): threadgroup_places and threadgroup_arg_base. The
 * runtime's part is played here: buffer n begins 1024 n past the base. */
static unsigned nir_run_places, nir_run_places_base;

static bool
run_stop(struct nir_run *r, const char *what, const char *name)
{
   if (!r->why[0])
      snprintf(r->why, sizeof(r->why), "%s %s", what, name ? name : "");
   return false;
}

static uint8_t *
run_memory(struct nir_run *r, unsigned kind, uint64_t binding, uint64_t at, unsigned bytes)
{
   static uint8_t none[256];
   if (kind == 0)
      return binding < NIR_RUN_BUFFERS && at + bytes <= NIR_RUN_BYTES ? r->buffer[binding] + at : (memset(none, 0, sizeof(none)), none);
   uint8_t *m = kind == 1 ? r->scratch : r->shared;
   if (at + bytes > 65536) {
      run_stop(r, "past the end of", kind == 1 ? "scratch" : "the threadgroup's memory");
      return none;
   }
   return m + at;
}

static void
run_read(nir_const_value *to, const uint8_t *from, unsigned n, unsigned bits)
{
   for (unsigned i = 0; i < n; i++) {
      to[i].u64 = 0;
      memcpy(&to[i], from + i * bits / 8, bits / 8);
   }
}

static bool
run_intrinsic(struct nir_run *r, nir_intrinsic_instr *in, nir_const_value (*v)[NIR_MAX_VEC_COMPONENTS])
{
#define SRC(i) v[in->src[i].ssa->index]
#define NUM(i, c) nir_const_value_as_uint(SRC(i)[c], in->src[i].ssa->bit_size)
   nir_const_value *d = nir_intrinsic_infos[in->intrinsic].has_dest ? v[in->def.index] : NULL;
   const unsigned n = d ? in->def.num_components : 0, bits = d ? in->def.bit_size : 0;
   switch (in->intrinsic) {
   case nir_intrinsic_load_ubo:
   case nir_intrinsic_load_ssbo:
      run_read(d, run_memory(r, 0, NUM(0, 0), NUM(1, 0), n * bits / 8), n, bits);
      return true;
   case nir_intrinsic_load_constant:
      if (NUM(0, 0) + nir_intrinsic_base(in) + n * bits / 8 > r->constant_bytes)
         return run_stop(r, "past the end of", "the shader's table");
      run_read(d, r->constants + NUM(0, 0) + nir_intrinsic_base(in), n, bits);
      return true;
   case nir_intrinsic_load_scratch:
      run_read(d, run_memory(r, 1, 0, NUM(0, 0), n * bits / 8), n, bits);
      return true;
   case nir_intrinsic_load_shared:
      run_read(d, run_memory(r, 2, 0, NUM(0, 0) + nir_intrinsic_base(in), n * bits / 8), n, bits);
      return true;
   case nir_intrinsic_store_ssbo:
   case nir_intrinsic_store_scratch:
   case nir_intrinsic_store_shared: {
      const bool ssbo = in->intrinsic == nir_intrinsic_store_ssbo, shared = in->intrinsic == nir_intrinsic_store_shared;
      const unsigned b = in->src[0].ssa->bit_size / 8, comps = in->src[0].ssa->num_components;
      uint8_t *to = run_memory(r, ssbo ? 0 : shared ? 2 : 1, ssbo ? NUM(1, 0) : 0,
                               NUM(ssbo ? 2 : 1, 0) + (shared ? nir_intrinsic_base(in) : 0), comps * b);
      for (unsigned i = 0; i < comps; i++)
         if (nir_intrinsic_write_mask(in) & (1u << i))
            memcpy(to + i * b, &SRC(0)[i], b);
      return true;
   }
   case nir_intrinsic_get_ssbo_size:
      d[0].u64 = NUM(0, 0) < NIR_RUN_BUFFERS ? r->size[NUM(0, 0)] : 0;
      return true;
   case nir_intrinsic_decl_reg:
      memset(d, 0, sizeof(v[0]));
      return true;
   case nir_intrinsic_load_reg:
      memcpy(d, SRC(0), sizeof(v[0]));
      return true;
   case nir_intrinsic_store_reg:
      for (unsigned i = 0; i < in->src[0].ssa->num_components; i++)
         if (nir_intrinsic_write_mask(in) & (1u << i))
            SRC(1)[i] = SRC(0)[i];
      return true;
   case nir_intrinsic_load_workgroup_id:
   case nir_intrinsic_load_global_invocation_id:
      for (unsigned i = 0; i < n; i++)
         d[i].u64 = r->workgroup[i];
      return true;
   case nir_intrinsic_load_local_invocation_id:
   case nir_intrinsic_load_local_invocation_index:
   case nir_intrinsic_load_subgroup_invocation:
   case nir_intrinsic_load_subgroup_id:
      memset(d, 0, sizeof(v[0]));
      return true;
   case nir_intrinsic_load_num_workgroups:
   case nir_intrinsic_load_workgroup_size:
   case nir_intrinsic_load_subgroup_size:
   case nir_intrinsic_image_size:
      for (unsigned i = 0; i < n; i++)
         d[i].u64 = in->intrinsic == nir_intrinsic_image_size ? 16 : in->intrinsic == nir_intrinsic_load_num_workgroups ? 1 : 8;
      return true;
   case nir_intrinsic_load_vertex_id:
   case nir_intrinsic_load_instance_id:         /* a vertex function that writes buffers: the second of a draw from 1 */
   case nir_intrinsic_load_base_instance:
      d[0].u64 = 1;
      return true;
   case nir_intrinsic_read_first_invocation:
   case nir_intrinsic_reduce:                   /* of one thread */
   case nir_intrinsic_inclusive_scan:
   case nir_intrinsic_quad_broadcast:
      memcpy(d, SRC(0), sizeof(v[0]));
      return true;
   case nir_intrinsic_ballot:
      memset(d, 0, sizeof(v[0]));
      d[0].u64 = SRC(0)[0].b;
      return true;
   case nir_intrinsic_load_num_subgroups:
      d[0].u64 = 1;
      return true;
   case nir_intrinsic_load_ssbo_address:
      d[0].u64 = (NUM(0, 0) + 1) << 32 | NUM(1, 0);
      return true;
   case nir_intrinsic_barrier:
      return true;
   case nir_intrinsic_image_store: {            /* kept, for a load of the same unit and texel */
      struct run_texel *at = &r->texels[r->num_texels++ % ARRAY_SIZE(r->texels)];
      at->unit = 1 + NUM(0, 0);
      at->x = NUM(1, 0);
      at->y = NUM(1, 1);
      at->bits = in->src[3].ssa->bit_size;
      memcpy(at->value, SRC(3), sizeof(at->value));
      return true;
   }
   case nir_intrinsic_image_load:
      memset(d, 0, sizeof(v[0]));
      for (unsigned k = 0; k < ARRAY_SIZE(r->texels); k++) {
         const struct run_texel *at = &r->texels[(r->num_texels + ARRAY_SIZE(r->texels) - 1 - k) % ARRAY_SIZE(r->texels)];
         if (at->unit != 1 + NUM(0, 0) || at->x != NUM(1, 0) || at->y != NUM(1, 1) || at->bits != bits)
            continue;
         memcpy(d, at->value, sizeof(at->value));
         return true;
      }
      for (unsigned i = 0; i < n; i++)
         d[i] = nir_const_value_for_float(i == 0 ? 200.0 + NUM(0, 0) : i < 3 ? (double)(int32_t)NUM(1, i - 1) : 1.0, bits);
      return true;
   default:
      return run_stop(r, "no answer for", nir_intrinsic_infos[in->intrinsic].name);
   }
}

static bool
run_tex(struct nir_run *r, nir_tex_instr *t, nir_const_value (*v)[NIR_MAX_VEC_COMPONENTS])
{
   unsigned index = t->texture_index;
   double at[2] = { 0, 0 }, level = 0;
   for (unsigned i = 0; i < t->num_srcs; i++) {
      nir_def *s = t->src[i].src.ssa;
      if (t->src[i].src_type == nir_tex_src_texture_offset)
         index += nir_const_value_as_uint(v[s->index][0], s->bit_size);
      if (t->src[i].src_type == nir_tex_src_coord)
         for (unsigned k = 0; k < MIN2(s->num_components, 2); k++)
            at[k] = t->op == nir_texop_txf || t->op == nir_texop_txf_ms ? (double)nir_const_value_as_int(v[s->index][k], s->bit_size)
                                           : nir_const_value_as_float(v[s->index][k], s->bit_size);
      if ((t->op == nir_texop_txf && t->src[i].src_type == nir_tex_src_lod) || t->src[i].src_type == nir_tex_src_ms_index)
         level = nir_const_value_as_int(v[s->index][0], s->bit_size);
   }
   memset(v[t->def.index], 0, sizeof(v[0]));
   if (t->op == nir_texop_txs || t->op == nir_texop_query_levels) {
      for (unsigned i = 0; i < t->def.num_components; i++)
         v[t->def.index][i].u64 = t->op == nir_texop_txs ? 16 : 4;
      return true;
   }
   if (nir_tex_instr_is_query(t))
      return run_stop(r, "no answer for", "a question about a texture");
   for (unsigned i = 0; i < t->def.num_components; i++)
      v[t->def.index][i] = nir_const_value_for_float(i == 0 ? 100.0 + index : i < 3 ? at[i - 1] : 1.0 + level, t->def.bit_size);
   return true;
}

static void
run_alu(nir_alu_instr *a, nir_const_value (*v)[NIR_MAX_VEC_COMPONENTS])
{
   const nir_op_info *info = &nir_op_infos[a->op];
   nir_const_value src[NIR_MAX_VEC_COMPONENTS][NIR_MAX_VEC_COMPONENTS], *srcs[NIR_MAX_VEC_COMPONENTS];
   unsigned bits = !nir_alu_type_get_type_size(info->output_type) ? a->def.bit_size : 0;
   memset(src, 0, sizeof(src));
   for (unsigned i = 0; i < info->num_inputs; i++) {
      if (!bits && !nir_alu_type_get_type_size(info->input_types[i]))
         bits = a->src[i].src.ssa->bit_size;
      for (unsigned k = 0; k < nir_ssa_alu_instr_src_components(a, i); k++)
         src[i][k] = v[a->src[i].src.ssa->index][a->src[i].swizzle[k]];
      srcs[i] = src[i];
   }
   memset(v[a->def.index], 0, sizeof(v[0]));
   nir_eval_const_opcode(a->op, v[a->def.index], a->def.num_components, bits ? bits : 32, srcs, 0);
}

/* false: r->why says what stopped it */
static bool
nir_run(nir_shader *nir, struct nir_run *r)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   r->constants = nir->constant_data;
   r->constant_bytes = nir->constant_data_size;
   nir_index_ssa_defs(impl);
   nir_metadata_require(impl, nir_metadata_block_index);
   nir_const_value(*v)[NIR_MAX_VEC_COMPONENTS] = calloc(impl->ssa_alloc + 1, sizeof(*v));
   nir_block *at = nir_start_block(impl), *from = NULL;
   while (at != impl->end_block && !r->why[0]) {
      /* the phis of a block all read before any is written */
      nir_const_value now[64][NIR_MAX_VEC_COMPONENTS];
      unsigned n = 0, k = 0;
      nir_foreach_phi(phi, at)
         nir_foreach_phi_src(s, phi)
            if (s->pred == from && n < 64)
               memcpy(now[n++], v[s->src.ssa->index], sizeof(now[0]));
      nir_foreach_phi(phi, at)
         if (k < n)
            memcpy(v[phi->def.index], now[k++], sizeof(now[0]));
      nir_foreach_instr(i, at) {
         if (++r->steps > 1000000)
            run_stop(r, "it does not end", NULL);
         switch (i->type) {
         case nir_instr_type_alu:
            run_alu(nir_instr_as_alu(i), v);
            break;
         case nir_instr_type_intrinsic:
            run_intrinsic(r, nir_instr_as_intrinsic(i), v);
            break;
         case nir_instr_type_tex:
            run_tex(r, nir_instr_as_tex(i), v);
            break;
         case nir_instr_type_load_const:
            memcpy(v[nir_instr_as_load_const(i)->def.index], nir_instr_as_load_const(i)->value,
                   nir_instr_as_load_const(i)->def.num_components * sizeof(nir_const_value));
            break;
         case nir_instr_type_undef:   /* told from a zero */
            for (unsigned c = 0; c < nir_instr_as_undef(i)->def.num_components; c++)
               v[nir_instr_as_undef(i)->def.index][c].u64 =
                  nir_instr_as_undef(i)->def.bit_size == 1 ? 1 : 0xdeadbeefdeadbeefull >> (64 - nir_instr_as_undef(i)->def.bit_size);
            break;
         case nir_instr_type_phi:
         case nir_instr_type_jump:
            break;
         default:
            run_stop(r, "an instruction it does not know", NULL);
         }
         if (r->why[0])
            break;
      }
      nir_if *nif = nir_block_get_following_if(at);
      from = at;
      at = nif && !v[nif->condition.ssa->index][0].b ? at->successors[1] : at->successors[0];
   }
   free(v);
   return !r->why[0];
}

/* a shader as the frontend makes it, run on buffers full of the pattern; the first words of the first four buffers after it, which
 * tests/air/*.ll have in their line "; RESULT" as this processor computes them from the same module */
static bool
nir_run_and_say(nir_shader *nir, struct nir_run *r, unsigned words)
{
   bool progress;
   do {
      progress = false;
      NIR_PASS(progress, nir, nir_lower_vars_to_ssa);
      NIR_PASS(progress, nir, nir_copy_prop);
      NIR_PASS(progress, nir, nir_opt_dce);
   } while (progress);
   memset(r, 0, sizeof(*r));
   for (unsigned b = 0; b < NIR_RUN_BUFFERS; b++) {
      r->size[b] = NIR_RUN_BYTES;
      for (unsigned k = 0; k < NIR_RUN_BYTES; k++)
         r->buffer[b][k] = (k * 7 + 13 + b * 31) & 0xff;
   }
   for (uint32_t n = 0; nir_run_places && n < 31; n++) {
      const uint32_t at = nir_run_places_base + 1024 * n;
      memcpy(r->buffer[nir_run_places - 1] + 4 * n, &at, 4);
   }
   if (!nir_run(nir, r)) {
      printf("STOPPED %s\n", r->why);
      return false;
   }
   printf("RESULT");
   for (unsigned b = 0; b < 4; b++) {
      printf(" |");
      for (unsigned k = 0; k < words; k++) {
         uint32_t w;
         memcpy(&w, r->buffer[b] + 4 * k, 4);
         printf(" %08x", w);
      }
   }
   printf("\n");
   return true;
}
