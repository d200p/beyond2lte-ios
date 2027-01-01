/* SPDX-License-Identifier: MIT */
/*
 * S10 port, round 146: a table of constants inside a Metal function, read at a
 * place known only while the function runs.
 *
 * Boot 153: the extension that draws the Pride wallpaper ended at its first
 * pipelines, twice, in Panfrost's compiler (a read through address 0 while it
 * looked for the parts of a vector). Its functions keep their corners and their
 * colours in tables (`constant half3 colors[11] = ...; colors[i]`). The Metal
 * frontend makes NIR's load_constant of such a read, and Panfrost's compiler
 * for this GPU has no load_constant: it writes the intrinsic's name to
 * stderr, which nobody sees here, and goes on as if the value had been made.
 * One number then is whatever its register held (corners anywhere, nothing
 * seen), and a vector ends the process. VectorKit's blurs and the drawing of
 * curves in other frameworks read tables the same way.
 *
 * Here every such read becomes a choice between the table's own values, made by
 * halving, about as many steps as the table's size has bits: no buffer to bind,
 * and a place that becomes known later (a loop unrolled) folds to its value.
 * Where the read's alignment leaves few places it can be at (8 bytes for a
 * half3), only those are looked at. A place past the end reads the last value.
 *
 * Round 179: a wallpaper of iOS 27 (Vitra's fragment function) has 31 tables and
 * reads them at 40 places. Every read looked through all the tables together, at
 * every second byte: 39 000 instructions of an 1 400 line function, in which
 * Panfrost's register allocation did not end in 100 s. A read looks now only in
 * its own table (the frontend says which bytes those are: BASE and RANGE), and,
 * where the place is made of a number times something (an array of structs), only
 * as far apart as that.
 */
#ifndef B2L_CONST_TABLE_H
#define B2L_CONST_TABLE_H

#include <stdint.h>
#include "compiler/nir/nir.h"
#include "compiler/nir/nir_builder.h"

/* The places one read may look at. Above this the read is left (patch_bi_unhandled.py: said in the log, and 0). */
#define B2L_TABLE_PLACES 4096

struct b2l_const_tables {
	unsigned reads, places, left;   /* replaced; the most places one of them had; not replaced */
};

/* The `bytes` at `at` of the data as one number; what lies past the end is 0. */
static uint64_t
b2l_const_at(const uint8_t *data, unsigned size, uint64_t at, unsigned bytes)
{
	uint64_t v = 0;
	for (unsigned k = 0; k < bytes; k++) {
		if (at + k < size) {
			v |= (uint64_t)data[at + k] << (8 * k);
		}
	}
	return v;
}

/* value[from..to) by its number: one compare and one choice for each halving, none where all are the same. Number i is where the
 * place is i times `apart`, and less than one `apart` more. */
static nir_def *
b2l_const_choice(nir_builder *b, const uint64_t *value, unsigned bits, nir_def *place, unsigned apart,
    unsigned from, unsigned to)
{
	bool same = true;
	for (unsigned i = from + 1; same && i < to; i++) {
		same = value[i] == value[from];
	}
	if (same) {
		return nir_imm_intN_t(b, value[from], bits);
	}
	const unsigned mid = from + (to - from) / 2;
	nir_def *low = b2l_const_choice(b, value, bits, place, apart, from, mid);
	nir_def *high = b2l_const_choice(b, value, bits, place, apart, mid, to);
	return nir_bcsel(b, nir_ult(b, place, nir_imm_intN_t(b, mid * apart, place->bit_size)), low, high);
}

static unsigned
b2l_const_gcd(unsigned a, unsigned b)
{
	while (b != 0) {
		const unsigned r = a % b;
		a = b;
		b = r;
	}
	return a;
}

/* How far apart the values of a number are (0: it has only one), counted from `first`. An index times a struct's size does not go
 * past the end of 32 bits; what the index itself was made of may (a hash), and then only a power of two is left of its steps. */
static unsigned
b2l_const_apart(nir_scalar s, unsigned depth, int64_t *first)
{
	*first = 0;
	if (nir_scalar_is_const(s)) {
		*first = nir_scalar_as_int(s);
		return 0;
	}
	if (depth == 0 || !nir_scalar_is_alu(s)) {
		return 1;
	}
	int64_t a = 0, c = 0;
	unsigned apart = 1, times = 1;
	switch (nir_scalar_alu_op(s)) {
	case nir_op_iadd:
		apart = b2l_const_apart(nir_scalar_chase_alu_src(s, 0), depth - 1, &a);
		apart = b2l_const_gcd(apart, b2l_const_apart(nir_scalar_chase_alu_src(s, 1), depth - 1, &c));
		*first = a + c;
		break;
	case nir_op_imul:
	case nir_op_ishl: {
		const bool shift = nir_scalar_alu_op(s) == nir_op_ishl;
		nir_scalar x = nir_scalar_chase_alu_src(s, 0), y = nir_scalar_chase_alu_src(s, 1);
		if (!shift && nir_scalar_is_const(x)) {
			const nir_scalar z = x;
			x = y;
			y = z;
		}
		const uint64_t by = nir_scalar_is_const(y) ? nir_scalar_as_uint(y) : 0;
		if (by == 0 || by > (shift ? 12 : 4096)) {
			return 1;
		}
		times = shift ? 1u << by : (unsigned)by;
		apart = b2l_const_apart(x, depth - 1, &a);
		apart &= 0u - apart;
		*first = a * times;
		break;
	}
	case nir_op_u2u32:
	case nir_op_i2i32:
	case nir_op_u2u64:
	case nir_op_i2i64:
		apart = b2l_const_apart(nir_scalar_chase_alu_src(s, 0), depth - 1, first);
		apart &= 0u - apart;
		break;
	default:
		return 1;
	}
	if (apart == 0 || apart > 65536 || *first > INT32_MAX || *first < INT32_MIN) {
		*first = 0;             /* (constants that nobody has worked out yet: as if not known) */
		return 1;
	}
	apart *= times;
	*first %= apart;
	return apart;
}

static bool
b2l_const_read(nir_builder *b, nir_intrinsic_instr *in, void *data)
{
	struct b2l_const_tables *t = data;
	if (in->intrinsic != nir_intrinsic_load_constant) {
		return false;
	}
	const nir_shader *nir = b->shader;
	const uint8_t *bytes = nir->constant_data;
	const unsigned size = nir->constant_data_size, bits = in->def.bit_size, per = bits / 8;
	const unsigned comps = in->def.num_components, base = nir_intrinsic_base(in), range = nir_intrinsic_range(in);
	/* The read's own table begins at `base`. The places it can be at are this far apart. */
	const unsigned table = base >= size ? 0 : range != 0 && range < size - base ? range : size - base;
	const unsigned mul = nir_intrinsic_align_mul(in);
	const unsigned aligned = mul != 0 && nir_intrinsic_align_offset(in) == 0 && base % mul == 0 ? mul : 1;
	const bool known = nir_src_is_const(in->src[0]);
	int64_t from = 0;
	unsigned apart = known ? 0 : b2l_const_apart(nir_get_scalar(in->src[0].ssa, 0), 12, &from);
	if (per == 1) {
		apart &= 0u - apart;    /* bytes: the index is the place */
	}
	unsigned first = apart != 0 ? (unsigned)(((from % apart) + apart) % apart) : 0;
	const bool strides = apart > aligned && apart % aligned == 0 && first % aligned == 0 && first < table;
	if (!strides) {
		apart = aligned;
		first = 0;
	}
	const unsigned places = DIV_ROUND_UP(table - first, apart);
	if (bits < 8 || table == 0 || bytes == NULL || (!known && places > B2L_TABLE_PLACES)) {
		t->left++;
		return false;
	}
	b->cursor = nir_before_instr(&in->instr);
	nir_def *part[NIR_MAX_VEC_COMPONENTS];
	if (known) {
		const uint64_t at = (uint64_t)base + nir_src_as_uint(in->src[0]);
		for (unsigned c = 0; c < comps; c++) {
			part[c] = nir_imm_intN_t(b, b2l_const_at(bytes, size, at + c * per, per), bits);
		}
	} else {
		uint64_t *value = malloc(places * sizeof(*value));
		if (value == NULL) {
			t->left++;
			return false;
		}
		nir_def *place = strides ? in->src[0].ssa : nir_ushr_imm(b, in->src[0].ssa, util_logbase2(apart));
		for (unsigned c = 0; c < comps; c++) {
			for (unsigned i = 0; i < places; i++) {
				value[i] = b2l_const_at(bytes, size, base + first + (uint64_t)i * apart + c * per, per);
			}
			part[c] = b2l_const_choice(b, value, bits, place, strides ? apart : 1, 0, places);
		}
		free(value);
		t->places = MAX2(t->places, places);
	}
	nir_def_rewrite_uses(&in->def, nir_vec(b, part, comps));
	nir_instr_remove(&in->instr);
	t->reads++;
	return true;
}

/* Every read of the shader's constant data; the data goes with the last of them. */
static struct b2l_const_tables
b2l_const_tables(nir_shader *nir)
{
	struct b2l_const_tables t = { 0 };
	nir_shader_intrinsics_pass(nir, b2l_const_read, nir_metadata_control_flow, &t);
	if (t.left == 0 && nir->constant_data_size != 0) {
		ralloc_free(nir->constant_data);
		nir->constant_data = NULL;
		nir->constant_data_size = 0;
	}
	return t;
}
#endif
