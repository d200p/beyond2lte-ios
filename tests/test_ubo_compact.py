#!/usr/bin/env python3
"""Round 128 (boot 128): Maps's shaders name constant buffers up to 26.

A Metal buffer index was the UBO's number, so three of VectorKit's pipelines
had more than 16 UBOs, the only ones in the system, and theirs were the passes
whose fragment jobs stopped reading address 0. compact_ubos() of b2l_mtl.c
numbers the buffers a shader reads again from 0. It is compiled here as it is
in the source, over a made-up NIR of a few lines, and run:

- fewer than 16: left alone; a computed index: left alone;
- 27 named, 3 read (17, 2, 25): they become 1, 0, 2, and slot[] says which
  Metal buffer each is; every load is rewritten, the others untouched;
- none read: no UBO at all.

And the text of b2l_mtl.c: the pipelines take their bindings through it, the
constant buffers are bound by the map and the device buffers are not, and a
buffer shorter than what the shader reads of it gets its zeros
(constant_short) before the unaligned copy is thought of. A pipeline with no
fragment function (RenderBox's path edges; Photos ended on it in boot 128)
draws with a fragment shader that does nothing and no colour written.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
start = source.index("#define COMPACT_UBOS_FROM 16")
function = source[start:source.index("\n}\n", start) + 3]

assert source.count("collect_bindings(") == 3            # declared, defined, called by stage_bindings_of alone
assert source.count("stage_bindings_of(") == 4
assert "const struct bound *bb = &st->buffers[s][b->ubo_slot[i]];" in source
ssbo = source[source.index("unsigned n = util_last_bit(b->ssbo_mask);"):]
assert "const struct bound *bb = &st->buffers[s][i];" in ssbo[:400]          # device buffers keep Metal's numbers
bind = source[source.index("\nbind_stage_as_is("):]
assert bind.index("constant_short(dev, bb, fixed, &c, s, b->ubo_slot[i])") < bind.index("constant_unaligned(dev, bb->buffer")
assert "if (copied || padded) {\n\t\t\tpipe_resource_reference(&c.buffer, NULL);" in bind
assert re.search(r"b->ubo_slot\[i\] = \(uint8_t\)i;", source)
# a binding bound whole is not good enough for a shader that reads past its end
assert "k->copied == 0 ? fixed <= c.buffer_size : fixed != 0 && fixed <= k->copied" in bind
# boot 128, Photos: a pipeline with no fragment function never binds NULL (Panfrost reads through it at the draw)
draw = source[source.index("\nexec_draw("):source.index("\nunbind_all(")]
assert "void *const fs = p->fs != NULL ? wide_stage(dev, p->wide[B2L_MTL_FRAGMENT], &bf," in draw and ": no_fragment(dev);" in draw
assert "void *const blend = p->fs != NULL ? p->blend : dev->no_blend;" in draw
assert "bind_fs_state(pipe, fs);" in draw and "bind_fs_state(pipe, p->fs)" not in source
assert draw.index("if (fs == NULL || blend == NULL) {\n\t\treturn;") < draw.index("pipe->draw_vbo(")
assert "blend.rt[0].colormask = 0;" in source and "nir_builder_init_simple_shader(MESA_SHADER_FRAGMENT, dev->nir_options" in source

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#define B2L_MTL_MAX_BUFFERS 31
typedef struct nir_def { bool is_const; uint64_t value; } nir_def;
typedef struct { nir_def *ssa; } nir_src;
typedef enum { nir_instr_type_alu, nir_instr_type_intrinsic } nir_instr_type;
typedef struct nir_instr { nir_instr_type type; struct nir_instr *next; } nir_instr;
typedef enum { nir_intrinsic_load_ubo, nir_intrinsic_load_ssbo } nir_intrinsic_op;
typedef struct { nir_instr instr; nir_intrinsic_op intrinsic; nir_src src[2]; } nir_intrinsic_instr;
typedef struct { nir_instr *first; } nir_block;
typedef struct { nir_block *block; } nir_function_impl;
typedef struct { struct { unsigned num_ubos; } info; nir_function_impl *impl; unsigned dce; } nir_shader;
typedef struct { int cursor; } nir_builder;
#define nir_foreach_function_impl(impl, nir) for (nir_function_impl *impl = (nir)->impl; impl != NULL; impl = NULL)
#define nir_foreach_block(block, impl) for (nir_block *block = (impl)->block; block != NULL; block = NULL)
#define nir_foreach_instr(instr, block) for (nir_instr *instr = (block)->first; instr != NULL; instr = instr->next)
#define nir_foreach_instr_safe(instr, block) nir_foreach_instr(instr, block)
#define nir_metadata_control_flow 0
static nir_intrinsic_instr *nir_instr_as_intrinsic(const nir_instr *i) { return (nir_intrinsic_instr *)(uintptr_t)i; }
static bool nir_src_is_const(nir_src s) { return s.ssa->is_const; }
static uint64_t nir_src_as_uint(nir_src s) { assert(s.ssa->is_const); return s.ssa->value; }
static int nir_before_impl(nir_function_impl *i) { (void)i; return 0; }
static int nir_before_instr(nir_instr *i) { (void)i; return 1; }
static nir_builder nir_builder_at(int cursor) { nir_builder b = { cursor }; return b; }
static unsigned made;
static nir_def *nir_imm_int(nir_builder *b, int v) {
 static nir_def pool[64];
 assert(b->cursor == 1 && made < 64); nir_def *d = &pool[made++]; d->is_const = true; d->value = (uint64_t)v; return d;
}
static void nir_src_rewrite(nir_src *s, nir_def *d) { s->ssa = d; }
static void nir_metadata_preserve(nir_function_impl *i, int what) { (void)i; (void)what; }
static void nir_opt_dce(nir_shader *s) { s->dce++; }
@FUNCTION@
#define LOADS 6
static nir_def defs[LOADS + 2];
static nir_intrinsic_instr loads[LOADS];
static nir_shader *shader(unsigned num_ubos, const int *index, unsigned n) {
 static nir_shader s; static nir_function_impl impl; static nir_block block;
 static nir_instr other;
 s = (nir_shader){ .info.num_ubos = num_ubos, .impl = &impl }; impl.block = &block; block.first = n ? &loads[0].instr : NULL;
 other = (nir_instr){ nir_instr_type_alu, NULL };
 for (unsigned i = 0; i < n; i++) {
  defs[i] = (nir_def){ index[i] >= 0, (uint64_t)(index[i] >= 0 ? index[i] : 0) };
  loads[i] = (nir_intrinsic_instr){ { nir_instr_type_intrinsic, i + 1 < n ? &loads[i + 1].instr : &other },
      index[i] == 99 ? nir_intrinsic_load_ssbo : nir_intrinsic_load_ubo, { { &defs[i] }, { &defs[LOADS] } } };
  if (index[i] == 99) defs[i].value = 26;       /* a device buffer 26: no UBO, never renumbered */
 }
 made = 0;
 return &s;
}
int main(void) {
 uint8_t slot[B2L_MTL_MAX_BUFFERS] = { 0 }; uint32_t read = 7;
 const int few[] = { 3, 14 }, computed[] = { 17, -1, 2 }, maps[] = { 17, 2, 99, 25, 17, 2 }, far[] = { 30 };
 nir_shader *s = shader(15, few, 2);
 assert(compact_ubos(s, slot, &read) == -1 && read == 0 && s->info.num_ubos == 15 && made == 0 && defs[1].value == 14);
 s = shader(27, computed, 3);
 assert(compact_ubos(s, slot, &read) == -1 && read == 0 && s->info.num_ubos == 27 && made == 0 && loads[0].src[0].ssa == &defs[0]);
 s = shader(27, maps, 6);
 assert(compact_ubos(s, slot, &read) == 3 && read == (1u << 17 | 1u << 2 | 1u << 25) && s->info.num_ubos == 3 && s->dce == 1);
 assert(slot[0] == 2 && slot[1] == 17 && slot[2] == 25 && made == 5);
 const uint64_t want[] = { 1, 0, 26, 2, 1, 0 };
 for (unsigned i = 0; i < 6; i++) assert(nir_src_as_uint(loads[i].src[0]) == want[i]);
 assert(loads[2].src[0].ssa == &defs[2] && loads[0].src[1].ssa == &defs[LOADS]);          /* the offsets and the SSBO as they were */
 s = shader(31, far, 1);
 assert(compact_ubos(s, slot, &read) == 1 && slot[0] == 30 && read == 1u << 30 && nir_src_as_uint(loads[0].src[0]) == 0);
 s = shader(16, far, 0);
 assert(compact_ubos(s, slot, &read) == 0 && s->info.num_ubos == 0 && read == 0);
 puts("PASS");
 return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "compact.c", Path(tmp) / "compact"
    src.write_text(TEST.replace("@FUNCTION@", function))
    subprocess.run(["clang", "-std=gnu11", "-g", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", str(src),
                    "-o", str(exe)], check=True)
    run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    assert run.returncode == 0 and run.stdout.strip() == "PASS", run.stdout + run.stderr[-1500:]
print("test_ubo_compact: ok")
