#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 179: more values between a vertex and a fragment function than the 32 slots NIR has for them.

iOS 27's tori wallpapers have 40 (four of three numbers, 36 of one): each took a slot, and they were refused. Now they share
slots, first in the translator (air_varying_place, nir_air.h), then in the pipeline, where both functions are known
(share_varyings, b2l_mtl.c). Here both run with a short stand-in for NIR's variables, on functions made at random: no two values
on one place, none past its slot's end, one way of interpolating in each slot, an output and the input that reads it on the same
place, what nobody reads or writes taken away, and a refusal where there is no room. The variants in which one of those is left
out have to be noticed.
"""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
air = (ROOT / 'scripts/mesa/air/nir_air.h').read_text(encoding='utf-8')
mtl = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')


def part(text, begin, end):
    a = text.index(begin)
    return text[a:text.index(end, a)]


PLACES = part(air, '/* b2l_varying_place (tests', '/* b2l_varying_place end */')
start = mtl.index('struct shared_varying {')
end = mtl.index('\n}\n', mtl.index('\nshare_varyings(nir_shader *vs')) + 3
SHARED = mtl[start:end]
PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define VARYING_SLOT_VAR0 32
PLACES
typedef enum { nir_var_shader_in, nir_var_shader_out } nir_variable_mode;
struct kind { bool is_float; };
typedef struct { struct { int location; unsigned location_frac, interpolation; bool centroid, sample; } data; const struct kind *type; bool gone; } nir_variable;
typedef struct { nir_variable vars[140]; unsigned n; } nir_shader;
#define nir_foreach_variable_with_modes(var, nir, mode) for (nir_variable *var = ((void)(mode), (nir)->vars); var < (nir)->vars + (nir)->n; var++)
#define glsl_type_is_float_16_32(t) ((t)->is_float)
struct air_varying { unsigned slot, component, components; const char *link; };
struct air_shader_info { struct air_varying varyings[140]; unsigned num_varyings; };
struct b2l_mtl_pipeline_report { unsigned varyings_linked, varyings_unmatched; };
struct set { const void *has[140]; unsigned entries; };
static struct set sets[2]; static unsigned made;
static struct set *_mesa_pointer_set_create(void *c) { (void)c; struct set *s = &sets[made++ % 2]; memset(s, 0, sizeof *s); return s; }
static void _mesa_set_add(struct set *s, const void *p) { s->has[s->entries++] = p; }
static void drop_varyings(nir_shader *nir, nir_variable_mode mode, struct set *gone)
{
	(void)mode;
	for (unsigned i = 0; i < gone->entries; i++) {
		nir_variable *v = (nir_variable *)gone->has[i];
		assert(v >= nir->vars && v < nir->vars + nir->n && !v->gone);
		v->gone = true;
	}
}
static void b2l_drm_detail(const char *f, ...) { (void)f; }
SHARED
static uint32_t state = 7;
static unsigned rnd(unsigned n) { state = state * 1664525u + 1013904223u; return (state >> 8) % n; }
static const struct kind kinds[2] = { { true }, { false } };
static char names[200][8];
static unsigned number(const char *v) { return (unsigned)((v[1] - '0') * 100 + (v[2] - '0') * 10 + v[3] - '0'); }
#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

/* one value: where the translator puts it */
static bool
add(nir_shader *nir, struct air_shader_info *info, struct air_varying_room *room, unsigned name, unsigned components, unsigned kind)
{
	const int place = air_varying_place(room, 1 + kind, components);
	if (place < 0) {
		return false;
	}
	nir_variable *v = &nir->vars[nir->n++];
	memset(v, 0, sizeof *v);
	v->data.location = VARYING_SLOT_VAR0 + place / 4;
	v->data.location_frac = (unsigned)place % 4;
	v->data.interpolation = kind & 3;
	v->data.centroid = kind >> 2 & 1;
	v->type = &kinds[kind >> 3 & 1];
	info->varyings[info->num_varyings++] = (struct air_varying){ VARYING_SLOT_VAR0 + (unsigned)place / 4, (unsigned)place % 4, components, names[name] };
	return true;
}

int
main(void)
{
	for (unsigned i = 0; i < 200; i++) {
		names[i][0] = 'v'; names[i][1] = (char)('0' + i / 100); names[i][2] = (char)('0' + i / 10 % 10); names[i][3] = (char)('0' + i % 10);
	}
	/* the place of each: never shared, never past the end, one kind a slot, and the wallpaper's 40 in twelve slots */
	struct air_varying_room room = { 0 };
	for (unsigned i = 0; i < 40; i++) {
		CHECK(air_varying_place(&room, 1, i < 4 ? 3 : 1) >= 0);
	}
	CHECK(room.used[11] == 4 && room.used[12] == 0);
	CHECK(air_varying_place(&room, 1, 0) == -1 && air_varying_place(&room, 1, 5) == -1);
	unsigned fitted = 0;
	for (unsigned k = 0; k < 20000; k++) {
		static nir_shader vs, fs;
		static struct air_shader_info vi, fi;
		struct air_varying_room a = { 0 }, c = { 0 };
		struct b2l_mtl_pipeline_report report = { 0 };
		unsigned kind[140], size[140], order[140], lost = 0, kept = 0;
		vs.n = fs.n = vi.num_varyings = fi.num_varyings = 0;
		const unsigned n = 1 + rnd(k % 7 == 0 ? 130 : 60), many = 1 + rnd(k % 3 == 0 ? 8 : 2);
		for (unsigned i = 0; i < n; i++) {
			kind[i] = rnd(many) * 3 % 16;
			size[i] = 1 + rnd(4) * (rnd(3) == 0);
			order[i] = i;
		}
		bool out[140] = { false };
		for (unsigned i = 0; i < n; i++) {
			/* the vertex function says nothing of how its value is read */
			if (rnd(9) != 0 && add(&vs, &vi, &a, i, size[i], kind[i] & 8)) { out[i] = true; }
		}
		for (unsigned i = n; i > 1; i--) {
			const unsigned j = rnd(i), t = order[i - 1]; order[i - 1] = order[j]; order[j] = t;
		}
		for (unsigned i = 0; i < n; i++) {
			if (rnd(9) != 0 && add(&fs, &fi, &c, order[i], size[order[i]], kind[order[i]])) { out[order[i]] ? kept++ : lost++; }
		}
		const bool fits = share_varyings(&vs, &fs, &vi, &fi, &report);
		if (!fits) { continue; }
		fitted++;
		CHECK(report.varyings_linked == kept && report.varyings_unmatched == lost);
		uint8_t of[2][128] = { { 0 } }, way[32] = { 0 };
		unsigned left[2] = { 0, 0 };
		for (unsigned s = 0; s < 2; s++) {
			const nir_shader *nir = s ? &fs : &vs;
			const struct air_shader_info *info = s ? &fi : &vi;
			for (unsigned i = 0; i < nir->n; i++) {
				const nir_variable *v = &nir->vars[i];
				if (v->gone) { continue; }
				left[s]++;
				const unsigned name = number(info->varyings[i].link), slot = (unsigned)(v->data.location - VARYING_SLOT_VAR0);
				CHECK(slot < 32 && v->data.location_frac + info->varyings[i].components <= 4);
				for (unsigned p = 0; p < info->varyings[i].components; p++) {
					uint8_t *at = &of[s][4 * slot + v->data.location_frac + p];
					CHECK(*at == 0);
					*at = (uint8_t)(1 + name);
				}
				if (s) {
					CHECK(way[slot] == 0 || way[slot] == 1 + kind[name]);
					way[slot] = (uint8_t)(1 + kind[name]);
				}
			}
		}
		CHECK(left[0] == kept && left[1] == kept && memcmp(of[0], of[1], 128) == 0);
	}
	CHECK(fitted > 19000);
	/* each fits by itself, but not the two together: fours of one and of three, taken in the vertex function's order */
	for (unsigned groups = 3; groups <= 4; groups++) {
		static nir_shader vs, fs;
		static struct air_shader_info vi, fi;
		struct air_varying_room a = { 0 }, c = { 0 };
		struct b2l_mtl_pipeline_report report = { 0 };
		vs.n = fs.n = vi.num_varyings = fi.num_varyings = 0;
		for (unsigned g = 0; g < groups; g++) {
			/* names: 16 a group, of kind 2g the first eight, a one and a three in turn */
			for (unsigned i = 0; i < 4; i++) {
				CHECK(add(&vs, &vi, &a, 16 * g + 8 + 2 * i, 1, 0) && add(&vs, &vi, &a, 16 * g + 2 * i + 1, 3, 0));
			}
			for (unsigned i = 0; i < 4; i++) {
				CHECK(add(&vs, &vi, &a, 16 * g + 8 + 2 * i + 1, 3, 0) && add(&vs, &vi, &a, 16 * g + 2 * i, 1, 0));
			}
			for (unsigned i = 0; i < 16; i++) {
				CHECK(add(&fs, &fi, &c, 16 * g + i, i % 2 ? 3 : 1, 2 * g + i / 8));
			}
		}
		CHECK(share_varyings(&vs, &fs, &vi, &fi, &report) == (groups == 3));
	}
	return 0;
}
'''.replace('PLACES', PLACES, 1).replace('SHARED', SHARED, 1)
with tempfile.TemporaryDirectory() as tmp:
    source, binary = pathlib.Path(tmp, 't.c'), pathlib.Path(tmp, 't')

    def run(text):
        source.write_text(text, encoding='utf-8')
        subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(source),
                        '-o', str(binary)], check=True)
        return subprocess.run([str(binary)], capture_output=True, text=True)

    done = run(PROGRAM)
    assert done.returncode == 0, done.stdout + done.stderr
    for good, bad in (('r->used[s] + components > 4', 'r->used[s] + components > 5'),                   # past the slot's end
                      ('r->key[s] != key || ', ''),                                                    # two ways in one slot
                      ('r->used[s] += components;', 'r->used[s] = components;'),                       # two values on one place
                      ('r->var->data.location_frac = out[i].var->data.location_frac =', 'out[i].var->data.location_frac ='),
                      ('r->var->data.location = out[i].var->data.location =', 'out[i].var->data.location ='),
                      ('_mesa_set_add(unread, out[i].var);', ''),
                      ('_mesa_set_add(unwritten, in[k].var);', ''),
                      ('fits = false;', ''),
                      ('v->component == var->data.location_frac', 'v->component <= 4')):               # a neighbour's name
        assert PROGRAM.count(good) == 1, good
        assert run(PROGRAM.replace(good, bad)).returncode != 0, f'not noticed: {bad}'

# both functions are taken before what the driver is given is made of them, and the places go with the shader to the disk
assert mtl.index('if (!share_varyings(vs, fs,') < mtl.index('\tprepare_for_gallium(vs);')
assert 'blob_write_uint32(b, v->component);' in mtl and 'v->component = blob_read_uint32(r);' in mtl
print('test_varying_places: ok')
