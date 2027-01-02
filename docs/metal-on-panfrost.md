# Metal on the Mali-G76 (Panfrost)

Goal: Core Animation's own Metal renderer (`CA::OGL::MetalContext`) drawing the
window server on the S10's GPU, so that the effects iOS 26 only has in Metal
(Liquid Glass, vibrancy, SDF shapes, the blur passes) are drawn by Apple's own
shaders instead of being approximated on the OpenGL ES path.

Status (2026-11-17): M0 written, not built yet. The OpenGL ES path
(`docs/mesa-panfrost.md`) stays the default and the fallback.

## M0 as written

- `scripts/mesa/air/`: HakiOS's AIR frontend, unchanged (its README says from
  which commit); `build-panfrost-ios.sh` copies it to `src/compiler/air` and
  adds `subdir('air')`; the b2l target links `idep_air`.
- `scripts/mesa/b2l-target/b2l_mtl_sweep.c`, exported `b2l_mtl_sweep(start,
  progress_path)`: thin the fat library to its AIR64 slice, `air_metallib_parse`,
  then per job `air_to_nir` (Panfrost v7's NIR options) →
  `nir_assign_io_var_locations` → `bifrost_preprocess_nir(0x7211)` →
  `panfrost_nir_lower_sysvals` → `pan_shader_compile_v7`. Jobs: every function
  once with no function constant supplied, then each `fixed_frag_*` once per
  texture function in the GLES census list with constant 28 supplied. One log
  line per job through a B2LMali client that only logs (the kernel's runtime is
  reached by no log call).
- `userspace/b2l-gpu.c`: with `b2l_mtl_sweep=1`, 45 s after backboardd starts,
  once per boot, `posix_spawn` another `/usr/libexec/backboardd` with
  `B2L_MTL_SWEEP=<job>`; the library's constructor sees it first and runs the
  sweep at background QoS, then exits. A child that dies or makes no progress
  for 120 s is restarted after its job (40 restarts at most); the progress file
  is `/private/var/tmp/b2l-mtl-sweep.next`, 4294967295 when finished.
- `uefi/XnuLoader/XnuLoader.c`: `b2l_mtl_sweep=1`.

What its log is to answer: which of QuartzCore's functions the frontend takes
on iOS 26's AIR (HakiOS measured iOS 16.5's), where Bifrost's compiler stops,
and how long the uber shader takes to compile on the phone's CPU.

## M0 result (boot 64, build 63)

QuartzCore's library: AIR64 slice 1,552,128 bytes, MTLB 1.2, 189 functions.

- 137 compiled to Bifrost code: every vertex function (the fixed_vert uber
  shaders in 1 to 4 s), the downsample, narrow and variable blurs, all six
  glass functions (glass_background[_sdf][_no_bleed], glass_foreground[_sdf],
  5 to 14 KB of code), the framebuffer-fetch ones (p3_clamp, edr_clamp,
  path_blit).
- 16 refused as tile shaders / imageblocks: expected, CA asks for them only
  when the device supports tile shaders.
- 16 refused for `air.get_read_sampler` (iOS 26's form of texture.read()).
- 9 functions (x2) crashed Bifrost in `bi_alu_src_index` (stack from the
  kernel's B2L BT lines with the Mesa symbol map): all and only the fragment
  functions that read `[[position]]`. The frontend emits it as a system-value
  variable for the consumer to lower; nothing lowered it.
- `fixed_frag_lph_cph`/`_cpf` ran past the 120 s limit, unsupplied and with only
  the texture function supplied; which phase was not known.

## M0.1

- The AIR frontend takes the iOS 26 read form (scripts/mesa/air/README.md).
- `nir_lower_system_values` (and the compute one), the half-pixel centre and
  then the driver locations before Bifrost.
- The uber shader only with constants, six texture functions, each phase
  (AIR, preprocessing, Bifrost) logged with its time and NIR size; the stall
  limit 600 s per phase; the child at utility QoS with the CPU monitor off;
  the parent logs the phase a child died in.

## M0.1 result (boot 65, build 64)

- 173 of 189 functions compile; the 16 left are the tile shaders. The read
  form and the position fix work (dynamic_system_ootf_decimate, the radial and
  conic gradients, variable_blur_frag, path_rect/path_cubic all compile).
- Ordinary functions: AIR 5 to 200 ms, Bifrost 2 to 150 ms at utility QoS.
- The uber shader did not specialise: 72 618 NIR instructions for texture
  functions 0, 1 and 52 alike, 56 475 after preprocessing, 47.4 s in Bifrost,
  296 160 bytes of code, 64 registers, 220 bytes of thread storage. Its
  configuration is a struct the frontend did not fold.
- QuartzCore's `default.pipelinelib` is an empty directory on iOS 26: there
  are no prebuilt variants to take, the specialisation is ours.
- backboardd (the real one) crashed at 196 s opening Weather, in the GLES
  path: `gli_tex_image2D` → `_mesa_TexImage2D` → `st_TexSubImage` →
  `util_copy_box` → `memcpy` reading the pixels Core Animation passed. Not in
  the Metal code (another process), while the child compiled the uber shader
  at utility QoS; no jetsam.

## M0.2

- Field folding in the frontend (scripts/mesa/air/README.md).
- The sweep compiles only the two uber shaders: six texture functions each,
  and the generic shader (fc_generic = 1, the configuration from its buffer at
  run time) once, which is the one that could be compiled once and kept as the
  fallback while specialised variants compile. A NIR clean-up after the
  frontend shows what folding left; 120 s after backboardd starts, background
  QoS.

## What iOS 26 does (read from the 23G90 cache)

- **Discovery.** `-[MTLIOAccelServiceGlobalContext init]` (Metal) matches
  `IOAcceleratorES` services; `getMetalPluginClassForService` reads the
  service's `MetalPluginName` (bundle `/System/Library/Extensions/<name>.bundle`)
  and `MetalPluginClassName` (`-classNamed:`, else the principal class), and
  keeps the class only if it is a subclass of Metal's base device class
  (`_MTLDevice`, as HakiOS found on iOS 16). The device is then made with
  `-initWithAcceleratorPort:`. Same mechanism as iOS 16.
- **Core Animation's side.** `CAMetalContextCreate` probes `IOAcceleratorES`
  for about 30 s today and falls back to OpenGL ES (`docs/build-0065.md`).
  QuartzCore's Metal code (600 functions) sends 353 distinct selectors. It asks
  the device first what it can do: `supportsTileShaders`,
  `supportsMemorylessRenderTargets`, `supportsRasterOrderGroups`,
  `supportsSIMDGroup`, `supportsSIMDReduction`, `supportsSIMDShuffleAndFill`,
  `supportsNativeHardwareFP16`, `supportsLossyCompression`, `supportsFamily:`,
  limits (`maxTextureWidth2D`, `maxFragmentTextures`, alignments). Answering NO
  where the Mali has nothing keeps CA off tile shaders and imageblocks.
- **Shaders.** `QuartzCore.framework/default.metallib` exists on iOS 26 (fat:
  AIR64 slice + Apple GPU binary; 189 functions per slice). The window server's
  fragment work is one uber shader (`fixed_frag_lph_cph`) specialised by
  function constants; `FragmentShaderConfig` field 2 (`texture_function`) is the
  same function code the OpenGL ES path reports (52 = `vcm`, 59 = `dff`, ...).
  Separate functions: downsample/blur passes, variable blur (render and
  compute), glass background/foreground, SDF field generation, path rendering.
  LLVM 23's `llvm-dis` reads the AIR (tools/third-party, not committed).

## Architecture

```
backboardd (CA::OGL::MetalContext)
   |  Metal.framework: MTLCreateSystemDefaultDevice -> IOAcceleratorES -> bundle
   v
B2LMetal.bundle (Objective-C)       _MTLDevice / _MTLCommandQueue / ... subclasses,
   |                                MTLDevice + MTLDeviceSPI etc. declared,
   |                                unknown selectors logged once, answered 0
   v
libb2l-mesa.dylib: b2l_mtl_* (C)    a Gallium frontend over the same pipe_screen
   |                                the EAGL layer uses (b2l_fscreen):
   |                                buffers, textures (IOSurface import), samplers,
   |                                pipelines (blend/raster/DSA CSOs + shaders),
   |                                render passes (framebuffer, clears, draws),
   |                                blits, compute dispatch, fences
   |  shaders: AIR --air_to_nir (HakiOS, MIT)--> NIR --Metal lowering--> Panfrost
   v
Panfrost (Gallium, Mesa 25.0.7) -> b2l_drm -> B2LMali (kernel)
```

Why Gallium and not a hand-written backend (hakios-metal does PM4 for the
Adreno by hand) or Metal on Vulkan (metal2vulkan + PanVK): Panfrost already
runs here, handles job chains, tiler, blend shaders, framebuffer fetch, AFBC
and IOSurface import; PanVK on Bifrost v7 is not conformant in 25.0.7 and the
Vulkan route measured half the speed on the Adreno.

### Metal semantics on Gallium

| Metal | Gallium / NIR |
|---|---|
| NDC y up, row 0 at the top, depth 0..1 | viewport y scale negated, `clip_halfz`, front face flipped with it, `[[position]]` upper-left origin |
| `[[buffer(n)]]` constant / `setVertexBytes` | UBO n+1 (user buffers for bytes) |
| `[[buffer(n)]]` device | SSBO n |
| `[[texture(n)]]`, `[[sampler(m)]]` | sampler view n, sampler state m (separate indices in NIR tex) |
| `constexpr sampler` | a sampler state made at pipeline creation, bound past the API's |
| `[[color(n)]]` input (framebuffer fetch) | `load_output` in the fragment shader (Panfrost: tile buffer read) |
| function constants | folded by air_to_nir (`is_function_constant_defined` kept) |
| vertex descriptor | `pipe_vertex_element` + vertex buffers |
| blend descriptor per attachment | `pipe_blend_state` (independent blend) |
| load/store actions | `clear` at pass begin; store Don'tCare = invalidate |
| shared storage buffers | persistent coherent mapped `pipe_resource` |
| `MTLSharedEvent`, completion handlers | `pipe_fence_handle` + a completion thread |
| memoryless textures | ordinary textures |
| tile shaders, imageblocks, raster order groups, SIMD-group functions | not offered (device answers NO) |

## Milestones (each a build and a boot; GLES stays the default)

| # | What | Checked by |
|---|---|---|
| M0 | air_to_nir in the Mesa build; at boot `b2l-gpu` compiles every function of the phone's own QuartzCore `default.metallib` (no file leaves the phone) through NIR to Bifrost code, the uber shader with the function-constant sets the GLES census saw | kernel log: compiled / refused per function, with the reason |
| M1 | kernel: an `IOAcceleratorES` nub under B2LMali with `MetalPluginName`/`MetalPluginClassName` behind boot-arg `b2l_metal=N` (1: a test program only); B2LMetal.bundle installed in the root; device + queue + caps, every other selector logged | `b2l-mtltest`: the device, its name, the first unanswered selectors |
| M2 | buffers, textures (IOSurface), samplers, library/functions, render and compute pipelines, command buffers, blit, render pass with clear and draw | `b2l-mtltest` draws a triangle and a textured quad into an IOSurface, read back pixel by pixel |
| M3 | backboardd shown the device (`b2l_metal=2`); a marker falls back to OpenGL ES after a crash, as the GLES bring-up did | the lock screen and home screen drawn by Metal; crash reports |
| M4 | the rest CA asks: events, heaps/residency sets, variable blur compute, glass passes; speed | the GLES glitches gone (labels, Calculator keys, widgets, tab bars), frame rate |

## Licences

- HakiOS `tools/mesa/air/` (AIR to NIR, metallib reader): MIT, "Darwin on
  redwood contributors"; copied with its headers.
- hakios-metal `plugin/HakiosMetal.m`: MIT; read as reference.
- HakiOS `userland/src/HakiosMetalCA.m`: origin unverified there; not copied.
- Apple's `default.metallib` and the AIR disassembly stay off the repository.

## M0.2 result (boot 66, build 65)

Field folding works. fixed_frag_lph_cph and _cpf, background QoS (little
cores), texture function supplied and nothing else:

| texture function | NIR after the frontend | after clean-up | Bifrost | code |
|---|---|---|---|---|
| 0 clr | 677 | 278 | 34 ms | 1392 B |
| 1 img | 665 | 268 | 21 ms | 1216 B |
| 52 vcm | 963 | 349 | 36 ms | 1216 B |
| 59 dff | 748 | 298 | 24 ms | 1216 B |
| 66 kfh | 956 | 398 | 39 ms | 1216 B |
| 70 ghn | 664 | 268 | 22 ms | 1264 B |
| generic | 72 657 | 24 910 | 176 555 ms | 273 392 B |

The frontend takes 0.9 to 1.9 s per variant (the whole module is read and
translated each time); Bifrost tens of milliseconds. Every variant still has
148 bytes of thread storage: the constructor's stores into the folded struct
stay, and nothing removes stores to scratch nobody loads. No crash in the
boot; spindump stayed quiet.

What it decides for M2: compile the specialised variant a pipeline asks for,
on demand, and keep a cache on disk; the generic shader is not worth its
three minutes. To do later: read each module once per library, not once per
variant; drop dead scratch stores.

## M1 as written (build 66)

- `xnu-overlay/iokit/Kernel/arm/B2LMali.cpp`: a class `IOAcceleratorES` and,
  with boot argument `b2l_metal=N` (N >= 1), one such nub under B2LMali once
  its self-test passed, with `MetalPluginName` = `B2LMetal-<hash>` and
  `MetalPluginClassName` = `B2LMetalDevice` ("B2L METAL:" in the kernel log).
- `xnu-overlay/bsd/kern/b2l_userspace_seed.h`: the bundle published with the
  GPU library, `/System/Library/Extensions/B2LMetal-<hash>.bundle/{Info.plist,
  B2LMetal}`, the hash over both so a new build is a new bundle.
- `scripts/build-gpu-library.py`: builds `userspace/b2l-metal.c` (a dylib,
  ad-hoc signed) and its Info.plist into the kernel's payload header.
- `userspace/b2l-metal.c`: the plug-in. A `_MTLDevice` subclass made at run
  time with `MTLDevice` and `MTLDeviceSPI` declared, `-initWithAcceleratorPort:`,
  `-name`, `-registryID`, `-maxBufferLength`, `-newCommandQueue` (a
  `_MTLCommandQueue` subclass with the `MTLCommandQueue*` protocols); every
  other message answered with a zero of the protocol's return type and logged
  once ("mtl M1:"). The approach is HakiOS's (hakios-metal plugin, MIT).
  Level 1 shows the device only to a process with `B2L_MTL_TEST` set; level 2
  (M3) to everyone.
- `userspace/b2l-gpu.c`: 60 s after backboardd starts, once per boot, another
  backboardd with `B2L_MTL_TEST=1`, whose constructor calls
  `MTLCreateSystemDefaultDevice()`, logs the device, its name, a command queue
  and a few capability answers, and exits.
- `uefi/XnuLoader/XnuLoader.c`: `b2l_metal=1`; the M0 sweep off.

Also in this build, for the OpenGL ES path: `gli_tex_image2D` and
`gli_tex_sub_image2D` (b2l_eagl.c) check with `vm_region_64` that every page
the upload reads is mapped and readable, and upload nothing otherwise -- boot
65's backboardd crash (memcpy under `_mesa_TexImage2D`), the check UniXNU's
AdrenoMetal added on 18 November for client buffers.

## M1 result (boot 67, build 66)

- The kernel published `B2LMetal-431d96f31bbd.bundle` (error 0) and registered
  the IOAcceleratorES at level 1.
- The test child: `MTLCreateSystemDefaultDevice()` returned a `B2LMetalDevice`
  in 80 ms; `-name` "Mali-G76 MP12 (Panfrost, S10)", `-registryID` 8451 (the
  accelerator port); `-newCommandQueue` a `B2LMetalQueue`. While adding the
  device Metal asked one message the class has no method for: `-featureProfile`
  (answered 0). `_MTLDevice` itself answers the capability questions:
  `supportsTileShaders` 0, `supportsRasterOrderGroups` 0,
  `supportsNativeHardwareFP16` 0, `supportsFamily:` Apple4 0 -- and
  `supportsMemorylessRenderTargets` 1, which M2 has to answer itself.
- backboardd, SpringBoard, chronod, iconservicesagent, WidgetRenderer, Weather
  and MobilePhone loaded the bundle, were not shown the device, and stayed as
  they were. No crash in the boot.
- With an IOAcceleratorES present Core Animation stops looking for one sooner:
  backboardd made its OpenGL ES renderer at about 49 s instead of 59 s; the
  context was ready at about 61 s in both boots.
- The texture upload page check did not have to act (Weather opened).

## M2a as written (build 67)

M2 in two builds: M2a the objects, the shaders through Gallium and render
passes that only clear; M2b the draws.

- `scripts/mesa/b2l-target/b2l_mtl.h`, `b2l_mtl.c`: the Gallium half, one
  table (`b2l_mtl_api(1)`) the plug-in takes with one dlsym. The process's
  Panfrost screen (`b2l_fscreen`, the EAGL layer's) and a context of its own
  under a lock; buffers mapped once, persistently, for `-contents`; textures,
  IOSurfaces imported as the EAGL layer imports them; sampler and
  depth-stencil CSOs; libraries read by the AIR frontend (fat or thin, from a
  file or bytes); functions with their constants (by index, or by name through
  `air_module_function_constant_decls`), translated when a pipeline first needs
  them and kept; render pipelines: fragment inputs linked to vertex outputs by
  `air_varying.link`, system values lowered, the half-pixel position, driver
  locations, then Panfrost's own `create_vs_state` / `create_fs_state` (which
  compile the default variant there and then), blend and vertex element CSOs;
  command buffers recorded as a list and executed in order at commit (render
  passes: framebuffer, Clear load actions as `clear` per target; buffer copy
  and fill; texture copy; buffer to texture and back), then a flush with a
  fence. B2LMali runs each job to its end, so commit returns with the GPU's
  work done.
- `scripts/mesa/air`: two frontend additions (README): constant names and
  types; the name varyings link by.
- `userspace/b2l-metal.c`: buffers, textures (IOSurface ones), samplers,
  depth-stencil states, libraries (URL, file, data, default), functions
  (`newFunctionWithName:`, `...constantValues:error:`,
  `newFunctionWithDescriptor:error:`, the constants read through Metal's own
  `newIndexedConstantArray` / `newNamedConstantArray`), render pipeline states,
  command buffers (commit, handlers on a serial queue, status, error), render,
  blit and compute encoders. Every class but the device and the queue is made
  on NSObject, so nothing of Metal's private bases runs uninitialised. Draws
  and compute are recorded as not implemented: the command buffer ends in
  error. `supportsMemorylessRenderTargets` is NO; a few limits answered.
- `userspace/b2l-mtltest.c`: the test child's steps, each logged with ok or
  FAILED ("mtl M2: test:"): buffers zeroed and from bytes; a blit copy and
  fill; a 64 x 64 BGRA8 texture written and read back; an IOSurface texture;
  render passes clearing the IOSurface to (0.25, 0.5, 0.75, 1) and the texture
  to red, read back pixel by pixel; a texture copy; a sampler; QuartzCore's
  library; pipelines std_vert0 + attachment_clear and fixed_vert_lph_spc +
  fixed_frag_lph_cph with `fc_texture_function` = 0 given by name. The child
  may run 120 s.

Risk: the test's jobs share the GPU address space with backboardd's OpenGL ES
work; a job that faults stops it until the GPU is reset, which would freeze
the interface until a reboot.

## M2a result (boot 68, build 67)

All 14 steps passed (log `logs/2026-11-21-userspace-boot68-build67`). The test
child ran at about 86 s, took 2 s and exited 0; the kernel freed its 16 buffer
objects with its client.

- `MTLCreateSystemDefaultDevice` gave `B2LMetalDevice` in 451 ms, opening
  libb2l-mesa and its Panfrost context included (25 ms); the only message
  without a method was again `-featureProfile`. `supportsMemorylessRenderTargets`
  is now NO.
- Buffers zeroed and from bytes; a blit copy and fill, 0 bytes wrong (0.9 ms).
- A 64 x 64 BGRA8 texture written and read back unchanged; an IOSurface (id
  19) imported as a texture.
- Render passes clearing the IOSurface and the texture: 0 of 4096 pixels wrong
  in each, read back through the IOSurface's own lock (1.1 ms for both, two
  fragment jobs); `copyFromTexture:toTexture:` 0 pixels wrong.
- A sampler; QuartzCore's library, 189 functions, in 2 ms.
- std_vert0_lph + attachment_clear_frag_lph: AIR 7 ms, Panfrost 3 ms.
- fixed_vert_lph_spc + fixed_frag_lph_cph with `fc_texture_function` = 0 given
  by name: AIR 316 ms (utility QoS), Panfrost 15 ms; the fragment shader is
  278 NIR instructions, the size boot 66 measured for that constant, so the
  constant given by name was applied; 10 fragment inputs linked to vertex
  outputs, none unmatched.
- No GPU fault, no crash before the shutdown to TWRP; the interface stayed on
  OpenGL ES throughout.

Next, M2b: draws (vertex buffers and bytes, constant buffers, textures and
samplers bound per stage, viewport and scissor, rasterizer state, depth-
stencil, blend colour, draw and indexed draw), checked by a triangle drawn
with std_vert0 into an IOSurface and read back.

## M2b as written (build 67 + 1)

- `b2l_mtl.h`: table version 2, the render encoder: pipeline, buffers (and
  offsets), bytes, textures and samplers per stage, viewport, scissor, cull,
  winding, fill, depth clip, depth-stencil state, stencil reference, blend
  colour, draws (vertex count or indices, instances, base vertex and
  instance).
- `b2l_mtl.c`:
  - A pipeline records what each stage reads, from its functions' interface:
    the UBO count, device buffers, textures (null textures), samplers; the
    shader's own constexpr samplers become sampler CSOs when it is made.
    Storage images are logged as not bound (argument buffers: round 143).
  - The encoder's state starts afresh with each pass (viewport and scissor the
    whole target, Metal's defaults). A draw binds the shaders, blend, the
    depth-stencil state (none: depth off), stencil reference and blend colour,
    a rasterizer (cached per state: scissor always on, top-left rule,
    half-pixel centre, first vertex provoking, depth 0 to 1, Metal's clockwise
    = Gallium's counter-clockwise on a y-down screen), the viewport with its y
    scale negated (Metal's NDC +y is up, row 0 the top), the vertex buffers the
    elements read (bytes through the context's upload buffer), UBOs, SSBOs,
    sampler views and samplers; a zero buffer, a zero 1 x 1 texture and a
    nearest sampler stand in for what the shader reads and nothing bound.
  - Indexed draws: the index bounds are computed from the buffer's mapping
    (no Panfrost index cache), restart at the all-ones index for strips.
  - After a command buffer that drew, nothing of it stays bound (Panfrost links
    the bound vertex and fragment shaders whenever either is bound again).
- `b2l-metal.c`: the render encoder's methods (with Core Animation's
  `setFragmentTexture:atTextureIndex:samplerState:atSamplerIndex:`), and
  depth bias (round 122).
- Visibility results (`-setVisibilityResultMode:offset:`, round 178). VectorKit
  asks for each label of a map whether something stands before it; the call was
  passed over, and the buffer kept what it had. Now each stretch of draws
  between two settings is an occlusion query of Panfrost's (predicate for
  "any", counter for "how many"), and when the command buffer is done the
  answers go to the 8 bytes at each offset of the pass's
  `visibilityResultBuffer` (`seen_set`, `seen_give`). A command buffer that
  asks waits for the GPU at its commit, as one whose shaders write buffers
  does. `b2l_visibility=0` passes it over again. `tests/test_visibility.py`;
  not seen on the phone yet, nor that it is what misplaced names in Maps on a
  car's screen come from.
- `b2l-mtltest.c`: two draws read back pixel by pixel:
  - a triangle, std_vert0 + attachment_clear (which writes zero), vertices
    from a buffer and the matrix from `setVertexBytes`, NDC (-1, 1), (1, 1),
    (-1, -1) onto the IOSurface cleared blue: the top left half zero, the rest
    blue (checks the orientation);
  - a textured quad, image_rect_blit_vert + _frag (four vertices from
    `[[vertex_id]]`, the rectangle in buffer 1), a 2 x 2 texture at
    texture(3) with a nearest sampler: the left half of the target shows the
    four texels in quarters, the right half the clear colour.

### Added to the same build (so that one boot answers more)

- Compute: `compute_pipeline_new` (Panfrost's `create_compute_state`, which
  compiles there and then; the kernel's resources as for a render stage, the
  textures it writes as storage images), compute encoders (`dispatchThreadgroups`
  and `dispatchThreads` rounded up to whole threadgroups, threadgroup memory
  as Panfrost's variable shared memory, a barrier after each dispatch).
- Storage images in every stage (`set_shader_images`) for textures a shader
  writes.
- Texture views (`newTextureViewWithPixelFormat:` and the ranged forms): the
  parent's resource from a level and layer offset, another format of the same
  size per pixel; sampled, rendered to, copied, read back.
- What Core Animation's Metal renderer creates besides: events and shared
  events (signalled when a command buffer has run, listeners called on their
  queue, `waitUntilSignaledValue:timeoutMS:`), fences, heaps (each resource an
  allocation of its own, counted against the heap), residency sets (no-ops),
  an empty binary archive that accepts additions, the asynchronous pipeline
  creations, `newTextureWithBytesNoCopy:` (copied, as buffers are).
- The test child's further steps: an indexed draw; culling back faces keeps
  the clockwise triangle, culling front faces drops it (the winding mapping);
  a scissor; blending (a zero source alpha keeps the target); two triangles
  covering the target; `read_write_surf_compute` copying a 64 x 64 RGBA8
  texture; a shared event signalled by a command buffer with a listener; a
  heap and a buffer from it; a fence; an sRGB view cleared and read through
  its parent; and last, Core Animation's own Metal renderer: `CARenderer
  rendererWithMTLTexture:` drawing a red layer half covered by a green one
  into a texture of this device, in the test process only. The child may run
  180 s; each step is logged before the risky ones.
- Checked before the build: `userspace/b2l-metal.c` and `b2l-mtltest.c` pass
  clang 23 `-fsyntax-only -Wall -Wextra -Werror` against stand-ins for the
  SDK headers (two errors found and fixed); `b2l_mtl.c`'s Gallium calls and
  structures were read against Mesa 25.0.7's own headers.

QuartzCore's own selector references have no `drawPrimitives` or
`setVertexBytes`: Core Animation's draws reach the encoder another way, which
M3's log of unanswered messages will show.

## M2b result (boot 70, build 68)

27 of 31 checks passed, with no GPU fault. Right to the pixel: the triangle
into the IOSurface, the textured quad (`image_rect_blit`), the indexed
triangle, two triangles covering the target, the scissor, blending, the
compute kernel copying a texture (`read_write_surf_compute`, 384 threads),
the heap, the fence and the sRGB texture view. The uber pipeline took AIR
332 ms and Panfrost 202 ms.

Failed:

- **Culling, both checks**: culling back faces dropped the clockwise triangle
  and culling front faces kept it. With the negative-y viewport, Panfrost
  takes Metal's clockwise as Gallium's clockwise, so `front_ccw` is now set
  for counter-clockwise winding.
- **Shared-event listener**: the command buffer set the value to 5, but the
  block did not run within 1 s. The cause is unknown; the plug-in now logs
  the registration, the value reaching it, the dispatch and the block's run
  ("event listener:" lines).
- **CARenderer**: no command buffer reached the queue and the texture stayed
  zero. The test attached the layer after its transaction's commit, so the
  renderer had no committed tree. It now attaches it inside a transaction and
  flushes. Labelled empty buffers before and after the frame
  (`test: before/after CARenderer`) count what Core Animation commits.

## M2c as written (build 69 + 1)

- **Listener**: boot 71 showed the test's `MTLSharedEventListener` was nil,
  so the plug-in was never called. The test now says whether the class was
  found and tries `+sharedListener` and `-initWithDispatchQueue:`.
- **CARenderer**: boot 71 committed Core Animation's own command buffer
  (`com.apple.coreanimation.command-buffer`, two draws and a fragment job,
  23 ms) and the target still read zero. Every pipeline's colour format,
  blending and write mask and its vertex attributes are logged, and the
  encoders of Core Animation's command buffers log what they are told
  (`ca:` lines: the pass with its target, load/store and clear, pipelines,
  buffers, the first 64 bytes of every `setVertexBytes`/`setFragmentBytes`,
  textures, viewport, scissor, raster state, draws).
- **Back to TWRP by itself**: `b2l_recovery_after=480` restarts into
  recovery 8 minutes after start, synced as the volume-key chord does
  (B2LPower.cpp), so each test boot's log can be read without anyone at the
  phone. Holding both volume keys for 3 s still does it at once.

### Added after boot 72 (build 70 + 1)

Boot 72's trace: Core Animation's pass loads and stores our 64 x 64 BGRA8
target; its pipeline (`fixed_vert_lph_spc` + `fixed_frag_lph_cph`, no
blending, write mask 0xf; attributes Float4 at 0, Float2 at 16 and 24, Half4
at 32, stride 48, buffer 1) draws two indexed triangle pairs with the
matrix in vertex buffer 2 and uniforms in fragment buffer 1 (one 256 KiB
buffer), no bytes, no textures, and the target stays zero. Both shaders came
out exactly as the test's built with default constants (130 + 278 NIR
instructions), though the fragment shader declares about 60 function
constants (`fc_texture_function`, `fc_color_inputs0`, `fc_color_opcodes0`,
`fc_image_count`...) and the vertex shader's inputs and outputs depend on
five: so Core Animation's constants may not arrive. Logged now: every
function made (name, the constant-values class, each array's count, every
constant with its value, how many of the declared ones were supplied), the
contents of each buffer at its offset, the indices of each draw and buffer
offset changes. The listener test, Apple's `MTLSharedEventListener` being nil
whichever way, now calls our `notifyListener` without one. The `B2L CS`
lines (17,000 a session, which pushed everything else out of the log ring)
are kept for the first 64, then one in 1000 with the count.

### Boot 73 (build 71) and what was added after it

30 of 31 tests pass. The listener test now passes: with a nil listener our
`notifyListener` runs the block on the completion queue at value 5. The
`B2L CS` limit kept the log readable. CARenderer still leaves its target
zero, and the new lines narrow down why:

- Core Animation's constants do arrive: 5 to `fixed_vert_lph_spc` (all zero)
  and 60 to `fixed_frag_lph_cph` (`fc_attachment_count=1`,
  `fc_blend_function=0x3e`, ...). The line that would say how many of the 60
  were matched was cut at the log's 256 bytes, and the fragment shader is
  still 278 NIR instructions, as with the test's one constant. So whether
  the 60 are applied is not settled yet.
- The vertex shader's `buffer(2)` is a `float4x4` (the AIR metadata says so,
  64 bytes). At bind time Core Animation's vertex buffer 2 at offset 256
  and fragment buffer 1 at offset 0 hold only zeros. The vertices at
  offset 512 are already in place: pixel positions (0,0), (32,0), (32,64)
  with the colour as half4 (1,0,0,1), and so are the indices at 768
  (0 1 2 2 3 0). With a zero matrix every vertex lands on one point and
  nothing is drawn, which matches the zero target.
- No `newBufferWithBytesNoCopy`, blit or compute is involved. The only
  unimplemented calls were `-featureProfile` and the protection options.

Our command buffers run all their commands at `commit`. If Core Animation
filled the matrix only after binding, the GPU would still see it, so it is
either written somewhere else or not at all. Added to the next build:

- Each buffer a traced encoder binds (stage, index, last offset, including
  `setVertexBufferOffset:`) is read again at each draw and at `commit`: 64
  bytes, and 128 for the uniforms of buffer 2 and up.
- A function's summary (matched constants) comes first, then its constants
  on as many lines as they need.

### Boot 74 (build 72) and what was added after it

The reads at draw and at commit settle the geometry. Core Animation writes
its matrix after binding the buffer and before the draw, and at commit it is
right: column-major (1/32, 0, 0, 0), (0, -1/32, 0, 0), (0, 0, 0, 0),
(-1, 1, 0, 1), pixels 0..64 to NDC -1..1, y flipped. The vertices are right
too: red half4 for the first layer, green for the second. Its fragment
uniforms (`CA::OGL::Metal::Uniform`, 256 bytes in buffer 1) are still zero
at commit. All 60 fragment constants are matched. Among them,
`fc_framebuffer_fetch` is 1, `fc_attachment_count` 1 and
`fc_blend_function` 0x3e: pipeline blending is off, and the shader reads its
target (`dest_0`, an `air.render_target` input) and blends itself. The
shader's `air.static_init` gives `frg_has_color0 = (fc_generic &&
fc_attachment_count != 0) || fc_dest_index == 0` (true here) and
`has_dest_0` true for these constants. So this shader should differ from the
test's (fetch off), yet both came out at 278 NIR instructions, and the frame
is still zero.

Added to the next build:

- One line per fragment shader made into a pipeline. It gives the constants
  it was translated with (count, nonzero, a digest) and what came out: the
  outputs it writes, its output stores, framebuffer fetches (and whether
  `uses_fbfetch_output` is set), UBO loads and discards.
- Two new tests draw Core Animation's red layer by hand, without Core
  Animation: the same pipeline, all 60 constants typed as the AIR declares
  them, the same vertex layout, matrix, zero uniforms and indices, onto a
  target cleared blue. They read back whether the left half is red and the
  right half blue. One uses Core Animation's constants (fetch on, blend
  0x3e), the other turns fetch and blend off. If only the first fails, the
  framebuffer fetch is to blame. If both fail, the fixed-function shader
  itself is.

### Boot 75 (build 73) and what was added after it

Both draws of Core Animation's red layer by hand left their target
untouched, blue everywhere, with fetch on and with fetch off. The
fragment-shader lines show why the two cannot differ: whatever the
constants (the test's one, Core Animation's 60 with three nonzero, the
fetch-off set with one nonzero), `fixed_frag_lph_cph` comes out the same.
It writes outputs `0x70` (three colour targets) with 3 stores and 2
framebuffer fetches, and `uses_fbfetch_output` is set even with
`fc_framebuffer_fetch` 0. So the constants the `air.static_init`
constructor turns into program-scope variables (and into the
`__metal_implicit_fc_pred_*` predicates of the interface) do not specialise
the shader. The output equals the destination, as a blend with a
transparent source would give: blue over blue here, zero over zero in
Core Animation's frame.

Added to the next build:

- The whole NIR of the first fragment shader with a nonzero constant (the
  fetch-on draw by hand) and of its vertex shader, one log line per NIR
  line. With it, the per-shader line also counts scratch loads and stores:
  where the constructor's variables would sit if they are not folded.
- A third draw by hand: Core Animation's vertex shader and data with
  `attachment_clear_frag_lph`, which the other tests prove. A zero left
  half clears the vertex shader, and blue there puts it in question too.

### Boot 76 (build 74) and what was added after it

The vertex-shader check failed too: Core Animation's vertex shader with
`attachment_clear` (a fragment shader the other tests prove) left the
target blue. So nothing `fixed_vert_lph_spc` emits gets rasterised. The
fragment shader's specialisation (122 scratch stores, 2 or 4 scratch loads)
is a second problem behind this one. The dumped NIR of the vertex shader
reads correctly: the position is the four `buffer(2)` columns (UBO 2 at 0,
16, 32, 48) times the position input. Its other outputs are ten varyings,
two of them `f16vec4` colours, and a point size (PSIZ, written as 0 for
triangles). It also keeps 35 bytes of scratch for the constructor's
variables, read twice. No GPU fault was reported, and the vertex and tiler
jobs completed as for every other draw.

Added to the next build: six probes, each one change from that failing
draw, all with `attachment_clear`, so a zero left half means the
triangles were drawn:

- `std_vert0_lph`, a proven vertex shader, with Core Animation's buffer
  layout and data;
- the vertices in NDC with an identity matrix;
- the vertices in buffer 0;
- six vertices and no index buffer;
- `fixed_vert_lph_spc` without constant values;
- NDC, buffer 0 and no indices together.

### Boot 77 (build 75) and what was added after it

The probes found the side at fault. `std_vert0_lph` with Core Animation's
exact layout, matrix, vertices and indices drew right (left half zero).
`fixed_vert_lph_spc` drew nothing in every variant: NDC with identity,
buffer 0, no indices, no constant values, and all three together. So the
data and our draw path are right, and the shader as we translate it is the
problem.

Its dumped NIR shows what no proven vertex shader has. It has two
`[[point_size]]` outputs, `point_size_per` and `point_size_lin`: in the AIR
they are alternatives chosen by function constants, and since those are not
folded both remain, both at `VARYING_SLOT_PSIZ`. One of them is stored to
without being declared in the shader's variables (driver slot 1 is a gap
in the declared outputs). A store to an output the driver never placed can
land anywhere, including on the position.

`b2l_mtl.c` now fixes the outputs before Panfrost sees a shader. Stores to
undeclared outputs are dropped, and of several declared `[[point_size]]`
outputs only the first is kept (only one exists for any set of constants,
and Panfrost reads it only for points). It logs what it dropped. The
pipeline label (newly passed from the plug-in, appended to the descriptor
struct so an older library still reads the rest) turns this off with
`b2l:keep`, the tests' control, logged and not counted. `b2l:no-psiz`
removes every point size instead. The six probes run again with the fix on,
plus the control and the no-psiz case, and Core Animation's own frame runs
with the fix too.

### Boot 78 (build 76) and what was added after it

The output fixes work. With them, `fixed_vert_lph_spc` draws Core
Animation's data in every probe that keeps the vertices in buffer 1, and the
control without them (`b2l:keep`) still draws nothing. 37 of 42 tests
passed, against 31 of 40. Three things remain.

Core Animation's red layer comes out `00000000`: the triangles are drawn,
with a zero colour. Its fragment shader, as Panfrost gets it, is one block.
`air.static_init` stores the function constants as constants into a struct
in scratch (148 bytes), and four byte loads of that struct choose the
outputs. For colour 0 the choice is `color_per`, `color_lin`, or zero.
The stores before those loads make it `color_lin`, and the frame is what a
zero load gives. No pass forwarded a scratch store to a later load (the
frontend's field folding sees only values that are already constant while
it translates). `b2l_mtl.c` now does that before Panfrost: in the entry
block, in order, a scratch load whose bytes earlier stores set to constants
becomes those constants. In a later block it does the same for bytes that
no store outside the entry block touches. Then it folds, and with no scratch
load left it drops the stores and the scratch size. A fragment shader with
no framebuffer fetch left no longer asks for one. That was the other
leftover of the unfolded constants: fbfetch on even with
`fc_framebuffer_fetch` 0. It logs what it forwarded. The label
`b2l:raw-scratch` skips it, as the control.

`color_lin` is a 16-bit noperspective varying. Panfrost has no
noperspective interpolation of its own: it keys a vertex shader variant on
the fragment shader's noperspective inputs and corrects by w in both
stages, code written for GL, where such varyings are 32-bit. Such inputs
are now made 32-bit in both stages, converted around the store and the
load. The label `b2l:narrow` skips that.

Round 132 (boot 132) found the rule behind it, and it is not about
noperspective. On Bifrost, Panfrost's compiler writes a vertex stage's
varying from 32-bit registers whatever the value's size
(`bi_emit_store_vary`: "we require 32-bit", an assert that a release build
leaves out; `bi_emit_load_vary` has the same one for a flat varying read,
`bi_emit_image_store` for a texture write). GL never asks for anything else:
it narrows only a fragment stage's inputs. Metal's `half` varyings arrived as
16-bit stores, so four halves in two registers were read as four floats: the
first two components became a pair of halves taken as one float (next to
zero for any colour), the other two whatever the next registers held. Maps
showed it whole in its light style: label text, bytes 33 29 24, drew as
`#0016ff` (red zero, green the float made of the blue and alpha halves, blue
whatever was there), the ground's light per vertex made land and sea black,
the borders lost their green. `tests/test_narrow_varyings.py` does that
arithmetic on the host. Every varying narrower than 32 bits (half, short,
char; smooth, flat or noperspective) is now 32-bit in both stages, a vertex
function with no fragment function included, and a texture write from a
narrow value is widened the same way in every stage. RenderBox's and
SwiftUI's shaders use half varyings throughout, so the widgets are expected
to change too; that is to be seen on the phone.

With the vertices in buffer 0 nothing was drawn. The attribute the
descriptor does not describe (the vertex shader's `point_size`) read buffer
0 with stride 0, and Panfrost keeps one stride per vertex buffer, so every
vertex became the first. Undescribed attributes now read a slot of their
own, where the zero buffer is always bound.

The red layer runs again: with `fc_perspective` set (the smooth
`color_per`), and as controls without the scratch forwarding and without
the 32-bit varyings. Each can say which of the two was at fault. The
`CARenderer` frame was still all zero in boot 78, which fits the same
fragment shader.

### Boot 79 (build 77) and what was added after it

39 of 43 passed. The zero slot works: the probes with the vertices in
buffer 0 now draw. The scratch forwarding works too: every scratch load of
both shaders is forwarded, the scratch goes from 148 and 35 bytes to 0, and
the framebuffer fetch is no longer asked for. Core Animation's fragment
shader is now three stores: `color0 = color_lin`, and NaN to `color1` and
`color2`. Yet the red layer, and every variant of it (with
`fc_perspective`, and both controls), still came out `00000000`, which is
NaN as unorm8.

The pipeline has one colour attachment. Bifrost writes each colour output
with a `BLEND` instruction that reads the blend descriptor of its render
target from FAU (`BIR_FAU_BLEND_0 + rt`, `bifrost_compile.c`), and Panfrost
lays out descriptors only for the targets that are bound. So a store to
colour 1 or 2 does not land nowhere, and the last one written, NaN, is what
target 0 shows. In Metal a colour output with no attachment is simply not
written. `b2l_mtl.c` now removes such outputs and their stores before
Panfrost sees the shader, and logs the mask. The label `b2l:all-targets`
skips this, as the control. The `b2l:raw-scratch` and `b2l:narrow` controls
stay, and with this fix in place they now say whether those two fixes are
needed as well.

### Boot 80 (build 78) and what was added after it

The stores to the missing targets are gone (colours 1 and 2 of
`fixed_frag_lph_cph`, colour 1 of `attachment_clear` and `image_rect_blit`),
and the red layer is still `00000000` in every variant and control. With
the fragment shader down to one store of the vertex colour, the colour
itself has to be zero. No test so far carried a vertex attribute to a
fragment output: `image_rect_blit` has no attributes, and the probes'
`attachment_clear` ignores the colour.

Panfrost counts a vertex shader's attributes as the inputs it reads
(`pan_shader.c`: `attribute_count = util_bitcount64(inputs_read)`), and
`bifrost_compile.c` indexes them by the input's driver location. Gallium's
frontends number only the inputs a shader reads, so that fits. We numbered
every declared input. `fixed_vert_lph_spc` declares five (position, two
texture coordinates, colour, point size) and reads two, so its colour had
driver location 3, past the 2 attribute descriptors Panfrost emits. The
position, at location 0, was right, which is why the geometry always was.
`b2l_mtl.c` now removes the vertex inputs a shader does not read before
the driver locations are given, and the vertex elements follow them. The
label `b2l:all-inputs` skips this, as the control. The earlier controls stay
and now say which of the other fixes are still needed.

### Boot 81 (build 79): M2c done, and M3 as written

With only the inputs it reads numbered, Core Animation's vertex colour
reaches the fragment shader. The red layer with Core Animation's own
constants comes out red (`ffff0000`). `CARenderer`, Core Animation's own
Metal renderer driven from outside, draws its two layers: red
`ffff0000` and green `ff00ff00`. 41 of 43 passed. The `b2l:all-inputs`
control, which keeps the old numbering, is zero again. The two that failed
used `fc_blend_function` 0, which is not "copy" in Core Animation's
encoding: that draw is now a control. Most of the other controls ran with
blend 0 and said nothing. They now use Core Animation's own constants, so
they say whether the scratch forwarding, the 32-bit varyings and the
dropped stores are still needed.

M3 (`b2l_metal=2`): the plug-in shows the device to backboardd too, and
Core Animation's render server draws the lock screen and home screen with
Metal. `b2l_metal=3` shows it to every process. As the OpenGL ES
bring-up had one, there is a fallback. Each backboardd start counts itself
in `/private/var/tmp/b2l-metal-backboardd.starts`, and a backboardd started
again in the same boot (after a crash, or the watchdog's kill) is not shown
the device. Core Animation then stays on OpenGL ES. A marker older than the
boot counts for nothing. Command buffer errors after the first 32 are only
counted, and every 600 command buffers one line gives the count, the
errors and the GPU time.

### Boot 82 (build 80): M3 reached, and M4 as written

backboardd took the device on its first start and drew the lock screen and
home screen with Metal: no crash, no fallback to OpenGL ES, more than 600
command buffers with one error (`generateMipmapsForTexture:`, not
implemented), about 6.5 ms each. On the phone most things looked right,
but everything was much slower. The first frame came at about 200 s
(OpenGL ES, boot 81: 68 s). Core Animation asked for its generic fragment
shader, `fixed_frag_lph_cpf` with 25 of its 60 constants (`fc_generic=1`,
25,996 NIR instructions after the clean-up, framebuffer fetch on), in six
pipelines that differ only in their colour format (71, 81, 80, 43, 70,
115). Each translated the AIR again (1.4-2.3 s) and Panfrost compiled it
again (about 20 s); backboardd's CPU was busy for those two minutes. After
that, 52-151 frames reached the screen per 600 vsyncs (OpenGL ES: 103-165).
Opening Mesa took 12 s in backboardd, as for OpenGL ES at boot 81.
backboardd also refused 59 IOSurfaces whose rows are 480 bytes (the Mali
needs multiples of 64), so what they hold was not drawn.

The test program: 41 of 42 passed. The draw with `fc_perspective=1` still
comes out near zero. The controls: without the scratch forwarding, the
32-bit varyings or the vertex input numbering Core Animation's red layer
is wrong again, so all three stay. Without the dropped stores to colour
outputs with no attachment it is right, so that one is no longer needed
(it stays: it costs nothing).

M4, first step (speed, build 81):

- A translated function is kept by its bitcode and constants (SHA-1): the
  next `MTLFunction` with the same ones uses the same NIR. Core Animation
  makes a new `MTLFunction` for every pipeline.
- A Panfrost shader is kept by the SHA-1 of its final NIR (after the
  per-pipeline fixes): the next pipeline with the same NIR uses the same
  shader. Bifrost's fragment variants do not depend on the colour format,
  as the framebuffer fetch reads its conversion at draw time. So the six
  pipelines above need one compile, not six. Up to 128 shaders are kept,
  and a shader no pipeline holds makes room. The label `b2l:no-share` turns
  this off for a pipeline.
- An IOSurface whose rows the Mali cannot use gets a shadow, as in the EAGL
  layer since boot 55: storage of its own, filled from the surface. Every
  texture of the same surface shares it. A shadow nothing has drawn into is
  filled again when the next texture of it is made. It is not written back.
- `generateMipmapsForTexture:` through `util_gen_mipmap` (API version 3; a
  plug-in asking for 2 gets the same table). A texture of several levels is
  made a render target when its format allows it, so the blits can draw it.
- Diagnostics: a draw that takes 100 ms or more on the CPU (a shader variant
  made at the draw), and every 600 command buffers the time spent encoding
  and waiting for the GPU.
- Tests: `generateMipmapsForTexture:` (level 3 of a green texture), and a
  120 x 16 IOSurface with 480-byte rows cleared through one texture and read
  back through another.

Still to do for M4: a disk cache for the compiled shaders across boots,
which needs Mesa's `pan_disk_cache.c` adapted to Mach-O (it identifies the
driver by an ELF build-id), and executing command buffers off the caller's
thread. Today `commit` waits for the GPU before it returns.

### Boot 83 (build 81): one compile, and M4's second step

The shaders were shared. backboardd compiled Core Animation's generic
fragment shader once (21 s, done at 86 s after start). Every later pipeline
used it, which saved about 105 s of Panfrost compiling by 101 s. Shared
translations saved about 12 s more. The first frame reached the screen at
about 110 s (boot 82: 200 s; OpenGL ES at boot 81: 68 s). The panel then went
to sleep at 119 s (the lock screen's idle time) and was not woken, so this
boot says nothing about the frame rate. The test program: 43 of 44, with
the mipmap and 480-byte-row IOSurface tests passing; the perspective draw
still fails. backboardd asked one selector the plug-in did not have,
`-[MTLBuffer newLinearTextureWithDescriptor:offset:bytesPerRow:bytesPerImage:]`,
and was answered nil.

Added for build 82:

- Panfrost's disk shader cache. The build enables Mesa's `shader-cache`
  (zlib is there). `patch_pan_disk_cache.py` names the driver by a SHA-1 of
  the Mesa release and every file under `scripts/mesa` (since round 144 only of
  what compiles, see the end), as a Mach-O library has no ELF build-id note. That build-id lookup is what upstream uses, and
  without the note a release build would read through a null pointer.
  `B2L_IDVS` joins the cache key, as it changes the programs. The cache
  lives in `/private/var/tmp/b2l-mesa-cache`, 256 MB at most. backboardd can
  write there (its Metal start marker is there too), and it outlives a boot.
  The log line `mesa: disk shader cache on/OFF` says which. The probe's
  screens still compile everything. The first boot fills the cache; from
  the second one, the 21 s compile should be a disk read.
- `newLinearTextureWithDescriptor:offset:bytesPerRow:bytesPerImage:` (API
  version 4). The texture has storage of its own, as the Mali's linear rows
  need 64-byte strides and Panfrost cannot alias a buffer. It is filled from
  the buffer when made and before each command buffer that uses it, and
  written back after each one that draws, copies or computes into it. A
  test checks both directions.

### Boots 84 and 85 (build 82): the cache written but not found, and M4's third step

Both boots said `mesa: disk shader cache on ... (writable)`. Boot 84 filled
the cache: read back read-only from the phone, `mesa_shader_cache_db/part0`
held 174 KB of data and a 2,848-byte index. Boot 85, a plain restart, still
compiled the generic fragment shader (20.8 s). The cache works; the key does
not match. Panfrost keys a shader by the SHA-1 of its NIR, which is
evidently not the same from one boot to the next. Core Animation used the
textures on buffers at once (a 718 x 466 BGRA8 image, a8 and rg8 glyph
textures), which boot 83 answered nil. The test program: 44 of 45 (the new
linear-texture test passed). In 600 command buffers, encoding took 8.1-8.6 s
of CPU and waiting for the GPU 0.8-1.1 s: 57 draws and about 390 commands
each.

Added for build 83 (speed first, as asked after boot 85):

- A stage made for a keyed pipeline is named `b2l:` and the SHA-1 of what
  made it: the functions' bitcode and constants, and the pipeline's
  descriptor without Core Animation's label. `patch_pan_disk_cache.py` keys
  such a shader by that name, so the same shader is found at the next boot
  whatever its NIR's bytes. A long compile logs the first bytes of the NIR's
  SHA-1, to see whether it changes between boots. The disk cache is probed
  at each start: what the last start stored is read back, then this start's
  boot and process are stored.
- What the context holds is remembered between draws (`dev->bound`, which
  `unbind_all` forgets): shaders, blend, depth, rasterizer, stencil
  reference, blend colour, viewport, scissor, vertex elements and buffers,
  constant buffers (the same buffer and offset, or the same bytes), sampler
  views and samplers are set only when they differ. Rebinding a shader made
  Panfrost link the two stages again at every draw. The summary every 600
  command buffers counts the state calls made and skipped.
- A render pipeline is kept by its functions' keys and its descriptor, and
  the same request gets the same pipeline (256 kept): no clone, fixes,
  serialization and hashing again. Boot 84 made more than 150 of the same
  few functions.
- The Metal test child starts 200 s after backboardd instead of 60 s, so it
  no longer runs while backboardd makes its first frames.
- No `b2l_recovery_after` any more: the phone stays in iOS. Both volume keys
  held for 3 s sync the log and restart into TWRP.

### Boots 86 and 87 (build 83): a crash, white widgets, a cache that does not outlive a boot

From the user: no more visual glitches. Widgets come out white, as they
always have. Swiping the lock screen stops for a few seconds, and opening
Files crashed backboardd; its OpenGL ES fallback took over.

- The disk cache probe: the test child read back what backboardd stored in
  the same boot, but at the next boot nothing was there, and the generic
  shader was compiled again. Its NIR's SHA-1 was the same in both boots
  (`a0f2cd35`), so the key was not at fault: `/private/var/tmp` is emptied at
  each boot. The clock starts at 1970 at every boot, so a boot is now named
  by `kern.bootsessionuuid`.
- The swipe's stop: a new variant of `fixed_frag_lph_cph` took Panfrost 11 s
  at that moment.
- The crash (read back from the phone's crash reports, read-only): SIGSEGV in
  `pan_preload_fb_part` < `pan_preload_fb_v7` < `submit_batch` <
  `panfrost_flush`, from `cmdbuf_execute`'s flush. It came right after the
  first `generateMipmapsForTexture:` of 1179 x 2556 textures. The likely
  cause: drawing the levels made Panfrost lay the texture out anew while
  earlier work still named the old memory.
- Encoding: 9.7-14.1 s of CPU per 600 command buffers (42,000 draws), the
  state cache skipping about 16 calls a draw.
- Widgets: `WidgetRenderer_*` and `chronod` were never shown the device.

Added for build 84:

- `generateMipmapsForTexture:` submits and waits for what was recorded
  before it, and again after its blits.
- The disk cache lives in the first directory the process can make and
  write: `/private/var/mobile/Library/Caches/b2l-mesa-cache` (Core
  Animation's processes run as uid 501), then `/private/var/db`, then
  `/private/var/tmp`.
- `WidgetRenderer_*` and `chronod` are shown the device at `b2l_metal=2`.
- Textures on buffers are linear, and a command buffer copies the buffer in
  only when its bytes differ from the last copy.
- The 600-buffer summary splits the encoding time: draws, Panfrost's
  `draw_vbo` alone, and the textures on buffers (copied in, unchanged,
  written back).

### Boot 88 (build 84): the same crash, without mipmaps

The disk cache now lives in `/private/var/mobile/Library/Caches/b2l-mesa-cache`
and is writable. chronod and WidgetRenderer_Default were shown the device.
backboardd died again while the user swiped between home screen pages, at
the same place: `pan_preload_fb_part+0x4fc`, from `cmdbuf_execute`'s flush,
this time with no mipmaps before it. The faulting instruction (decoded from
the unstripped library) is a store, `str w8, [x0, #0x108]`. Panfrost was
packing a descriptor (stores at +0x0 to +0x10c) whose start lies 0xa0 bytes
before a 16 KB page boundary. The next page was unmapped (boot 87) or
protected (boot 88), so the write landed about 0x6c bytes past the end of a
CPU mapping.

Added for build 85:

- Every buffer object the CPU can map is made one 16 KB page larger than
  asked (if the kernel can give it), so such an overrun lands inside the
  object. `b2l_drm_mmap` logs a mapping shorter than its object.
- A colour attachment with `MTLLoadActionDontCare` is cleared to zero, not
  preloaded: undefined contents allow it. This also saves the preload's
  full-screen pass.

### Boot 89 (build 84, a plain restart): the disk cache works

The probe read back boot 88's entry, and no compile of a second or more was
left: the generic shader came from the disk cache. The first frame came at
79 s (boot 83: 110 s, boot 82: 200 s, OpenGL ES at boot 81: 68 s). What
remained was the AIR translation: 217 pipelines took 40 s of translating in
the boot, up to 2.2 s at a time. In 600 command buffers, Panfrost's
`draw_vbo` took 80-90 % of the draw time, about 0.17 ms a draw. Widgets:
`WidgetRenderer_Default` now has the device, but its RenderBox shaders
(`uber_vertex` + `uber_fragment`) are refused by the translator ("a phi of
pointers one of whose operands is itself a pointer chosen at run time"). The
widgets stay white, or black once touched.

Added (build 85, with the BO page and DontCare changes above):

- A translated function (its NIR and its `air_shader_info`) is stored in
  the disk cache by its key, and a later boot reads it back instead of
  translating.
- The Metal test child runs only with `b2l_mtl_test=1`. The M2c NIR dump is
  gone. The two lines every pipeline wrote are kept for the first 40, every
  100th, and any slow one.

### Boot 90 (build 85): GPU memory ran out

After 11 minutes backboardd died in `texture_replace` <
`u_default_texture_subdata` < `panfrost_ptr_map`, at NULL + 0x148. Just
before it, Panfrost refused full-screen textures (`resource_create refused
b8g8r8a8_unorm 1112x2432`). B2LMali's limit on resident buffer objects
(768 MiB) had been reached, sooner because every mappable object carried
16 KiB more. The limit is now 1 GiB (the objects' GPU range is 1.5 GiB), and
only Panfrost's 64 KiB pool slabs get the extra page. No mapping shorter than
its object was logged.

### Boot 91 (build 85, a plain restart): freezes, then the same crash

The disk cache now holds the AIR translations too: 24 of them came back in
1 to 75 ms each, where boot 89 spent 40 s translating. The user opened the
share menu in Photos: everything froze for several seconds, then backboardd
died as in boot 90 (`panfrost_ptr_map`, NULL + 0x148). Freeform quit with
SIGABRT: Metal is shown to backboardd only (`b2l_metal=2`).

- The freezes: three GPU jobs faulted in the MMU, two reading or writing
  address 0 and one at 0x3d4400. These are the descriptors of buffers that
  were never allocated, because the GPU memory was used up. A faulted job
  waits on its page fault and never finishes, so only the timeout ends it.
  The 1 s timeout counted 100,000 waits of 10 us, but each wait sleeps about
  88 us (B2LMali sleeps at least 50 us), so it lasted 8.8 s. After the hard
  stop, the code waited for the DONE and FAILED bits together, which a
  stopped job never raises, so another 0.9 s went by.
- The crash: backboardd's `replaceRegion` into an AFBC texture goes through
  a staging texture of GPU memory. With the memory used up,
  `pan_alloc_staging` returned NULL and Mesa only asserts on it.
- backboardd held about 700 MB in 1561 objects when it died: 67 MB stayed
  resident with the other clients.
- In 600 command buffers, Panfrost's `draw_vbo` took 8.1 s of 9.0 s of
  draws (0.19 ms a draw). The profiler put backboardd's rendering in
  `libsystem_malloc` for 43-82 % of its samples.
- Widgets: besides `uber_vertex`, `plane_color_fragment` was refused, for
  a float4 function constant (128 bits, one word allowed).

Added (build 86, with build 85's 1 GiB limit):

- Waits end by a clock (`now_us`). A job whose address space faults is
  hard-stopped at once (`B2L_MALI_STATUS_MMU_FAULT` plus the fault type),
  and the GPU is reset. The wait after a hard stop takes either bit.
- B2LMali logs each refused buffer object: which limit, how much the
  caller and everyone hold, and the peak. The 500-job line has the
  resident and peak MB.
- Panfrost's map fails instead of crashing when the staging texture is
  refused (`patch_pan_resource_staging.py`).
- A texture the CPU fills (Shared storage, no RenderTarget usage) is made
  linear (`PIPE_BIND_CONST_BW`). `replaceRegion` then writes straight into
  it, with no staging texture and no blit job.
- The 600-command-buffer summary is three lines (one was cut at 255
  characters). It now also gives the `replaceRegion` count and time, and
  the textures and buffers alive in the process.
- Function constants up to 128 bits (`bits_hi`), for the widgets'
  `plane_color_fragment`.
- The kernel's PC and stack samplers follow backboardd. The stacks follow
  its `coreanimation.display` thread (`b2l_stack_thread`), to show who
  calls malloc.

The lock-screen swipe (boot 91, the user: "it still freezes for a few
seconds"): after the swipe, 3.5 s went by without a command buffer from
backboardd. In that time it made about ten pipelines of `fixed_vert_lph_spc`
and `fixed_frag_lph_cph` (other vertex layouts and attachments). The log
timed one of them: 660 ms. Panfrost's `pan_shader_preprocess` runs before
its disk cache is looked up, so it runs again at every boot. Added, so that
the next boot says where those seconds go:

- Every pipeline of 100 ms or more is noted whole: the translation, this
  layer's own passes, the wait for the device lock, and Panfrost.
- A gap of 0.5 s or more between two command buffers is noted with what this
  layer did in it: pipelines (and their lock waits), textures,
  `replaceRegion` and buffers, by count and time. Anything left over belongs
  to Core Animation, and the stack sampler shows it.
- B2LMali notes how long the runtime takes to start for the first client.
  Every boot's first call waited about 12 s for that lock.

### Boot 92 (build 86): the share sheet works

The user: the Photos share sheet no longer crashes; the rest is unchanged
(the lock-screen swipe still freezes, widgets white). No backboardd crash
report of this build. The phone stayed on for 9 hours before TWRP, and the
16 MiB log kept only the last 6 hours at rest, so the swipe, the stall notes
and Wi-Fi mode 22 were overwritten. 55 % of what remained was
`triggered unnest` lines (bluetoothd and seputil started again every few
seconds), 13 % the PC sampler, 12 % the input line. At rest the PC sampler
now writes one line, and the input line comes every 2 minutes instead of
every 10 s.

### Boot 93 (build 87): the stalls are not ours

The whole 4.4-hour session fitted in the log this time. 36 gaps of 0.5 s or
more came without a command buffer, and in most of them this layer did
little: 7065 ms with no work at all, 3253 ms with 144 ms of pipelines,
3118 ms with 13 ms. A few gaps were half pipelines (873 of 1648 ms):
`fixed_vert_lph_gen` + `fixed_frag_lph_cpf` pipelines took 200-340 ms of
this layer's passes each time, and `fixed_frag_lph_cph` translations about
260 ms. During the long gaps the render thread mostly waited in its run
loop, yet backboardd used 68 % of a CPU, its profile 35-65 % in
`libsystem_malloc`. There was no GPU fault and no refused buffer object
(peak 569 MB), and no backboardd crash.

The user saw small glitches again. In a screenshot the home screen's
"Cerca" label was drawn as repeated bands of its first rows. Boots 89-91 had
had none; build 86 had made textures the CPU fills linear. They are now
16x16 u-interleaved (explicit modifier), still without AFBC. iOS showed the
battery at 11 % all afternoon on a charger while B2LBattery read 45, 85,
then 100 %; the source now stamps `UpdateTime` at every reading.

Added: the profiler in backboardd walks the frame records of every sample
in the allocator (thread suspended, `vm_read_overwrite`). It logs the direct
callers, and the first code outside the system libraries, as image+offset.

### Boot 94 (build 88): the first swipe re-reads AIR

The user saw the first swipe from the lock screen freeze every time, and
the later swipes not. The longest gap was 6662 ms without a command buffer.
In it, this layer made 15 pipelines in 3490 ms. They were
`fixed_vert_lph_spc` + `fixed_frag_lph_cph`, each with a new set of
function constants, and each spent 280-300 ms in AIR translation.
Over the session, `fixed_frag_lph_cph` was translated 19 times (4.7 s) and
`fixed_frag_lph_cpf` 6 times (2.2 s). Nothing came from the disk cache,
because it was the first start of a new build.

The profiler now walks the stack of samples in the allocator. In that
window the render thread ran 731 of its samples, 62 % of them in
`libsystem_malloc`. Read against the library's symbol map, the callers
were all in the AIR reader and translator:

- `unsafe_free`: 216 samples, freeing a whole module after every use.
- `rzalloc_array_size` and `rzalloc_size`: 174.
- `layout_lookup`: 78. It parsed the datalayout string with `strchr` and
  `strtoul` on every call.
- `ralloc_strndup` under `md_key`: 16. It copied every metadata string it
  compared.

Every `newFunctionWithName:constantValues:` read the function's whole
module three times: its stage, its constants, then their names. Each
translation read it a fourth time. None of that time was counted in the
stall report.

Changed:

- The library keeps each function's module. It is read once, with
  `air_module_open`, when a function of it is first made. After that, the
  three questions and the translation use it (`air_module_*_of`,
  `air_to_nir_options.module`).
- Metadata strings are copied once while the module is read, each followed
  by a NUL, and `air_md_string` returns them in place. A module shared by
  threads is therefore never written to.
- The datalayout is parsed once per module.
- The stall report also counts the functions made in a gap.
- The profiler logs chains of the first four non-system callers.

The second start of a build still reads translations from the disk cache,
but before this change it re-read the modules in any case. This is likely
why the earlier boots froze on the first swipe as well.

B2LBattery went from 59 % to 100 % during the session, with `UpdateTime`
moving. iOS still showed 59 %, the reading at publication. The driver now
logs:

- who registers interest in the battery;
- who reads its properties (`serializeProperties`), and how often between
  two changes;
- what `messageClients` answered.

### Boot 95 (build 89): modules read once

The user found the swipe from the lock screen much faster. The gap after the
first swipe was 1499 ms, against 6662 ms in boot 94. In it:

- 15 functions were made in 25 ms.
- 15 pipelines were made in 1372 ms.
- The 19 variants of `fixed_frag_lph_cph` took 1129 ms of AIR translation in
  all (4706 ms in boot 94), about 60 ms each instead of about 250.
- Each module was read once (the largest, `fixed_frag_lph_cpf`, 113792 bytes
  of bitcode, in 65 ms) and then reused more than 200 times.

There was no crash and no GPU fault. On the first start of a build the disk
cache is still empty: Panfrost compiled the first uber fragment shader in
21.5 s.

Battery: powerd registered interest, received all 11 messages (result 0) and
read the properties after each change. Even so, iOS's level fell but never
rose on a charger. The strings of 23G90's powerd show that it reads keys the
source did not publish: `AppleRawExternalConnected`, `ChargerData`
(`NotChargingReason`) and `AdapterDetails` (`FamilyCode`, `Watts`). They are
now published:

- the raw connection;
- `NotChargingReason` 0, with the charging current and voltage;
- while a charger is connected, a dedicated USB charging port of 15 W
  (family code `0xe0004004`), and family code 0 otherwise.

### Boot 96 (build 90): the battery rises; labels past 16

This was the second start of the same Mesa build, so 27 translations were
read from the disk cache. The first swipe's gap was 858 ms, with 15
pipelines made in 734 ms, and the user felt about one second only on the
first swipe after a reboot. With the charger keys published, the battery
level in iOS now rises on a charger.

Some labels and one Control Center icon were drawn as noise, rows of what
looked like other glyphs: in Settings, the "Temperatura" label and the value
of "Formato numerico". Core Animation draws text from a8 textures on
buffers, and `linear_collect` filled at most 16 of them per command buffer
(`LINEAR_MAX`). The others kept what the buffer held when their texture was
made. The limit is now 1024. The 600-buffer summary gives how many textures
went past it and the most that one command buffer used.

#### Widgets and Control Center controls: a pointer chosen in one buffer

The Control Center's gallery offered only two controls. Controls are drawn
by WidgetRenderer like widgets, and its `uber_vertex` + `uber_fragment`
pipeline was refused: "a phi of pointers one of whose operands is itself a
pointer chosen at run time".

RenderBox's path vertex functions (exterior, interior, edges, distance) and
a gradient-stop lookup in `uber_fragment` do the same thing: they
binary-search one device buffer. A pointer is stepped round a loop, each
turn `select`ed between itself and a GEP from it, and phied back. A choice
of pointers could not cross the phi. A `select` between two places in one
memory resource is now one pointer whose offset is chosen (`nir_bcsel` of
the two offsets). The phi then carries that offset in a register, as it
already did for one resource at different offsets. Textures and samplers
still go through `AIR_VAL_PTR_SELECT`.

### Boot 97 (build 91): widgets one step on; the GPU's jobs queued

WidgetRenderer's `uber_vertex` now translates. Its `uber_fragment` was
refused at `custom_fn`, a visible function table (Metal function pointers
for custom effects) that is a parameter only when the function-constant
predicate `has_function_table` is true. It is now taken as absent. When the
predicate is false, the block that calls through it is never entered. When
it is true, the call is refused where it is made, and the refusal says so.

The textures-on-buffers summary confirmed the glitch's cause: one command
buffer used 24 of them, past the old limit of 16. None went past the new
limit.

**CPU.** The summaries gave Panfrost's `draw_vbo` about 9 s in 600 command
buffers, while the PC sampler found the render thread mostly in system
calls. `draw_vbo` was waiting. libdrm's SUBMIT ran each job chain to the
end inside the call (b2l_drm.c: "Jobs are synchronous in the kernel"), so
every flush that `draw_vbo` makes sat out the GPU. The Scion port measured
the same on the S9: 27 % of the render thread's wall time.

B2LMali now queues chains (boot argument `b2l_gpu_async`, on by default):

- `kB2LMaliJobQueue` appends a chain and returns a sequence number.
- A kernel thread runs the chains in order, each under `runtimeLock` as
  before, so page tables still change only while the GPU is idle.
- `kB2LMaliJobWait` sleeps until a number is done, without `runtimeLock`.
- Freeing a buffer object, or a client closing, first drains the queue.

libdrm asks at open whether chains are queued; `B2L_DRM_SYNC=1` keeps a
process synchronous. In the queued mode:

- A sync object that a submit signals is PENDING on its number. Waits,
  queries and sync-file exports ask the kernel and never answer "done"
  early. The Scion port saw GPU faults when its shim did.
- `WAIT_BO` waits for every chain submitted so far, by its absolute
  deadline (0: only ask).
- Metal still settles at the end of each command buffer. What is gained is
  the encoding that no longer stops at every flush.

The build also drops `-mstrict-align` and
`-mllvm -aarch64-enable-ldst-opt=false`. Every buffer-object page lies in
the DRAM span (0 of 123,868 outside), so XNU maps them Normal non-cacheable,
where unaligned and paired accesses are legal. `b2l_memset.c` stays for
now.

### Boot 98 (build 92): queued chains, smoother; widgets at a struct phi

The user found the phone smoother. No alignment fault appeared with
`-mstrict-align` and the pair-pass flag gone, and the library shrank from
17.0 to 15.9 MB. The queue held at most one chain waiting at once.

Panfrost's `draw_vbo` still took 6 to 8 s per 600 command buffers, about
0.13 ms a draw against 0.21 ms before. One reason: `WAIT_BO` waited for
every chain queued, whatever the buffer. It now waits for the last chain
whose submit named the buffer (`bo_handles`), as Linux's reservation
objects do, and a buffer no queued chain names costs no system call.

The status bar's clock and battery percentage still showed glitches. At
most 33 textures on buffers were used per command buffer and none went past
the limit, so the remaining cause lies elsewhere.

WidgetRenderer's `uber_fragment` now stops at "a phi of a struct". A phi of
a struct or an array becomes a tree of registers, one per member that is a
number. The tree is read back where the phi stands and stored member by
member on each edge. A member that is a pointer is refused by name, and so
is a tree of more than 256 registers.

### Boot 99 (build 93): streaks from NoCopy copies; widgets waiting on a handler

The user's screenshots showed the status bar's clock glitching almost every
time the Control Center opened or closed, and Settings' labels with streaks
and stale text after scrolling down and back up. These images are drawn with
the CPU by other processes (SpringBoard, Settings) and reach backboardd as
`newBufferWithBytesNoCopy` buffers with textures on them. The log said it
once: "newBufferWithBytesNoCopy: copied, not shared". The bytes were copied
when the buffer was made, so the GPU showed rows from before and after a
drawing, and never the next drawing.

From build 94 (libb2l-mesa API version 5, `buffer_share`), the caller's
memory is the buffer's contents: the CPU reads and writes it there, and the
GPU's copy is brought in step before each command buffer that binds the
buffer, copies from it or draws with it as an index buffer. The copy is made
only when the bytes differ; the log counts refreshes and unchanged buffers.

The widgets were white again, and the Control Center had nothing new.
WidgetRenderer asked `-newFunctionWithDescriptor:completionHandler:` and got
the "not implemented" stand-in, which returns nothing: the uber pipeline was
made, and nothing it needed after came. Build 94 answers it and
`-newFunctionWithName:constantValues:completionHandler:`, calling the
handler before returning, as Metal allows.

### Boot 100 (build 94): widgets drawn black; use counts not kept

The widgets were white at first and then black. RenderBox now made its
pipelines: `uber_vertex` with `uber_fragment` (2,266 and 6,313 NIR
instructions; Panfrost took 4.3 s) and `plane__vertex` with
`plane_color_fragment`. Its "RBLayer" command buffers ran in 1 to 4 ms each.
So the widgets are drawn, and what they draw is zero. From round 101 the
first eight "RBLayer" encoders a process are traced like Core Animation's
(the "ca:" lines: pipelines, buffers with their bytes, textures, draws).
For eight traced command buffers, five pixels of the first colour target
(the middle and near the corners) are read back once the work is done.

The clock still glitched. No IOSurface shadow was used, and the GPU driver
already cleans a surface's CPU lines before each job when its seed moved.
GPU caches are cleaned and invalidated at each job's start and end. What was
missing: the kernel kept no use counts. IOSurfaceIncrementUseCount and
DecrementUseCount (traps 0 and 1) answered success and did nothing, so
every surface looked free to the process drawing it. Core Animation reuses
a backing store's buffer that is not in use, so SpringBoard could draw the
clock into a buffer backboardd was still showing. Traps 8 and 9 (chronod,
backboardd) were refused without a trace.

From round 101 the kernel counts uses per surface and logs the first 48
changes. Traps 6 to 9 log their arguments and are refused. Where iOS's
library reads "in use" is not known yet: the cache's export trie is not in
the local subcaches. So every process that opens the Metal device logs the
first 24 instructions of `IOSurfaceIsInUse`, `IOSurfaceGetUseCount` and
`IOSurfaceIncrementUseCount`, and the library's answers around one increment
on a 16x16 test surface.

### Boot 101 (build 95): where iOS reads "in use"; widgets discard

The probe gave the first instructions of `IOSurfaceIsInUse`. In the local
23G90 cache they read like this:

- `IOSurfaceIsInUse` loads the object's client and branches to
  `IOSurfaceClientIsInUse`.
- `IOSurfaceClientIsInUse` returns whether the u64 at **+0x18 of the shared
  state page** is not zero. It finds the page through the client, at +0x78.
- `IncrementUseCount` and `DecrementUseCount` keep each process's own count
  (a u64 at client + 8: category 0 in the low half, category 1 in the high
  half). They call trap 0 or 1 only when that count goes from 0 to 1 or
  back.
- `GetUseCount` returns that local count.

So the kernel counted (1 after an increment), but `IsInUse` still answered
0. From round 102 the kernel keeps the shared word: the processes holding
the surface, category 0 in the low half and category 1 in the high half. A
client that goes takes its counts with it.

Traps 8 (an id and a user pointer) and 9 (an id and flags 0x1, 0x40,
0x20000 or 0x3fffff) come from chronod and backboardd and are still
refused.

The widget pixels: after the first two "RBLayer" command buffers, the
first colour target held only its clear colour (opaque black). The pass has
three colour targets:

- 0: BGRA8, cleared;
- 1: RG16Float, don't care;
- 2: BGRA8, don't care.

`uber_fragment` writes all three outputs, reads all three back (framebuffer
fetch) and has three discards. A width of 0 is derived from the attachments
correctly. From round 102, targets 1 and 2 are read back too.

### Boot 102 (build 96): "in use" answered; the widgets' targets stay empty

`IOSurfaceIsInUse` answered 1 after an increment and 0 after the decrement
in backboardd, chronod and WidgetRenderer. backboardd and SpringBoard took
use counts on the surfaces they hold. Nothing crashed.

The widgets' first colour target held only its clear colour after the
first two "RBLayer" command buffers, and targets 1 (RG16Float) and 2
(BGRA8) stayed zero. So `uber_fragment` wrote nothing anywhere. The
pipeline does pass all three targets' formats and blend states to Gallium
(`max_rt`, per-target blend), so that is not the cause.

### Round 104, a test: uber_fragment without its discards

The translator turns `air.discard_fragment` into `nir_demote`. With the boot
argument `b2l_nodemote=FUNCTION` (the loader passed `uber_fragment` from
round 104 to round 128), b2l-metal sets `B2L_AIR_NODEMOTE` before the device opens. The
translator then skips that one function's discards, and the translation's
key gets a salt ("b2l:nodemote"), so neither the memory cache nor the disk
cache gives back the old translation. If the widgets then show something
(not necessarily right), the discards are what blanks them. This is a test,
not a fix.

### Boot 121 (build 114, iOS 27): the black widgets explained, and round 122

**Constant buffers.** Metal lets one begin at any multiple of 4. Panfrost puts the address in a
descriptor of the Mali-G76 whose low 4 bits do not exist, so a binding at byte 1836 was read from
byte 1824 on. The values Panfrost pushes itself (fixed offsets, the first few) came from the
right place, which is why shaders saw part of their data right and the search for a discard
(rounds 102 to 104) led nowhere. Core Animation packs its data by 16 and never met it; RenderBox
packs by 4. A binding at such an offset now gets a copy that begins at a multiple of 16: the bytes
the shader reads where they are fixed, else a window of 128 KB shared by the command buffer's
other bindings with the same low bits. A command that writes a buffer makes the copies old.

**Samples.** `MTLStoreActionMultisampleResolve` did nothing. Maps and Weather draw everything
with 4 samples, so what they showed was never written. A Gallium blit from 4 samples to 1 does it
at the end of the pass; depth and stencil take sample 0, Metal's default.

(Round 182: Maps' map, `VectorKit`, hears yes for Apple 2 as well. It asks seven families at once and takes one thing of that one: that ASTC is
read. Hearing no, it gave a landmark's ASTC texture the format 0, and Maps ended itself near the Colosseum. Nobody else gets that answer.)

**Families.** `supportsFamily:` gives the answer of Metal's own class, and Apple 2 to Metal
Performance Shaders alone: it aborts the program on a device without it. (Round 122 said no to
Apple 1 as well, which made everything slower: corrected in round 124.)

**Smaller:** depth bias (API 8), clip distances as planes of the rasterizer, ETC2, EAC and ASTC
textures, `setScissorRects:count:`.

**Translator.** Arrays of textures and samplers as one argument, with a constant index; a `memcpy`
of them into a local; `[[clip_distance]]` up to 8; `median3`; arguments and results behind a
function constant that is false, of any kind, argument buffers included; and constants followed
through `select`, `&&`, `||` and phis, so a branch on a function constant is decided even when LLVM
hid it. Still refused: argument buffers with inline constants or with sets inside them (the
particles of Weather's rain and snow), imageblocks that are really used, and shaders that choose
a texture at run time.

## Round 124: pipeline libraries, two-plane surfaces, what a frame costs

**Pipeline libraries** (`newPipelineLibraryWithFilePath:error:`): a folder with a description
of the states and one file of compiled shaders per Apple chip. Metal's own code opens it, asks
this device for `targetDeviceInfo` (the chip's name at 0x10, the version at 8: `g17p`, and the
version the file itself gives), never uses the compiled shaders, and comes back for the library,
the functions (`newFunctionWithName:constantValues:functionCache:error:`) and the states. The
shaders of ActivityRings, PencilKit, StickerKit, SiriUICore and TextInputUI call nothing the
translator does not know.

**Command buffers** have `presentDrawable:`, `presentDrawable:atTime:`,
`presentDrawable:afterMinimumDuration:` and a `userDictionary`; the device has
`newCommandQueueWithDescriptor:`.

**Extended-range formats** (552 to 555): the device says no to them, a `CAMetalLayer` given one
takes the eight-bit format of the same kind, and a texture or a state of one is drawn as that.
Only as render targets: what the CPU writes in such a format would be read wrong.

**Surfaces with rows the Mali cannot use** get a shadow per plane now, and a shadow still in use
is filled again when the CPU has written the surface since (its seed moved): a video keeps its
textures and changes what is in them.

**Where a frame's time goes** (boot 123, backboardd, 600 command buffers): encoding 16.9 s, of it
15.1 s in Panfrost's `draw_vbo`, waiting for the GPU 2.3 s. A millisecond a draw was the unmapping
of freed memory, which waited for the GPU's queue. Command buffers still wait for the GPU at
commit; that is 4 ms a frame and can stay.

## Round 127 (boot 127): why the widgets and Maps were black

Boot 127 had 1233 failed GPU jobs: translation faults reading addresses 0, 8
and 16, and 0x5a (address out of range). A picture of Maps showed the first
tiles of the map in a corner and nothing after them: the pass had stopped
half way.

**Buffer 0.** The shaders were compiled with `first_ubo_is_default_ubo`, which
tells Panfrost that uniform buffer 0 is OpenGL's default block: bytes of the
frontend's own, never a buffer object. Panfrost then copies the words a
shader reads from it on the CPU, at every draw, into the push constants. In
Metal `[[buffer(0)]]` is any buffer, and RenderBox (the widgets) and
VectorKit (Maps) bind real ones there. `panfrost_emit_const_buf()` finds no
user pointer and returns 0 half way: the draw goes to the GPU with no table
of uniform buffers and with push constants that were never written. Read in
the library this tree built (the check comes before the offset is added,
which is why a binding with an offset did not crash either). Draws whose
buffer 0 was set as bytes were right, which is why most of the screen was.

`b2l_mtl.c` now leaves the bit clear, and
`scripts/mesa/b2l-drm/patch_pan_push_ubo.py` makes Panfrost obey it: buffer 0
is read through the table like the others, and only the driver's own system
values are pushed. `tests/test_pan_push_ubo.py`.

**Lost memory.** A command buffer kept 32 handlers and dropped the rest
without a word. QuartzCore of iOS 27 releases its textures inside such
handlers, one for each picture, so each one dropped was memory never given
back: backboardd ended at the limit of 2560 MB. The lists grow now
(`grow_one()` in `userspace/b2l-metal.c`, `tests/test_metal_handlers.py`).

**What a fault says.** `B2L GPU FAULT` lines: after a failed job the kernel
walks the chain and says which job it was, how many draws have no uniform
table, push constants or state, and for the failed one its program, its
tables and its first words (`b2l_mali_chain_walk`).

None of this has run on the phone yet.

## Round 128 (boot 128): half a fix, and what is left

Boot 128 (build 120): backboardd had no failed job at all (428 at the same
point of boot 127), the handlers of a command buffer reached 65, the memory
stayed at 683 MB. Most widgets are drawn and Maps shows the map on the whole
screen. Still wrong: 271 fragment jobs failed, and what a failed job has not
drawn stays as it was (Maps moves and most of the map stands still) or is
noise (the Weather and Photos widgets).

**Maps: reads of address 0** (195 jobs). Seen from the log: the first passes
(clear, grid) are whole; the ones that fail are the passes with the map in
them. The fault's source is the shader's own load, not the fetch of a
descriptor as in boot 127. In the whole system three pipelines have more than
16 UBOs, VectorKit's DaVinci ground, fill and stroke: a Metal buffer index was
the UBO's number, and they name buffers up to 26 (of which, with their
function constants in, they read 3 to 6). Panfrost offers 16 a stage.
`compact_ubos()` numbers the buffers such a shader reads again from 0; the
pipeline keeps which Metal buffer each one is. Shaders with fewer than 16 are
not touched. That more than 16 is what the GPU does not take is a guess the
next boot will settle (`tests/test_ubo_compact.py` runs the renumbering).

**Widgets: 0x5a, an address out of range** (75 jobs, RenderBox's
`uber_fragment`). Not explained. One thing that could do it is closed: a
constant buffer with fewer bytes than the shader reads of it at fixed places
now gets a copy with zeros after them, and says so (`constant_short`).

**What a failed fragment job says now** (`b2l_mali_draws_look`): what the GPU
left in the job's header (the first task not done and the address it gives),
the framebuffer's words and its frame shaders, the local storage, and the
draws of the pass by kind: how many uniform buffers, textures and samplers
the state counts, which entries of the uniform table have no address, which
textures have no surface, which tables are missing; and in which draw's table
the GPU's address lies.

**Photos ended** (once in boot 128, by a read of address 0xb0). The crash
report's three frames inside this tree's library are
`panfrost_update_shader_state` for the fragment stage, `panfrost_draw_vbo`
and `cmdbuf_execute`: the context had no fragment shader. Metal lets a
pipeline have none (depth and stencil only); RenderBox draws the edges of a
path into the stencil with `path_edges_vertex` and nothing, and this layer
bound NULL. Such a pipeline now draws with a fragment shader that does
nothing and a blend state that writes no colour (`no_fragment`).

**The whole log of boot 128**, read before round 128 was built: no panic;
the GPU's time for 500 jobs is what it was (median 556 ms, 583 in boot 127),
so reading buffer 0 through the table costs nothing that shows; the first
start after a new Mesa compiles Core Animation's shader twice, 32 and 21 s;
the big cores reach 86 C and step down to 1378 MHz as before. Ended by
themselves: terminusd and fileindexerd four times each, fileproviderd twice,
spotlightknowledged, contextstored, chronod (once, at second 85) and
BackgroundShortcutRunner (a call through NULL, not in this tree's code as far
as the frames say). bluetoothd ran from its start to the shutdown.

## Round 129 (boot 129): two things Panfrost takes from OpenGL

Boot 129 (build 121): no panic, backboardd without one failed job; 223 failed
fragment jobs, 194 of the widgets' renderer (0x5a and after it 0x5b, no MMU
fault) and 29 of Maps (a read of address 0, every one). Both come from what a
Gallium driver may assume of Mesa's OpenGL frontend and not of this one. The
uniform buffer 0 of round 127 was the first of the kind.

**Samplers are not textures.** OpenGL's samplers are combined: sampler n
goes with texture n, and Panfrost writes one number into a draw's state for
both counts, the highest texture the shader uses. Metal numbers them apart.
RenderBox's `uber_fragment` reads four textures (0 to 3) through sixteen
samplers, fourteen of them written into the shader (constexpr), numbered up
to 15; the state said 4 samplers. Of all the pipelines boot 129 logged it is
the only one with a sampler above its textures, and the only one whose jobs
failed with 0x5a: always at the first draw of the pass, in the fragment job,
the address the GPU gave being that draw's tiler job. The hardware checks a
sampler's number against the state's count; that this is what 0x5a means is
inferred from this, not read anywhere. The AIR frontend now fills
`nir_shader::info.samplers_used`, and `patch_pan_sampler_count.py` makes
Panfrost's sampler count the higher of the two sets.

Ruled out before this was found, each by the log or the code: a uniform
buffer the shader reads and nobody bound (`bind_stage` binds a stand-in for
every slot; the empty entries of the table are buffers the fragment shader
does not read as uniform buffers); a buffer shorter than the shader reads
(no `constant_short` line); index bounds (computed here); a stale binding
cache (`unbind_all` clears it); the size of the thread storage (768 threads
times 23 cores is what Mesa asks for).

**A vertex shader has more than one partner.** Gallium binds the vertex and
the fragment shader on their own. Panfrost joins them (which varying the
fragment shader reads from where in the vertex shader's output, the size of
a vertex's varyings, the two tables of records the GPU reads) the first time
a vertex shader draws, keeps the result in the vertex shader and uses it for
every later draw, unless one of the two says it is a "separate" shader
(`nir_shader::info.separate_shader`). OpenGL sets that for separable
programs only: a linked program has shader objects of its own, so there the
first partner is the only one. Here a vertex shader made for one pipeline
serves every pipeline with the same vertex NIR (M4's sharing): in boot 129
QuartzCore's `plane__vertex` went with six fragment shaders, a blur's
vertex shader (`downsample_blur_vert_lph`) with five, and VectorKit's glyph
vertex shader with more than one variant of its fragment function. The
second partner then read its varyings by the first one's
table: the right bytes when both read the same varyings in the same order
(most of Core Animation, which is why this stayed hidden), other bytes when
they do not, and no table at all when the first partner read no varying.
With no table the GPU reads the record at address 0. That this is Maps's
fault is the likeliest reading, not a thing seen: boot 129's report did not
look at a draw's varyings. A fragment job that stops there leaves every tile
after it as it was, which is the map of which only a part follows the
finger. Every shader made here is now a separate one, set before the
NIR's identity is taken; Panfrost then joins the two at each draw, as for
OpenGL's separable programs.

What this may also have been doing: wrong colours or coordinates in any
pipeline whose vertex shader had met another fragment shader first. Nothing
of that is claimed fixed until it is seen.

**Round 104's test is off.** `b2l_nodemote=uber_fragment` kept the widgets'
shader from discarding; the discards were never why nothing was drawn, and
a widget drawn without them has no shapes.

**What the log says now.** A pipeline with more than one colour attachment
names each one's format, blend and write mask (the first 8 such pipelines of
a process). A failed fragment job's report counts, for each kind of draw,
the varyings that are read from a buffer with no address, and marks a draw
whose state counts varyings and has no table of them (0x80 in `missing`);
when the address the GPU gives is a job of the pass it says which, and
prints that draw's 32 words, its state's 16 and the blend descriptors of
three colour targets.

**Still open after this round**, in the order to look: whether a colour
target the pipeline does not write (mask 0) and the shader reads back gets a
usable conversion (Panfrost leaves the blend descriptor of such a target
empty; the new lines show whether RenderBox has one); IOSurface's shared
events, which Maps asks the kernel for once and is refused (`0xe00002c7`;
this tree's `MTLSharedEvent` signals its listeners itself, so nothing is
known to wait on it).

## Round 130 (boot 130): no faults, and what was still wrong

Boot 130 ran build 122: not one GPU job fault (223 the boot before), with the
widgets, Maps and Photos in use, and the widgets are no longer black. What
the user still saw, and what this round does about each:

- **Glitches.** A texture's swizzle was never looked at: the descriptor's
  `swizzle` was not read, a view made with one said "not applied yet", and
  the getter always answered the identity. RenderBox (SwiftUI, the widgets)
  sets one on its descriptors; QuartzCore, CoreImage and IconRendering make
  views with one. It is now in the texture's description
  (`b2l_mtl_texture_desc.swizzle`, a view's taken over its parent's by
  `b2l_mtl_swizzle_over`) and reaches the sampler view over what the format
  itself gives (`swizzle_apply`). The first six of each kind are logged.
  API version 9. Test: `tests/test_texture_swizzle.py`.
- **Maps' labels**: letters missing, some labels a filled rectangle of the
  halo's colour. Each glyph is drawn twice by one fragment function (a
  constant tells the halo's pass from the letter's); the halo's alpha is
  `1 - clamp((|distance| - size) / min(2, size))`, which covers the whole
  quad when the number it scales the distance by is 0, when the size is
  huge, or when the atlas's second channel is flat. Which one is not known:
  `glyph_look` logs what the first twelve such draws are given (constants,
  the start of every bound buffer, the textures).
- **Fragment inputs with no vertex output.** `link_varyings` counted them
  and said nothing more; three pipelines have some (Maps' glyphs three, the
  widgets' image pipeline one, the stroke pipeline one). The files name the
  same outputs on both sides, so the vertex function leaves some out for its
  constants. They read zeros; the log now names each (the first 24).
- **Jerky.** A frame of the compositor costs 40 to 60 ms of the GPU while
  something moves: some thirty jobs of 1.6 ms. `B2L GPU PASSES` now splits
  each 500 jobs' time into vertex/tiler chains and fragment jobs by how much
  they draw on (`b2l_mali_pass_kind`): the next step depends on whether the
  time is in a few passes over the whole panel or in many small ones.
  The kernel does not get an interrupt for a job's end here: it sleeps and
  looks. `B2L GPU WAIT` says, with the same 500 jobs, how many sleeps there
  were, how long one really took against what was asked, how many jobs had
  ended before any sleep and how long after the last sleep the others' end
  was seen. If a sleep takes much longer than asked, the time is in the
  waiting and not in the GPU. In boot 130 the 500 jobs of a line took under
  150 ms in 12 lines of 219, 150 to 300 ms in 20, 300 to 600 ms in 64, 600 ms
  to a second in 51 and more in 72.
- **YouTube above 144p is black, with sound.** No line of boot 130 says what
  the larger frames are. `B2L SURF FORMAT` now says each pixel format
  surfaces are made with, by whom, and again when one four times larger
  comes; a description that was refused is said too.

## Round 136: what a panel of pixels costs, and the stores nobody reads

Boot 139's frame clock: 91.7 % of the GPU's time is in passes that cover the
whole panel with Core Animation's simple shader, about 12 ms for each
full-screen layer, and iOS renders 1179 x 2556. Two things in this round.

**The stores.** `forward_scratch` turns a load of a constant from the
shader's scratch memory into the constant, and drops the stores when no load
is left. Where one load stayed, every store stayed: the variants that blend
in the shader kept 124 stores of constants for one load ("1 of 2 loads
forwarded, 0 stores dropped"), written again for every pixel of a layer.
`drop_unread_scratch_stores` now removes a store none of whose bytes any
remaining load reads. It does nothing when a load's offset is not a constant
(such a load could read anything) and leaves values narrower than a byte
alone. Only loads read scratch, so nothing else can miss a store.

**The bench.** `b2l_gpu_bench=1` (in the loader's arguments from round 136 to round 168) runs, once a
boot and 200 s after the window server starts, a few seconds of passes on a
1179 x 2556 target in the test process and says for each what one layer
costs: a clear alone, a load alone, a constant colour with and without the
target loaded, the same blended by the chip, a texture with nearest and with
linear sampling, and Core Animation's own colour layer with and without its
blending. Each case is run with one layer and with eight, three times, and
the fastest is kept, so the cost of a layer is told apart from the cost of
the pass. The lines are `mtl M2: test: bench: ...`; the long test
(`b2l_mtl_test=1`) is still off and would run the bench at its end. The
screen may stutter for those seconds.

What the numbers decide: if a layer of constant colour costs about as much
as Core Animation's, the 12 ms are the chip's fill rate at this size and the
ways left are fewer pixels or fewer layers; if it costs much less, the
shader's own work is the cost and the translator is where to look.

### Round 136, second part: the samplers are off, and the GPU's flush

**The samplers.** Since boot 91 the loader pointed the kernel's stack sampler
at backboardd's `coreanimation.display` thread: every 20 ms that thread was
held and stopped so that its stack could be read, fifty times a second, on
the one thread every frame goes through. The PC sampler looked at the
process's name in every timer interrupt. Nobody has read either since round
130. Both went off; the PC sampler is gone since round 174, the stacks are
asked for by hand: `b2l_stack=1`, with `b2l_pcs_app=` and
`b2l_stack_thread=` as before. (The paragraph of round 91 above describes
the old default.)

**Bring-up lines that are gone.** `B2L FB PERF`, `B2L FB CALL`, `B2L FB
DETAIL`, `B2L FB RECORD`, `B2L SURF CALL`, and the answers that went well of
`B2L SURF USE`, the key store, AMFI's launch constraints and the sandbox
extensions: they said the first calls of a boot and nothing after. What is
refused, unmatched or in error is still said. `B2L EMU PERF` is written only
when one of its numbers is not zero (none was in boot 139); `B2L FRAMES`
lost its two fields that had been -1 and 0 since the clocks got a line of
their own. A selector of the display that is not answered is said twice,
not 24 times. In the Metal bridge the per-command-buffer "ca:" lines, the
pixel probes and the notes on function constants wait for
`b2l_mtl_trace=1`; `supportsFamily` says its refusals only; libdrm says a
chain only when it failed and a process's first four surfaces.

**Flush reduction.** Every job began with a flush of the GPU's caches
(`JS_CONFIG` start flush: clean and invalidate). Bifrost can skip it: the
GPU counts its flushes (`GPU_LATEST_FLUSH_ID`, 0x38), a job is given the
count read when its memory was last written (`JS_FLUSH_ID_NEXT`, the slot's
0x70) with bit 14 of its configuration, and the GPU flushes at the start
only if it has not flushed since. Linux's panfrost does this on the
Mali-G76. Here the count is read when a chain is queued, after the client's
writes, and only the queued chains use it; a synchronous submit and
everything the kernel runs for itself start with the flush as before. `B2L
GPU WAIT` says how many jobs began without one; `b2l_gpu_flushred=0` turns
it off. It is a small saving for each job, and there are thousands a
second.

### Round 136, third part: the job interrupt, one layer, turned textures

On the phone since build 129 (boot 140); the turned textures have not been
seen, because the interface did not turn.

**The end of a job, by interrupt.** It was found by looking every 25 us (a
sleep that takes 64 to 87 us in fact: about 28 of them and 2.5 ms for an
average job, the end seen 75 to 97 us late). The GPU's job line is now
delivered: `patches/0084` lets the interrupt controller's driver take a
device's shared interrupt (`pexpert/arm/b2l_gic_spi.h`), and `B2LMali.cpp`
sleeps until it comes. The rules for an interrupt that gets lost are Scion's
(`b2l_mali_irq.h`): after sixteen in a row the driver goes back to looking,
and tries the interrupt again later. `b2l_gpu_irq=0` leaves it off.

**One layer a frame.** The window server took this display for one that shows
several layers at once and YCbCr ones among them, and gave it a map's Metal
layer beside the rest. Such a frame left the GPU's way (1.6 ms) for the CPU's
copy (10 to 14 ms). The display now says what it takes, one BGRA layer, and
everything is drawn into it by the GPU. The keys are Scion's finding.
`b2l_fb_layers=0` publishes nothing, as before.

**Turned textures.** With the interface in landscape Core Animation asks for
a texture of the turned size over the panel's surface, with a `rotation` in
its descriptor (3 on a phone on its side). It was refused, and the panel kept
its last upright picture. Now the caller draws into a texture of its own and
one more pass at the end of the command buffer writes it, turned, into the
surface (`b2l_turn.h`, after Scion's `TurnShaders.metal`, whose direction was
wrong: see round 139). Upright nothing
changes. The turning itself comes from the sensor hub
([sensors-bringup.md](sensors-bringup.md)).

### Round 137: broken labels, 123 stores a pixel, clean surfaces

Written from boot 140's log and screenshots, not run on the phone yet.

**Labels drawn broken** ("Foto" under its icon, the battery's figures, rows of
Settings). A texture made on a buffer has its own storage here, filled from
the buffer when the pixels differ from a copy kept beside it. That copy came
from `malloc` with whatever it held. A label made again often got the block
its twin had just freed, with the very same pixels in it: "nothing changed",
nothing filled, and the new storage was drawn with the compressed rows of an
older target. The copy counts only after the first fill now. Test:
`tests/test_linear_fill.py`.

**20 ms for one layer of the panel.** Core Animation's plain copy
(`fixed_frag_lph_cph`) has 123 stores to scratch memory and not one load. The
pass that removes unread stores returned early when there was no load to
forward, so each pixel wrote 123 times to memory for nothing. It also left the
shader marked as reading the target, and Panfrost then neither skips it under
an opaque layer nor lets it hide what lies below. Both are gone. What small
shaders still keep in scratch at constant offsets becomes values in registers
(`scratch_to_values`); Core Animation's generic shader and the uber shader are
left alone, since the compiler's register allocator would not survive them.
Test: `tests/test_scratch_stores.py`. Any change here renames the disk cache of
compiled shaders, so the first boot compiles them again: about a minute, once.

**Two more programs are shown the device**: the lock screen's player
(MediaRemoteUI ended on the missing device at its first start of every boot
with music) and the service that draws the small maps of other programs.

**What a cache clean covers.** Between CPU and GPU a surface's rows times
its height was cleaned, from its offset. A second plane may lie past that, and
with elements more than a pixel high it went past the end of the memory. A
surface now knows where its pixels end (`usedBytes`,
`tests/test_surface_layout.py`). And a surface whose memory could not be mapped
is no longer marked clean.

**Waiting for a job** woke every program that was waiting for any job. Each
now waits on its own job's word.

### Round 138: boot 141 ended at a gradient

Build 130 lasted two minutes: WidgetRenderer ended at RenderBox's
`primitive_gradient_fragment`, and 20 s later backboardd at the same shader,
with iOS's screens. Both in `glsl_array_type`, called by
`nir_lower_scratch_to_var`, which round 137 had begun to use. Mesa keeps its
array and structure types in a table that exists while someone holds a
reference to it. OpenGL's state tracker holds one; the Metal side never did, and
no pass before had asked for an array type. `hold_types()` takes the reference
with the first device and keeps it.

The test had not seen it because its NIR was a stand-in. So the Mesa workflow has
a second job beside the library's: the same patched Mesa, built for the runner
with its assertions, runs our scratch passes (taken from `b2l_mtl.c` by
`take_passes.py`, never copied) on 400 made-up shaders. NIR's validator looks
after every pass, the answer is compared with a model of the memory, and
Panfrost's compiler makes Mali-G76 code of each (`b2l_pass_check.c`). It first
runs without `hold_types()` and must crash. A failure there fails the run, and
the kernel build takes no library from a failed run. What may become registers is
now 128 bytes, half of the register file, not 256.

**The second end of boot 141** followed from the first. backboardd had lived
103 s, and the kernel withdraws the brightness service when backboardd ends in
its first two minutes; without it the next sleep of the screen ends SpringBoard.
Once iOS has set a level through the service it is not why, and it stays
(`B2LBacklight.h`, `tests/test_backlight_withdraw.py`).

### Round 139: landscape was upside down

Boot 142 (build 131), seen by the user: the interface turns, but the wrong way
round. The log has the phone on its left side and on its right side told apart
(orientation 3 and 4), and the same texture rotation, 3, asked for in both.

Core Animation keeps one bit for a turned destination. With it the texture has
the turned size and `rotation` 3, and the projection sends the panel's point
(x, y) to the picture's column `height - y` and row `x`. The numbers come from
running `MetalContext::update_projection_matrix` of iOS 27.2.1 for a panel of
1179 x 2556. The pass that stores the picture read column `y` and row
`width - x`, half a turn away, so both landscapes were upside down and a touch
landed on the opposite side of what was under the finger. Turns 1 and 3 are
exchanged in `b2l_turn.h`, and `tests/test_turn.py` now holds turn 3 against
that projection instead of against Scion's shaders. Scion exchanged the two
landscape codes of the sensor instead (18 November): the picture is upright
that way, the touches are not. Not on the phone yet.

### Round 139, second part: a video's colours on the GPU, and what a video left behind

The target is a steady 60 pictures a second. Boot 142 showed 43 to 54 in its
best half minutes.

**The colours of a video frame.** iOS's decoder writes two planes, and one
texture over both was filled by the CPU: 11 ms a 1080p frame and one more to
upload it, 18.6 s for the 1501 frames of one video. A pass of the port's own
does it now (`b2l_ycc_nir.h`): the planes are bound as integer textures and the
fragment shader does the CPU's integer arithmetic, not a float version of it, so
the two can be compared exactly. The first frames of each layout are: two rows of
the GPU's picture against the CPU's. After three that differ the CPU does the
rest of the boot ("mtl M4: ... on the core"). `tests/test_ycc.py` runs the
shader on the host, and `b2l_pass_check.c` folds it in the real Mesa.

The planes are imported **read only** (`B2L_MALI_IMPORT_READ`): the decoder's
next lock of the surface does not wait for the GPU, and the surface's
"written by the GPU" mark stays as it is.

**24 pictures of 8 MB each stayed after the video**, with the surfaces under
them about 270 MB. A shadow nobody has drawn from for two seconds is given back
(`shadows_let_go`), and all of them when memory is short.

**Weather stood still for 0.9 and 1.3 s.** It asks for each of the 17 functions
of an effects library about a hundred times. One was not understood by the
reader ("call of 66 arguments": the limit was 63), and what is not understood was
read three times again at each request, 6 ms a read. The limit is 255, and a
module once refused is not read again. All 1371 functions of iOS 27's libraries
extracted so far are read. Weather's animated backgrounds are still refused:
their buffers hold constants of their own (`air.indirect_constant`), which the
front end does not bind.

**What was late is now counted.** Every 30 seconds in which something moved for
half a second or more, the log has "B2L FRAMES: while something moved": pictures
a second over the moving time alone, and how many came on time, one refresh
late, two or three, or more (`b2l_pace.h`, `tests/test_pace.py`). The counts of
the rounds before divided by the whole time, still moments too.

### Round 139, third part: a tap that trembles

YouTube's controls came up at one tap in many. While they are hidden its page
prevents every touchmove that is not where the touch began, and WebKit then
makes no click. The panel reports every tremble. The two taps of boot 142 that
brought the controls up lasted 17 and 26 ms and did not move; most of those
longer than 90 ms were not tried as clicks at all. A finger now stays where it
came down until it is 0.7 mm away (`b2l_touch_still.h`, boot-arg
`b2l_touch_still` in micrometres, 0 for the old way; `tests/test_touch_still.py`).
63 of that boot's 64 taps ended within that distance; UIKit asks for 1.7 mm
before it scrolls. That this was the whole cause is to be seen on the phone.

### Round 139, fourth part: towards 60 pictures a second

Written and tried on the host only; the phone has not run it yet.

**The Home Screen asked for less.** iOS 27's SpringBoard tells Core Animation it
would like 15 or 30 pictures a second for much of its own motion, which saves
power on a ProMotion iPhone. `userspace/b2l-kbd.c` raises those requests to 60
in SpringBoard alone (`rate_install`): five methods, each changed only if its
arguments are the ones known. Scion found and measured this on a Galaxy S9 with
the same iOS (44 pictures a second in a swipe before, 58 after, and a phone 1 to
3 degrees warmer). `b2l_sb_fps=0` leaves the requests alone. The log has "B2L SB
FPS": which methods were changed, and once a minute how many requests were
raised.

**The panel had one buffer.** Every picture was drawn into the memory the
display controller was reading, so a picture in motion could show the top of one
frame and the bottom of another. There are three now (`b2l_flip.h`): the GPU
draws where the controller is not reading, then the controller is given the new
address, which it takes at its next refresh. Nobody waits for that refresh. A
picture that is ready while the one before still waits takes its place. The
buffer of the boot loader stays the first of the three; the CPU's paths, the
black of a sleeping panel and the text of a panic go there and the panel is
pointed back at it. If eight requests in a row are not taken the driver says so
and goes on with one buffer. `b2l_fb_flip=0`: one buffer from the start.

**Pictures queue (round 140).** The user felt scrolling jerky with build 132, and
the counters agreed: about one picture in ten came a refresh late and the next
one then took its place, so the eye saw one twice and one never. The panel
refreshes 59.90 times a second and backboardd makes 60.00 pictures. There are
four buffers now and an early picture waits its turn behind the one before
(`b2l_fb_flip=2`, the default; `1` is the newest-wins of round 139). In the model
600 pictures with the measured lateness give at most one repeat and no skip,
against more than fifty of each. The six pictures a minute that the panel has no
refresh for are still dropped, one at a time. While a picture waits, what is seen
is up to one refresh older. `flip one|newest|queue` on the USB console changes it
on a running phone.
`tests/test_flip.py` runs the driver's own functions against a model of the
controller. The log has the first four pictures ("picture 1, buffer 1 at ...:
taken after ... us") and then, beside "B2L FRAMES", how many were shown whole and
how many were never seen.

**The panel's rate is said.** backboardd asked the display for
`IOMFBDisplayRefresh` and got nothing. It is told 60 Hz (`publishRefresh`,
`b2l_fb_refresh=0` not to). Where Scion tried it the pace did not change.

**A panic before the log has its disk** left the phone halted, to be restarted by
hand. It now shows the text for 30 seconds and restarts into recovery
(`b2l_power_panic_unsaved`; `b2l_panic_recovery=0` keeps it halted). For that the
registers that restart the phone are mapped as soon as threads run, not when the
platform expert starts.

### Round 140: scrolling, YouTube's buttons, opening an app

Written after boot 143 (build 132), where the user reported scrolling a little
jerky, buttons missing from YouTube's player, and apps slow to open. Pictures
that queue are above ("Pictures queue"); the disk is in `native-ufs-transport.md`.

**A finger is told at even steps.** The panel looks at the finger every 8.33 ms by
its own clock and the kernel looked at the panel every 8.5 to 9 ms by another, so
one picture got the way of one look and the next that of three: a finger that
moves evenly gave uneven steps. `b2l_touch_pace.h` keeps the panel's reports with
their times and tells where the finger was 5 ms ago, on the line between two
reports or a little past the newest, 240 times a second. In a model of finger,
panel and display the frames whose step differs from the finger's by more than a
tenth go from 16.5 % to 1 %, and the picture trails the finger by 7.3 ms instead
of 8.5. A press is told at once; a release once the finger has been told where it
left. `b2l_touch_hz=0` tells the reports as they come; `tests/test_touch_pace.py`.

**YouTube's buttons.** Previous, next, captions, full screen and the total time
were not there; play and the elapsed time were. The missing ones are drawn half
transparent or with a shadow, that is through CoreGraphics' transparency layers.
In iOS 27 `com.apple.WebKit.GPU`, which draws every web page, gives those to
QuartzCore's renderer: on the Metal device if the process has one, else on a
software renderer that no iPhone uses. It was not shown the device. It is now;
that this is the whole cause is to be seen on the phone. `metal
-com.apple.WebKit.GPU` on the USB console takes it away again.

**Where an app's opening goes.** `launch on` on the USB console: from then on the
main thread of each app that starts is looked at every 10 ms for 3 seconds, and
the log says how often it was waiting, what the disk read meanwhile and its
commonest call stacks, each with the time it was first seen ("B2L LAUNCH", "B2L
STACK").

### Round 141: touches, and half a second to the page of the widgets

Written after boot 145 (build 134), where the user found the phone much smoother and
reported a touch that seems to be skipped at times, a jerk at times in swipes and
animations, and half a second from the swipe to the page of the widgets.

**No touch was lost on the way.** 197 presses, 197 releases, 197 of each told to iOS.
What there was:

- The last byte of a touch event has the number of those still waiting in five
  bits; six were read. The sixth says that the touch is the strongest one, so every
  press and release looked like 32 more events, and 31 empty places were fetched: 7 ms
  of the bus, 27,000 of 30,000 events read.
- An event can be read about 1.5 ms before the interrupt line drops for it. Round 140
  asked every 7 ms until the line was believed, met one event in five with the line
  still high, and so never believed it: the finger was sampled by the driver's clock,
  and the even steps were steps between uneven samples. With the line as it is the
  model has 170 to 220 uneven frames in a thousand for boot 145, as many as without
  the even steps, and 12 to 16 now (`tests/test_touch_pace.py`). A line that may be
  alive is given 12 ms to drop; one that was high at event after event is asked every
  7 ms; one that is low with nothing to read is not run after.
- 25 reads in 15 minutes never began, 8 ms each. 3 ms now, and the next look asks
  again; the controller is set up again only after 60 ms of failures. When the time
  is over the FIFO is looked at once more: it may have gone to another thread.
- A finger the controller takes for a palm or for a wet one is a finger, as on
  Android. What touched the dark screen is thrown away when it lights up.
- Without a finger down a believed line is looked at every 4 ms, or 8 at rest, half of
  what a read took.

**The half second is work.** Twelve swipes sampled with `stack SpringBoard`: once the
finger has left, the main thread runs without a pause for 350 to 500 ms (the scenes of
the widgets are told that they appear, views laid out, snapshots decoded), alone, on
the big cores at 2080 MHz. That is their limit: Samsung's own table goes to 2340 MHz
only with the two middle cores switched off, and to 2730 with one big core left. So
what can go is what is not iOS's: the kernel's checks (`kernel-checks.md`). The
interconnect's clock, which nobody here had asked for, is now asked for at Android's
534 MHz, with the wait for one line of memory measured before and after.

**B2L ANSWER.** The second after the last finger left is measured by itself: the first
picture, the longest time without one, and for a hole of 100 ms or more what
SpringBoard's main thread did in it (in the app, in the kernel, on which cores, page
faults, system calls) and what the other programs did. `launch NAME` on the USB
console looks at the main thread of a program that runs already, every 4 ms for 3
seconds: `stack` shows where a thread last entered the kernel, this where it is.

### Round 142: the black wallpapers

The lock screen has been black since the first build. Five causes, one behind the other:

- The default wallpaper asks `supportsTextureSampleCount:2`, was told no, and drew nothing. Panfrost has 4, 8 and 16
  samples here, not 2: two are said yes to and drawn with four, and the texture still answers two.
- The astronomy wallpapers' `Space.metallib` is no metallib: a Mach-O compiled for Apple's GPU, refused as "not a
  metallib". The readable shaders are whole in its section `__metallib`, and are taken from there, alone or in a fat file
  that has no AIR64 slice.
- `air.sincos` (Metal's `sincos(x, cosval)`) was not translated, and a module with it was refused whole: the flower
  wallpapers, and 35 functions of the frameworks.
- Choosing another wallpaper exchanges two folders in one step, which HFS+ cannot do: `apfs-data-volume.md`.
- The picture of a wallpaper that is kept and shown again is an ASTC file already in the GPU's order of blocks, and comes
  to the compositor through `newTextureWithBytesNoCopy:length:descriptor:deallocator:`. Its length, in whole pages, was
  shared out over the lines of the picture instead of its rows of blocks: 1179x2556 in 8x8 blocks has 320 rows of 2368
  bytes and was read in steps of 301.

All 124 functions of iOS 26's four wallpaper libraries are read, and call nothing that is not translated. What they look
like on the panel is not known yet, and iOS 27 has one library more (`Celosia.metallib`).

**Texture memory.** iOS asks the device for the GPU's order of blocks
(`newTextureLayoutWithDescriptor:isHeapOrBufferBacked:`) and was told nothing. It now gets an object that puts blocks in
and takes them out, and whose order is the plainest: row after row, level after level. A program that is shown no device
(SpringBoard; PosterBoard too, until boot 150) finds nobody to ask, stores the blocks as they are and leaves the file's
mark at zero; the object's mark is zero too, so either reads what the other wrote. The files written before by a program
that saw the device are not good: told a size of zero, it wrote a file with no picture (16392 bytes), and 39 of the 43
pictures PosterBoard kept were such at boot 150. ImageIO gives the address of the blocks and no length, so PosterBoard,
once it saw the device, read 3 MB past the file and ended. `b2l_texture_source.h` now looks at what is mapped there: a
picture that is not all there comes out as zeroes, which Apple's decoder refuses. HDR ASTC and anything but one plain 2D
picture get no object. Left open: such a file drawn by the processor, in a program with no device, cannot be turned back
and comes out in one flat colour.

### Round 142: where the half second of the widgets goes

`B2L ANSWER` says how long the picture stood still after a swipe, not who was working. The kernel now looks by itself:
when the last finger leaves and the picture then stays the same for 50 ms, SpringBoard's main thread is sampled every
4 ms until it moves, and with 20 samples or more the log has `B2L ANSWER STACKS: N samples while the picture stood still,
W waiting` and up to twelve `B2L STACK:` lines (`w=` how many of them were waiting). At most 16 times a boot, never
with `b2l_stack=1`.

### Round 142: the power key

With the display off the keys were looked at every 100 ms, and a press counts when two looks agree: a short one fell
between them, and had to be repeated. Now every 30 ms, and 8 ms after a look that found something changing. In the test
a press of 50 ms counts once wherever it falls, and a spike of 5 ms never.

### Round 143: argument buffers, for Weather's sky

Boot 146: every pipeline of Weather's animated background was refused (`member dt of the argument buffer globals is
air.indirect_constant`), and the encoders its program asked for did not exist. All of iOS 27's VFX framework binds this
way: a struct in a buffer, with numbers as they are and eight bytes for each buffer, texture and sampler.

- **The shader's side** (`scripts/mesa/air`): a set may hold numbers, structs of numbers, arrays, and pointers to other
  sets, up to four deep. Nothing is followed on the GPU. Each resource the shader really reads gets a number of its own
  among Metal's buffers, textures or samplers, and the record says at which byte of which set its eight bytes are. The
  numbers are read from the set's buffer. A member of an unknown kind is refused when it is read, not when it is there.
- **The draw's side** (`b2l_argbuf.h`, `bind_stage` in `b2l_mtl.c`): the eight bytes are an entry of a table and an
  offset. At each draw they are read where the program wrote them, and what they name is bound like any other argument.
  Something that was let go of is found missing, not mistaken for what came after it.
- **The program's side** (`b2l_arg_layout.h`, `b2l-metal.c`): Metal's own classes make the struct's description, and ask
  the device for a layout and an encoder of it; both exist now, and so do `newArgumentEncoderWithBufferIndex:` (what
  VectorKit calls) and `gpuAddress` / `gpuResourceID` with the same eight bytes.

Limits: the set is read when the draw is encoded, so a program that fills it afterwards, or on the GPU, is not followed;
pipelines, function tables and acceleration structures in a set are ignored. `tests/test_argument_buffers.py` goes from
what the program writes by `[[id(n)]]` to what the draw finds by byte. What the sky looks like is not known yet.

### Round 143: what else boot 146 asked for

- **Waiting without a thread.** Swift's `await commandBuffer.completed()` calls `__waitUntilCompletedAsync:`, which our
  command buffers did not have. The block is called once, at once when the buffer is over already. With it came the methods
  that only say who a thing belongs to (`setResponsibleProcess:`, `setResponsibleTaskIDs:count:`, `protectionOptions`,
  `globalTraceObjectID`, `isCompressed`, `allowGPUOptimizedContents`). `tests/test_metal_handlers.py`.
- **The codes of a video frame.** Pixel formats 540 to 545 read a frame's numbers as they are: red is Cr, green the luma,
  blue Cb, and VideoToolbox does the colours in a shader of its own. Maps asked for one over every tile it had decoded,
  more than 256 times, and got none. `tests/test_ycc.py`.
- **Memory.** iOS gives its small services limits that count on a driver whose memory is the kernel's: 14 MB for MapKit's
  snapshot service, which went over that with Mesa's compiler and caches in it, three times in one boot. A task that opens
  the GPU gets 96 MB more (patch 0091).

### Round 143: IOSurfaceSharedEvent

SpringBoard asks for a listener of these events at its start, Core ML (Siri's own models too) for events and listeners, and
each was told "unsupported". `B2LSurface.cpp` now makes them: the value lives in memory that every process holding the event
can read and only the kernel writes; signalling, waiting and leaving word are two traps and five methods, listed above
`B2LSurfaceEvent`. `tests/test_surface_event.py`.

One thing is refused on purpose, trap 10: adding an event to what a surface's readers wait for. Core Animation does it for a
drawable shown "on finish", and then waits for the GPU's driver to signal, which `b2l-metal` does not do; refused, it shows
the drawable at once, and by then our GPU has always finished. Before this round the trap was not refused but missing, and
XNU answers a missing trap with success.

### Round 144: an update no longer compiles everything again

Boot 150, the first with its build, showed its first picture after 66 s: one thread of backboardd compiled Core Animation's
generic fragment shader twice, 38.7 and 25.1 s, for two formats of the target. Its NIR (0fa81e14) is the one boots 140, 142
and 143 had compiled: nothing of it had changed, but the disk cache's name covered every file under `scripts/mesa`, so each
build that touched our layer began with an empty cache.

Two names now. The driver's covers the Mesa release, its options and our patches to it, which is all that decides how a NIR is
compiled. Our own layer's (`B2L_LAYER_ID`, every file under `scripts/mesa`) goes into the keys of what the layer makes: the
translations of Metal's bitcode, and the name a shader gets from its pipeline. Beside that name a shader now has the SHA-1 of
its NIR, and Panfrost's binary is stored and looked for under both: the first finds it at every start, whatever a NIR's bytes
do; the second after an update that gives the same NIR. `tests/test_disk_cache_names.py`.

The first start of the build that brings this still compiles everything, once more.

### Round 144: a second reading of the display and GPU code

Nothing here was seen on the phone: the code was read against what Metal, Linux's Panfrost and XNU do, and what could be
shown wrong was put right. Each has a host test with the function as it is.

- **Memory lent to the GPU** (`newBufferWithBytesNoCopy`). It went back to the program with the buffer's object, while a
  texture on it or a command buffer in progress still read it: now with their last use. What the GPU writes there reaches
  the program; it used to stay in the GPU's copy, and the next command buffer took it away.
  `tests/test_shared_buffer.py`, `tests/test_metal_objects.py`.
- **Waiting.** `waitUntilCompleted` did nothing, which was right for the thread that commits and for no other. It also comes
  back after the completed handlers now, as Metal's does. Both waits end by themselves. `tests/test_metal_wait.py`.
- **Time.** Letting go of a texture no longer waits for the GPU (the completion queue did, with a frame's handlers behind it);
  the Objective-C runtime is not asked for an object's ivar at every message; one command buffer in ten seconds is timed
  pass by pass after the first four tables, not one in sixteen; a new object's pages are made before the kernel's GPU lock is
  taken; the driver looks for 10 us before it sleeps; the vertical sync's timer runs only while somebody asks for it.
- **The kernel's side.** A GPU reset that fails is tried again before the next job, not taken for done; an answer of the
  power controller that never comes no longer ends the clock's management at once: it is asked again after pauses that
  double, and given up after eight lost in a row; a surface's use counts are changed with one atomic addition. `tests/test_mali_recover.py`, `tests/test_mali_ask.py`,
  `tests/test_surface_races.py`, `tests/test_fb_vsync.py`.

Known and left: the device's lock is still held while the GPU works, so a new texture or pipeline of another thread waits for
it; a command buffer waits for the GPU before its commit returns; the kernel runs all programs' work in the order it came; and
a shader that puts a different pointer in a local in each branch gets the last branch's (`air_to_nir.c`, `slot_at_zero`). Of
the libraries at hand only VFX has such shaders, its ray tracing kernels and `compute_pbr_lighting`.

## Round 146 (boot 153): tables of constants, buffers nobody bound, planes of a surface

- **A table of constants read at a computed place.** `constant half3 colors[11]` and `colors[n]`: the AIR frontend makes it
  NIR's `load_constant`, and Panfrost's Bifrost compiler has no code for that. It said "Unhandled intrinsic" on a stderr
  nobody sees and went on with a value nothing had made. A lone number was whatever the register held; a vector ended the
  process in the compiler, the first time its parts were asked for: the Pride wallpaper's extension, twice in boot 153. Of
  the libraries at hand Pride (its quad's corners, its palettes), VectorKit (the weights of four blurs) and VFX (splines,
  the instanced cube) have such tables. `b2l_const_table.h` makes the read a choice between the table's values, halving it
  each time, before anything else sees the shader: 11 colours are at most ten choices for each part, none when the place is
  known, and equal neighbours are one. `patch_bi_unhandled.py`: an operation the compiler has no code for is said in our log
  ("THE COMPILER HAS NO CODE FOR ...") and reads as 0. `tests/test_const_table.py`; with Mesa itself, `b2l_pass_check.c`.
- **Three refusals of the same boot.** A phi whose operands are constant expressions (the palettes of Pride's lights) was
  taken for a loop's. A copy of 14 bytes (Pride's particles) was refused for not being whole words. And VFX's
  `custom_mesh_vert` (the Weather wallpaper) asks whether a buffer is null, which has an answer now: a storage buffer nobody
  bound is bound to zeros with a size no other binding is given (`AIR_NO_BUFFER_BYTES`), and the shader compares the size.
  `tests/air/*.ll`, made up here, go through the frontend in the Mesa workflow.
- **Where a surface's pixels begin.** A texture on a surface without planes, or on its plane 0, was taken to begin at the
  surface's first byte. The surface AirPlay's encoder reads says 512 for its plane 0, so the brightness was written 512 bytes
  before the place it is read from, and the car showed the colours 512 pixels to the side of what they belong to. Every plane
  begins where the surface says now, for the GPU and for the processor: `b2l_surface_at.h`, `tests/test_surface_at.py`.

## Round 147 (boot 154): discard_fragment did nothing

The line added in round 146 paid at once: "THE COMPILER HAS NO CODE FOR demote", eleven times in the first minutes of boot 154.
Metal's `discard_fragment()` is NIR's `demote`; Panfrost's Bifrost compiler knows `terminate` alone, the word GL uses, and let
the other pass without a word. So since the first shader of ours every pixel an effect throws away was drawn: 38 of the shaders
of Core Animation at hand discard (the Liquid Glass background among them), 21 of VectorKit's (Maps), 50 of VFX's.

The hardware's DISCARD is a demote already: the lane goes on, for its neighbours' derivatives, until a clause has the bit that
ends discarded threads. `patch_bi_demote.py` gives both words the same code; the phone's compiled shaders are renewed for it.
`tests/test_const_table.py`, and with Mesa itself `b2l_pass_check.c` (check_discard).

## Round 148 (boots 153 and 154): the wallpapers iOS closed, and where a translation's time went

The first time a build ran, the lock screen's wallpapers stayed black for two minutes. iOS's own reports say why: the poster was
closed because its scene took more than 10 s ("scene-create watchdog"), twelve times in a row, each time with its main thread
waiting for VideoToolbox to give it a picture's tile. Two things took the time.

**The same module, read for every tile.** VideoToolbox makes a transfer session for each tile, and with it a library from the
same `default.metallib`. A poster read the same two modules 50 to 100 times, 60 to 150 ms each with six posters at it, and
freed 12 to 17 MB of them again. A module is now read once for all the libraries that bring the same bytes: the device holds
the last two big ones until the process has been quiet for three seconds (`shared_module` in `b2l_mtl.c`,
`tests/test_module_once.py`). A viewfinder does the same at every start.

**The same instructions, read for every variable.** Which program-scope variables of a shader are values and not memory is
asked for each of them; `VTMTSComputeFunction1x1` has 622, 32,000 instructions and 75,000 operands, and each question went
through all of them. Measured on a PC with the phone's own shaders: 27 ms for the scalars and 65 for the structs, where reading
the module takes 3. Now the operands are read once into a list of uses for each value (`air_uses` in `air_to_nir.c`):

| | before | now | answers that differ |
|---|---|---|---|
| VideoToolbox, 12 modules | 667 ms | 5.4 ms | 0 |
| MetalPerformanceShaders' images, 1837 modules | 3.6 ms | 10.7 ms | 0 |
| RenderBox, 109 modules | 1.7 ms | 1.8 ms | 0 |

(A small module has nothing to save: 6 microseconds each.) `tests/test_air_uses.py` asks both ways of 60,000 modules made at
random. What the phone gains is to be read in its log: `compute VTMTSComputeFunction1x1: AIR ... ms`, 1045 ms alone and 3600 to
5400 with six posters in boots 153 and 154, and `module of an earlier library with the same bytes`.

## Round 148: a minute of the first start with a new compiler

Boot 156 was the first with a compiler the phone had not had: what it had
compiled was of no use, and Core Animation's generic fragment shader
(`fixed_frag_lph_cpf`, 28,500 NIR instructions) took Panfrost 37 s, its second
variant 24 s. backboardd makes both before it answers anybody. The screen stood
still for a minute, and four programs that asked which displays there are gave up
and ended (callservicesd, chronod, contextstored, replicatord).

The time goes with the square of a shader's size, and it is register allocation:
for every instruction all values were looked at, and for every value that had to
go to memory everything was worked out again. `patch_bi_ra.py` keeps what is known
from one such value to the next. What it decides is unchanged, so the code is
Mesa's to the bit and the disk cache's name stays: `b2l-pass-check registers`, on
the build machine, compiles shaders both ways and compares after every round.
It stopped the first build of it: of two values that met, the second to go to
memory looked for itself in the first one's empty row (`tests/test_ra_forget.py`
runs that on the host).
`B2L_RA_OLD=1` is Mesa's way. `patch_bi_steps.py` times the parts of a
compilation: for a shader of 300 ms or more the log says `N compiled: nir ..,
instructions .., optimise .., order .., registers .., clauses .., code .. ms`.

### Round 149: textures whose place is computed, and what is drawn into a shadow

Boot 157's green photographs: iOS scales a picture with kernels whose argument buffer says a texture's place by an expression of the
function constants (a sum, a choice), not by a number. `air_to_nir.c` took what it could not read for "no texture": the kernel ran,
wrote nothing, and the picture stayed as its surface was made, green in YCbCr. The expressions are followed now, through the
constructors that compute them (their `switch` and their typed pointers), and `tests/test_air_places.py` holds them against the
metadata. A compute kernel's writes count as drawing too, and a surface the Mali cannot use in place, which has a shadow, gets back what
the GPU wrote into the shadow when the command buffer is done (`b2l_mtl.c`).

### Round 151: textures on a buffer's memory

`linear_sync` brings the pixels of a texture that shares its memory with a buffer into our own storage before each command buffer that
uses it. To know that they are the same as last time it kept a copy, and read both. Now it keeps a number of 128 bits
(`b2l_same.h`, made as xxHash's XXH3 makes its own), and what the caller may still be writing is read once: the storage and its
number come from the same bytes.

## Round 152 (boot 162): the names of a pipeline's arguments

Weather's rain and snow are drawn by VFX, which asks each pipeline for its `reflection` and binds buffers and textures by the
names in it. This device answered nothing, 2300 times a second, and the particles were drawn with nothing bound. Apple's compiler
service makes the reflection; here it is read from the library itself, where the compiler had already written the same table
for every function (`userspace/b2l_reflection.h`, `tests/test_reflection.py`), and what a function constant leaves out of
the pipeline is taken away (`nir_air.h`: the translator says which arguments remain).

## Round 153 (boot 163): what is written into a picture's two planes

A photograph or a film in YCbCr is two planes in one IOSurface. Read as one RGB texture it goes through a copy of ours, and a shader that
WROTE into that texture (VideoToolbox's scaler does, for Photos) wrote into the copy alone: the surface stayed empty, and empty is
green. It is written back now as the two planes, 8 or 10 bit, video or full range; and what is drawn into a plane by itself makes the
copies of the RGB view anew. Not proven on the phone yet: the photographs that opened green are the test.

## Round 154 (boot 164): a function's constants, all of them

In boot 164 Photos still showed green pictures. The cause is not where rounds 149 and 153 looked: VideoToolbox gives one function
of its scaler 242 or 243 function constants at once, and `constants_of()` (`userspace/b2l-metal.c`) kept the first 96. Constant 105,
`dstNeedsFloatToFixed`, was among those left out. The shader then wrote a colour between 0 and 1 where the surface holds whole
numbers: everything below 1 becomes 0, which is green in YCbCr and black in RGB. The same scaler is behind the films that were green, and
very likely behind wallpapers that stayed black.

All of them are taken now, up to the 65,536 of each kind Metal allows; when there is no memory for them the function is refused, not
made with some. `tests/test_function_constants.py` gives a function more than it had room for.

Read name by name, the scaler's programs use two intrinsics the translator refused: `air.pack.unorm.rgb10a2` and its inverse, a pixel of ten
bits a colour in one word. A scaling with such a picture on either side made no pipeline. They are there now (`rgb10a2_op()`,
`tests/test_air_rgb10a2.py`), with the layout of Apple's own table. Nothing of this has been seen on the phone yet.

## Round 159 (boot 175): Weather's clouds, and what a function says of its constants

The top of Weather's page was covered by grey rectangles. They are its clouds: particles of VFX, each a square with a picture of
a cloud on it, drawn here without the picture.

**Why.** `particle_quad_frag` chooses with function constants whether the particle has a picture (`enable_texture_2d`, `_3d`,
`_2d_array`, `_cube`) and gives white when it has none. VFX makes the function first without constants, asks it for its
`functionConstantsDictionary`, and then gives the one it will use only those of the effect's constants that it finds there. This
driver answered with an empty dictionary: VFX then gives none at all, every choice is "no", and nothing is refused or
logged. Now the dictionary holds an `MTLFunctionConstant` of Metal's own class for each constant the module declares, with its
type, its index and whether it is required (`function_constants_dictionary()`, `b2l_constant_type.h`,
`tests/test_constants_dictionary.py`). The rain and the snow go through the same path.

**What the shader needs then.** The picture is a member of a member: `struct { texture2d<half> storage; } texture [[id(201)]]`
in the argument buffer of the material. The translator kept a struct inside a set as numbers and refused the pointer read from
it. Its members are the set's own now, at the struct's byte and with ids counted from its id (`argbuf_members()`,
`tests/test_air_sets.py`). Over the 119 functions at hand that take argument buffers, the description changes only where such a
struct holds a texture, a buffer or a sampler: VFX's particles, RealityKit's materials, Maps' splats.

**ASTC HDR** (`MTLPixelFormat` 222 to 236) was refused though the Mali reads it: Panfrost gives every block that is not sRGB the
format that takes both kinds. Accepted now, also as texture memory. Which format the clouds' files have is not known here; the
driver says so in the log if it refuses one.

**A wait that begins before the commit.** Weather waits on one thread for a command buffer another has not committed yet; the
wait came back at once. Metal's own looks only at "scheduled" and "completed", so it waits, and so does this one now, for ten
seconds at most and once in a process if nobody ever commits (`tests/test_metal_wait.py`).

Small ones, asked for in boot 175 and answered with nothing: `useResources:count:usage:stages:` and its kin on the render
encoder, `externFunctionNames`, `sharedMemorySize`, `dedicatedMemorySize`.

None of this has been on the phone yet. To see: clouds with a shape in Weather, and no line `render pipeline particle_quad_vert +
particle_quad_frag refused`.

### Round 159: functions linked into a pipeline (the icons)

`scripts/mesa/air` (`air_to_nir.c`, `--link NAME=FILE[:FUNCTION]` of `air2nir`), `b2l_mtl.c` (`function_linked`, API version 15),
`b2l-metal.c` (`with_linked`); `tests/air/linked`, compiled and joined in every build of Mesa (`air-check: linked:`).

`MTLLinkedFunctions` gives a pipeline functions of another library. RenderBox draws iOS's icons with it: `newFunctionWithDescriptor:`
makes `sdfFill_v1` and its kin under one name, `custom_fn` or `custom_blend` (`specializedName`), and they go into the fragment stage's
`privateFunctions`. Its own shader calls that name, which its library declares and nobody defines, or takes the address of it and calls
through that.

- The translator puts the linked function's body where it is called. A call through an address is followed back to the one function whose
  address it is; one that cannot be followed is refused, with its name.
- The linked function's constants are its own: it is made with the values it was asked for with, before it is joined.
- Two pipelines with the same shader and different linked functions are two shaders in the cache on the phone.
- Not here: `functions` and `binaryFunctions` with visible function tables, and `groups`. `newLibraryWithStitchedDescriptor:`, which SwiftUI's own
  shaders of a program want, and CoreImage for every filter it draws with the GPU (`newLibraryWithDescriptor:` with an
  `MTLStitchedLibraryDescriptor`, a graph of functions), came with round 177 (below). Until then: from round 170 on a context nobody gave a device to draws with the processor
  (`scripts/fix-coreimage.py`, `docs/what-remains.md`, "The empty icons"); one made with a device of the program's own still cannot draw.

### Round 160 (boot 176): a local that could hold a pointer and holds numbers

`clampToEdges_v1` of IconRendering keeps a texture and five pairs of numbers in one local, fills the pairs in a loop, and takes the texture
from an argument. A local whose type has a pointer is no memory here but a set of places known while translating, so a store at a computed
place was refused, and with it the small icons of Settings. Such a local is memory now when nobody puts a pointer in or takes one out, it is
handed to nobody, and a computed index reaches it (`local_is_memory()`); every other stays what it was. `tests/air/local_loop.ll`,
`tests/test_air_reader.py`.

### Round 169 (boot 179): and a pointer beside the numbers

Round 167 had iOS draw its icons again, and Photos, Health, Settings, the App Store and Games came out without their glass parts: until then they
had been the ones the processor drew, before the icon service was given the GPU. RenderBox's `displacementMap_v1`, which bends what is
behind the glass, puts each of its two textures into such a local before it fills the numbers in a loop, and samples the arguments: a pointer put
in, so it stayed a slot, and the computed store was refused. The numbers of such a local are memory now and its pointer is kept in a slot beside
it (`beside_cell()`), found by a constant offset as in any other. `tests/air/local_beside.ll`, `tests/test_air_reader.py`.

### Round 163 (boot 177): the commits that answer

`-commitAndWaitUntilSubmitted` and its kin with a deadline give back whether the buffer has been submitted, `-setGPUPriority:` and
`-setBackgroundGPUPriority:` whether the priority was taken; all four gave back nothing. After a no Core Animation gives its scheduled
handlers to a buffer already committed, and those were dropped here. The story is in `docs/what-remains.md`. Found by comparing the type
strings of the library's 365 methods with iOS's own; the rest agree.

### Round 172 (boot 184): apps that draw by themselves, half a planet, functions told apart

- **An installed app that draws with Metal itself showed white.** Its pictures are files the device makes, in `/private/var/tmp`, where the
  fence of round 154 lets no installed app write. It asked again without end, and the phone got hot. They go into the app's own `tmp` when
  that place is refused (`surface_file()` in `scripts/mesa/b2l-drm/b2l_drm.c`, `tests/test_app_surface_file.py`).
- **Programs compiled from their source as the app runs** (Skia in Spotube 6, SceneKit in Measure). Metal's own method has the compiler
  service make them, and wraps them in a class of Metal's, whose functions no pipeline here takes. The `.metallib` is taken out of it and
  opened as any other (`device_new_library_source()`, `tests/test_metal_source.py`). Whether the service answers an installed app, and
  whether the reader knows everything Skia writes, is to be seen on the phone.
- **The planets of the astronomy wallpapers ended after two rows and a half.** Their patches' vertices are a `constant` array of 110,976
  bytes; a constant array is a UBO here, and a UBO ends at 65,536: 14 patches of 289 vertices and 50 more, as the picture showed to the
  quad. A shader whose arrays are longer gets a variant, made when one is bound, that reads them as memory (`wide_get()` in
  `scripts/mesa/b2l-target/b2l_mtl.c`, `tests/test_wide_constants.py`).
- **`-bitCodeHash`** answered 0 and the program that draws the icons read through it, twice. The library's own hash of the function, with
  the constants it was specialised by mixed in (`b2l_function_hash()`, `tests/test_reflection.py`).
- **The wallpapers' previews.** PosterBoard's calls to make a surface purgeable were refused, over a hundred while the previews were to be
  made. The library always gives room for the old state, so it is the state itself that was not taken: as in XNU's own calls the bits
  above the low four say in what order the memory would go. They are taken now, and a state that still is not known is written down.
- **Whose memory.** iOS ends the icons' program at 111 MB and the wallpapers' extension at 226, every few minutes. `patches/0111` says at
  that moment how much of it is the process's own and how much is mapped by drivers.

### Round 174: memory that never went back

Read whole, with nothing of it seen on the phone yet:

- **A shader once read** (its bitcode as a tree, 20 to 40 times its bytes) stayed as long as its library, which for QuartzCore, RenderBox and
  VideoToolbox is as long as the process. What is asked again of it, its stage and its constants, is kept beside; the tree goes when the process
  has been quiet for three seconds.
- **What goes last.** Panfrost's cache of buffers was emptied first and then filled again with what was let go after it. It is emptied last now,
  and letting go of a texture wakes the thread that does it.
- **A command buffer** lets go of its handlers and of what it used when its handlers have been called, as Metal does; one that named its own command
  buffer kept a whole frame for good.
- **A recorded command** is 80 bytes, not 976. A shared buffer is compared once a command buffer. The clock of the passes and OpenGL's self-test have
  given their answers: `b2l_mtl_trace=1`, `B2L_EAGL_SELFTEST=1`.
- **In the kernel**: a process's buffers are a list, not a table of 12,288 looked through at each job; the tiler's heap of the kernel's own
  drawing is 4 MB; a surface is wiped once.

Two trials for later, off: `b2l_tiler_barrier=0` and `b2l_idvs=1` take back what was done at boots 44 and 49 against triangles that got lost, whose
cause was another one (boot 54).

### Round 177: the wait at the first start, and pointers the translator lost

- **The shader that kept `backboardd` 5.9 seconds** (`fixed_frag_lph_cpf`, Core Animation's general variant, translated again after every
  build that changes the translator; QuartzCore's clients wait 5 s for `query_displays`). On a computer 78 % of it was two steps of the Bifrost
  compiler that ask, for every block and every number, who is alive: the allocation of registers (694 ms of 1,242) and the order against
  pressure (74). They keep lists of the numbers a block names now, not tables of all of them (`patch_bi_ra.py`, `patch_bi_order.py`): 90 and
  9 ms, 460 in all, and 220 MB less memory at the peak. The code that comes out is the same to the bit, for 1,642 modules in four variants
  each. `B2L_RA_OLD=1` in a process's environment gives it Mesa's own way back. What is left is the simplification in NIR (130 ms) and the
  translation (120), with nothing in them that stands out.
- **A pointer in a local, written where the translator did not look**: by a function that was handed the local, or on one of two ways. It was
  read as it had been before, without a word. Such a shader is translated a second time with its locals in the shader's memory, where a pointer is
  two numbers, which buffer (or which texture) and how far in it (`air_locals.c`, after HakiOS). What makes it a third time is said there.
- **A pointer that goes on through a loop** of more than one block stayed at its first place: the block its edge comes back from was taken for
  one that never runs. Seen in no shader of iOS so far, only in a test.
- **What a function returns inside a struct in a struct** was read as nothing, and an array was refused. 26 functions of VFX have it: `particle_*_vert`
  gets the particle's matrices that way.
- **A texture, a function or a buffer chosen while the shader runs** (`air_choice.c`): a texture by its number in the table, where Bifrost
  wants one number for the four pixels, so the choice is unrolled (`chosen_textures()`; `mtl M2: a fragment function chooses its texture or image while
  it runs`); for a function or a buffer there is a call for each on a way of its own, four choices deep at most.
- **Six fragment functions of VFX ended the process**: a colour of two or three halves is filled up to four before the compiler sees it
  (`whole_half_color()`). A vertex function with more than 32 values for the fragment's did the same; it is refused. So did a question about a
  depth texture's size, at random: one operand too many was read.
- Added: texels of a cube written by number, a fence of a texture, `simd_prefix_inclusive_sum`, `llvm.maxnum`, `minnum`, `abs` and the saturated
  sums, the layer a fragment is of (0: a pass draws one). A refused function is remembered, so an app that asks at every picture does not
  pay for the translation each time.

`tests/air/*.ll` have a line `; RESULT` now: the words a processor computes from the same module (`tests/test_air_results.py`). The Mesa workflow
runs our translation with its memory (`air2nir --run`, `nir_run.h`) and says `air-check: NAME: RIGHT` or `WRONG`.

**With the compiler's own assertions in** (a debug build on a computer, all the shaders at hand; the phone's build leaves them out, so each of these
was a wrong instruction without a word):

- *Halves and bytes from the wrong place* (`patch_bi_swizzle.py`, `tests/test_small_numbers.py`): one instruction of RenderBox's
  `uber_resolve_fragment`, which joins the paths drawn for widgets and SwiftUI's shapes, had its bits written over by the place of its operand, and
  so did Core Animation's general shader in one variant and VFX's denoisers; and a sum over the threads read a register that was none
  (`compute_apl_fast`).
- *The samples of a multisampled texture* had no answer (`msaa_imr_resolve_kernel`), as the levels had not (`patch_pan_query_levels.py`); *the SIMD groups
  of a threadgroup* were counted from a size the shader does not declare (`simd_groups()`).
- *A kernel with attributes* (`stage_in`: VFX's `skin_*`, `blend_*`, `deformer_*`) read what nothing had written. It is refused.
- *The layer a vertex function chooses* is not written at all: a pass has one.
- Left: eight histogram kernels of Metal Performance Shaders need a register more than an instruction word can name (`bi_pack.c`, "cannot read 3 and
  write 2"). That is in Mesa's scheduler, and was there before.

### Round 177: functions joined by a graph, and what a function says of itself

`newLibraryWithStitchedDescriptor:` (and `newLibraryWithDescriptor:`, its older name, which sends it) is asked with a graph: this function's result is
that one's second argument, and so on. RenderBox makes an app's own SwiftUI effects so (`.colorEffect`, `.layerEffect`; its library has 22 small
functions, `RB::stitch::*`, for the pieces between), and CoreImage every filter it draws with the GPU. Metal's front end joins the functions
into one module without knowing the GPU, as it compiles a source (round 172), but it wants functions of its own classes:

1. each function of the descriptor is asked of a library of Metal's own over the same bytes, made once for each library of ours, with the same
   constants and the same name;
2. the base class's own method joins them, in Apple's compiler service; archives of compiled functions are left out, for ours hold none of it;
3. what comes out is a `.metallib`, opened as one from a source is.

`mtl M2: a library of 9 functions joined by 1 graphs: compiled in 35 ms, 9120 bytes, 1 functions` is a good one (the first 16 of a process); the same
line with a reason at its end is a refusal. **To leave it out: `b2l_stitch=0` among the boot arguments**; the caller is told so then, as before this
round it was told by the base class. Seen to work only against stand-ins on a computer: nothing here has Apple's compiler service.

**Every filter of Core Image that samples was refused until round 180** (boot 198, Maps: `compute pipeline ci_gaussianBlur7 refused: ... argument 0 is
not a texture`), in build 166 as in 167. In the joined kernel one function (`_ci_sampler_builder`) puts the texture, its sampler, a pointer to its matrix
and the place into a struct, and hands it to the filter's. A struct that a function returned had its numbers and nothing else: the pointers
were lost without a word, and one to numbers then read as undefined (`distanceColored`, its matrix). They come back now as a pointer returned by
itself does since round 179 (`return_place()`): into what it points is known while translating, how far into it is a number. One that by two ways
points into two places is refused where it is used (`AIR_PTR_LOST`). Joined on a computer as Metal does it, all 411 functions of Core Image's
stitchable libraries that take such a struct pass (4 of them did), with the same code as when they are handed the texture directly.
`tests/air/sampler_struct.ll`, `tests/air/returned_places.ll`.

Before it joins them, RenderBox asks each function what it takes, and CoreImage stops the program when a kernel's functions do not answer.
`-returnType` and `-arguments` come from the module's own metadata now (`air.stitching_info`, `air_signature.c`; `b2l_mtl.h` version 16) as objects
of Metal's classes, made as Metal makes them of its compiler's answer. All or nothing: an argument that cannot be described leaves both empty and
says so (`mtl M2: function NAME for others to call: ...`). Read on a computer for all 22 of RenderBox and the seven of the icons (`glassHighlight` ...).

`-reflectionWithOptions:` answers with the library's table of what the function binds, read by Metal as a pipeline's is (round 152), without
what its constants leave out. `-vertexAttributes` and `-stageInputAttributes` (SceneKit) were always empty; the library has them too, with
their names, places and types. A constant that leaves an attribute out does not take it from that list.

The list of protocols our classes declare had 96 places, and 48 are in use in every process. A protocol past the last would have been declared and not
listed, and a method of it that is not made would have ended the process instead of answering zero. It grows now. The other list, of the methods
said to be missing, says nothing more when it is full: before, it would have said everything each time.

### Round 179: Maps' cities in 3D (Flyover)

What of VectorKit's 340 functions was refused, and which of it a map on this phone asks for (read on a computer: every function through the
whole Metal layer and Panfrost's compiler; VectorKit's own choices read in its code):

| What is drawn | Functions | Before this round | Asked for here |
| --- | --- | --- | --- |
| the ordinary map, 3D buildings and landmarks, the globe with its stars and air, roads and routes over Flyover | all | translated | yes |
| the photographed cities of Flyover, mesh after mesh | `Flyover::flyover_bindless_vertex`, `_fragment` | **refused** | **always** |
| the cities made of splats ("Flyover V2") | `Flyover::splat_*`, `clear_tile`, `*_resolve_*`, and eight of the map with `useFV2BlendLayer` | refused: imageblocks, tile functions | never: only for a device of family Apple6 |
| `DaVinci::resetLM` | the same | refused | never seen asked |

VectorKit takes the bindless way for the meshes without asking the device anything, so there was no answer of ours that would have given it an
older one: no 3D city could be drawn at all. The splats it does ask about (`supportsFamily:` Apple6, besides the map's own data), and we say no,
which is true: that family means imageblocks and tile functions, and the Mali's tile memory can be reached by a fragment function for its own pixel
only. So nothing of theirs is missing on this phone; the map takes the meshes instead.

**How the meshes are drawn.** One set holds four arrays of 16,384: places, normals and texture places of the vertices as buffers, and the textures. A
draw has an instance, the program keeps a struct for each (`meshConstants[iid].meshID`), and the functions take `argBuffer.textures[...]` by it. Here
a set holds no GPU address (round 143), and Bifrost has no table that long. But the only thing unknown in that index is the instance, which the draw
says: `air_pick.c` follows the shader's own arithmetic from the descriptor back to it, and refuses every other shape, as before; before the draw
`b2l_arg_pick()` reads the same number in the program's memory and binds that one buffer or texture (`b2l_argbuf.h`). A draw of more instances is made
one instance after the other (`exec_draws()`). The fragment function knows its instance from a flat input: the pipeline is refused unless the vertex
function writes its `[[instance_id]]` there and nothing else. A number outside the array, or an empty place, is a texture that reads zeros, never
another mesh's.

`mtl M2: pipeline Flyover::flyover_bindless_vertex binds: ...; 6 through argument buffers (3 by the instance)` says one was made, and `mtl: NAME: a draw
of 8 instances that choose their own buffers and textures: one after the other` (the first four of a process) that one was split. **To leave it
out: `b2l_bindless=0` among the boot arguments**; the pipelines are refused then as before, with that in the reason.

`tests/test_bindless.py` computes 20,000 made-up offsets both ways; `tests/air/bindless.ll` is such a shader of ours, run by the Mesa workflow. Apple's own
pair was drawn on a computer with a driver that only writes down what is bound: each of nine draws had its mesh's three buffers and its texture. It has not
been seen on the phone: whether the city's data arrives is another question. (Boot 198: a city of photographs was drawn. The ordinary map of the same place stayed an
empty grid, which was not Metal: the kernel had [no more tokens](sandbox-policy.md#extensions-round-180) for geod to hand over the city's file.)

### Round 179: every library of iOS through the translator

The 264 shader libraries of iOS 27.2.1 went through the translator and Panfrost's compiler on a PC. Of 12 440 functions 1 971 did not pass; 230
of those do now, and no function that passed is refused. The Celosia wallpaper's 52 come on top: its library could not be opened. None of this
has run on the phone yet.

- **Tables of constants** (`b2l_const_table.h`): every read looked through all the tables of its module. `Vitra::fragment_s` has 31, and register
  allocation did not end in 100 s; it compiles in 70 ms. A read looks in its own table (BASE and RANGE), at the steps its place is made of.
- **Resources that are variables of the program** (`plan_global_binding()`): `!air.global_bindings`, the textures of Ajisai and Jurin.
- **More than 32 values between two stages** (`air_varying_place()`, `share_varyings()`): tori has 40 to 54. They share slots, given again at the
  pipeline, where both stages are known. A function with 32 or fewer keeps its slots. Log: `mtl M2: 40 outputs and ... share 12 slots`.
- **An image at a level the shader chooses** (`air_level_units()`): an image unit is one level, so such an image takes 13 units more, its levels,
  and a level the texture has not is an empty unit. Panfrost's own turns for differing image numbers crash its compiler, so `chosen_textures()`
  takes those too.
- **read() of a line of texels or of a multisampled texture** has no offset among its arguments. The level, or the sample, was taken for one and the
  next word for the level: those reads were wrong, though they compiled.
- **Several threadgroup buffers** (`threadgroup_places`): their lengths come with the dispatch, so the shader reads where each begins in a constant
  buffer of the runtime's own, at a number the shader leaves free.
- **A function of the module that returns a pointer** (`return_pointer()`), CoreRE's vertex functions; two buffers compared by their addresses; quads,
  reductions, the bits of a word, RGB9E5 and RG11B10 (`air_intrinsics.c`).
- **Four shaders ended the process** in the compiler. Three leave by a jump it has no code for (`nir_lower_returns`), one has vectors of ten numbers
  and is refused.

Still refused: tile shaders, ray tracing, mesh, tessellation, tables of visible functions, tensors, most of MPSNDArray, kernels with `stage_in`, rasterization
rate maps, a sampled cube read by texel, `calculate_clamped_lod`, `simd_shuffle_and_fill`, `primitive_id`.

The translations kept on disk are made again once (`AIR_DISK_VERSION` 3). `tests/air/*.ll`, `tests/test_varying_places.py`,
`tests/test_threadgroup_places.py`, `tests/test_const_table.py`, `tests/test_native_metallib.py`.

### Round 179: a web page's samplers, and whose memory a texture is

Two messages the logs up to boot 196 show asked of our classes and not made, both by WebKit's GPU process, never by Maps:

- `-setFragmentSamplerState:lodMinClamp:lodMaxClamp:atIndex:` (and its kin for a vertex function, for a kernel and for several at once). ANGLE, which
  draws WebGL, sends every texture's sampler this way and no other. It was answered with nothing, so a page's textures were read with the
  default sampler whatever filter and edge the page had set. Mali's sampler holds the levels itself: one is made for each pair of them, the last
  four are kept with the sampler they came from (`sampler_clamped()`, `tests/test_sampler_levels.py`).
- `-setOwnerWithIdentity:`, by which the memory of a page's textures is charged to the page's process. Our kernel's objects stay with the process that
  made them, so it is refused (`KERN_NOT_SUPPORTED`): zero, the answer until now, means done. ANGLE logs the refusal (`setOwnerWithIdentity failed with`)
  and goes on, WebGPU does not look at it. What a page holds in the GPU is counted against WebKit's GPU process, as before.

`-bitCodeHash` is there since round 172.

## Round 179: draws and dispatches whose numbers are in a buffer

`drawPrimitives:indirectBuffer:…`, `drawIndexedPrimitives:…indirectBuffer:…` and `dispatchThreadgroupsWithIndirectBuffer:…` were not
there: nothing was drawn, and no log has anybody asking. `cmdbuf_indirect` (version 18) says that how much the next command draws is in a
buffer; `exec_indirect` reads it just before, once the GPU is done if a shader may have written it. Panfrost would read such numbers on the
processor too on this GPU, and the layer goes through a draw's indices and instances by itself anyway.

With it a fault beside it: the lowest and highest index of a draw were read from an index buffer that a kernel was still writing. A
buffer a shader wrote is known now, and waited for only when it is the one. `tests/test_indirect.py`.

## Round 179: all of Metal held against what is here

Until now what was missing came to light when an app asked and the log said so. On 1 January 2027 it was looked for: every method
of Metal's protocols in iOS 27.2.1 against our classes, every place in iOS's own code that sends one of those we lack, and every function of
the 269 shader libraries on the system volume through the translator and Panfrost's compiler (10,469 of 12,440 pass).

Filled, because something in iOS sends them here (`tests/test_metal_gaps.py`, which also holds the type string of each of our 448 methods
against its name and its function):

- **Compute pipelines with a handler**, by descriptor or with options. `_MTLDevice` hands them to Apple's compiler, which is nil here, so the
  handler was never called and who waited for it waited for ever: ComputeGraph, RealityKit's deformer, VFX.
- **`newBufferWithIOSurface:`** and **`newBufferWithDescriptor:`**: 25 of iOS's parts, nearly all of them pictures on their way through Core ML, MPSGraph or the
  camera's steps. The contents are the surface's memory; the GPU has a copy, as of any memory of the caller's. Textures over the same surface write it
  too, so between two encoders of a command buffer with such a buffer the GPU finishes, what it wrote in the copy goes to the surface, and the copy takes the
  surface (`surface_buffers_meet`, version 19's `buffer_on_surface`). That wait is the price of not sharing the memory; no other command buffer pays it.
- **Copies** of several slices and levels, of whole textures with more than one (the levels both have), and the two with `options:`. The depth alone or the
  stencil alone of a texture that has both is refused, in the command buffer's error.
- **Store actions said at the end** (`setColorStoreAction:atIndex:` and its kin): accepted, and nothing is left to do, as a pass begun with an unknown
  action keeps and resolves what it can.
- `newTextureWithDescriptor:iosurface:plane:slice:`, which the base class answers with an exception that ends the program; `buffer`, `bufferOffset` and
  `bufferBytesPerRow` of a texture on a buffer; `allocatedSize` of a heap.

Not there, and not offered, as the device says it is of an early family: tile functions and imageblocks, tessellation, mesh and object functions, ray
tracing, tables of functions, indirect command buffers, Metal 4, tensors, sparse textures, counters, dynamic libraries, rasterization rate maps, kernels
with `stage_in`, parallel render encoders.
