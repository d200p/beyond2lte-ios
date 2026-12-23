/* SPDX-License-Identifier: BSD-2-Clause */
/*
 * The rule of b2l_ycc.h as a fragment shader of Mesa's (round 139).
 *
 * Boot 142: a 1920x1080 video cost backboardd, the process that draws the whole
 * screen, 11 ms of a core for each frame's colours and 1 ms more to hand them
 * over, while the GPU was all but idle: 18.6 s for 1501 frames. One pass over
 * the shadow does it instead, a texel read of the luma plane and four of the
 * chroma for each pixel. The planes are read as whole numbers and the arithmetic
 * is b2l_ycc_texel's, bit for bit, so that both ways give the same picture.
 *
 * One shader for a layout (the bits, the chroma halved across and down): what
 * else a video changes (its size, range and matrix) is in the uniform buffer.
 * b2l_pass_check.c runs it in the real Mesa against b2l_ycc_convert.
 */
#ifndef B2L_YCC_NIR_H
#define B2L_YCC_NIR_H

#include "b2l_ycc.h"

/* What the shader reads at UBO 0. */
struct b2l_ycc_uniform {
	int32_t y_off, middle;                  /* black's luma code; 16 times no colour's chroma */
	int32_t y, r_cr;
	int32_t g_cb, g_cr, b_cb;
	int32_t last_pair, last_row;            /* of the chroma plane */
	int32_t y_rb;                           /* y again, or 0 where red and blue are the codes */
	int32_t unused[2];
};

static inline struct b2l_ycc_uniform
b2l_ycc_uniform(const struct b2l_ycc *y, uint32_t w, uint32_t h)
{
	const struct b2l_ycc_coef c = b2l_ycc_coefficients(y);
	return (struct b2l_ycc_uniform){
		.y_off = c.y_off, .middle = 16 * c.c_mid, .y = c.y, .r_cr = c.r_cr, .g_cb = c.g_cb, .g_cr = c.g_cr,
		.b_cb = c.b_cb, .y_rb = c.y_rb, .last_pair = (int32_t)b2l_ycc_pairs(y, w) - 1, .last_row = (int32_t)b2l_ycc_rows(y, h) - 1,
	};
}

/* A texel of a plane, as whole numbers: texture 0 the luma, 1 the chroma. */
static inline nir_def *
b2l_ycc_fetch(nir_builder *b, unsigned plane, nir_def *x, nir_def *y)
{
	nir_tex_instr *fetch = nir_tex_instr_create(b->shader, 2);
	fetch->op = nir_texop_txf;
	fetch->sampler_dim = GLSL_SAMPLER_DIM_2D;
	fetch->dest_type = nir_type_uint32;
	fetch->coord_components = 2;
	fetch->texture_index = plane;
	fetch->sampler_index = 0;
	fetch->src[0] = (nir_tex_src){ .src_type = nir_tex_src_coord, .src = nir_src_for_ssa(nir_vec2(b, x, y)) };
	fetch->src[1] = (nir_tex_src){ .src_type = nir_tex_src_lod, .src = nir_src_for_ssa(nir_imm_int(b, 0)) };
	nir_def_init(&fetch->instr, &fetch->def, 4, 32);
	nir_builder_instr_insert(b, &fetch->instr);
	return &fetch->def;
}

/* The nearer and the farther of the chroma's places along an axis; the farther is NULL where it is not halved. */
static inline void
b2l_ycc_places(nir_builder *b, nir_def *at, bool halved, nir_def *last, nir_def *to[2])
{
	to[0] = at;
	to[1] = NULL;
	if (halved) {
		to[0] = nir_ishr_imm(b, at, 1);
		/* the one before for an even place, the one after for an odd one, inside the plane */
		nir_def *side = nir_iadd_imm(b, nir_ishl_imm(b, nir_iand_imm(b, at, 1), 1), -1);
		to[1] = nir_imin(b, nir_imax(b, nir_iadd(b, to[0], side), nir_imm_int(b, 0)), last);
	}
}

static inline nir_shader *
b2l_ycc_shader(const nir_shader_compiler_options *options, const struct b2l_ycc *y)
{
	nir_builder b = nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, options, "b2l-ycc-%u-%u%u", y->bits, y->sx, y->sy);
	nir_def *u[3];
	for (unsigned i = 0; i < 3; i++) {
		u[i] = nir_load_ubo(&b, 4, 32, nir_imm_int(&b, 0), nir_imm_int(&b, 16 * (int)i), .align_mul = 16,
		    .align_offset = 0, .range_base = 0, .range = sizeof(struct b2l_ycc_uniform));
	}
#define B2L_YCC_U(name) nir_channel(&b, u[offsetof(struct b2l_ycc_uniform, name) / 16], offsetof(struct b2l_ycc_uniform, name) / 4 % 4)
	nir_def *at = nir_f2i32(&b, nir_load_frag_coord(&b));   /* the centre of a pixel: its number and a half */
	nir_def *px = nir_channel(&b, at, 0), *py = nir_channel(&b, at, 1);
	nir_def *luma = nir_channel(&b, b2l_ycc_fetch(&b, 0, px, py), 0);
	nir_def *across[2], *down[2], *chroma[2] = { NULL, NULL };
	b2l_ycc_places(&b, px, y->sx, B2L_YCC_U(last_pair), across);
	b2l_ycc_places(&b, py, y->sy, B2L_YCC_U(last_row), down);
	/* sixteenths: three quarters the nearer and one the farther along a halved axis, all of it along another */
	for (unsigned j = 0; j < 2 && down[j] != NULL; j++) {
		for (unsigned i = 0; i < 2 && across[i] != NULL; i++) {
			const int weight = (y->sx ? (i == 0 ? 3 : 1) : 4) * (y->sy ? (j == 0 ? 3 : 1) : 4);
			nir_def *pair = b2l_ycc_fetch(&b, 1, across[i], down[j]);
			for (unsigned c = 0; c < 2; c++) {
				nir_def *code = nir_channel(&b, pair, c);
				if (y->bits > 8) {              /* ten bits, high in sixteen */
					code = nir_ushr_imm(&b, code, 6);
				}
				code = nir_imul_imm(&b, code, weight);
				chroma[c] = chroma[c] == NULL ? code : nir_iadd(&b, chroma[c], code);
			}
		}
	}
	if (y->bits > 8) {
		luma = nir_ushr_imm(&b, luma, 6);
	}
	nir_def *cb = nir_isub(&b, chroma[0], B2L_YCC_U(middle)), *cr = nir_isub(&b, chroma[1], B2L_YCC_U(middle));
	nir_def *above = nir_isub(&b, luma, B2L_YCC_U(y_off));
	nir_def *l = nir_iadd_imm(&b, nir_imul(&b, B2L_YCC_U(y), above), 32768);
	nir_def *rb = nir_iadd_imm(&b, nir_imul(&b, B2L_YCC_U(y_rb), above), 32768);
	nir_def *rgb[3] = {
		nir_iadd(&b, rb, nir_imul(&b, B2L_YCC_U(r_cr), cr)),
		nir_iadd(&b, nir_iadd(&b, l, nir_imul(&b, B2L_YCC_U(g_cb), cb)), nir_imul(&b, B2L_YCC_U(g_cr), cr)),
		nir_iadd(&b, rb, nir_imul(&b, B2L_YCC_U(b_cb), cb)),
	};
#undef B2L_YCC_U
	for (unsigned c = 0; c < 3; c++) {
		nir_def *v = nir_ishr_imm(&b, rgb[c], 16);
		v = nir_imin(&b, nir_imax(&b, v, nir_imm_int(&b, 0)), nir_imm_int(&b, 255));
		rgb[c] = nir_fmul_imm(&b, nir_i2f32(&b, v), 1.0 / 255.0);
	}
	nir_variable *out = nir_variable_create(b.shader, nir_var_shader_out, glsl_vec4_type(), "color0");
	out->data.location = FRAG_RESULT_DATA0;
	nir_store_var(&b, out, nir_vec4(&b, rgb[0], rgb[1], rgb[2], nir_imm_float(&b, 1.0f)), 0xf);
	b.shader->info.num_textures = 2;
	b.shader->info.num_ubos = 1;
	BITSET_SET(b.shader->info.textures_used, 0);
	BITSET_SET(b.shader->info.textures_used, 1);
	BITSET_SET(b.shader->info.samplers_used, 0);
	return b.shader;
}

#endif
