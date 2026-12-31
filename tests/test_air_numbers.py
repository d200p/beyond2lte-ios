#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: the shader translator's arithmetic corrected after Scion's (scripts/mesa/air), its own lines against numbers. A NIR that computes
as it is built: counting of bits in every width, halves of sums, powers of negative numbers, the inverse hyperbolic functions, and a float
that becomes a whole number of 8 or 16 bits. Then what may not come back, by its text."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
AIR = ROOT / 'scripts/mesa/air'
OPS = (AIR / 'air_intrinsics.c').read_text(encoding='utf-8')
TO = (AIR / 'air_to_nir.c').read_text(encoding='utf-8')

def branches(first, last):
    a = OPS.index(f'!strcmp(op, "{first}")')
    a = OPS.rindex('   } else if (', 0, a)
    b = OPS.rindex('   } else if (', 0, OPS.index(f'!strcmp(op, "{last}")', a))
    return OPS[a:b].replace('   } else if (', '   if (', 1) + '   }\n'

apple = TO[TO.index('static bool\nas_apple_counts('):]
apple = apple[:apple.index('\n}\n') + 3]
SRC = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define UNUSED __attribute__((unused))
/* what is needed of <math.h>, for a computer without it */
#define NAN __builtin_nan("")
static double flr(double x) { const double t = (double)(int64_t)x; return t > x ? t - 1 : t; }
static double absolute(double x) { return x < 0 ? -x : x; }
static double root(double x) { if (!(x > 0)) return x == 0 ? 0 : NAN; double r = x > 1 ? x : 1; for (int i = 0; i < 200; i++) r = 0.5 * (r + x / r); return r; }
static double nlog(double x) { if (!(x > 0)) return NAN; int k = 0; while (x > 1.5) { x /= 2; k++; } while (x < 0.75) { x *= 2; k--; }
   const double t = (x - 1) / (x + 1); double s = 0, p = t; for (int i = 1; i < 80; i += 2) { s += p / i; p *= t * t; } return 2 * s + k * 0.69314718055994530942; }
static double nexp(double x) { int k = 0; while (absolute(x) > 0.1) { x /= 2; k++; } double s = 1, p = 1; for (int i = 1; i < 20; i++) { p *= x / i; s += p; } while (k--) s *= s; return s; }
static double sine(double x) { double s = 0, p = x; for (int i = 1; i < 40; i += 2) { s += p; p *= -x * x / ((i + 1) * (i + 2)); } return s; }
static double cosine(double x) { return sine(x + 1.57079632679489661923); }
#define floor flr
#define fabs absolute
#define sqrt root
#define log nlog
#define sin sine
#define cos cosine
#define pow(x, y) nexp((y) * nlog(x))
typedef struct { unsigned bit_size, num_components; union { uint64_t u; double f; } v; bool flt, known; } nir_def;
typedef struct { bool exact; } nir_builder;
typedef union { uint64_t u; double f; } nir_const_value;
static nir_def pool[4096]; static unsigned used;
static nir_def *mk(unsigned bits, uint64_t u) { nir_def *d = &pool[used++ % 4096]; *d = (nir_def){ .bit_size = bits, .num_components = 1 }; d->v.u = bits == 64 ? u : u & ((1ull << bits) - 1); return d; }
static nir_def *mf(unsigned bits, double f) { nir_def *d = &pool[used++ % 4096]; *d = (nir_def){ .bit_size = bits, .num_components = 1, .flt = true }; d->v.f = f; return d; }
static int64_t sx(const nir_def *d) { return d->bit_size == 64 ? (int64_t)d->v.u : (int64_t)(d->v.u << (64 - d->bit_size)) >> (64 - d->bit_size); }
#define B nir_builder *b UNUSED
#define U2(name, e) static nir_def *name(B, nir_def *x, nir_def *y) { assert(x->bit_size == y->bit_size && !x->flt && !y->flt); return mk(x->bit_size, e); }
#define UI(name, e) static nir_def *name(B, nir_def *x, uint64_t y) { assert(!x->flt); return mk(x->bit_size, e); }
#define F1(name, e) static nir_def *name(B, nir_def *d) { assert(d->flt); const double x = d->v.f; return mf(d->bit_size, e); }
#define F2(name, e) static nir_def *name(B, nir_def *p, nir_def *q) { assert(p->flt && q->flt); const double x = p->v.f, y = q->v.f; return mf(p->bit_size, e); }
#define FI(name, e) static nir_def *name(B, nir_def *p, double y) { assert(p->flt); const double x = p->v.f; return mf(p->bit_size, e); }
#define FC(name, e) static nir_def *name(B, nir_def *p, double y) { assert(p->flt); const double x = p->v.f; return mk(1, e); }
U2(nir_iadd, x->v.u + y->v.u) U2(nir_imul, x->v.u * y->v.u) U2(nir_iand, x->v.u & y->v.u) U2(nir_ior, x->v.u | y->v.u)
U2(nir_umin, x->v.u < y->v.u ? x->v.u : y->v.u) U2(nir_imin, (uint64_t)(sx(x) < sx(y) ? sx(x) : sx(y))) U2(nir_imax, (uint64_t)(sx(x) > sx(y) ? sx(x) : sx(y)))
UI(nir_iadd_imm, x->v.u + y) UI(nir_iand_imm, x->v.u & y) UI(nir_ushr_imm, x->v.u >> y) UI(nir_ishr_imm, (uint64_t)(sx(x) >> y))
static nir_def *nir_ieq_imm(B, nir_def *x, uint64_t y) { return mk(1, x->v.u == y); }
static nir_def *nir_imm_int(B, int v) { return mk(32, (uint32_t)v); }
static nir_def *nir_u2uN(B, nir_def *x, unsigned bits) { assert(!x->flt); return mk(bits, x->v.u); }
static nir_def *nir_u2u32(B, nir_def *x) { return mk(32, x->v.u); }
static nir_def *nir_bit_count(B, nir_def *x) { return mk(32, (uint64_t)__builtin_popcountll(x->v.u)); }
static nir_def *nir_uclz(B, nir_def *x) { assert(x->bit_size == 32); return mk(32, x->v.u ? (uint64_t)__builtin_clz((uint32_t)x->v.u) : 32); }
static nir_def *nir_find_lsb(B, nir_def *x) { assert(x->bit_size == 32); return mk(32, x->v.u ? (uint64_t)__builtin_ctz((uint32_t)x->v.u) : UINT32_MAX); }
static nir_def *nir_unpack_64_2x32_split_x(B, nir_def *x) { assert(x->bit_size == 64); return mk(32, x->v.u); }
static nir_def *nir_unpack_64_2x32_split_y(B, nir_def *x) { assert(x->bit_size == 64); return mk(32, x->v.u >> 32); }
static nir_def *nir_bcsel(B, nir_def *c, nir_def *x, nir_def *y) { assert(c->bit_size == 1 && x->bit_size == y->bit_size && x->flt == y->flt); return c->v.u ? x : y; }
static double power(double x, double y) { return y == 1 ? x : y == 2 ? x * x : y == 3 ? x * x * x : y == 4 ? x * x * x * x : x < 0 ? NAN : pow(x, y); }
F1(nir_fabs, x < 0 ? -x : x) F1(nir_fneg, -x) F1(nir_ffloor, floor(x)) F1(nir_ffract, x - floor(x)) F1(nir_fsqrt, sqrt(x)) F1(nir_flog, log(x)) F1(nir_fsin, sin(x)) F1(nir_fcos, cos(x))
F1(nir_fsign, x > 0 ? 1 : x < 0 ? -1 : 0) F2(nir_fadd, x + y) F2(nir_fsub, x - y) F2(nir_fmul, x * y) F2(nir_fdiv, x / y)
static bool constant;
static nir_def *nir_fpow(B, nir_def *x, nir_def *y) { return mf(x->bit_size, constant ? power(x->v.f, y->v.f) : x->v.f < 0 ? NAN : pow(x->v.f, y->v.f)); }
FI(nir_fadd_imm, x + y) FI(nir_fmul_imm, x * y) FC(nir_fneu_imm, x != y) FC(nir_flt_imm, x < y)
static nir_def *nir_feq(B, nir_def *x, nir_def *y) { return mk(1, x->v.f == y->v.f); }
static nir_def *nir_imm_floatN_t(B, double v, unsigned bits) { return mf(bits, v); }
static nir_def *nir_src_for_ssa(nir_def *d) { return d; }
static const nir_const_value *nir_src_as_const_value(nir_def *d) { return constant ? (const nir_const_value *)&d->v : NULL; }
static double nir_const_value_as_float(nir_const_value v, unsigned bits UNUSED) { return v.f; }
struct air_ctx { nir_builder b; };
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
static nir_def *ask(const char *op, bool is_signed UNUSED, nir_def *x, nir_def *y, nir_def *z)
{
   struct air_ctx ctx = { { false } }, *c = &ctx;
   nir_def *a[3] = { x, y, z }, *r = NULL;
''' + branches('popcount', 'reverse_bits') + '   if (r) return r;\n' + branches('fast_pow', 'fast_fmod') + '   if (r) return r;\n' + branches('fast_asinh', 'fast_exp') + r'''
   assert(r != NULL);
   return r;
}
typedef enum { nir_type_float = 1, nir_type_int, nir_type_uint, nir_type_bool } nir_alu_type;
typedef struct { bool is_conversion; nir_alu_type input_types[1], output_type; } nir_op_info;
static const nir_op_info nir_op_infos[] = { { true, { nir_type_float }, nir_type_uint }, { true, { nir_type_float }, nir_type_int }, { true, { nir_type_float }, nir_type_float },
   { true, { nir_type_uint }, nir_type_float }, { false, { nir_type_float }, nir_type_float } };
typedef struct { int instr; int op; bool exact; nir_def def; struct { nir_def *src; } src[1]; } nir_alu_instr;
typedef struct { bool exact; int cursor; } builder2;
static nir_def *replaced; static unsigned exact_made;
#define nir_alu_type_get_base_type(t) (t)
#define nir_src_bit_size(s) ((s)->bit_size)
#define nir_before_instr(i) (*(i))
#define nir_ssa_for_alu_src(b, a, n) ((a)->src[n].src)
static nir_def *f2u32(builder2 *b, nir_def *x) { exact_made += b->exact; return mk(32, x->v.f > 0 ? x->v.f >= 4294967295.0 ? 0xffffffffu : (uint64_t)x->v.f : 0); }
static nir_def *f2i32(builder2 *b, nir_def *x) { exact_made += b->exact; return mk(32, (uint64_t)(int64_t)(x->v.f != x->v.f ? 0 : x->v.f >= 2147483647.0 ? 2147483647.0 : x->v.f <= -2147483648.0 ? -2147483648.0 : x->v.f)); }
#define nir_f2u32(b, x) f2u32(b, x)
#define nir_f2i32(b, x) f2i32(b, x)
#define nir_umin(b, x, y) nir_umin(NULL, x, y)
#define nir_imin(b, x, y) nir_imin(NULL, x, y)
#define nir_imax(b, x, y) nir_imax(NULL, x, y)
#define nir_imm_int(b, v) nir_imm_int(NULL, v)
#define nir_u2uN(b, x, n) nir_u2uN(NULL, x, n)
#define nir_def_replace(d, w) (replaced = (w))
#define nir_builder builder2
''' + apple + r'''
#undef nir_builder
static uint64_t bits_of(const char *op, unsigned bits, uint64_t x) { return ask(op, false, mk(bits, x), NULL, NULL)->v.u; }
static double f1(const char *op, double x) { return ask(op, false, mf(32, x), NULL, NULL)->v.f; }
static double pw(const char *op, double x, double y, bool k) { constant = k; const double r = ask(op, false, mf(32, x), mf(32, y), NULL)->v.f; constant = false; return r; }
static bool near(double x, double y) { return fabs(x - y) <= 1e-9 * (1 + fabs(y)); }
static uint64_t cut(int op, unsigned from, unsigned to, double x) {
   nir_def in = { .bit_size = from, .num_components = 1, .flt = true }; in.v.f = x;
   nir_alu_instr alu = { .op = op, .def = { .bit_size = to } }; alu.src[0].src = &in; builder2 b = { false, 0 };
   replaced = NULL; exact_made = 0;
   assert(as_apple_counts(&b, &alu, NULL) && replaced && replaced->bit_size == to && exact_made == (from == 16) && !b.exact);
   return replaced->v.u;
}
int main(void)
{
   static const unsigned widths[] = { 8, 16, 32, 64 };
   uint64_t seed = 88172645463325252ull;
   for (unsigned w = 0; w < 4; w++) {
      const unsigned n = widths[w]; const uint64_t all = n == 64 ? ~0ull : (1ull << n) - 1;
      assert(bits_of("clz", n, 0) == n && bits_of("ctz", n, 0) == n && bits_of("popcount", n, 0) == 0 && bits_of("popcount", n, all) == n);
      for (unsigned i = 0; i < 4000; i++) {
         seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17;
         const uint64_t x = (seed >> (i % 60)) & all, y = (seed * 31) & all;
         if (x) { assert(bits_of("clz", n, x) == (unsigned)__builtin_clzll(x) - (64 - n)); assert(bits_of("ctz", n, x) == (unsigned)__builtin_ctzll(x)); }
         assert(bits_of("popcount", n, x) == (unsigned)__builtin_popcountll(x));
         if (n > 32) continue;
         const int64_t sxx = (int64_t)(x << (64 - n)) >> (64 - n), syy = (int64_t)(y << (64 - n)) >> (64 - n);
         assert(ask("hadd", false, mk(n, x), mk(n, y), NULL)->v.u == (x + y) >> 1 && ask("rhadd", false, mk(n, x), mk(n, y), NULL)->v.u == (x + y + 1) >> 1);
         assert(ask("hadd", true, mk(n, x), mk(n, y), NULL)->v.u == ((uint64_t)((sxx + syy) >> 1) & all));
         assert(ask("rhadd", true, mk(n, x), mk(n, y), NULL)->v.u == ((uint64_t)((sxx + syy + 1) >> 1) & all));
      }
   }
   assert(ask("mad24", false, mk(32, 1000), mk(32, 3000), mk(32, 7))->v.u == 3000007 && ask("mul24", true, mk(32, (uint32_t)-5), mk(32, 6), NULL)->v.u == (uint32_t)-30);
   for (int k = 0; k < 2; k++) {
      assert(near(pw("pow", -2, 3, k), -8) && near(pw("fast_pow", -2, 2, k), 4) && near(pw("pow", -2, 5, k), -32) && near(pw("pow", -2, 6, k), 64));
      assert(near(pw("pow", -2, -1, k), -0.5) && near(pw("pow", -2, -2, k), 0.25) && near(pw("pow", 2, 0.5, k), sqrt(2)) && near(pw("pow", 3, 5, k), 243));
      assert(near(pw("pow", -7, 0, k), 1)); const double none = pw("pow", -2, 0.5, k); assert(none != none);
      assert(near(pw("powr", 2, 7, k), 128)); const double r = pw("fast_powr", -2, 5, k); assert(r != r);
   }
   for (double x = -3; x <= 3; x += 0.25) {
      assert(near(f1("asinh", x), x < 0 ? -log(-x + sqrt(x * x + 1)) : log(x + sqrt(x * x + 1))));
      if (x >= 1) assert(near(f1("fast_acosh", x), log(x + sqrt(x * x - 1))));
      if (x > -1 && x < 1) assert(near(f1("atanh", x), 0.5 * log((1 + x) / (1 - x))));
   }
   assert(near(f1("tanpi", 0.25), 1) && near(f1("fast_tanpi", -0.25), -1) && f1("asinh", 0) == 0);
   assert(cut(0, 32, 8, 300.0) == 255 && cut(0, 32, 8, 254.9) == 254 && cut(0, 32, 8, -4.0) == 0 && cut(0, 16, 16, 65504.0) == 65504 && cut(0, 32, 16, 1e9) == 65535 && cut(0, 32, 8, NAN) == 0);
   assert(cut(1, 32, 8, 300.0) == 127 && cut(1, 32, 8, -300.0) == 0x80 && cut(1, 16, 8, -5.5) == 0xfb && cut(1, 32, 16, -1e9) == 0x8000 && cut(1, 32, 16, 40000.0) == 0x7fff);
   /* the rounding of a half stays; nothing else is touched */
   for (int op = 0; op < 5; op++) for (unsigned from = 16; from <= 32; from += 16) {
      nir_def in = { .bit_size = from, .flt = true }; nir_alu_instr alu = { .op = op, .def = { .bit_size = 32 } }; alu.src[0].src = &in; builder2 b = { false, 0 };
      const bool want = from == 16 && op < 3; replaced = NULL;
      assert(as_apple_counts(&b, &alu, NULL) == want && alu.exact == want && replaced == NULL);
      assert(!want || !as_apple_counts(&b, &alu, NULL));
   }
   printf("air numbers: PASS\n");
   return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    (Path(d) / 't.c').write_text(SRC, encoding='utf-8')
    subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', '-fno-builtin', str(Path(d) / 't.c'), '-o', str(Path(d) / 't')], check=True)
    subprocess.run([str(Path(d) / 't')], check=True, timeout=30)
# every piece of a copy is as wide as the whole length allows, a sampler is noted once, no 17th, atomics of floats become a loop
assert 'const unsigned step = bytes % 2 ? 1 : bytes % 4 ? 2 : 4;' in OPS
at = TO.index('same = o->inline_sampler && o->sampler_state == word;')
assert TO.rindex('uint64_t word = 0;', 0, at) < at < TO.index('if (next >= 16) {', at) < TO.index('info->resources = reralloc', at)
assert OPS.index('if (flt && shared)') < OPS.index('aop = nir_atomic_op_fadd;') and TO.index('device_writes_from_ir(c.nir, info);') < TO.index('nir_lower_atomics, not_of_floats')
assert TO.index('NIR_PASS(_, c.nir, nir_inline_functions);') < TO.index('nir_shader_alu_pass, as_apple_counts')
mtl = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
assert mtl.index('const unsigned widened = widen_varyings(vs, fs);') < mtl.index('nir_shader_intrinsics_pass(fs, slope_of_the_float')
print('air numbers, and what holds them: PASS')
