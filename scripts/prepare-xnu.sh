#!/usr/bin/env bash
# Apply the board patch only to the pinned upstream revision. Never reset a checkout.
set -euo pipefail
repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
case "${B2L_BOOT_PROFILE:-diagnostic}" in
  diagnostic) storage_read_only=1 ;;
  userspace) storage_read_only=0 ;;
  *) echo 'B2L_BOOT_PROFILE must be diagnostic or userspace' >&2; exit 1 ;;
esac
xnu_path="${1:-${XNU_PATH:-$repo_root/xnu}}"
expected=ac9718fb1af618d5ce8678d0dc6e8a58f252216f
[[ "$(git -C "$xnu_path" rev-parse HEAD)" == "$expected" ]] || {
  echo "XNU must be at $expected" >&2; exit 1;
}
python3 "$repo_root/scripts/apply-board-patches.py" "$xnu_path" \
  "$repo_root/patches/0001-b2l-machine-and-local-dependencies.patch" \
  "$repo_root/patches/0002-b2l-builtin-hfs-root.patch" \
  "$repo_root/patches/0003-b2l-hfs-md5.patch" \
  "$repo_root/patches/0004-b2l-unavailable-amfi-entitlements.patch" \
  "$repo_root/patches/0005-b2l-userdata-root.patch" \
  "$repo_root/patches/0006-b2l-arm64e-compat.patch" \
  "$repo_root/patches/0007-b2l-disable-signature-enforcement.patch" \
  "$repo_root/patches/0008-b2l-userspace-progress-trace.patch" \
  "$repo_root/patches/0009-b2l-first-compat-trap-stages.patch" \
  "$repo_root/patches/0010-b2l-scalar-instruction-fetch.patch" \
  "$repo_root/patches/0011-b2l-native-pan-copyio.patch" \
  "$repo_root/patches/0012-b2l-unsigned-shared-cache.patch" \
  "$repo_root/patches/0013-b2l-unsigned-executable-boothash.patch" \
  "$repo_root/patches/0014-b2l-arm64e-dyld-page-fixups.patch" \
  "$repo_root/patches/0015-b2l-sandbox-container-query.patch" \
  "$repo_root/patches/0016-b2l-registered-sandbox-policy.patch" \
  "$repo_root/patches/0017-b2l-development-amfi-metadata.patch" \
  "$repo_root/patches/0018-b2l-prelockdown-policy-registration.patch" \
  "$repo_root/patches/0019-b2l-unsigned-code-identity.patch" \
  "$repo_root/patches/0020-b2l-volatile-development-keystore.patch" \
  "$repo_root/patches/0021-b2l-persistent-system-log.patch" \
  "$repo_root/patches/0022-b2l-two-core-startup.patch" \
  "$repo_root/patches/0023-b2l-automatic-native-cache.patch" \
  "$repo_root/patches/0024-b2l-bounded-crash-backtrace.patch" \
  "$repo_root/patches/0025-b2l-platform-status-and-watchdog.patch" \
  "$repo_root/patches/0026-b2l-persona-manifest-bootstrap.patch" \
  "$repo_root/patches/0027-b2l-der-entitlement-query.patch" \
  "$repo_root/patches/0028-b2l-smp-startup-diagnostics.patch" \
  "$repo_root/patches/0029-b2l-ordered-cpu-registration.patch" \
  "$repo_root/patches/0030-b2l-cpu-startup-context.patch" \
  "$repo_root/patches/0031-b2l-first-secondary-panic.patch" \
  "$repo_root/patches/0032-b2l-reject-secondary-affinity-alias.patch" \
  "$repo_root/patches/0033-b2l-el1-affinity-translation.patch" \
  "$repo_root/patches/0034-b2l-cdhash-metadata-query.patch" \
  "$repo_root/patches/0035-b2l-service-fault-detail.patch" \
  "$repo_root/patches/0036-b2l-signature-presence-status.patch" \
  "$repo_root/patches/0037-b2l-hfs-regular-file-swap.patch" \
  "$repo_root/patches/0038-b2l-owned-entitlement-query-bridges.patch" \
  "$repo_root/patches/0039-b2l-surface-framebuffer-hid-services.patch" \
  "$repo_root/patches/0040-b2l-physical-gpio-touch-input.patch" \
  "$repo_root/patches/0041-b2l-container-query-diagnostics.patch" \
  "$repo_root/patches/0042-b2l-targeted-ipc-wait-diagnostics.patch" \
  "$repo_root/patches/0043-b2l-ipc-copyout-and-right-lifetime.patch" \
  "$repo_root/patches/0044-b2l-service-exception-diagnostics.patch" \
  "$repo_root/patches/0045-b2l-mach-provenance-diagnostics.patch" \
  "$repo_root/patches/0046-b2l-anonymous-forward-connection-label.patch" \
  "$repo_root/patches/0047-b2l-null-safe-debugger-entry.patch" \
  "$repo_root/patches/0048-b2l-pinned-extension-cache-service.patch" \
  "$repo_root/patches/0049-b2l-eight-cpu-m4-trial.patch" \
  "$repo_root/patches/0050-b2l-m4-measured-identity.patch" \
  "$repo_root/patches/0051-b2l-explicit-generic-cpu-target.patch" \
  "$repo_root/patches/0052-b2l-exact-detached-cache-admission.patch" \
  "$repo_root/patches/0053-b2l-three-tier-edge-scheduler.patch" \
  "$repo_root/patches/0054-b2l-isolate-storage-scheduling-group.patch" \
  "$repo_root/patches/0055-b2l-discontiguous-owned-ram.patch" \
  "$repo_root/patches/0056-b2l-scalar-pacga-siphash.patch" \
  "$repo_root/patches/0057-b2l-scoped-coregraphics-backtrace.patch" \
  "$repo_root/patches/0058-b2l-owned-launch-cache.patch" \
  "$repo_root/patches/0059-b2l-typed-critical-exit.patch" \
  "$repo_root/patches/0060-b2l-bounded-rtc-wait-and-boot-timing.patch" \
  "$repo_root/patches/0061-b2l-acpm-dvfs.patch" \
  "$repo_root/patches/0062-b2l-platform-error-fault-detail.patch" \
  "$repo_root/patches/0063-b2l-wifi-shared-block-diagnostic.patch" \
  "$repo_root/patches/0064-b2l-max77705-battery.patch" \
  "$repo_root/patches/0065-b2l-power.patch" \
  "$repo_root/patches/0066-b2l-mali-g76-selftest.patch" \
  "$repo_root/patches/0067-b2l-gpu-ui-exec.patch" \
  "$repo_root/patches/0069-b2l-s2mpb02-torch.patch" \
  "$repo_root/patches/0070-b2l-usb-look.patch" \
  "$repo_root/patches/0071-b2l-wifi-en0.patch" \
  "$repo_root/patches/0072-b2l-wifi-apple80211.patch" \
  "$repo_root/patches/0073-b2l-network-null-tables.patch" \
  "$repo_root/patches/0074-b2l-usb-gadget.patch" \
  "$repo_root/patches/0075-b2l-darwin27-system-calls.patch" \
  "$repo_root/patches/0076-b2l-spawnattr27.patch" \
  "$repo_root/patches/0077-b2l-metal-apps.patch" \
  "$repo_root/patches/0078-b2l-metal-learn.patch" \
  "$repo_root/patches/0079-b2l-workloop-owner.patch" \
  "$repo_root/patches/0080-b2l-bluetooth-audio-camera.patch" \
  "$repo_root/patches/0081-b2l-miss-census.patch" \
  "$repo_root/patches/0082-b2l-necp-platform-binaries.patch" \
  "$repo_root/patches/0083-b2l-necp-signing-identifier.patch" \
  "$repo_root/patches/0084-b2l-device-interrupts.patch" \
  "$repo_root/patches/0085-b2l-video-codec.patch" \
  "$repo_root/patches/0086-b2l-vibration-motor.patch" \
  "$repo_root/patches/0087-b2l-sensor-hub.patch" \
  "$repo_root/patches/0088-b2l-work-interval-turns.patch" \
  "$repo_root/patches/0089-b2l-static-branch-cache.patch" \
  "$repo_root/patches/0090-b2l-apfs-data-volume.patch" \
  "$repo_root/patches/0091-b2l-memory-and-names.patch" \
  "$repo_root/patches/0092-b2l-cameras.patch" \
  "$repo_root/patches/0093-b2l-ios27-network-statistics.patch" \
  "$repo_root/patches/0094-b2l-platform-validation-category.patch" \
  "$repo_root/patches/0095-b2l-copy-window-faults.patch" \
  "$repo_root/patches/0096-b2l-connect-before-address.patch" \
  "$repo_root/patches/0097-b2l-processors-down.patch" \
  "$repo_root/patches/0098-b2l-kept-program.patch" \
  "$repo_root/patches/0100-b2l-try-mark.patch" \
  "$repo_root/patches/0101-b2l-sensors-and-reports.patch" \
  "$repo_root/patches/0102-b2l-wait-without-power.patch" \
  "$repo_root/patches/0103-b2l-video-encoder.patch" \
  "$repo_root/patches/0104-b2l-nfc.patch" \
  "$repo_root/patches/0105-b2l-apfs-root.patch" \
  "$repo_root/patches/0106-b2l-webkit-jit.patch" \
  "$repo_root/patches/0107-b2l-kernel-room.patch" \
  "$repo_root/patches/0108-b2l-home-screen.patch" \
  "$repo_root/patches/0109-b2l-clock24.patch" \
  "$repo_root/patches/0110-b2l-as-an-iphone.patch" \
  "$repo_root/patches/0111-b2l-whose-memory.patch" \
  "$repo_root/patches/0112-b2l-usb-send.patch" \
  "$repo_root/patches/0113-b2l-memory-answers.patch" \
  "$repo_root/patches/0114-b2l-after-scion.patch" \
  "$repo_root/patches/0115-b2l-prese.patch" \
  "$repo_root/patches/0116-b2l-ripetuti.patch" \
  "$repo_root/patches/0117-b2l-consumi.patch" \
  "$repo_root/patches/0118-b2l-no-snapshots.patch" \
  "$repo_root/patches/0119-b2l-read-ahead-pieces.patch" \
  "$repo_root/patches/0120-b2l-volume-folders.patch" \
  "$repo_root/patches/0121-b2l-dirlseek.patch"
# New files have separate provenance and are kept as an overlay.
while IFS= read -r -d '' source_file; do
  relative="${source_file#"$repo_root/xnu-overlay/"}"
  destination="$xnu_path/$relative"
  if [[ -f "$destination" ]] && ! cmp -s "$source_file" "$destination"; then
    echo "Refusing to replace a different local overlay file: $destination" >&2
    exit 1
  fi
done < <(find "$repo_root/xnu-overlay" -type f -print0)
rsync -a "$repo_root/xnu-overlay/" "$xnu_path/"
if [[ "${B2L_KERNEL_ONLY:-0}" == 1 ]]; then
  printf '#define B2L_HAS_USERSPACE_PAYLOAD 0\n' > "$xnu_path/bsd/kern/b2l_userspace_payload.h"
else
  python3 "$repo_root/scripts/build-userspace-bootstrap.py" --output "$xnu_path/bsd/kern/b2l_userspace_payload.h"
fi
# Core Animation GPU translation library for backboardd (from the
# StachowiakDawid fork). Built from userspace/b2l-gpu.c against the iPhoneOS SDK
# and embedded in the kernel, which publishes it at boot. B2L_GPU_LIBRARY=0
# builds a kernel without it; otherwise a failure stops the build.
# S10 port: Mesa for iOS (scripts/mesa), compressed into the kernel when the
# workflow fetched the Mesa workflow's library; otherwise a stub header.
mesa_dylib="${B2L_MESA_DYLIB:-$repo_root/out/b2l-mesa/libb2l-mesa.dylib}"
if [[ "${B2L_MESA:-1}" == 1 && -f "$mesa_dylib" ]]; then
  python3 "$repo_root/scripts/build-mesa-payload.py" --xnu "$xnu_path" --input "$mesa_dylib"
else
  python3 "$repo_root/scripts/build-mesa-payload.py" --xnu "$xnu_path"
fi
if [[ "${B2L_GPU_LIBRARY:-1}" == 1 ]]; then
  python3 "$repo_root/scripts/build-gpu-library.py" --xnu "$xnu_path" --output "$repo_root/out/b2l-gpu/b2l-gpu.dylib"
else
  printf '#define B2L_HAS_GPU_UI_PAYLOAD 0\n' > "$xnu_path/bsd/kern/b2l_gpu_payload.h"
fi
printf '#define B2L_DIAGNOSTIC_READ_ONLY %s\n' "$storage_read_only" > "$xnu_path/bsd/dev/b2l_build_profile.h"
for source_file in "$repo_root/common/cache/"*; do
  destination="$xnu_path/bsd/kern/$(basename "$source_file")"
  if [[ -f "$destination" ]] && ! cmp -s "$source_file" "$destination"; then
    echo "Refusing different generated cache source: $destination" >&2; exit 1
  fi
  cp "$source_file" "$destination"
done
echo "Prepared B2L source: $xnu_path"

for source_file in "$repo_root/common/smp/"*; do
  destination="$xnu_path/iokit/Kernel/arm/$(basename "$source_file")"
  if [[ -f "$destination" ]] && ! cmp -s "$source_file" "$destination"; then
    echo "Refusing different generated SMP header: $destination" >&2; exit 1
  fi
  cp "$source_file" "$destination"
done
