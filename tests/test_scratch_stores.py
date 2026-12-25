#!/usr/bin/env python3
"""Round 137: scripts/mesa/b2l-target/b2l_mtl.c, forward_scratch and what goes with it, run on a made-up shader.

Boot 140: Core Animation's plain copy has 123 stores to scratch and no load, and all of them stayed, 123 writes to memory
for each pixel. Mesa's headers are not here, so NIR is a short stand-in: instructions in a list, one block, with the few
functions these passes call. The real ones run in the Mesa workflow (b2l_pass_check.c, round 138): boot 141 ended at a
thing no stand-in knew, Mesa's table of types, so here an array type without hold_types() is an error too."""
from pathlib import Path
import subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
text = Path(sys.argv[1] if len(sys.argv) > 1 else ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
sys.path.insert(0, str(ROOT / "scripts/mesa/b2l-target"))
from take_passes import function, take
part = take(text)
opened = function(text, "static struct b2l_mtl_device *\ndevice_open(")
assert opened.index("hold_types();") < opened.index("->context_create(")
HEAD = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define NIR_MAX_VEC_COMPONENTS 16
enum { MESA_SHADER_VERTEX, MESA_SHADER_FRAGMENT };
typedef enum { nir_intrinsic_load_scratch, nir_intrinsic_store_scratch, nir_intrinsic_load_output, nir_intrinsic_store_output } nir_intrinsic_op;
enum { nir_instr_type_intrinsic, nir_instr_type_alu };
enum { nir_metadata_control_flow, nir_var_function_temp = 4 };
typedef union { uint64_t u; } nir_const_value;
typedef struct { unsigned bit_size, num_components; } nir_def;
typedef struct { nir_def *ssa; bool is_const; uint64_t value; } nir_src;
typedef struct nir_instr { int type; bool gone; struct nir_intrinsic_instr *in; } nir_instr;
typedef struct nir_intrinsic_instr { nir_intrinsic_op intrinsic; nir_def def; nir_src src[2]; unsigned align_mul, align_offset, mask; nir_instr *instr; } nir_intrinsic_instr;
typedef struct { nir_instr *i; unsigned n; } nir_block;
typedef struct { nir_block b[2]; } nir_function_impl;
typedef struct { struct { int stage; struct { bool uses_fbfetch_output, fbfetch_coherent; } fs; uint64_t outputs_read; } info; unsigned scratch_size; nir_function_impl f; } nir_shader;
typedef struct { int cursor; } nir_builder;
#define nir_foreach_function_impl(impl, nir) for (nir_function_impl *impl = &(nir)->f; impl != NULL; impl = NULL)
#define nir_foreach_block(block, impl) for (nir_block *block = (impl)->b; block < (impl)->b + 2; block++)
#define nir_foreach_instr(instr, block) for (nir_instr *instr = (block)->i; instr < (block)->i + (block)->n; instr++) if (!instr->gone)
#define nir_foreach_instr_safe nir_foreach_instr
static nir_function_impl *nir_shader_get_entrypoint(nir_shader *s) { return &s->f; }
static nir_block *nir_start_block(nir_function_impl *f) { return f->b; }
static nir_intrinsic_instr *nir_instr_as_intrinsic(nir_instr *i) { return i->in; }
static bool nir_src_is_const(nir_src s) { return s.is_const; }
static uint64_t nir_src_as_uint(nir_src s) { return s.value; }
static nir_const_value held[NIR_MAX_VEC_COMPONENTS];
static nir_const_value *nir_src_as_const_value(nir_src s) { for (int i = 0; i < 16; i++) held[i].u = s.value; return held; }
static uint64_t nir_const_value_as_uint(nir_const_value v, unsigned bits) { return bits >= 64 ? v.u : v.u & ((1ull << bits) - 1); }
static nir_const_value nir_const_value_for_raw_uint(uint64_t v, unsigned bits) { (void)bits; return (nir_const_value){ v }; }
static unsigned nir_intrinsic_write_mask(nir_intrinsic_instr *i) { return i->mask; }
static void nir_instr_remove(nir_instr *i) { i->gone = true; }
static nir_builder nir_builder_at(int c) { return (nir_builder){ c }; }
static int nir_before_impl(nir_function_impl *f) { (void)f; return 0; }
static int nir_before_instr(nir_instr *i) { (void)i; return 0; }
static uint64_t given;
static nir_def made;
static nir_def *nir_build_imm(nir_builder *b, unsigned c, unsigned bits, nir_const_value *v) { (void)b; (void)c; (void)bits; given = v[0].u; return &made; }
static void nir_def_rewrite_uses(nir_def *a, nir_def *b) { (void)a; (void)b; }
static void nir_metadata_preserve(nir_function_impl *f, int m) { (void)f; (void)m; }
static bool nir_opt_dce(nir_shader *s) { (void)s; return false; }
#define nir_copy_prop nir_opt_dce
#define nir_opt_constant_folding nir_opt_dce
#define nir_opt_algebraic nir_opt_dce
#define nir_opt_dead_cf nir_opt_dce
#define nir_opt_cse nir_opt_dce
static void nir_intrinsic_set_align(nir_intrinsic_instr *i, unsigned mul, unsigned off) { assert(off < mul); i->align_mul = mul; i->align_offset = off; }
static unsigned lowered, types;
static void glsl_type_singleton_init_or_ref(void) { types++; }
static unsigned left(nir_shader *s, nir_intrinsic_op op);
/* Mesa's: every access is a constant offset with its place in the word known, or it could not become a value */
static bool nir_lower_scratch_to_var(nir_shader *s) {
 assert(types == 1);
 nir_foreach_block(b, &s->f) { nir_foreach_instr(i, b) {
  if (i->type != nir_instr_type_intrinsic || i->in->intrinsic > nir_intrinsic_store_scratch) continue;
  const bool load = i->in->intrinsic == nir_intrinsic_load_scratch;
  const nir_src *at = &i->in->src[load ? 0 : 1];
  assert(at->is_const && i->in->align_mul == 16 && i->in->align_offset == at->value % 16);
  i->gone = true;
 } }
 lowered++;
 s->scratch_size = 0;
 return true;
}
static void nir_remove_dead_variables(nir_shader *s, int m, void *o) { (void)s; assert(m == nir_var_function_temp && o == NULL); }
static char said[512];
#define b2l_drm_note(...) snprintf(said, sizeof(said), __VA_ARGS__)
#define b2l_drm_detail b2l_drm_note
"""
TEST = r"""
static unsigned left(nir_shader *s, nir_intrinsic_op op) { return count_intrinsics(s, op); }
static nir_instr list[2][8000];
static nir_intrinsic_instr ins[2][8000];
static nir_def defs[2][8000];
static nir_shader sh;
static void fresh(int stage, unsigned scratch, bool fetch) {
 memset(list, 0, sizeof(list)); memset(ins, 0, sizeof(ins)); memset(&sh, 0, sizeof(sh));
 sh.info.stage = stage; sh.scratch_size = scratch; sh.f.b[0].i = list[0]; sh.f.b[1].i = list[1];
 sh.info.fs.uses_fbfetch_output = sh.info.fs.fbfetch_coherent = fetch; sh.info.outputs_read = fetch ? 16 : 0;
 said[0] = 0; lowered = 0; given = 0;
}
static nir_intrinsic_instr *add(int block, nir_intrinsic_op op, unsigned bits, unsigned comps, bool where, uint64_t off, bool what, uint64_t value) {
 const unsigned n = sh.f.b[block].n++;
 nir_intrinsic_instr *in = &ins[block][n];
 static nir_def scalar = { 32, 1 };
 list[block][n] = (nir_instr){ nir_instr_type_intrinsic, false, in };
 in->intrinsic = op; in->instr = &list[block][n]; in->mask = (1u << comps) - 1;
 defs[block][n] = in->def = (nir_def){ bits, comps };
 if (op == nir_intrinsic_store_scratch) { in->src[0] = (nir_src){ &defs[block][n], what, value }; in->src[1] = (nir_src){ &scalar, where, off }; }
 else in->src[0] = (nir_src){ &scalar, where, off };
 return in;
}
static void alu(unsigned n) { while (n-- > 0) list[0][sh.f.b[0].n++].type = nir_instr_type_alu; }
#define STORE nir_intrinsic_store_scratch
#define LOAD nir_intrinsic_load_scratch
int main(void) {
 hold_types(); hold_types();
 /* Core Animation's plain copy: only stores, and a fetch asked for that is not there */
 fresh(MESA_SHADER_FRAGMENT, 152, true);
 for (int i = 0; i < 123; i++) add(0, STORE, 8, 1, true, i, true, 1);
 add(0, nir_intrinsic_store_output, 32, 4, true, 0, false, 0);
 fold_scratch(&sh, "copy", "");
 assert(left(&sh, STORE) == 0 && sh.scratch_size == 0 && left(&sh, nir_intrinsic_store_output) == 1);
 assert(!sh.info.fs.uses_fbfetch_output && !sh.info.fs.fbfetch_coherent && sh.info.outputs_read == 0);
 assert(strstr(said, "123 stores dropped, 152 -> 0 bytes, framebuffer fetch no longer needed") != NULL);
 /* a store at an offset nobody knows is not read either when there is no load */
 fresh(MESA_SHADER_VERTEX, 64, false);
 add(1, STORE, 32, 1, false, 0, false, 0);
 fold_scratch(&sh, "vertex", "");
 assert(left(&sh, STORE) == 0 && sh.scratch_size == 0);
 /* a fetch that is made keeps its mark, with scratch or without */
 for (unsigned scratch = 0; scratch < 64; scratch += 32) {
  fresh(MESA_SHADER_FRAGMENT, scratch, true);
  if (scratch) add(0, STORE, 32, 1, true, 0, true, 7);
  add(0, nir_intrinsic_load_output, 32, 4, true, 0, false, 0);
  fold_scratch(&sh, "fetch", "");
  assert(sh.info.fs.uses_fbfetch_output && sh.info.fs.fbfetch_coherent && sh.info.outputs_read == 16 && sh.scratch_size == 0);
 }
 /* no scratch, a fetch asked for and not made */
 fresh(MESA_SHADER_FRAGMENT, 0, true);
 fold_scratch(&sh, "plain", "");
 assert(!sh.info.fs.uses_fbfetch_output && said[0] != 0);
 /* nothing to do, nothing said */
 fresh(MESA_SHADER_FRAGMENT, 0, false);
 fold_scratch(&sh, "nothing", "");
 assert(said[0] == 0);
 /* a constant still goes from its store to its load */
 fresh(MESA_SHADER_FRAGMENT, 16, false);
 add(0, STORE, 32, 1, true, 4, true, 0x12345678); add(0, LOAD, 32, 1, true, 4, false, 0);
 fold_scratch(&sh, "constant", "");
 assert(given == 0x12345678 && left(&sh, LOAD) == 0 && left(&sh, STORE) == 0 && sh.scratch_size == 0 && lowered == 0);
 /* a value that is not a constant: a register in a small shader */
 fresh(MESA_SHADER_FRAGMENT, 64, false);
 add(0, STORE, 32, 4, true, 16, false, 0); add(0, STORE, 16, 4, true, 40, false, 0); add(1, LOAD, 32, 4, true, 16, false, 0);
 fold_scratch(&sh, "stroke", "");
 assert(lowered == 1 && left(&sh, LOAD) == 0 && sh.scratch_size == 0 && strstr(said, "0 of 1 loads forwarded, 1 kept in registers, 1 stores dropped") != NULL);
 /* ... not in a big one, nor with much scratch, an unknown offset, a byte, a word across two */
 for (int k = 0; k < 6; k++) {
  fresh(MESA_SHADER_FRAGMENT, k == 1 ? 132 : 64, false);
  add(0, STORE, k == 3 ? 8 : 32, 1, true, 16, false, 0);
  add(1, LOAD, k == 3 ? 8 : 32, 1, k != 2, k == 4 ? 18 : 16, false, 0);
  if (k == 0) alu(SCRATCH_VALUES_INSTRS);
  if (k == 5) add(1, STORE, 32, 1, false, 0, false, 0);
  fold_scratch(&sh, "kept", "");
  assert(lowered == 0 && left(&sh, LOAD) == 1 && left(&sh, STORE) == (k == 5 ? 2u : 1u) && sh.scratch_size == (k == 1 ? 132u : 64u));
 }
 /* the tests' control */
 fresh(MESA_SHADER_FRAGMENT, 8, true);
 add(0, STORE, 32, 1, true, 0, true, 1);
 fold_scratch(&sh, "raw", "b2l:raw-scratch");
 assert(left(&sh, STORE) == 1 && sh.info.fs.uses_fbfetch_output);
 puts("scratch: no store without a load, no fetch mark without a fetch, small shaders in registers PASS");
 return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    source, exe = Path(d) / "t.c", Path(d) / ("t.exe" if sys.platform == "win32" else "t")
    source.write_text(HEAD + part + TEST, encoding="utf-8")
    subprocess.run(["clang", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-Wno-dangling-else",
                    "-fsanitize=undefined", "-fno-sanitize-recover=all", str(source), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
