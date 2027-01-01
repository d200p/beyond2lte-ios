# AIR frontend (Metal shaders to NIR)

These files are HakiOS's AIR frontend, copied unchanged from
[oosexgang/hackios-xnu-kernel](https://github.com/oosexgang/hackios-xnu-kernel)
at commit `63fc2b4633bac3af8e57dadab9f5a8d4cb940438`, directory `tools/mesa/air/`
(`air_run.c` left out: it needs freedreno). Licence: MIT, "Copyright © 2026
Darwin on redwood contributors", as each file's header says.

What it does: reads Apple's shader bitcode (AIR, one module per function of a
`.metallib`) with its own bitcode reader, no LLVM, and translates it to Mesa
NIR. Its conventions (UBO index = `[[buffer(n)]]`, texture and sampler indices
separate, `shader_in`/`shader_out` variables, upper-left `frag_coord`) are in
HakiOS's `docs/air.md`, section 3.1.

`scripts/mesa/build-panfrost-ios.sh` copies this directory to
`src/compiler/air` of the Mesa 25.0.7 tree and adds `subdir('air')` after
`subdir('spirv')` in `src/compiler/meson.build` (HakiOS's
`tools/mesa/air-frontend.patch`, the same single line). The S10 port's own use
of it is `scripts/mesa/b2l-target/b2l_mtl_sweep.c` (docs/metal-on-panfrost.md,
milestone M0).

Changes made here to these files, each marked "S10 port" in the source and
made in a commit of its own so the difference from upstream stays readable:

- `air_intrinsics.c`: iOS 26.6's AIR (`air64_v28`) reads a texture with
  `air.read_texture_2d(tex, air.get_read_sampler(), coord, offset, level, 0)`.
  `air.get_read_sampler` gives a sampler pointer bound to nothing, and the read
  branch consumes it and the offset (adding a non-zero one to the coordinate).
  QuartzCore's `sdf_gen_field`, `sdf_gen_gradients`, `rim_outline`,
  `brim_jump`, `brim_outline`, `read_surf_frag`, `compute_apl` and
  `compute_average_luma` were refused for it in boot 64.
- `air_to_nir.c`, `air_private.h`: field folding (`plan_field_folding`,
  `field_fold_store`, the head of `air_load_ptr`). iOS 26's uber shader keeps
  its configuration in a `FragmentShaderConfig` struct filled by the
  constructor and read through `select(has_config == 0, @config, runtime)`;
  only scalar globals were folded, so the shader stayed whole whatever the
  constants (72 618 NIR instructions, 47 s in Bifrost, boot 65). A variable
  whose every store is in the first block of an `air.static_init` function,
  through constant getelementptrs and casts only, and whose address escapes
  nowhere, now answers loads of bytes those stores wrote as constants.
- `air_to_nir.c`, `nir_air.h`: `air_module_function_constant_decls`, each
  function constant's index with its name and type name, read from the same
  `!air.function_constants` nodes as `air_module_function_constants`. Core
  Animation gives 46 of its constants by name (`setConstantValue:type:withName:`)
  and the Metal runtime (`scripts/mesa/b2l-target/b2l_mtl.c`, milestone M2)
  matches those names to indices with it.
- `air_to_nir.c`, `nir_air.h`: `air_varying.link`, the string a varying is
  linked by on both stages (after `air.vertex_output` / `air.fragment_input`,
  `generated(5colorDv4_Dh)`); `name` stays as it was, which for a fragment
  input is its `air.arg_name` and does not match the vertex output's. The Metal
  runtime links a pipeline's fragment inputs to its vertex outputs with it.
- `air_to_nir.c` (`unlinked_visible_call`), iOS 27.2.1 (24B156, `air64_v29`): a
  call of a visible function reference (`custom_blend.MTL_VISIBLE_FN_REF`, only
  declared, section `air.externally_defined`) answers its colour argument, with
  a note. iOS 27's RenderBox has one in 34 fragment functions behind a bit that
  does not fold here; every one of them would have been refused.
- `air_intrinsics.c`: `llvm.umax`, `llvm.umin`, `llvm.smax` and `llvm.smin`
  (iOS 27's `stroke_arc_instanced_vert_lpf` and `_lph`).
- Round 143, `air_to_nir.c`, `air_private.h`, `nir_air.h`: argument buffers with
  numbers in them (`air.indirect_constant`, and structs of numbers), arrays and
  sets inside sets; members get their binding when a load reads them, and
  `air_resource.argbuf_path` says at which byte of which set each one is.
  `air_module_argument_buffer` describes a set without translating the shader.
- Round 177: `air_locals.c` and `air_choice.c` (HakiOS's, with what is written in
  their heads), and with them `air_to_nir()` is the loop that translates a module
  again and `air_translate_module()` what it was. `ret_numbers()`: what a function
  returns, nested or an array. `resolve_pointer_phi()`: edges that go back. `nir_run.h`,
  `air2nir --run`: a shader run with its memory. `air_signature.c`: what a
  [[stitchable]] function takes and returns, without translating it.
- Round 179: `air_pick.c` (ours): one of an array of descriptors in a set, chosen by a number the program keeps for
  each instance, written down in `air_resource.pick` for the runtime to follow; `air_varying.instance`, a vertex output
  that is the [[instance_id]]; a texture's handle that is loaded as a number; arrays of up to 65,536 descriptors.
