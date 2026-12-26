#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 159: a picture inside a struct inside an argument buffer (air_to_nir.c).

VFX, which draws Weather's sky, keeps a particle's picture as `struct { texture2d<half> storage; } texture [[id(201)]]`
in the set of its material. The member was kept as a struct of numbers and the pointer read from it refused, so the
shader with a picture could not be made; boot 175 did not even ask for it (tests/test_constants_dictionary.py), and the
clouds were grey rectangles. Here that set, an array of such structs, one with numbers and pictures, and one with
numbers alone, which stays as it was; and the same table as Metal's argument encoder is given it."""
import pathlib, re, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
AIR = ROOT / 'scripts/mesa/air'
SRC = (AIR / 'air_to_nir.c').read_text(encoding='utf-8')
PRIVATE = (AIR / 'air_private.h').read_text(encoding='utf-8')
PUBLIC = (AIR / 'nir_air.h').read_text(encoding='utf-8')


def part(begin, end, src=SRC):
    a = src.index(begin)
    return src[a:src.index(end, a)]


def cut(begin, src, end='\n};\n'):
    return part(begin, end, src) + end


PIECES = (part('static const char *\nmd_str(', '/* -- stage ---') +
          part('static const struct air_type *\nnamed_struct(', '/* Metal\'s argument buffer: `air.indirect_buffer`') +
          part('static unsigned\nargbuf_index_class(', 'int\nair_module_argument_buffer('))
KINDS = ''.join(cut(b, s) for b, s in (
    ('enum air_resource_kind {', PUBLIC), ('enum air_set_member_kind {', PUBLIC), ('struct air_set_member {', PUBLIC),
    ('enum air_argbuf_what {', PRIVATE)))
STEPS = re.search(r'#define AIR_ARGBUF_STEPS .*\n', PUBLIC + PRIVATE)[0]
TABLE = part('struct air_argbuf_member {', '\n};\n', PRIVATE) + '\n};\n' + cut('struct air_argbuf {', PRIVATE)
LISTED = part('   unsigned num = 0;\n   for (unsigned i = 0; i < ab.num_members; i++) {', '   *size = ab.size;')

PROGRAM = r"""
#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
typedef struct no_file FILE;      /* the little C library these tests have there */
#endif
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#include "air_module.h"
""" + STEPS + KINDS + TABLE + r"""
struct air_constant_value { unsigned index; uint64_t bits, bits_hi; bool supplied; };
struct air_options { unsigned num_constants; const struct air_constant_value *constants; };
struct air_ctx { const struct air_module *m; const struct air_options *options; void *mem_ctx; char error[256]; };
static void *grown(void *old, size_t n)          /* never given back: one program's memory */
{
   size_t *p = calloc(1, n + 16);
   assert(p != NULL);
   *p = n;
   if (old) { const size_t had = ((size_t *)old)[-2]; memcpy(p + 2, old, had < n ? had : n); }
   return p + 2;
}
#define reralloc(ctx, p, type, n) ((void)(ctx), (type *)grown(p, sizeof(type) * (size_t)(n)))
static char *ralloc_asprintf(void *ctx, const char *format, ...)
{ (void)ctx; char *r = grown(NULL, 256); va_list ap; va_start(ap, format); vsnprintf(r, 256, format, ap); va_end(ap); return r; }
static bool air_error(struct air_ctx *c, const char *format, ...)
{ va_list ap; va_start(ap, format); vsnprintf(c->error, sizeof c->error, format, ap); va_end(ap); return false; }
const char *air_md_string(const struct air_md *md) { return md && md->kind == AIR_MD_STRING ? md->str : NULL; }
/* every member of these structs is eight bytes after the one before, but the first, of 144 in the material */
uint64_t air_struct_member_offset(const struct air_module *m, const struct air_type *t, unsigned i)
{ (void)m; return i == 0 ? 0 : (t->num_members == 4 ? 136 : 0) + 8 * (uint64_t)i; }
""" + PIECES + r"""
static bool static_init_value(struct air_ctx *c, const struct air_global *g, uint64_t *out)
{ (void)c; (void)g; (void)out; return false; }        /* no place here is computed (tests/test_air_places.py) */
static int listed(struct air_argbuf ab, struct air_set_member **out)
{
   void *mem_ctx = NULL;
""" + LISTED + r"""
   return (int)num;
}

/* ---- metadata, by hand ---- */
static const struct air_type I32 = { .kind = AIR_TYPE_INT, .bits = 32 };
enum { MOST = 1200 };
static struct air_constant numbers[MOST]; static unsigned nn;
static struct air_md mds[MOST]; static struct air_md *ops[4 * MOST]; static unsigned nm, no;
static struct air_md *num(uint64_t u)
{ struct air_constant *k = &numbers[nn++]; assert(nn < MOST); k->base.kind = AIR_VALUE_CONSTANT; k->base.type = &I32; k->ckind = AIR_CONST_INT; k->u = u;
  struct air_md *m = &mds[nm++]; assert(nm < MOST); m->kind = AIR_MD_VALUE; m->value = &k->base; return m; }
static struct air_md *str(const char *s) { struct air_md *m = &mds[nm++]; assert(nm < MOST); m->kind = AIR_MD_STRING; m->str = s; m->len = (unsigned)strlen(s); return m; }
static struct air_md *node(unsigned n, struct air_md **with)
{ struct air_md *m = &mds[nm++]; assert(nm < MOST); m->kind = AIR_MD_NODE; m->num_ops = n; m->ops = &ops[no]; memcpy(m->ops, with, n * sizeof *with); no += n; assert(no < 4 * MOST); return m; }
#define NODE(...) node(sizeof((struct air_md *[]){ __VA_ARGS__ }) / sizeof(struct air_md *), (struct air_md *[]){ __VA_ARGS__ })
#define HAS(kind, id) NODE(num(0), str(kind), str("air.location_index"), num(id), num(1), str("air.sample"), str("air.arg_name"), str("x"))
#define MEMBER(off, size, count, type, name, desc) num(off), num(size), num(count), str(type), str(name), str("air.indirect_argument"), desc
#define INSIDE(layout) str("air.struct_type_info"), layout
#define SET(size, layout) NODE(num(40), str("air.indirect_buffer"), str("air.buffer_size"), num(size), str("air.location_index"), num(2), num(1), \
   str("air.struct_type_info"), layout, str("air.arg_type_name"), str("material"), str("air.arg_name"), str("material"))

static const struct air_argbuf_member *at(const struct air_argbuf *ab, uint64_t offset)
{ for (unsigned i = 0; i < ab->num_members; i++) if (ab->members[i].offset == offset) return &ab->members[i]; return NULL; }

int main(void)
{
   /* the material of VFX's particles: a number, a sampler, the struct with the picture, one more picture */
   static struct air_type device = { .kind = AIR_TYPE_POINTER, .addrspace = 1 }, constant = { .kind = AIR_TYPE_POINTER, .addrspace = 2 };
   static const struct air_type *in_wrapper[] = { &device }, *in_material[] = { &I32, &constant, NULL, &device };
   static struct air_type types[3];
   types[0] = (struct air_type){ .kind = AIR_TYPE_STRUCT, .name = "struct.material", .num_members = 4, .members = in_material };
   types[1] = (struct air_type){ .kind = AIR_TYPE_STRUCT, .name = "struct.wrapper", .num_members = 1, .members = in_wrapper };
   in_material[2] = &types[1];
   static struct air_module module;
   module.types = types;
   module.num_types = 2;
   struct air_ctx c = { .m = &module };
   struct air_argbuf ab = { 0 };
   struct air_md *wrapper = NODE(MEMBER(0, 8, 0, "texture2d<half, sample>", "storage", HAS("air.texture", 0)));
   struct air_md *material = NODE(MEMBER(0, 64, 0, "float4x4", "transform", HAS("air.indirect_constant", 0)),
      MEMBER(144, 8, 0, "sampler", "textureSampler", HAS("air.sampler", 200)),
      INSIDE(wrapper), MEMBER(152, 8, 0, "texture2d_wrapper", "texture", num(201)),
      MEMBER(160, 8, 0, "texture2d<half, sample>", "prebaked", HAS("air.texture", 230)));
   assert(argbuf_describe(&c, SET(176, material), &ab) && ab.num_members == 4 && ab.size == 176);
   const struct air_argbuf_member *m = at(&ab, 152);
   assert(m && m->what == AIR_ARGBUF_RESOURCE && m->kind == AIR_RESOURCE_TEXTURE && m->metal_id == 201 && m->size == 8 && m->count == 1 && m->node && !m->numbers);
   m = at(&ab, 160);
   assert(m && m->what == AIR_ARGBUF_RESOURCE && m->metal_id == 230);
   assert(at(&ab, 144)->kind == AIR_RESOURCE_SAMPLER && at(&ab, 0)->what == AIR_ARGBUF_VALUE);
   struct air_set_member *out = NULL;
   assert(listed(ab, &out) == 4 && out[2].id == 201 && out[2].offset == 152 && out[2].kind == AIR_SET_TEXTURE && out[2].count == 1);

   /* three in a row of { float; texture; sampler; }, 24 bytes and three ids each, then a buffer behind them */
   static const struct air_type *in_property[] = { &I32, &device, &constant };
   static const struct air_type *in_pbr[] = { NULL, &constant };
   static struct air_type three = { .kind = AIR_TYPE_ARRAY, .count = 3 };
   types[1] = (struct air_type){ .kind = AIR_TYPE_STRUCT, .name = "struct.property", .num_members = 3, .members = in_property };
   types[0] = (struct air_type){ .kind = AIR_TYPE_STRUCT, .name = "struct.material", .num_members = 2, .members = in_pbr };
   three.elem = &types[1];
   in_pbr[0] = &three;
   struct air_md *property = NODE(MEMBER(0, 4, 0, "float", "value", HAS("air.indirect_constant", 0)),
      MEMBER(8, 8, 0, "texture2d<half, sample>", "picture", HAS("air.texture", 1)), MEMBER(16, 8, 0, "sampler", "how", HAS("air.sampler", 2)));
   ab = (struct air_argbuf){ 0 };
   assert(argbuf_describe(&c, SET(80, NODE(INSIDE(property), MEMBER(0, 24, 3, "property", "p", num(10)),
      MEMBER(72, 8, 0, "float", "rest", HAS("air.buffer", 40)))), &ab) && ab.num_members == 10);
   for (unsigned k = 0; k < 3; k++) {
      assert(at(&ab, 24 * k)->what == AIR_ARGBUF_VALUE && at(&ab, 24 * k)->metal_id == 10 + 3 * k && at(&ab, 24 * k)->size == 4);
      assert(at(&ab, 24 * k + 8)->kind == AIR_RESOURCE_TEXTURE && at(&ab, 24 * k + 8)->metal_id == 11 + 3 * k);
      assert(at(&ab, 24 * k + 16)->kind == AIR_RESOURCE_SAMPLER && at(&ab, 24 * k + 16)->metal_id == 12 + 3 * k);
   }
   assert(at(&ab, 72)->metal_id == 40 && at(&ab, 72)->what == AIR_ARGBUF_RESOURCE);

   /* a struct in a struct: the ids add up */
   ab = (struct air_argbuf){ 0 };
   struct air_md *outer = NODE(MEMBER(0, 4, 0, "float", "a", HAS("air.indirect_constant", 0)), INSIDE(wrapper), MEMBER(8, 8, 2, "texture2d_wrapper", "t", num(5)));
   assert(argbuf_describe(&c, SET(64, NODE(INSIDE(outer), MEMBER(16, 24, 0, "outer", "o", num(100)))), &ab) && ab.num_members == 3);
   assert(at(&ab, 16)->metal_id == 100 && at(&ab, 24)->metal_id == 105 && at(&ab, 32)->metal_id == 106 && at(&ab, 32)->kind == AIR_RESOURCE_TEXTURE);

   /* numbers alone stay one member with their layout, in either way of writing it */
   struct air_md *plain = NODE(num(0), num(4), num(0), str("float"), str("x"), num(4), num(4), num(0), str("float"), str("y"));
   struct air_md *described = NODE(MEMBER(0, 4, 0, "uint", "__s", HAS("air.indirect_constant", 0)));
   ab = (struct air_argbuf){ 0 };
   assert(argbuf_describe(&c, SET(32, NODE(INSIDE(plain), MEMBER(0, 8, 2, "pair", "p", num(3)), INSIDE(described), MEMBER(16, 4, 0, "metal::_atomic", "n", num(9)))), &ab) &&
          ab.num_members == 2 && ab.members[0].numbers == plain && ab.members[1].numbers == described && ab.members[0].what == AIR_ARGBUF_VALUE);
   out = NULL;
   assert(listed(ab, &out) == 5 && out[0].id == 3 && out[3].id == 6 && out[3].offset == 12 && out[4].id == 9 && out[4].offset == 16);

   /* damaged: a member with no descriptor beside one that has it is a struct of numbers as before, not a refusal of the set */
   struct air_md *half = NODE(MEMBER(0, 8, 0, "texture2d<half, sample>", "t", HAS("air.texture", 0)), num(8), num(4), num(0), str("float"), str("y"));
   ab = (struct air_argbuf){ 0 };
   assert(argbuf_describe(&c, SET(16, NODE(INSIDE(half), MEMBER(0, 16, 0, "half", "h", num(1)))), &ab) && ab.num_members == 1 && ab.members[0].numbers == half);
   puts("argument buffers in the shader: structs of pictures and of numbers PASS");
   return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 't.c').write_text(text, encoding='utf-8', newline='\n')
        subprocess.run(['cc', '-std=gnu2x', '-O1', '-Wall', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter', '-I', str(AIR),
                        str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')]).returncode


if __name__ == '__main__':
    assert run(PROGRAM) == 0
