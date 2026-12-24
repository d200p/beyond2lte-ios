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
 * Round 139: and the shader that gives a video's frames their colours
 * (b2l_ycc_nir.h), pixel by pixel against b2l_ycc_convert, which did it on a
 * core until now.
 *
 * Round 146: and tables of constants read at a computed place
 * (b2l_const_table.h): the answers against the table, the code for the Mali;
 * then the same read left to the compiler, which has no code for it (boot 153:
 * the Pride wallpaper's extension ended there): it must say so and go on.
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
#include "b2l_ycc_nir.h"
#include "b2l_const_table.h"

extern void (*b2l_compiler_says)(const char *name);     /* patch_bi_unhandled.py */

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

/* ---- a video's colours (b2l_ycc_nir.h) ---- */

struct frame {
	struct b2l_ycc ycc;
	uint32_t w, h, x, y;                    /* the size; the pixel asked for */
	const uint8_t *plane[2];
	size_t stride[2];
	struct b2l_ycc_uniform uniform;
};

/* The pixel's place, the uniforms and the texels as constants: what is read outside a plane stops the check. */
static bool
give_frame(nir_builder *b, nir_instr *instr, void *data)
{
	const struct frame *f = data;
	b->cursor = nir_before_instr(instr);
	if (instr->type == nir_instr_type_intrinsic) {
		nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
		if (in->intrinsic == nir_intrinsic_load_frag_coord) {
			nir_def_rewrite_uses(&in->def, nir_imm_vec4(b, (float)f->x + 0.5f, (float)f->y + 0.5f, 0.0f, 1.0f));
			nir_instr_remove(instr);
			return true;
		}
		if (in->intrinsic == nir_intrinsic_load_ubo) {
			int32_t v[4];
			assert(nir_src_is_const(in->src[0]) && nir_src_as_uint(in->src[0]) == 0 && nir_src_is_const(in->src[1]));
			const uint64_t at = nir_src_as_uint(in->src[1]);
			assert(in->def.num_components == 4 && in->def.bit_size == 32 && at % 16 == 0 && at + 16 <= sizeof(f->uniform));
			memcpy(v, (const uint8_t *)&f->uniform + at, sizeof(v));
			nir_def_rewrite_uses(&in->def, nir_imm_ivec4(b, v[0], v[1], v[2], v[3]));
			nir_instr_remove(instr);
			return true;
		}
		return false;
	}
	if (instr->type != nir_instr_type_tex) {
		return false;
	}
	nir_tex_instr *tex = nir_instr_as_tex(instr);
	const int coord = nir_tex_instr_src_index(tex, nir_tex_src_coord), lod = nir_tex_instr_src_index(tex, nir_tex_src_lod);
	assert(tex->op == nir_texop_txf && tex->texture_index < 2 && coord >= 0 && lod >= 0);
	const nir_scalar cx = nir_scalar_resolved(tex->src[coord].src.ssa, 0), cy = nir_scalar_resolved(tex->src[coord].src.ssa, 1);
	if (!nir_scalar_is_const(cx) || !nir_scalar_is_const(cy)) {
		return false;                   /* not folded yet */
	}
	assert(nir_src_is_const(tex->src[lod].src) && nir_src_as_uint(tex->src[lod].src) == 0);
	const int64_t x = nir_scalar_as_int(cx), y = nir_scalar_as_int(cy);
	const unsigned p = tex->texture_index;
	const bool wide = f->ycc.bits > 8;
	assert(x >= 0 && y >= 0 && x < (p == 0 ? f->w : b2l_ycc_pairs(&f->ycc, f->w)) &&
	       y < (p == 0 ? f->h : b2l_ycc_rows(&f->ycc, f->h)));
	const uint8_t *row = f->plane[p] + (size_t)y * f->stride[p];
	int v[2] = { 0, 0 };
	for (unsigned c = 0; c <= p; c++) {
		const size_t i = p == 0 ? (size_t)x : 2 * (size_t)x + c;
		v[c] = wide ? row[2 * i] | row[2 * i + 1] << 8 : row[i];
	}
	nir_def_rewrite_uses(&tex->def, nir_imm_ivec4(b, v[0], v[1], 0, 1));
	nir_instr_remove(instr);
	return true;
}

struct colour {
	bool found;
	float value[4];
};

static bool
read_colour(nir_builder *b, nir_intrinsic_instr *in, void *data)
{
	(void)b;
	struct colour *a = data;
	if (in->intrinsic == nir_intrinsic_store_deref && nir_intrinsic_get_var(in, 0)->data.mode == nir_var_shader_out) {
		a->found = in->num_components == 4;
		for (unsigned c = 0; c < 4 && a->found; c++) {
			const nir_scalar v = nir_scalar_resolved(in->src[1].ssa, c);
			a->found = nir_scalar_is_const(v);
			a->value[c] = a->found ? (float)nir_scalar_as_float(v) : 0.0f;
		}
	}
	return false;
}

static struct colour
colour_of(const nir_shader *shader, struct frame *f)
{
	nir_shader *nir = nir_shader_clone(NULL, shader);
	struct colour colour = { 0 };
	bool progress;
	do {
		progress = false;
		NIR_PASS(progress, nir, nir_shader_instructions_pass, give_frame, nir_metadata_control_flow, f);
		NIR_PASS(progress, nir, nir_opt_constant_folding);
		NIR_PASS(progress, nir, nir_opt_dce);
	} while (progress);
	nir_shader_intrinsics_pass(nir, read_colour, nir_metadata_all, &colour);
	if (!colour.found) {
		nir_print_shader(nir, stderr);
	}
	ralloc_free(nir);
	return colour;
}

static int
check_colours(void)
{
	static const uint32_t sizes[][2] = { { 16, 8 }, { 17, 9 }, { 1, 1 } };
	const nir_shader_compiler_options *options = pan_shader_get_compiler_options_v7();
	unsigned pixels = 0, kinds = 0, most = 0, biggest = 0;
	state = 139;
	for (unsigned layout = 0; layout < 6; layout++) {
		struct frame f = { .ycc = { .bits = layout < 3 ? 8 : 10, .sx = layout % 3 < 2, .sy = layout % 3 == 0 } };
		nir_shader *nir = b2l_ycc_shader(options, &f.ycc);
		nir_validate_shader(nir, "a video's colours");
		for (unsigned kind = 0; kind < 7 * ARRAY_SIZE(sizes); kind++) {
			f.ycc.codes = kind % 7 == 6;            /* 540 to 545 */
			f.ycc.video = !f.ycc.codes && (kind % 7 & 1);
			f.ycc.matrix = (uint8_t)(kind % 7 / 2 % 3);
			f.w = sizes[kind / 7][0];
			f.h = sizes[kind / 7][1];
			f.uniform = b2l_ycc_uniform(&f.ycc, f.w, f.h);
			static uint8_t luma[2 * 17 * 9], chroma[4 * 17 * 9], want[4 * 17 * 9];
			int32_t blend[2 * 17];
			for (unsigned i = 0; i < sizeof(luma); i++) {
				luma[i] = (uint8_t)rnd(256);
			}
			for (unsigned i = 0; i < sizeof(chroma); i++) {
				chroma[i] = (uint8_t)rnd(256);
			}
			f.plane[0] = luma;
			f.plane[1] = chroma;
			f.stride[0] = b2l_ycc_bytes(&f.ycc, f.w);
			f.stride[1] = b2l_ycc_bytes(&f.ycc, 2 * (size_t)b2l_ycc_pairs(&f.ycc, f.w));
			b2l_ycc_convert(&f.ycc, want, 4 * f.w, f.w, f.h, luma, f.stride[0], chroma, f.stride[1], blend);
			for (unsigned n = 0; n < 24; n++) {
				/* the four corners, then anywhere */
				f.x = n < 4 ? (n & 1) * (f.w - 1) : rnd(f.w);
				f.y = n < 4 ? (n >> 1) * (f.h - 1) : rnd(f.h);
				const struct colour got = colour_of(nir, &f);
				const uint8_t *right = want + 4 * (f.y * f.w + f.x);
				for (unsigned c = 0; c < 4; c++) {
					if (!got.found || (int)(got.value[c] * 255.0f + 0.5f) != right[c]) {
						fprintf(stderr, "colours: %u bits, chroma %u %u, %s range, matrix %u, %ux%u at %u,%u: channel %u is "
						    "%f, not %u\n", f.ycc.bits, f.ycc.sx, f.ycc.sy, f.ycc.video ? "video" : "full", f.ycc.matrix,
						    f.w, f.h, f.x, f.y, c, got.value[c] * 255.0f, right[c]);
						return 1;
					}
				}
				pixels++;
			}
			kinds++;
		}
		unsigned registers = 0, memory = 0;
		const unsigned bytes = compile(nir, &registers, &memory);
		assert(bytes > 0 && memory == 0);
		most = MAX2(most, registers);
		biggest = MAX2(biggest, bytes);
		ralloc_free(nir);
	}
	printf("pass-check: a video's colours: %u pixels of %u kinds of frames as b2l_ycc_convert's, 6 shaders for the Mali-G76 of "
	       "at most %u bytes and %u registers PASS\n", pixels, kinds, biggest, most);
	return 0;
}

/* ---- tables of constants (b2l_const_table.h) ---- */

static unsigned unknown;

static void
count_unknown(const char *name)
{
	assert(strcmp(name, "load_constant") == 0);
	unknown++;
}

/* Up to three tables in the shader's data; eight reads at places computed from the input. */
static struct made
make_table(uint32_t seed, unsigned *reads, bool wide)
{
	struct made s = { 0 };
	nir_def *in;
	nir_variable *out;
	state = seed * 2654435761u + 7;
	for (unsigned i = 0; i < WORDS; i++) {
		s.in[i] = rnd(1u << 24) << 8 | rnd(256);
	}
	nir_builder b = begin(&in, &out, 0);
	const unsigned size = 4 * (1 + rnd(seed % 8 == 0 ? 60 : 16));
	uint8_t *data = rzalloc_size(b.shader, size);
	for (unsigned i = 0; i < size; i++) {
		data[i] = (uint8_t)(rnd(4) == 0 ? 0 : rnd(256));
	}
	b.shader->constant_data = data;
	b.shader->constant_data_size = size;
	nir_def *acc = nir_channel(&b, in, 0);
	s.answer = s.in[0];
	for (unsigned n = 0; n < 8; n++) {
		const unsigned bits = wide ? 16 : 8u << rnd(3), per = bits / 8, comps = wide ? 3 : 1 + rnd(4);
		unsigned apart = wide ? 8 : per << rnd(3);              /* a half3 lies 8 bytes from the next */
		if (per * comps > size) {
			continue;
		}
		const unsigned last = (size - per * comps) / apart, word = rnd(WORDS);
		const uint32_t place = s.in[word] % (last + 1);
		const bool fixed = !wide && rnd(4) == 0;
		nir_def *at = fixed ? nir_imm_int(&b, (int)(place * apart)) :
		    nir_imul_imm(&b, nir_umod_imm(&b, nir_channel(&b, in, word), last + 1), apart);
		nir_def *v = nir_load_constant(&b, comps, bits, at, .base = 0, .range = size, .align_mul = apart);
		for (unsigned c = 0; c < comps; c++) {
			uint32_t u = 0;
			for (unsigned k = 0; k < per; k++) {
				u |= (uint32_t)data[place * apart + c * per + k] << (8 * k);
			}
			acc = nir_iadd(&b, nir_imul_imm(&b, acc, 33), nir_u2u32(&b, nir_channel(&b, v, c)));
			s.answer = s.answer * 33 + u;
		}
		(*reads)++;
	}
	finish(&b, out, acc);
	s.nir = b.shader;
	return s;
}

static int
check_tables(void)
{
	unsigned shaders = 0, reads = 0, most = 0, biggest = 0, spilled = 0;
	b2l_compiler_says = count_unknown;
	for (uint32_t seed = 0; seed < 200; seed++) {
		unsigned made = 0;
		struct made s = make_table(seed, &made, false);
		const struct b2l_const_tables t = b2l_const_tables(s.nir);
		nir_validate_shader(s.nir, "after b2l_const_tables");
		assert(t.reads == made && t.left == 0 && s.nir->constant_data_size == 0);
		const struct answer got = answer_of(s.nir, s.in);
		if (!got.found || got.value != s.answer) {
			nir_print_shader(s.nir, stderr);
			fprintf(stderr, "tables, seed %u: %08x, not %08x\n", seed, got.value, s.answer);
			return 1;
		}
		unsigned registers = 0, memory = 0;
		const unsigned bytes = compile(s.nir, &registers, &memory);
		assert(bytes > 0);
		spilled += memory != 0;
		most = MAX2(most, registers);
		biggest = MAX2(biggest, bytes);
		reads += made;
		shaders++;
		ralloc_free(s.nir);
	}
	assert(unknown == 0);
	/* left as it is: said, once for each read (two of one place are one by then), and the process goes on */
	unsigned made = 0, registers, memory;
	struct made s = make_table(1000, &made, true);
	assert(made > 0 && compile(s.nir, &registers, &memory) > 0 && unknown > 0 && unknown <= made);
	ralloc_free(s.nir);
	b2l_compiler_says = NULL;
	printf("pass-check: tables of constants: %u reads in %u shaders, the right answers, at most %u bytes of code and %u "
	       "registers (%u spilled); %u reads the compiler does not know said, and it goes on PASS\n", reads, shaders, biggest,
	       most, spilled, unknown);
	return 0;
}

/* ---- a discarded pixel (patch_bi_demote.py) ---- */

static bool seen_demote;

static void
count_demote(const char *name)
{
	(void)name;
	seen_demote = true;
}

/* A demote has code, under a condition and in a branch, as a terminate has. */
static int
check_discard(void)
{
	unsigned bytes[2][3] = { { 0 } };
	b2l_compiler_says = count_demote;
	for (unsigned word = 0; word < 2; word++) {
		for (unsigned how = 0; how < 3; how++) {        /* never; if an input says so; in a branch */
			nir_def *in;
			nir_variable *out;
			nir_builder b = begin(&in, &out, 0);
			nir_def *yes = nir_ult(&b, nir_channel(&b, in, 1), nir_imm_int(&b, 100));
			if (how == 1 && word == 0) {
				nir_demote_if(&b, yes);
			} else if (how == 1) {
				nir_terminate_if(&b, yes);
			} else if (how == 2) {
				nir_if *branch = nir_push_if(&b, yes);
				if (word == 0) {
					nir_demote(&b);
				} else {
					nir_terminate(&b);
				}
				nir_pop_if(&b, branch);
			}
			b.shader->info.fs.uses_discard = how != 0;
			finish(&b, out, nir_channel(&b, in, 0));
			unsigned registers = 0, memory = 0;
			bytes[word][how] = compile(b.shader, &registers, &memory);
			ralloc_free(b.shader);
		}
	}
	b2l_compiler_says = NULL;
	printf("pass-check: a discarded pixel: %u bytes of code with a demote_if, %u with a terminate_if; %u and %u in a branch; "
	       "%u without\n", bytes[0][1], bytes[1][1], bytes[0][2], bytes[1][2], bytes[0][0]);
	assert(!seen_demote);
	assert(bytes[0][1] > bytes[0][0] && bytes[0][2] > bytes[0][0]);
	puts("pass-check: a discarded pixel: demote discards as terminate does PASS");
	return 0;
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
	return check_colours() || check_tables() || check_discard();
}
