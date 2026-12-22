// SPDX-License-Identifier: MIT
/*
 * S10 port, round 138: b2l_mtl.c's scratch passes, run on the build machine in
 * the Mesa the library is made of.
 *
 * Boot 141: nir_lower_scratch_to_var had only ever run in a test whose NIR was
 * a stand-in. The real one wants an array type, and Mesa's table of types was
 * not there: backboardd ended at the first gradient. Here the passes (taken from
 * b2l_mtl.c by take_passes.py, not copied) get made-up fragment shaders; NIR is
 * validated after every one, the answer is compared with a model of the memory,
 * and Panfrost's compiler for the Mali-G76 makes code of the result.
 *
 * b2l-pass-check             all of it
 * b2l-pass-check no-types    without hold_types(): must crash, as the phone did
 */
#undef NDEBUG
#include <assert.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "compiler/glsl_types.h"
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"
#include "panfrost/util/pan_ir.h"
#include "util/u_dynarray.h"

void bifrost_preprocess_nir(nir_shader *nir, unsigned gpu_id);
const nir_shader_compiler_options *pan_shader_get_compiler_options_v7(void);
void pan_shader_compile_v7(nir_shader *nir, struct panfrost_compile_inputs *inputs,
                           struct util_dynarray *binary, struct pan_shader_info *info);

static char said[512];
#define b2l_drm_note(...) snprintf(said, sizeof(said), __VA_ARGS__)

#include "b2l_passes.inc"

#define GPU_ID 0x7211u          /* Mali-G76 */
#define WORDS  4                /* the input: one flat uvec4 */

static uint32_t state;
static uint32_t
rnd(uint32_t below)
{
	state = state * 1664525u + 1013904223u;
	return (state >> 8) % below;
}

/* What the shader reads and what it must answer. */
struct made {
	nir_shader *nir;
	uint32_t in[WORDS], answer;
};

struct memory {
	uint8_t byte[256];
	bool known[256];
};

/* `reach`: which side of an if this is on. A store goes to the model only on the side taken. */
static void
store(nir_builder *b, nir_def *in, const uint32_t *values, struct memory *m, unsigned size, bool taken)
{
	const unsigned bits = rnd(3) == 0 ? 16 : 32, per = bits / 8, comps = 1 + rnd(4);
	const unsigned off = rnd((size - per * comps) / per + 1) * per;
	unsigned mask = rnd(4) == 0 ? 1 + rnd((1u << comps) - 1) : (1u << comps) - 1;
	nir_def *c[4];
	for (unsigned i = 0; i < comps; i++) {
		const unsigned word = rnd(WORDS);
		const uint32_t plus = rnd(1u << 20);
		c[i] = nir_iadd_imm(b, nir_channel(b, in, word), plus);
		const uint32_t v = values[word] + plus;
		if (bits == 16) {
			c[i] = nir_u2u16(b, c[i]);
		}
		for (unsigned k = 0; k < per && (mask & (1u << i)); k++) {
			if (taken) {
				m->byte[off + i * per + k] = (uint8_t)(v >> (8 * k));
				m->known[off + i * per + k] = true;
			}
		}
	}
	nir_store_scratch(b, nir_vec(b, c, comps), nir_imm_int(b, off), .align_mul = per, .write_mask = mask);
}

static nir_def *
load(nir_builder *b, nir_def *acc, uint32_t *answer, const struct memory *m, unsigned size, unsigned *done)
{
	const unsigned bits = rnd(3) == 0 ? 16 : 32, per = bits / 8, comps = 1 + rnd(4);
	const unsigned off = rnd((size - per * comps) / per + 1) * per;
	for (unsigned k = 0; k < per * comps; k++) {
		if (!m->known[off + k]) {
			return acc;     /* nobody wrote it: any answer is right */
		}
	}
	nir_def *v = nir_load_scratch(b, comps, bits, nir_imm_int(b, off), .align_mul = per);
	for (unsigned i = 0; i < comps; i++) {
		uint32_t u = 0;
		for (unsigned k = 0; k < per; k++) {
			u |= (uint32_t)m->byte[off + i * per + k] << (8 * k);
		}
		acc = nir_iadd(b, nir_imul_imm(b, acc, 33), nir_u2u32(b, nir_channel(b, v, i)));
		*answer = *answer * 33 + u;
	}
	(*done)++;
	return acc;
}

static nir_builder
begin(nir_def **in, nir_variable **out, unsigned size)
{
	nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, pan_shader_get_compiler_options_v7(), "check");
	nir_variable *v = nir_variable_create(b.shader, nir_var_shader_in, glsl_uvec4_type(), "in");
	v->data.location = VARYING_SLOT_VAR0;
	v->data.interpolation = INTERP_MODE_FLAT;
	*out = nir_variable_create(b.shader, nir_var_shader_out, glsl_uvec4_type(), "out");
	(*out)->data.location = FRAG_RESULT_DATA0;
	b.shader->scratch_size = size;
	*in = nir_load_var(&b, v);
	return b;
}

static void
finish(nir_builder *b, nir_variable *out, nir_def *acc)
{
	nir_def *four[4] = { acc, acc, acc, acc };
	nir_store_var(b, out, nir_vec(b, four, 4), 0xf);
	nir_shader_gather_info(b->shader, nir_shader_get_entrypoint(b->shader));
	nir_validate_shader(b->shader, "as made");
}

/* Stores, an if with stores on both sides, loads; `wide`: every byte written first and read at the end. */
static struct made
make(uint32_t seed, unsigned size, bool wide)
{
	struct made s = { 0 };
	struct memory m = { 0 };
	unsigned loads = 0;
	nir_def *in;
	nir_variable *out;
	state = seed * 2654435761u + 1;
	for (unsigned i = 0; i < WORDS; i++) {
		s.in[i] = rnd(1u << 24) << 8 | rnd(256);
	}
	nir_builder b = begin(&in, &out, size);
	nir_def *acc = nir_channel(&b, in, 0);
	s.answer = s.in[0];
	for (unsigned off = 0; wide && off < size; off += 4) {
		nir_store_scratch(&b, nir_iadd_imm(&b, nir_channel(&b, in, off / 4 % WORDS), off * 77 + 1), nir_imm_int(&b, off), .align_mul = 4);
		const uint32_t v = s.in[off / 4 % WORDS] + off * 77 + 1;
		memcpy(m.byte + off, &v, 4);
		memset(m.known + off, 1, 4);
	}
	for (unsigned i = 0; i < 12; i++) {
		store(&b, in, s.in, &m, size, true);
	}
	for (unsigned i = 0; i < 3; i++) {
		const bool taken = (s.in[i] & 1) == 0;
		nir_push_if(&b, nir_ieq_imm(&b, nir_iand_imm(&b, nir_channel(&b, in, i), 1), 0));
		store(&b, in, s.in, &m, size, taken);
		nir_push_else(&b, NULL);
		store(&b, in, s.in, &m, size, !taken);
		nir_pop_if(&b, NULL);
		acc = load(&b, acc, &s.answer, &m, size, &loads);
	}
	for (unsigned i = 0; i < 40 && loads < 8; i++) {
		acc = load(&b, acc, &s.answer, &m, size, &loads);
	}
	if (wide) {
		nir_def *v[64];
		for (unsigned off = 0; off < size; off += 4) {
			v[off / 4] = nir_load_scratch(&b, 1, 32, nir_imm_int(&b, off), .align_mul = 4);
		}
		for (unsigned off = 0; off < size; off += 4) {
			uint32_t u;
			memcpy(&u, m.byte + off, 4);
			acc = nir_ixor(&b, nir_imul_imm(&b, acc, 33), v[off / 4]);
			s.answer = (s.answer * 33) ^ u;
		}
	}
	finish(&b, out, acc);
	s.nir = b.shader;
	return s;
}

static bool
give_input(nir_builder *b, nir_intrinsic_instr *in, void *data)
{
	if (in->intrinsic != nir_intrinsic_load_deref || nir_intrinsic_get_var(in, 0)->data.mode != nir_var_shader_in) {
		return false;
	}
	const uint32_t *v = data;
	b->cursor = nir_before_instr(&in->instr);
	nir_def_rewrite_uses(&in->def, nir_imm_ivec4(b, v[0], v[1], v[2], v[3]));
	return true;
}

/* What nobody wrote may be anything: a pattern, so that an answer that used it is wrong. */
static bool
give_undefined(nir_builder *b, nir_instr *instr, void *data)
{
	(void)data;
	if (instr->type != nir_instr_type_undef) {
		return false;
	}
	nir_def *def = &nir_instr_as_undef(instr)->def;
	nir_const_value v[NIR_MAX_VEC_COMPONENTS];
	for (unsigned c = 0; c < def->num_components; c++) {
		v[c] = nir_const_value_for_raw_uint(0xa5a5a5a5a5a5a5a5ull, def->bit_size);
	}
	b->cursor = nir_instr_remove(instr);
	nir_def_rewrite_uses(def, nir_build_imm(b, def->num_components, def->bit_size, v));
	return true;
}

struct answer {
	bool found;
	uint32_t value;
};

static bool
read_answer(nir_builder *b, nir_intrinsic_instr *in, void *data)
{
	(void)b;
	struct answer *a = data;
	if (in->intrinsic == nir_intrinsic_store_deref && nir_intrinsic_get_var(in, 0)->data.mode == nir_var_shader_out) {
		nir_scalar s = nir_scalar_resolved(in->src[1].ssa, 0);
		a->found = nir_scalar_is_const(s);
		a->value = a->found ? (uint32_t)nir_scalar_as_uint(s) : 0;
	}
	return false;
}

/* The shader with its input given: constant folding leaves the answer. */
static struct answer
answer_of(const nir_shader *shader, const uint32_t *in)
{
	nir_shader *nir = nir_shader_clone(NULL, shader);
	struct answer answer = { 0 };
	nir_shader_intrinsics_pass(nir, give_input, nir_metadata_control_flow, (void *)in);
	bool progress;
	do {
		progress = false;
		NIR_PASS(progress, nir, nir_shader_instructions_pass, give_undefined, nir_metadata_control_flow, NULL);
		NIR_PASS(progress, nir, nir_opt_dce);
		NIR_PASS(progress, nir, nir_opt_constant_folding);
		NIR_PASS(progress, nir, nir_opt_algebraic);
		NIR_PASS(progress, nir, nir_copy_prop);
		NIR_PASS(progress, nir, nir_opt_dead_cf);
		NIR_PASS(progress, nir, nir_opt_remove_phis);
		NIR_PASS(progress, nir, nir_opt_dce);
	} while (progress);
	nir_shader_intrinsics_pass(nir, read_answer, nir_metadata_all, &answer);
	if (!answer.found) {
		fprintf(stderr, "no answer: what is left of the shader\n");
		nir_print_shader(nir, stderr);
	}
	ralloc_free(nir);
	return answer;
}

/* As a Gallium frontend and Panfrost do; returns the bytes of code, and the thread memory asked for. */
static unsigned
compile(nir_shader *nir, unsigned *registers, unsigned *memory)
{
	nir_assign_io_var_locations(nir, nir_var_shader_in, &nir->num_inputs, MESA_SHADER_FRAGMENT);
	nir_assign_io_var_locations(nir, nir_var_shader_out, &nir->num_outputs, MESA_SHADER_FRAGMENT);
	bifrost_preprocess_nir(nir, GPU_ID);
	struct panfrost_compile_inputs inputs = { .gpu_id = GPU_ID };
	struct pan_shader_info info = { 0 };
	struct util_dynarray binary;
	util_dynarray_init(&binary, NULL);
	pan_shader_compile_v7(nir, &inputs, &binary, &info);
	const unsigned size = binary.size;
	*registers = info.work_reg_count;
	*memory = info.tls_size;
	util_dynarray_fini(&binary);
	return size;
}

int
main(int argc, char **argv)
{
	if (argc < 2 || strcmp(argv[1], "no-types") != 0) {
		hold_types();
	}
	unsigned shaders = 0, gone = 0, spilled = 0, most = 0;
	for (uint32_t seed = 0; seed < 400; seed++) {
		const unsigned size = 16 + 4 * rnd(SCRATCH_VALUES_BYTES / 4 - 3);
		const bool wide = seed % 4 == 3;
		struct made s = make(seed, seed % 16 == 15 ? SCRATCH_VALUES_BYTES : size, wide);
		nir_shader *nir = nir_shader_clone(NULL, s.nir);        /* as render_pipeline_new does */
		said[0] = 0;
		fold_scratch(nir, "check", "");
		nir_validate_shader(nir, "after fold_scratch");
		if (nir->scratch_size == 0) {
			const struct answer got = answer_of(nir, s.in);
			if (!got.found || got.value != s.answer) {
				nir_print_shader(s.nir, stderr);
				nir_print_shader(nir, stderr);
				fprintf(stderr, "seed %u: %08x, not %08x (%s)\n", seed, got.value, s.answer, said);
				return 1;
			}
			gone++;
		} else {
			assert(!"every access here is a constant offset: nothing may stay in scratch");
		}
		unsigned registers = 0, memory = 0;
		const unsigned bytes = compile(nir, &registers, &memory);
		assert(bytes > 0);
		spilled += memory != 0;
		most = MAX2(most, registers);
		shaders++;
		ralloc_free(nir);
		ralloc_free(s.nir);
	}
	printf("pass-check: %u shaders, %u with nothing left in scratch and the right answer, all compiled for the Mali-G76 "
	       "(at most %u registers, %u spilled) PASS\n", shaders, gone, most, spilled);
	return 0;
}
