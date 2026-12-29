#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 172: a constant array longer than 64 KB (scripts/mesa/b2l-target/b2l_mtl.c, wide_get and what belongs to it).

The planets of the Astronomy wallpaper stopped in the middle of a row: 24 patches of 289 vertices of 16 bytes in one constant
array, of which a UBO shows the first 4096. The functions are compiled as they are over a made-up NIR and a made-up Panfrost, and a
"draw" reads all 6936 vertices through whatever the stage's shader reads them with. Also: which arrays count at all (computed, with no
known end), by their Metal index after compact_ubos(); no second shader where nothing is that long; the same one the next time; a
refusal leaves the pipeline's own; everything given back. Then the functions are broken on purpose.
"""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
S = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")


def cut(start, end="\n}\n"):
    at = S.index(start)
    return S[at:S.index(end, at) + len(end)]


draw = S[S.index("\nexec_draw("):S.index("\nunbind_all(")]
assert "bind_vs_state(pipe, vs);" in draw and "B2L_MTL_VERTEX, bv);" in draw and "B2L_MTL_FRAGMENT, bf);" in draw
assert S.index("p->wide[B2L_MTL_VERTEX] = wide_keep(vs,") < S.index("name_for_disk(vs, pkey, 'v'")       # never found under the other's name
CODE = "".join([
    cut("#define UBO_MOST", "\n};\n"), "static struct wide_code *\n" + cut("wide_keep(const nir_shader *nir"),
    "static unsigned\n" + cut("constants_from_memory(nir_shader *nir"), "static void *\n" + cut("wide_get(struct b2l_mtl_device *dev"),
    "static void\n" + cut("wide_drop(struct b2l_mtl_device *dev"), "static void\n" + cut("wide_arrays(const struct air_shader_info *info"),
    "static uint32_t\n" + cut("wide_need(const struct stage_bindings *b"), "static void *\n" + cut("wide_stage(struct b2l_mtl_device *dev")])

HEAD = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define B2L_MTL_MAX_BUFFERS 31
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
typedef enum { MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT, MESA_SHADER_COMPUTE } gl_shader_stage;
typedef struct nir_def { bool is_const; uint64_t value; int num_components, bit_size; } nir_def;
typedef struct { nir_def *ssa; } nir_src;
typedef enum { nir_instr_type_alu, nir_instr_type_intrinsic } nir_instr_type;
typedef struct nir_instr { nir_instr_type type; struct nir_instr *next; } nir_instr;
typedef enum { nir_intrinsic_load_ubo, nir_intrinsic_load_ssbo } nir_intrinsic_op;
typedef struct { nir_instr instr; nir_intrinsic_op intrinsic; nir_src src[2]; nir_def def; int align; } nir_intrinsic_instr;
typedef struct { nir_instr *first; } nir_block;
typedef struct { nir_block *block; } nir_function_impl;
/* a shader of up to four loads: the index of the buffer (-1: computed) and whether it is a UBO */
typedef struct { struct { unsigned num_ubos, num_ssbos; } info; nir_function_impl *impl, one; nir_block b; nir_intrinsic_instr load[4]; nir_def d[8]; unsigned n; } nir_shader;
typedef struct { int cursor; } nir_builder;
#define nir_foreach_function_impl(impl, nir) for (nir_function_impl *impl = (nir)->impl; impl != NULL; impl = NULL)
#define nir_foreach_block(block, impl) for (nir_block *block = (impl)->block; block != NULL; block = NULL)
#define nir_foreach_instr_safe(instr, block) for (nir_instr *instr = (block)->first; instr != NULL; instr = instr->next)
#define nir_metadata_control_flow 0
static nir_intrinsic_instr *nir_instr_as_intrinsic(nir_instr *i) { return (nir_intrinsic_instr *)i; }
static bool nir_src_is_const(nir_src s) { return s.ssa->is_const; }
static uint64_t nir_src_as_uint(nir_src s) { assert(s.ssa->is_const); return s.ssa->value; }
static int nir_before_impl(nir_function_impl *i) { (void)i; return 0; }
static int nir_before_instr(nir_instr *i) { (void)i; return 1; }
static nir_builder nir_builder_at(int cursor) { nir_builder b = { cursor }; return b; }
static nir_def ints[256]; static unsigned nints;
static nir_def *nir_imm_int(nir_builder *b, int v) { assert(b->cursor == 1 && nints < 256); ints[nints] = (nir_def){ true, (uint64_t)v, 1, 32 }; return &ints[nints++]; }
static int nir_intrinsic_align_mul(nir_intrinsic_instr *i) { return i->align; }
static int nir_intrinsic_align_offset(nir_intrinsic_instr *i) { (void)i; return 0; }
enum { ACCESS_NON_WRITEABLE = 1, ACCESS_CAN_REORDER = 2 };
struct load_args { int access, align_mul, align_offset; };
static struct { nir_def index, *offset; struct load_args a; nir_def out; } loaded;
static nir_def *load_ssbo(nir_builder *b, int comps, int bits, nir_def *index, nir_def *offset, struct load_args a)
{ assert(b->cursor == 1); loaded.index = *index; loaded.offset = offset; loaded.a = a; loaded.out = (nir_def){ false, 0, comps, bits }; return &loaded.out; }
#define nir_load_ssbo(b, comps, bits, index, offset, ...) load_ssbo(b, comps, bits, index, offset, (struct load_args){ __VA_ARGS__ })
static nir_intrinsic_instr *rewritten;
static void nir_def_rewrite_uses(nir_def *old, nir_def *made) {
	assert(made == &loaded.out && made->num_components == old->num_components && made->bit_size == old->bit_size);
	rewritten = (nir_intrinsic_instr *)((char *)old - offsetof(nir_intrinsic_instr, def)); }
static nir_def pool[256]; static unsigned npool;
static void nir_instr_remove(nir_instr *i) {    /* the load becomes the new one, in its place */
	nir_intrinsic_instr *in = (nir_intrinsic_instr *)i;
	assert(rewritten == in && loaded.a.align_mul == in->align && loaded.a.access == 3 && loaded.offset == in->src[1].ssa && npool < 256);
	in->intrinsic = nir_intrinsic_load_ssbo; pool[npool] = loaded.index; in->src[0].ssa = &pool[npool++]; rewritten = NULL; }
static void nir_metadata_preserve(nir_function_impl *i, int what) { (void)i; (void)what; }
static unsigned shaders;
static void place(nir_shader *s, const int *index, unsigned n) {
	s->n = n; s->impl = &s->one; s->one.block = &s->b; s->b.first = n ? &s->load[0].instr : NULL;
	for (unsigned i = 0; i < n; i++) {
		s->d[i] = (nir_def){ index[i] >= 0, (uint64_t)(index[i] >= 0 ? index[i] : 0), 1, 32 }; s->d[4 + i] = (nir_def){ false, 0, 1, 32 };
		s->load[i] = (nir_intrinsic_instr){ { nir_instr_type_intrinsic, i + 1 < n ? &s->load[i + 1].instr : NULL }, nir_intrinsic_load_ubo,
		    { { &s->d[i] }, { &s->d[4 + i] } }, { false, 0, 4, 32 }, 16 };
	}
}
static nir_shader *shader(unsigned ubos, const int *index, unsigned n) { nir_shader *s = calloc(1, sizeof(*s)); shaders++; s->info.num_ubos = ubos; place(s, index, n); return s; }
static void ralloc_free(void *s) { shaders--; free(s); }
struct blob { uint8_t *data; size_t size; bool out_of_memory; };
struct blob_reader { const uint8_t *data; size_t size; bool overrun; };
struct kept { unsigned ubos, n; int index[4]; };
static bool no_memory;
static void blob_init(struct blob *b) { memset(b, 0, sizeof(*b)); }
static void nir_serialize(struct blob *b, const nir_shader *s, bool strip) {
	assert(strip); struct kept *k = calloc(1, sizeof(*k)); k->ubos = s->info.num_ubos; k->n = s->n;
	for (unsigned i = 0; i < s->n; i++) k->index[i] = s->d[i].is_const ? (int)s->d[i].value : -1;
	b->data = (uint8_t *)k; b->size = sizeof(*k); b->out_of_memory = no_memory; }
static void blob_finish(struct blob *b) { free(b->data); }
static void blob_reader_init(struct blob_reader *r, const void *d, size_t n) { *r = (struct blob_reader){ d, n, false }; }
static nir_shader *nir_deserialize(void *mem, const int *options, struct blob_reader *r) {
	struct kept k; assert(mem == NULL && *options == 7 && r->size == sizeof(k)); memcpy(&k, r->data, sizeof(k)); return shader(k.ubos, k.index, k.n); }
struct pipe_compute_state { int ir_type; const void *prog; unsigned static_shared_mem; };
enum { PIPE_SHADER_IR_NIR = 3 };
static unsigned created, deleted; static bool refuse;
static void *create_cs(void *p, const struct pipe_compute_state *cs) { (void)p; assert(cs->ir_type == 3 && cs->static_shared_mem == 512); created++; return (void *)cs->prog; }
static void delete_cs(void *p, void *cso) { (void)p; deleted++; ralloc_free(cso); }
struct pipe_context { void *(*create_compute_state)(void *, const struct pipe_compute_state *); void (*delete_compute_state)(void *, void *); };
struct b2l_mtl_device { struct pipe_context *pipe; const int *nir_options; };
static void *shader_get(struct b2l_mtl_device *dev, nir_shader *nir, const unsigned char *key, bool *shared, bool *hit, uint32_t *ms)
{ (void)dev; (void)shared; (void)hit; (void)ms; assert(key == NULL); if (refuse) { ralloc_free(nir); return NULL; } created++; return nir; }
static void shader_put(struct b2l_mtl_device *dev, void *cso, gl_shader_stage stage, bool shared) { (void)dev; assert(!shared && stage != MESA_SHADER_COMPUTE); deleted++; ralloc_free(cso); }
static uint64_t now_us(void) { return 0; }
static unsigned notes;
#define b2l_drm_note(...) (notes++, (void)snprintf((char[300]){ 0 }, 300, __VA_ARGS__))
struct b2l_mtl_buffer { uint64_t length; const float (*bytes)[4]; };
struct bound { struct b2l_mtl_buffer *buffer; uint64_t offset; const uint8_t *bytes; uint32_t length; };
struct stage_bindings { unsigned ubos; uint32_t ssbo_mask; uint8_t ubo_slot[B2L_MTL_MAX_BUFFERS]; uint32_t wide_able; };
enum { AIR_RESOURCE_DEVICE_BUFFER, AIR_RESOURCE_CONSTANT_BUFFER };
struct air_resource { int kind; unsigned index, size; };
struct air_shader_info { unsigned num_resources; struct air_resource resources[8]; };
struct b2l_mtl_function { const char *name; };
static const char *function_name(struct b2l_mtl_function *f) { return f->name; }
'''
TEST = r'''
static const int options = 7;
static struct pipe_context pipe_ = { create_cs, delete_cs };
static struct b2l_mtl_device device = { &pipe_, &options };
static struct b2l_mtl_function function = { "calliope_vsh" };
#define VERTICES (24 * 289)
static float vertices[VERTICES][4];
/* what the shader's load i gets of element `at' of the array it reads */
static float reads(const nir_shader *s, unsigned i, const struct stage_bindings *b, const struct bound *buffers, unsigned at) {
	const unsigned n = (unsigned)s->load[i].src[0].ssa->value;
	const bool memory = s->load[i].intrinsic == nir_intrinsic_load_ssbo;
	const unsigned slot = memory ? n : b->ubo_slot[n];
	assert(!memory || ((b->ssbo_mask & (1u << n)) && s->info.num_ssbos > n));
	const struct bound *bb = &buffers[slot]; const uint64_t from = bb->offset + 16ull * at;
	assert(!memory || from < bb->buffer->length);           /* past the end of memory the job ends */
	return from >= bb->buffer->length || (!memory && 16ull * at >= 65536) ? 0 : bb->buffer->bytes[from / 16][0];
}
static unsigned right(const nir_shader *s, const struct stage_bindings *b, const struct bound *buffers) {
	unsigned n = 0; while (n < VERTICES && reads(s, 0, b, buffers, n) == vertices[n][0]) n++; return n; }
int main(void) {
	for (unsigned i = 0; i < VERTICES; i++) vertices[i][0] = (float)(i + 1);
	/* which arrays: buffer 3 has no known end, 5 says 256 bytes, 9 says 70000, 11 is memory already; UBOs 0 to 2 are 3, 5, 9 */
	const struct air_shader_info info = { 4, { { AIR_RESOURCE_CONSTANT_BUFFER, 3, 0 }, { AIR_RESOURCE_CONSTANT_BUFFER, 5, 256 },
	    { AIR_RESOURCE_CONSTANT_BUFFER, 9, 70000 }, { AIR_RESOURCE_DEVICE_BUFFER, 11, 0 } } };
	struct stage_bindings b = { .ubos = 3, .ssbo_mask = 1u << 11, .ubo_slot = { 3, 5, 9 }, .wide_able = 7 };
	wide_arrays(&info, &b); assert(b.wide_able == (1u << 3 | 1u << 9));
	b.wide_able = 6; wide_arrays(&info, &b); assert(b.wide_able == 1u << 9);
	b.wide_able = 0; wide_arrays(&info, &b); assert(b.wide_able == 0);
	assert(wide_keep(NULL, 0) == NULL);
	/* the planet: load 0 reads array 3, load 1 array 5, load 2 array 3 again */
	b.wide_able = 1u << 3; const int loads[] = { 0, 1, 0 }; nir_shader *own = shader(3, loads, 3);
	struct wide_code *w = wide_keep(own, b.wide_able); assert(w != NULL);
	struct b2l_mtl_buffer planet = { sizeof(vertices), vertices }, small = { 65536, vertices };
	struct bound buffers[B2L_MTL_MAX_BUFFERS] = { 0 }; buffers[3].buffer = &planet; buffers[5].buffer = &small;
	assert(sizeof(vertices) == 110976 && right(own, &b, buffers) == 4096);          /* as in build 160 */
	const struct stage_bindings *with = &b; struct stage_bindings room; const struct stage_bindings before = b;
	nir_shader *s = wide_stage(&device, w, &with, buffers, own, &room, MESA_SHADER_VERTEX, 0, &function);
	assert(s != own && with == &room && room.ssbo_mask == (1u << 11 | 1u << 3) && created == 1 && notes == 1);
	assert(right(s, with, buffers) == VERTICES);                                     /* every one */
	assert(s->load[1].intrinsic == nir_intrinsic_load_ubo && s->load[2].intrinsic == nir_intrinsic_load_ssbo && !memcmp(&b, &before, sizeof(b)));
	/* the next frame: the same one; and nothing for an array that fits */
	with = &b; assert(wide_stage(&device, w, &with, buffers, own, &room, MESA_SHADER_VERTEX, 0, &function) == s && created == 1 && shaders == 2);
	buffers[3].offset = sizeof(vertices) - 65536; with = &b;
	assert(wide_stage(&device, w, &with, buffers, own, &room, MESA_SHADER_VERTEX, 0, &function) == own && with == &b);
	buffers[3].offset = sizeof(vertices) + 16; assert(wide_need(&b, buffers) == 0);
	buffers[3] = (struct bound){ .bytes = (const uint8_t *)vertices, .length = 4096 }; assert(wide_need(&b, buffers) == 0);
	memset(&buffers[3], 0, sizeof(buffers[3])); assert(wide_need(&b, buffers) == 0);
	assert(wide_stage(&device, NULL, &with, buffers, own, &room, MESA_SHADER_VERTEX, 0, &function) == own);
	wide_drop(&device, w, MESA_SHADER_VERTEX); assert(deleted == 1 && shaders == 1);
	/* refused: the pipeline's own, asked once */
	buffers[3] = (struct bound){ .buffer = &planet }; w = wide_keep(own, 8); refuse = true; notes = 0; with = &b;
	for (int i = 0; i < 3; i++) assert(wide_stage(&device, w, &with, buffers, own, &room, MESA_SHADER_FRAGMENT, 0, &function) == own && with == &b);
	assert(notes == 1); refuse = false; wide_drop(&device, w, MESA_SHADER_FRAGMENT);
	/* a kernel, and more kinds than there is room for */
	w = wide_keep(own, 8); struct stage_bindings k = b;
	for (uint32_t mask = 1; mask <= 6; mask++) { void *c = wide_get(&device, w, &k, 8 | mask << 16, MESA_SHADER_COMPUTE, 512, "k"); assert((c != NULL) == (mask <= WIDE_KINDS)); }
	wide_drop(&device, w, MESA_SHADER_COMPUTE); assert(deleted == 1 + WIDE_KINDS);
	no_memory = true; assert(wide_keep(own, 8) == NULL); wide_drop(&device, NULL, MESA_SHADER_VERTEX);
	ralloc_free(own); assert(shaders == 0);
	puts("PASS"); return 0;
}
'''
BROKEN = [("a UBO after all", "nir_def_rewrite_uses(&in->def, from);\n\t\t\t\tnir_instr_remove(instr);", "(void)from;"),
          ("every constant buffer", "if ((mask & (1u << index)) == 0) {", "if (mask == 0) {"),
          ("the UBO's number for Metal's", "const unsigned index = slot[nir_src_as_uint(in->src[0])];", "const unsigned index = (unsigned)nir_src_as_uint(in->src[0]); (void)slot;"),
          ("not bound as memory", "with->ssbo_mask |= need;", ""),
          ("made again at every draw", "w->of[i].mask == mask", "false"),
          ("one that fits", "bb->buffer->length - bb->offset > UBO_MOST", "true"),
          ("a function that says the end", "(r->size == 0 || r->size > UBO_MOST)", "true"),
          ("not given back", "shader_put(dev, w->of[i].cso, stage, false);", "")]


def run(folder, code):
    src, exe = folder / "wide.c", folder / "wide"
    src.write_text("#include <stddef.h>\n" + HEAD + code + TEST, encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-sign-compare",
                    "-fsanitize=address,undefined", str(src), "-o", str(exe)], check=True)
    done = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    return done.returncode == 0 and "PASS" in done.stdout, (done.stdout + done.stderr)[-1200:]


with tempfile.TemporaryDirectory() as tmp:
    for number, (what, old, new) in enumerate([("", "", "")] + BROKEN):
        folder = pathlib.Path(tmp) / str(number)
        folder.mkdir()
        assert not old or CODE.count(old) == 1, what
        good, said = run(folder, CODE.replace(old, new) if old else CODE)
        assert good != bool(old), what or said
print(f"test_wide_constants: a whole planet; {len(BROKEN)} faults noticed: PASS")
