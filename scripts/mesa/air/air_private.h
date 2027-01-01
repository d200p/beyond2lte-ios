/*
 * Copyright © 2026 Darwin on redwood contributors
 * SPDX-License-Identifier: MIT
 */

/* Shared between air_to_nir.c and air_intrinsics.c. */

#ifndef AIR_PRIVATE_H
#define AIR_PRIVATE_H

#include "air_module.h"
#include "nir_air.h"

#include "nir.h"
#include "nir_builder.h"

/* Where a pointer points. AIR's address spaces say which kind of memory;
 * which buffer, and the byte offset into it, the translator tracks itself
 * (docs/air.md section 3): no pointer in the corpus is ever stored to
 * memory or cast to an integer, so a pointer never has to become a number.
 */
enum air_ptr_class {
   AIR_PTR_NONE,
   AIR_PTR_UBO,           /* a constant buffer: .binding is its index */
   AIR_PTR_SSBO,          /* a device buffer */
   AIR_PTR_SHARED,        /* threadgroup memory */
   AIR_PTR_SCRATCH,       /* an alloca, or a program-scope variable */
   AIR_PTR_CONSTANT_DATA, /* a constant global: nir->constant_data */
   AIR_PTR_FUNCTION_CONSTANT, /* a function constant: .binding is its index */
   AIR_PTR_TEXTURE,       /* a texture handle; offset: how many further on in the table, or NULL (air_choice.c) */
   AIR_PTR_SAMPLER,       /* a sampler handle; the same */

   /* An ARGUMENT BUFFER (`air.indirect_buffer`): .binding is the set's number
    * in air_ctx.argbufs and .offset the byte offset into it. A pointer loaded
    * through it RESOLVES to the member that byte offset names (argbuf_load),
    * which is the whole of why argument buffers need no addresses here; a
    * number loaded through it is read from the set's own buffer
    * (argbuf_bytes, round 143).
    */
   AIR_PTR_ARGBUF,

   /* A LOCAL, OR A READ-ONLY GLOBAL, THAT HOLDS A POINTER -- kept as a
    * translation-time slot and not as memory, because a pointer in this
    * frontend is a resolution and has no bytes to put anywhere. .binding is
    * the slot's number in air_ctx.slots, and a slot holds a whole air_val, so
    * what comes back out of one may itself be a texture or a sampler.
    *
    * Only a whole load or store at offset 0 reaches a slot. That is not a
    * simplification: the two shapes this exists for are `alloca ptr
    * addrspace(2)` followed by a store of a sampler argument, and
    * `constant %"struct.metal::sampler" { ptr addrspace(2) @__air_sampler_state }`
    * read through a getelementptr whose every index is zero -- and offset 0 of
    * a struct is offset 0 of its first member, transitively, which is the only
    * byte arithmetic a tree of values can answer. Anything else is refused by
    * name rather than resolved to whichever member the offset happened to land
    * on (air_to_nir.c, slot_at_zero).
    */
   AIR_PTR_SLOT,

   /* S10 port, round 159: THE ADDRESS OF A FUNCTION, .function. RenderBox hands
    * its helper the function the pipeline links as a pointer, and the helper
    * calls through it; a call is translated for its own arguments, so which
    * function it is stays known where it is called.
    */
   AIR_PTR_FUNCTION,

   /* S10 port, round 180: a pointer in a struct that a function returned, which points into no one place (air_ret_place). Whatever
    * uses it is refused; AIR_PTR_NONE would read as undefined. */
   AIR_PTR_LOST,
};

struct air_ptr {
   enum air_ptr_class class;
   unsigned binding;
   bool is_image;                    /* a texture the shader writes: an image, not a view */
   unsigned handles;                 /* S10 port: how many textures or samplers an argument is, whose offset is in bytes; 0: one */
   nir_def *offset;                  /* bytes, 32-bit; NULL means zero */
   const struct air_type *pointee;   /* for sizes, and for loads without a type */
   const struct air_function *function;   /* AIR_PTR_FUNCTION */
   unsigned beside;                  /* S10 port: a local in memory whose pointers are in slot `beside` - 1; 0: none */
   unsigned table, table_size;       /* S10 port, round 179: constant data: the one global it is into, its first byte and how
                                      * many it has; no size: more than one, or not known */
};

enum air_val_kind {
   AIR_VAL_NONE,
   AIR_VAL_SSA,   /* a scalar or vector */
   AIR_VAL_AGG,   /* a struct or array, as a tree of values */
   AIR_VAL_PTR,

   /* A POINTER as a value rather than a resolution. air_ptr is *(where, byte
    * offset)* decided while translating, which is what lets this frontend emit
    * load_ubo at Metal's own index with no descriptor indirection; a pointer
    * CHOSEN at run time has no such resolution, so the choice itself is kept
    * and made where the pointer is used. A pointer STORED to memory is the
    * other half of the same problem and has no form here at all -- see
    * docs/air.md section 3 for what that costs.
    */

   /* `select i1 %c, ptr %a, ptr %b`: .def is the condition and .elems[0..1]
    * are the two pointers. A LOAD through it loads BOTH and selects the
    * values, which is the only form NIR has; that is why it leaves a note.
    */
   AIR_VAL_PTR_SELECT,
};

struct air_val {
   enum air_val_kind kind;
   nir_def *def;
   struct air_ptr ptr;
   unsigned num_elems;
   struct air_val **elems;
};

/* One member of an argument buffer, as `air.struct_type_info` declares it.
 *
 * Found by `offset` and not by the member number, which is what makes the
 * three shapes SPIRV-Cross emits one case: a buffer member is the pointer
 * itself, while a texture or sampler member is a one-field
 * `metal::texture2d` / `metal::sampler` wrapper whose field sits at byte 0 of
 * it -- so the extra `getelementptr` into the wrapper adds nothing to the
 * offset and resolves by the same lookup (docs/air.md section 8.2).
 *
 * S10 port, round 143 (boot 146, Weather's background): a member may also be a
 * NUMBER kept in the set (`air.indirect_constant`), a set of its own reached
 * through a pointer, or a kind nothing here binds; the last is refused when a
 * shader reads it and not for being declared.
 */
enum air_argbuf_what {
   AIR_ARGBUF_VALUE,       /* bytes of the set itself */
   AIR_ARGBUF_RESOURCE,    /* a buffer, a texture or a sampler: .kind */
   AIR_ARGBUF_SET,         /* a pointer to another set: .node describes it */
   AIR_ARGBUF_OTHER,       /* .other says what */
};

struct air_argbuf_member {
   uint64_t offset;        /* bytes from the start of the set: the KEY */
   uint64_t size;          /* one element's bytes */
   unsigned count;         /* elements: `array<texture2d<half>, 3>` is one member */
   enum air_argbuf_what what;
   enum air_resource_kind kind;
   unsigned metal_id;      /* the member's own air.location_index: Metal's [[id(n)]] */

   /* A buffer member: 1 device, 2 constant, 0 when only the load can say. The
    * metadata does not -- not one of the 82 048 members of Resident Evil 4's
    * 7 857 argument buffers carries `air.address_space` -- so this comes from
    * the module's own struct type, and every load through the member checks the
    * pointer it loads against it (argbuf_load).
    */
   unsigned addrspace;
   bool read, write;
   const char *name, *type_name, *other;
   const struct air_md *node;   /* the member's own air.indirect_argument descriptor */
   const struct air_md *numbers;   /* a struct of numbers: its own air.struct_type_info */
};

struct air_argbuf {
   unsigned metal_index;   /* the outermost SET's own Metal [[buffer(n)]] */
   unsigned size;          /* air.buffer_size */
   unsigned addrspace;     /* 1 device, 2 constant: what a load of its own bytes is */
   unsigned param;         /* the entry point's parameter the set arrives as */
   /* round 143: the pointers that lead to a set inside a set, each one's byte in the set before it */
   unsigned steps, path[AIR_ARGBUF_STEPS];
   const char *name, *type_name;
   const struct air_md *node;
   unsigned num_members;
   struct air_argbuf_member *members;
};

/* S10 port, round 177: locals that hold pointers, over the attempts at one shader (air_locals.c) */
struct air_locals {
   void *mem_ctx;
   bool in_memory;       /* this attempt keeps them in memory, and not in slots */
   bool met;             /* there is one */
   bool crossed;         /* what a slot held was written over by another block, or by a function that was handed it */
   bool again;           /* something was learned of an address whose pointer is to be asked at run time ... */
   struct air_learned *learned;   /* ... and all that was (air_locals.c) */
   unsigned num_learned;
};

struct air_ctx {
   void *mem_ctx;
   const struct air_module *m;
   const struct air_function *fn;
   nir_shader *nir;
   nir_builder b;

   const struct air_to_nir_options *options;
   struct air_shader_info *info;

   /* S10 port (round 149): the constructors' stores and the way through each, made
    * when the interface first asks for a number they compute (init_of_module) */
   struct air_init *init;

   /* translated values, keyed on const struct air_value * */
   struct hash_table *values;
   /* air_block * -> nir_block * */
   struct hash_table *blocks;
   /* a cursor in each block, before its terminator, where phi stores go */
   struct hash_table *phi_cursors;
   /* phi -> nir register decl */
   struct hash_table *phi_regs;
   /* Where this function's constants are built: the top of its entry block,
    * which dominates every use of them. air_get caches a constant the first
    * time it is asked for, so the def has to be somewhere every later block
    * can see; built at the cursor of the first use, a constant shared by a
    * branch and the block after it is a non-dominating use, and nir_repair_ssa
    * turns that into undef on the path that misses the branch.
    */
   nir_cursor const_cursor;
   /* set while a constant is being built there, so that the elements of an
    * aggregate constant -- which come through air_get too -- keep appending
    * after it instead of each restoring the cursor to where the aggregate
    * itself will go, which put a vec before the components it reads */
   bool in_const;

   /* A call of another function in the module becomes a nir_call, and
    * nir_inline_functions folds it in afterwards. These two carry the state
    * that needs: the functions already translated, so a callee shared by two
    * call sites is translated once, and -- while a callee is being
    * translated -- the deref its `ret` has to store through, since a NIR call
    * returns nothing and the convention is an out-parameter at index 0.
    * ret_deref is NULL while the entry point is being translated, which is how
    * emit_return tells the two apart.
    */
   struct hash_table *fns;
   nir_deref_instr *ret_deref;

   /* S10 port, round 179: a callee that returns a POINTER returns its offset, a number; into what it points is one of these, one place
    * whatever the way through the function (fn_returns: of each such nir_function, for the calls of it). Round 180: and the pointers
    * inside a struct it returns, one for each number of ret_fields, which a member that is a number leaves alone. */
   struct air_ret_place {
      bool set, two;          /* some way returned one; two ways do not agree, or one could not be kept */
      bool moved, moves;      /* it has an offset, `at`; not the same known one by every way */
      uint32_t at;
      struct air_ptr ptr;     /* without its offset */
   } *ret_places;
   struct hash_table *fn_returns;

   /* ... and, for a callee whose return type is a STRUCT or an array, that type
    * and one out-parameter per NUMBER in it instead of one for the whole value:
    * a NIR function parameter carries a number, and a struct is a tree of
    * values in this translator and never a NIR value at all. ret_fields is in
    * the order ret_numbers() walks the type; the `[8 x i8]` tail padding that
    * Metal's own vertex-output structs carry takes no parameter, because
    * nothing may read or write it. ret_type is set only while such a callee is
    * being translated, and that is how emit_return tells this case from the
    * scalar one.
    */
   nir_deref_instr **ret_fields;
   const struct air_type *ret_type;

   /* What each module global resolves to, decided once (plan_globals) and
    * turned into a value in whichever function needs it (materialise_globals).
    * The two are separate because the deciding half has side effects that must
    * happen once -- it appends inline samplers to info->resources and lays out
    * shared and scratch memory -- while the making half emits an nir_def for
    * the byte offset, and a def belongs to the impl that created it. Copying
    * the entry point's values into a callee instead left the callee using the
    * caller's defs, which is a cross-function def/use: nir_repair_ssa then
    * asks the wrong function for its dominance metadata and asserts.
    */
   struct air_global_plan {
      enum air_ptr_class class;
      unsigned binding;
      unsigned offset;      /* bytes, when has_offset */
      bool has_offset;
      bool skip;            /* llvm.* lists, and anything that failed */

      /* A PROGRAM-SCOPE VARIABLE THAT IS A VALUE, not memory. Set by
       * plan_global_folding for a scalar integer global that the module only
       * ever loads and stores WHOLE, whose single store is in its
       * air.static_init constructor, and whose address never escapes. `known`
       * and `bits` are then filled when that store is translated and the value
       * turns out to be a constant -- which it is when it came from a function
       * constant -- and every later load answers with the constant instead of
       * a load_scratch. The scratch slot is still allocated and still written:
       * the fold is an answer on top of memory that is there, not a promise
       * that nothing reads it (air_to_nir.c, AIR_OP_LOAD).
       */
      bool fold;
      bool known;
      uint64_t bits;
      unsigned bit_size;

      /* S10 port: the same for the BYTES of a program-scope variable of any
       * type -- iOS 26's QuartzCore keeps its uber shader's configuration in a
       * FragmentShaderConfig struct the constructor fills field by field, and
       * the body reads fields through a select between it and a bound buffer
       * (plan_field_folding, air_to_nir.c). field_fold: every store that can
       * reach it is in the first block of an air.static_init function; kbytes
       * holds what those stores wrote as constants, kmask which bytes that is.
       */
      bool field_fold;
      unsigned size;
      uint8_t *kbytes, *kmask;
   } *global_plan;

   /* S10 port: set while an air.static_init function is being translated:
    * field folding records its constant stores then. */
   bool in_static_init;

   /* The translation-time slots: locals and read-only globals that hold a
    * POINTER. Grown as allocas are met; the read-only globals reserve theirs
    * in plan_globals, before any body is translated, and materialise_globals
    * fills each one from the global's initialiser in whatever builder is
    * asking -- the same rule the offsets follow, and for the same reason.
    */
   struct air_slot {
      struct air_val *val;
      const struct air_type *type;      /* what a whole load of it yields */
      const struct air_value *init;     /* a read-only global's initialiser, or NULL */
      uint32_t at;                      /* S10 port: the byte of scratch the local begins at, whose pointers these are */
      bool is_copy;                     /* made for a function from its caller's slot: what it stores the caller does not see */
      bool written;
      nir_block *block;                 /* the only one that wrote it, or NULL: several did (slot_written) */
   } *slots;
   unsigned num_slots;

   /* S10 port, round 177 (air_locals.c): how such locals are kept in this attempt, and, in memory, what is known of the
    * pointers in them */
   struct air_locals *locals;
   struct air_local_pointer *local_pointers;
   unsigned num_local_pointers;
   unsigned sides;      /* calls being made once for each of two pointers, one in the other (air_call_sides) */

   /* The reserved texture slot the null texture lives in, or -1 before anything
    * has asked for one. Allocated once per shader and shared by every
    * air.get_null_texture_* call in it, because a module with fifteen of them
    * (fixed_frag_lph_cph) wants one zero texture and not fifteen.
    */
   int null_texture_index;

   /* what the entry point's parameters are */
   unsigned num_params;
   struct air_val **params;

   /* the argument buffers the entry point declares, in the order its input
    * metadata lists them, which is the order their members are numbered in */
   unsigned num_argbufs;
   struct air_argbuf *argbufs;

   /* S10 port, round 179 (air_pick.c): the values that are the same for a whole instance, by which a descriptor may be chosen:
    * the vertex function's [[instance_id]], and the fragment function's flat inputs of one 32-bit number */
   nir_def *instance_id;
   unsigned num_flat_inputs;
   struct air_flat_input {
      nir_def *def;
      const char *link;
   } *flat_inputs;

   /* outputs, in the order of the returned struct's fields */
   unsigned num_outputs;
   struct {
      unsigned location;      /* gl_varying_slot or gl_frag_result */
      unsigned index;         /* dual-source index */
      nir_variable *var;
      nir_variable *var2;     /* [[clip_distance]] 5 to 8: the second vec4 */
      bool absent;            /* [[function_constant(false)]]: nothing is written */
      bool instance, other;   /* round 179: some return gives the [[instance_id]] here; some gives another value */
   } *outputs;

   /* S10 port, round 179: more than 32 values to or from the other stage, which share slots (air_varying_place) */
   bool pack_varyings;
   struct air_varying_room varying_room;

   unsigned scratch_size;
   unsigned shared_size;
   uint32_t tg_args;          /* the [[threadgroup(n)]] arguments there are, and the parameter each is */
   unsigned tg_param[32];

   /* module-scope variables, by their air_global */
   struct hash_table *globals;

   /* S10 port, round 159: the functions the pipeline links (options->linked, one
    * for one), each read and its globals planned the first time it is called */
   struct air_link {
      const struct air_module *m;
      const struct air_function *f;
      struct air_global_plan *plan;
      struct air_to_nir_options options;
   } *links;

   char error[256];
};

bool air_error(struct air_ctx *c, const char *fmt, ...) PRINTFLIKE(2, 3);

/* value bookkeeping */
struct air_val *air_val_ssa(struct air_ctx *c, nir_def *def);
struct air_val *air_val_ptr(struct air_ctx *c, struct air_ptr ptr);
struct air_val *air_val_agg(struct air_ctx *c, unsigned n);
bool air_copy_handles(struct air_ctx *c, const struct air_val *dst, const struct air_val *src,
                      uint64_t bytes);

/* a pointer chosen while the shader runs (air_choice.c) */
struct air_val *air_val_ptr_select(struct air_ctx *c, nir_def *cond, struct air_val *a, struct air_val *b);
bool air_is_pointer(const struct air_val *v);
/* what earlier translations learned of a place that holds pointers: air_locals.c */
bool air_learned_numbers(struct air_ctx *c, uint64_t at, const struct air_val *v, nir_def **which, nir_def **offset);
struct air_val *air_learned_pointer(struct air_ctx *c, uint64_t at, nir_def *which, nir_def *offset);
unsigned air_learned_places(const struct air_ctx *c, uint64_t at, const struct air_ptr **place);
bool air_learn_early(struct air_ctx *c, uint64_t at, const struct air_val *v);
struct air_val *air_retype_pointer(struct air_ctx *c, const struct air_val *v, const struct air_type *pointee);
bool air_in_table(const struct air_ptr *p);
nir_def *air_table_index(struct air_ctx *c, const struct air_ptr *p);
struct air_ptr air_table_place(struct air_ctx *c, struct air_ptr p);
struct air_val *air_choose_in_table(struct air_ctx *c, nir_def *cond, const struct air_val *a, const struct air_val *b);
struct air_val *air_choose(struct air_ctx *c, nir_def *cond, struct air_val *a, struct air_val *b);
struct air_val *air_load_choice(struct air_ctx *c, const struct air_val *v, const struct air_type *t, unsigned align);
bool air_store_choice(struct air_ctx *c, const struct air_val *v, nir_def *value, unsigned align);
bool air_call_pointer(struct air_ctx *c, const struct air_inst *in, const struct air_val *v);
bool air_call_sides(struct air_ctx *c, const struct air_inst *in, const char *name, unsigned operand, const struct air_val *v);
struct air_val *air_argbuf_load(struct air_ctx *c, struct air_ptr ptr, const struct air_type *type, unsigned align);

/* a descriptor chosen by the instance (air_pick.c) */
void air_pick_flat_input(struct air_ctx *c, nir_def *def, const char *link);
bool air_pick(const struct air_ctx *c, nir_def *offset, uint64_t *base, struct air_argbuf_pick *pick);
bool air_same_pick(const struct air_argbuf_pick *a, const struct air_argbuf_pick *b);

/* registers for a value of type `t`, whatever way it comes: a tree of them for a struct */
struct air_val *air_phi_regs(struct air_ctx *c, const struct air_type *t);
struct air_val *air_phi_load(struct air_ctx *c, const struct air_val *regs);
bool air_phi_store(struct air_ctx *c, const struct air_val *regs, const struct air_val *v);

/* a local that holds pointers, in memory (air_locals.c): a value of `type` out of it, into it, and what is known of the pointers
 * in `bytes` that were copied */
struct air_val *air_local_load(struct air_ctx *c, struct air_ptr from, const struct air_type *type, unsigned align);
bool air_local_store(struct air_ctx *c, struct air_ptr to, const struct air_val *v, const struct air_type *type, unsigned align);
bool air_local_copy(struct air_ctx *c, struct air_ptr to, struct air_ptr from, uint64_t bytes);
/* one attempt at a module, for air_to_nir() (air_locals.c) */
nir_shader *air_translate_module(void *mem_ctx, const void *bitcode, size_t size, const char *entry_point,
                                 const struct air_to_nir_options *options, const nir_shader_compiler_options *nir_options,
                                 struct air_shader_info *info, const char **error, struct air_locals *locals);
struct air_val *air_get(struct air_ctx *c, const struct air_value *v);
void air_set(struct air_ctx *c, const struct air_value *v, struct air_val *val);

/* an SSA value, with aggregates and pointers refused */
nir_def *air_get_ssa(struct air_ctx *c, const struct air_value *v);

/* the NIR type of an AIR type: bit size and components */
unsigned air_nir_bit_size(struct air_ctx *c, const struct air_type *t);
unsigned air_nir_components(const struct air_type *t);

/* Records that the shader was translated with a caveat: what it asked for and
 * what was done instead (air_shader_info.notes). Not an error -- translation
 * continues -- and not a warning about our own code: it is for a thing the
 * hardware or this frontend cannot do exactly, where doing something else is
 * still correct. Refusing is air_error; passing over it in silence is the one
 * option this is here to remove.
 */
void air_note(struct air_ctx *c, const char *fmt, ...) PRINTFLIKE(2, 3);

/* memory, by the pointer's class */
/* The reserved texture slot a null texture lives in, allocated on the first
 * air.get_null_texture_* of a shader and shared by the rest of them. Negative
 * when it does not fit, with the reason already in c->error. Across the file
 * boundary because the interface half decides it and the INTRINSIC half asks
 * (air_intrinsics.c).
 */
int air_null_texture_slot(struct air_ctx *c);
/* round 179: the unit of level 0 of the image BINDING, whose other levels are the units after it; negative: no room, said */
int air_level_units(struct air_ctx *c, unsigned binding);

nir_def *air_load_ptr(struct air_ctx *c, struct air_ptr ptr, const struct air_type *type,
                      unsigned align);
bool air_store_ptr(struct air_ctx *c, struct air_ptr ptr, nir_def *value, unsigned align);
struct air_ptr air_ptr_add(struct air_ctx *c, struct air_ptr ptr, nir_def *bytes);

/* air.* and llvm.* calls; the result is set on the instruction by the callee */
bool air_translate_call(struct air_ctx *c, const struct air_inst *in, const char *name);
/* a call of a function defined in this module, folded in by nir_inline_functions */
bool air_call_in_module(struct air_ctx *c, const struct air_inst *in, const char *name);

#endif /* AIR_PRIVATE_H */
