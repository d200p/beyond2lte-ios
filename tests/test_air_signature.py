#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: what a [[stitchable]] function takes and returns, read from its module (air_signature.c).

A module written for this (tests/air/linked/signature.ll) with every kind of type the metadata has: numbers, vectors, a matrix, structs
in structs, arrays, a pointer and a reference, a texture that is read and written, a depth cube, a sampler. Told back whole; and
modules with one thing changed, or that nest without end, are refused with a reason and never told in part."""
import os, pathlib, shutil, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
AIR = ROOT / 'scripts/mesa/air'
CLANG = shutil.which('clang')
assert CLANG, 'a clang that reads LLVM IR'
beside = (ROOT / 'tests/test_air_reader.py').read_text(encoding='utf-8')
ns = {}
exec(beside[beside.index("UTIL = {"):beside.index('MAIN = LOCAL')], ns)          # the few of Mesa's helpers the reader needs
UTIL = ns['UTIL']
UTIL['ralloc.h'] += r"""
#include <stdarg.h>
#include <stdio.h>
#ifdef _WIN32
int vsnprintf(char *, size_t, const char *, va_list);
#endif
static inline char *ralloc_vasprintf(const void *ctx, const char *f, va_list v) { (void)ctx; char *p = made(256); vsnprintf(p, 256, f, v); return p; }
"""
GOOD = (ROOT / 'tests/air/linked/signature.ll').read_text(encoding='utf-8')
WANT = ('19 (position 4, layer Layer{tex@0 tex2/1/0:16, info@8 [5 x 4], inner@48 Inner{n@0 33, b@4 [3 x 53]}}, turns ptr:12/48/16, raw ptr:61/0/0, smp 59, '
        'shadow tex5/0/1:3)')
CHANGED = {
    'a type nobody knows': ('!"air.bool_type"', '!"air.odd_type"', 'air.odd_type'),
    'a vector of nine': ('null, !50, i32 4}', 'null, !50, i32 9}', 'a vector of air.half_type'),
    'a vector of structs': ('i32 8, i32 8, null, !51, i32 2}', 'i32 8, i32 8, null, !39, i32 2}', 'a vector of air.struct_type'),
    'a type of itself': ('!"air.record_field", i32 0, i32 4, !54, !"n"', '!"air.record_field", i32 0, i32 4, !32, !"n"', 'types inside types'),
    'a field without its place': ('!"air.record_field", i32 8, i32 8, !38', '!"air.record_field", !"8", i32 8, !38', 'a field of Layer'),
    'an array without its length': ('!31, i32 5}', '!31}', 'an array without a length'),
    'a texture of no shape': ('air.depth_cube_type', 'air.depth_blob_type', 'a texture depth_blob'),
}
MAIN = r"""
static char out[900]; static int k;
#define PUT(...) (k += snprintf(out + k, sizeof out - (size_t)k, __VA_ARGS__))
static void tell(const struct air_signature *s, uint32_t which)
{
   assert(which < s->num_types);
   const struct air_signature_type *t = &s->types[which];
   if (t->data_type == 1) {
      PUT("%s{", t->name);
      for (uint32_t i = 0; i < t->num_fields; i++) {
         const struct air_signature_field *f = &s->fields[t->first_field + i];
         PUT("%s%s@%u ", i ? ", " : "", f->name, f->offset);
         tell(s, f->type);
      }
      PUT("}");
   } else if (t->data_type == 2) {
      PUT("[%u x ", t->count); tell(s, t->element); PUT("]");
   } else if (t->data_type == 58) {
      PUT("tex%u/%u/%u:%u", t->texture_type, t->access, t->depth, s->types[t->element].data_type);
   } else if (t->data_type == 60) {
      const struct air_signature_type *of = &s->types[t->element];
      PUT("ptr:%u/%u/%u", of->data_type, of->size, of->align);
   } else {
      PUT("%u", t->data_type);
   }
}
int main(void)
{
   const char *why = NULL, *error = "untouched";
   struct air_module *m = air_module_read(NULL, BC, sizeof(BC), &why);
   if (!m) { printf("reader: %s\n", why ? why : "?"); return 1; }
   const struct air_signature *s = air_module_signature_of(NULL, m, "layered", &error);
   if (WRONG[0]) {
      printf("%s\n", error ? error : "(taken)");
      return !s && error && strstr(error, WRONG) ? 0 : 1;
   }
   if (!s || error) { printf("refused: %s\n", error ? error : "?"); return 1; }
   tell(s, s->returns);
   for (uint32_t i = 0; i < s->num_arguments; i++) {
      PUT("%s%s ", i ? ", " : " (", s->fields[s->first_argument + i].name);
      tell(s, s->fields[s->first_argument + i].type);
   }
   PUT(")");
   printf("%s\n", out);
   if (strcmp(out, WANT)) return 1;
   assert(!air_module_signature_of(NULL, m, "plain", &error) && !error);       /* visible, not stitchable: nothing, and no fault */
   assert(!air_module_signature_of(NULL, m, "nobody", &error) && !error);
   s = air_module_signature_of(NULL, m, "quiet", &error);
   assert(s && !error && s->returns == AIR_NO_TYPE && s->num_arguments == 1 && s->fields[s->first_argument].name[0] == 0);
   return 0;
}
"""


def build(top, name, ll, source, wrong):
    d = top / name
    (d / 'util').mkdir(parents=True)
    (d / 'compiler').mkdir()
    (d / 'compiler/shader_enums.h').write_text('#pragma once\ntypedef int gl_shader_stage, gl_system_value, gl_varying_slot, gl_frag_result, gl_vert_attrib;\n', newline='\n')
    for h, t in UTIL.items():
        (d / 'util' / h).write_text(t, newline='\n')
    if os.name == 'nt':
        (d / 'inttypes.h').write_text('#pragma once\n#include <stdint.h>\n#define PRIu64 "llu"\n#define PRId64 "lld"\n#define PRIx64 "llx"\n', newline='\n')
    (d / 'm.ll').write_text(ll, encoding='utf-8', newline='\n')
    subprocess.run([CLANG, '-x', 'ir', '-c', '-emit-llvm', '-Wno-everything', '-target', 'arm64-apple-macos13', str(d / 'm.ll'), '-o', str(d / 'm.bc')], check=True)
    (d / 'air_signature.c').write_text(source, encoding='utf-8', newline='\n')
    text = '#include <assert.h>\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>\n#ifdef _WIN32\ntypedef struct no_file FILE;\n#endif\n'
    text += ''.join('#include "%s"\n' % f for f in ('air_module.c', 'air_layout.c', 'air_bitcode.c'))
    text += '#include "air_signature.c"\nstatic const unsigned char BC[] __attribute__((aligned(8))) = {%s};\n#define WRONG "%s"\n#define WANT "%s"\n' % (
        ','.join(map(str, (d / 'm.bc').read_bytes())), wrong, WANT)
    (d / 'test.c').write_text(text + MAIN, encoding='utf-8', newline='\n')
    subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wno-unused', '-Wno-sign-compare', '-I', str(d), '-I', str(AIR), str(d / 'test.c'), '-o', str(d / 'test')], check=True)
    return subprocess.run([str(d / 'test')], capture_output=True, text=True)


SOURCE = (AIR / 'air_signature.c').read_text(encoding='utf-8')
BROKEN = [
    ('t.data_type = base + count - 1;', 't.data_type = base + count;'),
    ('(count - 2) * 3 + rows - 2', '(rows - 2) * 3 + count - 2'),
    ('t.first_field = fields(r, list->num_ops);', 't.first_field = 0;'),
    ('list->num_ops == 1 || (is_name && name && !strcmp(is_name, name))', 'true'),
    ("t.depth = kind[0] == 'd';", 't.depth = false;'),
]
with tempfile.TemporaryDirectory() as folder:
    top = pathlib.Path(folder)
    r = build(top, 'good', GOOD, SOURCE, '')
    assert r.returncode == 0, (r.stdout, r.stderr)
    print(r.stdout, end='')
    for i, (name, (old, new, wrong)) in enumerate(CHANGED.items()):
        assert GOOD.count(old) == 1, old
        r = build(top, 'changed%d' % i, GOOD.replace(old, new), SOURCE, wrong)
        assert r.returncode == 0, (name, r.stdout, r.stderr)
    for i, (old, new) in enumerate(BROKEN):
        assert SOURCE.count(old) == 1, old
        assert build(top, 'broken%d' % i, GOOD, SOURCE.replace(old, new), '').returncode != 0, 'not noticed: ' + old
print('PASS: what stitchable functions take, told whole or refused (%d ways); %d readers broken on purpose noticed' % (len(CHANGED), len(BROKEN)))
