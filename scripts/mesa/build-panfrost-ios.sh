#!/usr/bin/env bash
# S10 port: first step towards GPU composition through Core Animation's OpenGL
# ES renderer (CA::OGL::GLESContext, which iOS 26 still tries after Metal).
# Cross-compiles Mesa's Panfrost (Mali-G76 is Bifrost v7) for iOS arm64e with
# the same pointer-authentication choices as userspace/b2l-gpu.c, so that the
# errors of each step show what the port needs. The product is
# libb2l-mesa.dylib (scripts/mesa/b2l-target): Panfrost, the GL state tracker
# and our frontend over the B2LMali libdrm (scripts/mesa/b2l-drm), with the
# EAGL layer Core Animation's GLESContext uses (b2l-target/b2l_eagl.c).
#
# Usage: build-panfrost-ios.sh MESA_SOURCE_DIR BUILD_DIR
#
# With B2L_PASS_CHECK=1 (round 138) nothing is made for the phone: the same Mesa,
# with the same patches, is built for this machine as far as b2l-pass-check
# needs, and b2l_mtl.c's scratch passes run in it (b2l-target/b2l_pass_check.c).
set -euo pipefail
src=$(cd "$1" && pwd)
build=$2
repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
sdk=$(xcrun --sdk iphoneos --show-sdk-path)
cc=$(xcrun --sdk iphoneos -f clang)
cxx=$(xcrun --sdk iphoneos -f clang++)
ar=$(xcrun --sdk iphoneos -f ar)
strip=$(xcrun --sdk iphoneos -f strip)
mkdir -p "$build"
cross="$build/ios-arm64e.txt"
# -mstrict-align: B2LMali maps buffer objects as device memory on the CPU side,
# where every access must be aligned to its size. Boot 48 died on a 64-bit
# store at a 4-byte boundary in panfrost_update_shader_state (two 32-bit
# descriptor words merged by the compiler); the flag keeps every access the
# compiler emits naturally aligned. memcpy/memset come from b2l_memset.c.
# Boot 55: st_draw_quad's `stp s11, s9` (two aligned 32-bit stores merged
# into one pair) wrote across a page boundary of an upload buffer and took
# an alignment fault; the load/store pair pass is off, so every access to
# such memory stays one aligned access that cannot cross a page.
# Boot 97: both flags are gone. Every buffer-object page now lies in the DRAM
# span (B2LMali's "pages outside the DRAM span ... 0 of 123868"), and XNU maps
# a write-combined page there as Normal non-cacheable memory, where unaligned
# and paired accesses are legal; the device-memory mappings boots 48 and 55
# tripped over are no longer made. Inlined struct copies and descriptor
# packing compiled byte by byte and one store at a time cost every draw.
# b2l_memset.c stays for now: a fault would name a remaining device mapping.
# -D_DARWIN_C_SOURCE (2026-11-16, Xcode 27.1): its SDK has <endian.h>, so Mesa's
# u_endian.h tests BYTE_ORDER, which Darwin's headers hide where a file defines
# _POSIX_C_SOURCE (flex's lexers do): program_lex.yy.c stopped the build with
# "UTIL_ARCH_LITTLE_ENDIAN and/or UTIL_ARCH_BIG_ENDIAN were unset".
flags="'-target', 'arm64e-apple-ios26.0', '-isysroot', '$sdk', '-fno-ptrauth-returns', '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics', '-D_DARWIN_C_SOURCE', '-I$repo/scripts/mesa/include'"
cat > "$cross" <<EOF
[binaries]
c = '$cc'
cpp = '$cxx'
objc = '$cc'
ar = '$ar'
strip = '$strip'
pkg-config = 'false'

[host_machine]
system = 'darwin'
subsystem = 'ios'
kernel = 'xnu'
cpu_family = 'aarch64'
cpu = 'arm64'
endian = 'little'

[built-in options]
c_args = [$flags]
cpp_args = [$flags]
objc_args = [$flags]
c_link_args = ['-target', 'arm64e-apple-ios26.0', '-isysroot', '$sdk']
cpp_link_args = ['-target', 'arm64e-apple-ios26.0', '-isysroot', '$sdk']
EOF
# Only Panfrost and the OpenGL ES state tracker; everything that needs a
# window system, LLVM, X11, Wayland or Linux-only libraries stays off. Options
# differ between Mesa releases (25.3 has no gallium-vdpau): only those this
# release declares are passed.
options_file="$src/meson.options"; [[ -f "$options_file" ]] || options_file="$src/meson_options.txt"
args=()
for kv in platforms= egl=disabled glx=disabled gbm=disabled gallium-drivers=panfrost vulkan-drivers= \
    opengl=true gles1=disabled gles2=enabled llvm=disabled shared-llvm=disabled valgrind=disabled \
    libunwind=disabled lmsensors=disabled zstd=disabled xmlconfig=disabled expat=disabled \
    build-tests=false tools= gallium-va=disabled gallium-vdpau=disabled gallium-mediafoundation=disabled \
    gallium-rusticl=false android-libbacktrace=disabled shader-cache=enabled; do
  name=${kv%%=*}
  if grep -q "option('$name'\|option(\"$name\"\|^  '$name'" "$options_file"; then args+=("-D$kv"); else echo "skipping -D$kv (not in this release)"; fi
done
# The libdrm calls Panfrost makes: what the B2LMali-backed libdrm must provide.
grep -rhoE '\bdrm[A-Z][A-Za-z0-9]+\(' "$src/src/panfrost" "$src/src/gallium/drivers/panfrost" \
  "$src/src/gallium/winsys/panfrost" 2>/dev/null | sort | uniq -c | sort -rn > "$build/libdrm-calls.txt" || true
grep -rhoE 'DRM_IOCTL_[A-Z0-9_]+' "$src/src/panfrost" "$src/src/gallium/drivers/panfrost" \
  "$src/src/gallium/winsys/panfrost" 2>/dev/null | sort | uniq -c | sort -rn > "$build/drm-ioctls.txt" || true
echo '--- libdrm calls'; cat "$build/libdrm-calls.txt"; echo '--- DRM ioctls'; cat "$build/drm-ioctls.txt"
# Buffer objects are mapped by the B2LMali libdrm, not by mmap on a DRM fd:
# os_mmap/os_munmap (src/util/os_mman.h) go to b2l_drm_mmap/b2l_drm_munmap,
# which fall back to mmap/munmap for any other descriptor.
python3 "$repo/scripts/mesa/b2l-drm/patch_os_mman.py" "$src/src/util/os_mman.h"
# No IDVS on this GPU (B2L_IDVS=1 brings it back): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_shader_idvs.py" "$src/src/gallium/drivers/panfrost/pan_shader.c"
# Uniform buffer 0 is copied into the draw for OpenGL only (boot 127: widgets and Maps black): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_push_ubo.py" "$src/src/gallium/drivers/panfrost/pan_shader.c"
# A shader's samplers are counted apart from its textures (boot 129: the widgets'
# shader uses 16 samplers on 4 textures, and every job of theirs failed): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_sampler_count.py" "$src/src/panfrost/lib/pan_shader.c"
# Tiler jobs wait for every earlier job (B2L_NO_TILER_BARRIER=1 undoes it): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_jm_barrier.py" "$src/src/gallium/drivers/panfrost/pan_jm.c"
# A pass's geometry may be drawn beside the pixels of the pass before it (round 170): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_beside.py" \
  "$src/src/gallium/drivers/panfrost/pan_jm.c" "$src/src/gallium/drivers/panfrost/pan_job.h"
# A refused IOSurface import returns NULL instead of crashing (boot 58): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_bo_import.py" "$src/src/gallium/drivers/panfrost/pan_bo.c"
# A refused staging texture fails the map instead of crashing (boot 91): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_resource_staging.py" \
  "$src/src/gallium/drivers/panfrost/pan_resource.c"
# A texture drawn anew while the panel's open pass still reads it gets memory of its own again (round 179): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_fresh.py" \
  "$src/src/gallium/drivers/panfrost/pan_resource.c"
# The number of mip levels, which iOS 27's variable blur asks for: see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_query_levels.py" \
  "$src/src/gallium/drivers/panfrost/pan_nir_lower_sysvals.c" "$src/src/gallium/drivers/panfrost/pan_cmdstream.c"
# A compute dispatch's workgroup memory is not sized by its whole grid (boot 124:
# 1472 MiB in one object): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_wls.py" \
  "$src/src/gallium/drivers/panfrost/pan_cmdstream.c" "$src/src/gallium/drivers/panfrost/pan_job.c"
# The disk cache's entries are deflated fast, not small (boot 124: 17% of
# backboardd's time while the first screens are compiled): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_util_compress.py" "$src/src/util/compress.c"
# A process that stopped drawing gives back the objects it freed (boot 126: the
# GPU's memory full of them with eight apps open): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_trim.py" "$src/src/gallium/drivers/panfrost/pan_screen.c"
# An operation the compiler does not know is said and reads as 0 (boot 153: the
# Pride wallpaper's extension ended in the compiler): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_bi_unhandled.py" "$src/src/panfrost/compiler/bifrost_compile.c"
# Metal's discard_fragment did nothing (boot 154): see the script.
python3 "$repo/scripts/mesa/b2l-drm/patch_bi_demote.py" "$src/src/panfrost/compiler/bifrost_compile.c"
python3 "$repo/scripts/mesa/b2l-drm/patch_bi_swizzle.py" "$src/src/panfrost/compiler/bi_lower_swizzle.c" \
  "$src/src/panfrost/compiler/bi_opt_copy_prop.c"
# A large shader's registers in a fraction of the time, the same ones (boot 156: 37 s for Core Animation's generic
# shader), and which part of the compiler takes the time: see the scripts.
python3 "$repo/scripts/mesa/b2l-drm/patch_bi_ra.py" "$src/src/panfrost/compiler/bi_ra.c"
python3 "$repo/scripts/mesa/b2l-drm/patch_bi_order.py" "$src/src/panfrost/compiler/bi_pressure_schedule.c"
python3 "$repo/scripts/mesa/b2l-drm/patch_bi_steps.py" "$src/src/panfrost/compiler/bifrost_compile.c"
# M4 (boot 83): Panfrost's disk shader cache (shader-cache=enabled above), the
# driver named by a SHA-1 instead of an ELF build-id: see the script. Round 144:
# of what decides how a NIR is compiled, the Mesa release, its options and our
# patches to it; what our own layer makes of a Metal shader before that is in
# the names it gives (layer_id, b2l_mtl.c), so that a build that changes only the
# layer finds the shaders the phone has already compiled.
sum_of() { while IFS= read -r f; do shasum -a 1 "$f"; done | shasum -a 1 | cut -c1-40; }
# (round 176: of what decides the translation, not of every line under scripts/mesa: layer_id.py)
layer_id=$(python3 "$repo/scripts/mesa/layer_id.py" "$repo")
[[ ${#layer_id} == 40 ]] || { echo "no name for the layer: $layer_id"; exit 1; }
# patch_bi_unhandled.py is left out: it changes nothing for a NIR the compiler has all the code for, and the others
# (a load_constant) no longer reach it, so what the phone has compiled stays good. So are patch_bi_ra.py and
# patch_bi_order.py, whose code is Mesa's to the bit (b2l-pass-check registers, below, stops the build if it is not),
# patch_bi_steps.py, a clock, and patch_pan_beside.py and patch_pan_fresh.py, which are about how chains are handed over.
patches_id=$(cd "$repo" && find scripts/mesa/b2l-drm -type f -name 'patch_*.py' ! -name patch_bi_unhandled.py \
  ! -name patch_bi_ra.py ! -name patch_bi_order.py ! -name patch_bi_steps.py ! -name patch_pan_fresh.py \
  ! -name patch_pan_beside.py | LC_ALL=C sort | sum_of)
cache_id=$(printf '%s\n' "$(basename "$src")" "${args[@]}" "$patches_id" | shasum -a 1 | cut -c1-40)
echo "disk shader cache id: $cache_id, layer $layer_id" | tee "$build/cache-id.txt"
python3 "$repo/scripts/mesa/b2l-drm/patch_pan_disk_cache.py" "$src/src/gallium/drivers/panfrost/pan_disk_cache.c" \
  "$cache_id"
# The AIR (Metal shader) frontend, HakiOS's (scripts/mesa/air, MIT): it lives
# in src/compiler/air and one subdir() after spirv's reaches it, as HakiOS's
# tools/mesa/air-frontend.patch does (docs/metal-on-panfrost.md).
rm -rf "$src/src/compiler/air"
cp -R "$repo/scripts/mesa/air" "$src/src/compiler/air"
python3 - "$src/src/compiler/meson.build" <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
if "subdir('air')" not in s:
    if "\nsubdir('spirv')\n" not in s:
        raise SystemExit("src/compiler/meson.build: no subdir('spirv') line to put subdir('air') after")
    s = s.replace("\nsubdir('spirv')\n", "\nsubdir('spirv')\n\nsubdir('air')\n", 1)
    open(p, 'w').write(s)
PY
# Our target, built by Mesa's own meson like the OSMesa one.
target="$src/src/gallium/targets/b2l"
mkdir -p "$target"
cp "$repo/scripts/mesa/b2l-target/meson.build" "$repo/scripts/mesa/b2l-target/b2l_mesa.c" \
  "$repo/scripts/mesa/b2l-target/b2l_eagl.c" "$repo/scripts/mesa/b2l-target/b2l_memset.c" \
  "$repo/scripts/mesa/b2l-target/b2l_mtl_sweep.c" "$repo/scripts/mesa/b2l-target/b2l_mtl.c" \
  "$repo/scripts/mesa/b2l-target/b2l_mtl.h" "$repo/scripts/mesa/b2l-target/b2l_ycc.h" \
  "$repo/scripts/mesa/b2l-target/b2l_ycc_nir.h" \
  "$repo/scripts/mesa/b2l-target/b2l_pass_clock.h" \
  "$repo/scripts/mesa/b2l-target/b2l_written.h" "$repo/scripts/mesa/b2l-target/b2l_turn.h" "$repo/scripts/mesa/b2l-target/b2l_same.h" \
  "$repo/scripts/mesa/b2l-target/b2l_surface_at.h" \
  "$repo/scripts/mesa/b2l-target/b2l_const_table.h" \
  "$repo/scripts/mesa/b2l-target/b2l_argbuf.h" \
  "$repo/scripts/mesa/b2l-target/b2l_pass_check.c" \
  "$repo/scripts/mesa/b2l-drm/b2l_drm.c" "$repo/scripts/mesa/b2l-drm/b2l_drm.h" \
  "$repo/xnu-overlay/iokit/Kernel/arm/b2l_mali_uapi.h" "$target/"
printf '#define B2L_LAYER_ID "%s"\n' "$layer_id" > "$target/b2l_layer_id.h"
python3 "$repo/scripts/mesa/b2l-target/take_passes.py" "$repo/scripts/mesa/b2l-target/b2l_mtl.c" "$target/b2l_passes.inc"
# The EAGL layer's GLI dispatch table, from the build machine's macOS SDK
# (Apple's header is read here, never copied into the repository or the
# artifacts); the script stops if the layout is not the one 23G90 uses.
gli_rel=System/Library/Frameworks/OpenGL.framework/Headers/gliDispatch.h
gli_header="$(xcrun --sdk macosx --show-sdk-path)/$gli_rel"
if [[ ! -f "$gli_header" ]]; then
  for sdk_dir in /Applications/Xcode*.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX*.sdk \
      /Library/Developer/CommandLineTools/SDKs/MacOSX*.sdk; do
    if [[ -f "$sdk_dir/$gli_rel" ]]; then gli_header="$sdk_dir/$gli_rel"; break; fi
  done
fi
echo "gli: $gli_header" | tee "$build/gli.log"
python3 "$repo/scripts/mesa/b2l-target/gen-gli-dispatch.py" "$gli_header" "$target/b2l_gli_table.h" \
  2>&1 | tee -a "$build/gli.log"
grep -q "targets/b2l" "$src/src/gallium/meson.build" || printf "\nsubdir('targets/b2l')\n" >> "$src/src/gallium/meson.build"
if [[ "${B2L_PASS_CHECK:-}" == 1 ]]; then
  # debugoptimized: Mesa's assertions and the NIR validator are in.
  cat > "$build/host.txt" <<EOF
[binaries]
pkg-config = 'false'

[built-in options]
c_args = ['-D_DARWIN_C_SOURCE', '-I$repo/scripts/mesa/include']
cpp_args = ['-D_DARWIN_C_SOURCE', '-I$repo/scripts/mesa/include']
EOF
  meson setup "$build/host" "$src" --native-file "$build/host.txt" --buildtype=debugoptimized \
    --default-library=static "${args[@]}" 2>&1 | tee "$build/configure.log"
  check=src/gallium/targets/b2l/b2l-pass-check
  ninja -C "$build/host" "$check" 2>&1 | tee "$build/build.log" | tail -5
  # It must see what boot 141 saw before it is believed.
  if ("$build/host/$check" no-types) > "$build/no-types.log" 2>&1; then
    echo "pass-check: without Mesa's table of types it did not crash: it proves nothing" >&2
    exit 1
  fi
  echo "pass-check: without Mesa's table of types it crashes, as boot 141 did"
  "$build/host/$check" 2>&1 | tee "$build/pass-check.log" | tail -200
  # patch_bi_ra.py, patch_bi_order.py: both ways, after every round and then the code; with the whole register file, and with a small one.
  for small in "" spill; do
    BIFROST_MESA_DEBUG=$small "$build/host/$check" registers 2>&1 | tee -a "$build/pass-check.log"
  done
  NIR_DEBUG=novalidate "$build/host/$check" registers-large 2>&1 | tee -a "$build/pass-check.log"
  # Round 146: small shaders of our own through the AIR frontend, run by NIR's constant folding (air2nir --eval).
  # Said and not judged: this clang's bitcode is not the Metal compiler's, and the reader was made for that one.
  air=src/compiler/air/air2nir
  if ninja -C "$build/host" "$air" > "$build/air-build.log" 2>&1; then
    for ll in "$repo"/tests/air/*.ll; do
      name=$(basename "$ll" .ll)
      echo "air-check: $name: $(grep '^; EXPECTS' "$ll")"
      xcrun clang -x ir -c -emit-llvm -Wno-everything -target arm64-apple-macos13 "$ll" -o "$build/$name.bc" &&
        "$build/host/$air" --eval "$build/$name.bc" 2>&1 | head -40 || echo "air-check: $name: NOT DONE"
      # Round 177: run with its memory (nir_run.h), against what a processor computes from the same module (tests/test_air_results.py).
      want=$(sed -n 's/^; \(RESULT .*\)/\1/p' "$ll")
      if [[ -n "$want" ]]; then
        got=$("$build/host/$air" --run "$build/$name.bc" 2>&1 | tail -1)
        if [[ "$got" == "$want" ]]; then echo "air-check: $name: RIGHT"; else echo "air-check: $name: WRONG: $got"; fi
      fi
    done
    # Round 159: a function that the pipeline links to a shader (tests/air/linked).
    echo "air-check: linked: $(grep '^; EXPECTS' "$repo/tests/air/linked/calls.ll")"
    { for name in calls effect; do
        xcrun clang -x ir -c -emit-llvm -Wno-everything -target arm64-apple-macos13 "$repo/tests/air/linked/$name.ll" \
          -o "$build/linked-$name.bc"
      done
      "$build/host/$air" --link "effect=$build/linked-effect.bc" --eval "$build/linked-calls.bc"; } 2>&1 | head -40 ||
      echo "air-check: linked: NOT DONE"
  else
    echo "air-check: air2nir was not built"; tail -20 "$build/air-build.log"
  fi
  exit 0
fi
meson setup "$build/out" "$src" --cross-file "$cross" --buildtype=release \
  --default-library=static "${args[@]}" 2>&1 | tee "$build/configure.log"
ninja -C "$build/out" -k 0 2>&1 | tee "$build/build.log" || true
# The library, stripped of local symbols and ad-hoc signed like b2l-gpu.dylib.
lib="$build/out/src/gallium/targets/b2l/libb2l-mesa.dylib"
mkdir -p "$build/b2l-mesa"
if [[ -f "$lib" ]]; then
  cp "$lib" "$build/b2l-mesa/libb2l-mesa.dylib"
  "$strip" -x "$build/b2l-mesa/libb2l-mesa.dylib"
  codesign --force --sign - "$build/b2l-mesa/libb2l-mesa.dylib"
  { ls -l "$lib" "$build/b2l-mesa/libb2l-mesa.dylib"; xcrun --sdk iphoneos nm -gU "$build/b2l-mesa/libb2l-mesa.dylib" | grep -c ' T ' ;
    xcrun --sdk iphoneos nm -gU "$build/b2l-mesa/libb2l-mesa.dylib" | grep ' _b2l_'; xcrun --sdk iphoneos otool -L "$build/b2l-mesa/libb2l-mesa.dylib";
    gzip -9 -c "$build/b2l-mesa/libb2l-mesa.dylib" | wc -c; shasum -a 256 "$build/b2l-mesa/libb2l-mesa.dylib"; } 2>&1 | tee "$build/b2l-mesa.log"
  # For reading crash backtraces from the phone: the same library before
  # strip, and its full symbol map (with local symbols), sorted by address.
  mkdir -p "$build/b2l-mesa-symbols"
  cp "$lib" "$build/b2l-mesa-symbols/libb2l-mesa-unstripped.dylib"
  xcrun --sdk iphoneos nm -n "$lib" > "$build/b2l-mesa-symbols/libb2l-mesa.nm.txt" || true
  shasum -a 256 "$lib" "$build/b2l-mesa/libb2l-mesa.dylib" > "$build/b2l-mesa-symbols/SHA256SUMS"
else
  echo "b2l-mesa: not built" | tee "$build/b2l-mesa.log"
  mesa_missing=1
fi
# The B2LMali libdrm alone, against this release's DRM uapi headers, with -Werror.
drm_out="$build/b2l-drm"
mkdir -p "$drm_out"
if "$cc" -target arm64e-apple-ios26.0 -isysroot "$sdk" -fno-ptrauth-returns -fno-ptrauth-calls \
    -fno-ptrauth-intrinsics -std=gnu11 -O2 -Wall -Wextra -Werror -I"$repo/scripts/mesa/include" \
    -I"$repo/scripts/mesa/b2l-drm" -I"$src/include" -I"$repo/xnu-overlay/iokit/Kernel/arm" \
    -c "$repo/scripts/mesa/b2l-drm/b2l_drm.c" -o "$drm_out/b2l_drm.o" 2>&1 | tee "$build/b2l-drm.log"; then
  "$ar" rcs "$drm_out/libb2l-drm.a" "$drm_out/b2l_drm.o"
  echo "b2l-drm: built $drm_out/libb2l-drm.a" | tee -a "$build/b2l-drm.log"
else
  echo "b2l-drm: FAILED" | tee -a "$build/b2l-drm.log"
fi
# A run without the library must fail: the kernel build would otherwise embed
# the last good one without saying so (2026-11-16). The logs upload anyway.
if [[ -n "${mesa_missing:-}" ]]; then
  echo "b2l-mesa: build failed, see build.log" >&2
  exit 1
fi
