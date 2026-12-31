#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 159: the reader of shader modules (air_module.c) on modules of today's LLVM.

Metal's compiler writes an address into a table (a constant getelementptr) in the older of LLVM's forms, and only those
were read. A newer LLVM has one more (record 32), so the shaders of tests/air that have such an address could not be read
in the build of Mesa, and the one that looks at functions linked into a pipeline proved nothing. Here the same modules are
made by the clang at hand and read whole: the address is the table's, with its two steps. That clang gives them its own
target's layout, which leaves the i32 out: LLVM's default is 4 bytes, and here it was taken for 8 (air_layout.c).

Round 160: which locals with room for a pointer are memory all the same (local_is_memory of air_to_nir.c); round 169: those
that keep one, too."""
import os, pathlib, shutil, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
AIR = ROOT / 'scripts/mesa/air'
SRC = (AIR / 'air_module.c').read_text(encoding='utf-8')
NIR = (AIR / 'air_to_nir.c').read_text(encoding='utf-8')
LOCAL = NIR[NIR.index('static bool\ntype_has_pointer('):NIR.index('static unsigned\nnew_slot(')]
assert 'holds_pointer = type_has_pointer(in->aux_type, 8);' in NIR and 'holds_pointer && !c->locals->in_memory && !local_is_memory(c->fn, &in->base)' in NIR
LL = {'effect': (ROOT / 'tests/air/linked/effect.ll', 1, 2), 'calls': (ROOT / 'tests/air/linked/calls.ll', 0, 0),
      'table_phi': (ROOT / 'tests/air/table_phi.ll', 2, 6), 'copy_tail': (ROOT / 'tests/air/copy_tail.ll', 0, 0),
      'null_buffer': (ROOT / 'tests/air/null_buffer.ll', 0, 0), 'local_loop': (ROOT / 'tests/air/local_loop.ll', 0, 0),
      'local_beside': (ROOT / 'tests/air/local_beside.ll', 0, 0)}
CLANG = shutil.which('clang')
assert CLANG, 'a clang that reads LLVM IR'

UTIL = {'macros.h': r"""
#pragma once
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define ALIGN_POT(x, a) (((x) + (a) - 1) & ~((__typeof__(x))(a) - 1))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define PRINTFLIKE(a, b)
#ifndef unreachable
#define unreachable(s) abort()
#endif
""", 'u_math.h': r"""
#pragma once
#define DIV_ROUND_UP(a, b) (((a) + (b) - 1) / (b))
#define ALIGN_NPOT(x, a) (((x) + (a) - 1) / (a) * (a))
static inline uint64_t util_next_power_of_two64(uint64_t x) { uint64_t p = 1; while (p < x) p <<= 1; return p; }
static inline unsigned util_next_power_of_two(unsigned x) { return (unsigned)util_next_power_of_two64(x); }
#ifdef _WIN32
static inline unsigned long strtoul(const char *s, char **end, int base) { unsigned long n = 0; while (*s >= '0' && *s <= '9') n = n * (unsigned)base + (unsigned)(*s++ - '0'); if (end) *end = (char *)(uintptr_t)s; return n; }
#endif
""", 'ralloc.h': r"""
#pragma once
#include <stdlib.h>
#include <string.h>
static inline void *made(size_t n) { void *p = calloc(1, n ? n : 1); if (!p) abort(); return p; }      /* never freed: a test */
#define ralloc_context(ctx) made(1)
#define ralloc_free(p) ((void)(p))
#define ralloc_size(ctx, n) ((void)(ctx), made(n))
#define rzalloc_size(ctx, n) ((void)(ctx), made(n))
#define ralloc(ctx, type) ((void)(ctx), (type *)made(sizeof(type)))
#define rzalloc(ctx, type) ((void)(ctx), (type *)made(sizeof(type)))
#define ralloc_array(ctx, type, n) ((void)(ctx), (type *)made(sizeof(type) * (size_t)(n)))
#define rzalloc_array(ctx, type, n) ((void)(ctx), (type *)made(sizeof(type) * (size_t)(n)))
#define reralloc(ctx, p, type, n) ((void)(ctx), (type *)again(p, sizeof(type) * (size_t)(n)))
#define rerzalloc(ctx, p, type, old, n) ((void)(ctx), (type *)grown(p, sizeof(type) * (size_t)(old), sizeof(type) * (size_t)(n)))
static inline void *grown(const void *p, size_t old, size_t n) { void *q = made(n); if (old) memcpy(q, p, old < n ? old : n); return q; }
static inline void *again(void *p, size_t n) { p = realloc(p, n ? n : 1); if (!p) abort(); return p; }
static inline char *ralloc_strndup(const void *ctx, const char *s, size_t n) { (void)ctx; size_t l = 0; while (l < n && s[l]) l++; char *p = made(l + 1); return memcpy(p, s, l); }
static inline char *ralloc_strdup(const void *ctx, const char *s) { return ralloc_strndup(ctx, s, strlen(s)); }
"""}
MAIN = LOCAL + r"""
/* the addresses into a table that a module's instructions use, looked at one by one */
static unsigned seen(const struct air_value *v, uint64_t entries)
{
   const struct air_constant *c = air_value_as_constant(v);
   if (!c || c->ckind != AIR_CONST_EXPR)
      return 0;
   assert(c->expr_op == AIR_OP_GEP && c->inbounds && c->num_operands == 3);
   assert(c->src_type && c->src_type->kind == AIR_TYPE_ARRAY && c->src_type->count == entries);
   assert(c->operands[0] && c->operands[0]->kind == AIR_VALUE_GLOBAL);
   const struct air_constant *zero = air_value_as_constant(c->operands[1]), *step = air_value_as_constant(c->operands[2]);
   assert(zero && (zero->ckind == AIR_CONST_NULL || (zero->ckind == AIR_CONST_INT && zero->u == 0)));
   assert(step && step->ckind == AIR_CONST_INT && step->u == (entries == 2 ? 1 : 2));
   return 1;
}
static unsigned locals;
static void look(const char *name, const unsigned char *data, size_t size, unsigned want, uint64_t entries)
{
   const char *why = NULL;
   struct air_module *m = air_module_read(NULL, data, size, &why);
   if (!m) { printf("%s: %s\n", name, why ? why : "?"); exit(1); }
   unsigned found = 0, insts = 0;
   for (unsigned f = 0; f < m->num_functions; f++)
      for (unsigned b = 0; b < m->functions[f]->num_blocks; b++)
         for (unsigned i = 0; i < m->functions[f]->blocks[b].num_insts; i++, insts++)
            for (unsigned k = 0; k < m->functions[f]->blocks[b].insts[i]->num_operands; k++)
               found += seen(m->functions[f]->blocks[b].insts[i]->operands[k], entries);
   for (unsigned i = 0; i < m->num_types; i++)          /* that clang's layout does not name i32, and it is no i64 */
      if (m->types[i].kind == AIR_TYPE_INT && m->types[i].bits == 32)
         assert(air_type_alloc_size(m, &m->types[i]) == 4 && air_type_abi_align(m, &m->types[i]) == 4);
   for (unsigned f = 0; f < m->num_functions; f++)
      for (unsigned b = 0; b < m->functions[f]->num_blocks; b++)
         for (unsigned i = 0; i < m->functions[f]->blocks[b].num_insts; i++) {
            const struct air_inst *in = m->functions[f]->blocks[b].insts[i];
            if (in->op != AIR_OP_ALLOCA)
               continue;
            assert(type_has_pointer(in->aux_type, 8));
            const char *of = m->functions[f]->base.name;
            assert(local_is_memory(m->functions[f], &in->base) == (!strcmp(of, "local_loop") || !strcmp(of, "with_pointer") || !strcmp(of, "local_beside")));
            locals++;
         }
   printf("%s: %u instructions, %u addresses into a table\n", name, insts, found);
   if (found != want || insts < 2) exit(1);
}
"""


LAYOUT = (AIR / 'air_layout.c').read_text(encoding='utf-8')


def program(modules, main):
    text = '#include <assert.h>\n#include <stdio.h>\n#include <stdlib.h>\n#ifdef _WIN32\ntypedef struct no_file FILE;      /* the little C library these tests have there */\n#endif\n#include "air_module.c"\n#include "air_bitcode.c"\n#include "air_layout.c"\n' + main
    for name, data in modules.items():
        text += 'static const unsigned char %s_bc[] __attribute__((aligned(8))) = {%s};\n' % (name, ','.join(map(str, data)))
    return text + 'int main(void)\n{\n' + ''.join('   look("%s", %s_bc, sizeof(%s_bc), %d, %d);\n' % (n, n, n, LL[n][1], LL[n][2]) for n in modules) + '   return locals == 5 ? 0 : 1;\n}\n'


NEWER = '      case CST_CODE_CE_GEP: {\n'
assert SRC.count(NEWER) == 1
with tempfile.TemporaryDirectory() as folder:
    top = pathlib.Path(folder)
    modules = {}
    for name, (ll, _, _) in LL.items():
        out = top / (name + '.bc')
        subprocess.run([CLANG, '-x', 'ir', '-c', '-emit-llvm', '-Wno-everything', '-target', 'arm64-apple-macos13', str(ll), '-o', str(out)], check=True)
        modules[name] = out.read_bytes()
    for name, source, layout, main, good in (('good', SRC, LAYOUT, MAIN, True), ('1', SRC.replace('c->inbounds = e.ops[i++] & 1;', 'c->inbounds = e.ops[i] & 1;'), LAYOUT, MAIN, False),
                               ('2', SRC.replace('c->pending[k] = e.ops[i + 1];', 'c->pending[k] = e.ops[i];'), LAYOUT, MAIN, False),
                                       ('3', SRC, LAYOUT.replace("bits == 16 || bits == 32)", 'bits == 16)'), MAIN, False),
                                       ('4', SRC, LAYOUT, MAIN.replace('return computed;', 'return true;'), False),
                                       ('5', SRC, LAYOUT, MAIN.replace('in->base.type->kind != AIR_TYPE_POINTER && ', ''), False),
                                       ('6', SRC, LAYOUT, MAIN.replace('if (!in->operands[0]->name || strncmp(in->operands[0]->name, "llvm.lifetime.", 14))', 'if (false)'), False)):
        d = top / name
        (d / 'util').mkdir(parents=True)
        for h, t in UTIL.items():
            (d / 'util' / h).write_text(t, newline='\n')
        if os.name == 'nt':
            (d / 'inttypes.h').write_text('#pragma once\n#include <stdint.h>\n#define PRIu64 "llu"\n#define PRId64 "lld"\n#define PRIx64 "llx"\n', newline='\n')
        (d / 'air_module.c').write_text(source, encoding='utf-8', newline='\n')
        (d / 'air_layout.c').write_text(layout, encoding='utf-8', newline='\n')
        c, exe = d / 'test.c', d / 'test'
        c.write_text(program(modules, main), newline='\n')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wno-unused', '-Wno-sign-compare', '-I', str(d), '-I', str(AIR), str(c), '-o', str(exe)], check=True)
        r = subprocess.run([str(exe)], capture_output=True, text=True)
        assert (r.returncode == 0) == good, (name, r.returncode, r.stdout[-400:], r.stderr[-400:])
        if good:
            print(r.stdout, end='')
print('PASS: modules of a newer LLVM are read, tables and all; a local of numbers is memory, with a pointer beside them or not')
