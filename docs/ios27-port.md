# iOS 27.2 on the S10: what changes, and the plan (round 118)

Written 17 December 2026, before any iOS 27 file was on the PC. The target is iOS 27.2,
build **24B119**, iPhone17,2, `iPhone17,2_27.2_24B119_Restore.ipsw`, 12,991,731,974 bytes,
SHA-256 `1cec1c52…b28f` (api.ipsw.me). Apple has since released 27.2.1, **24B156**
(12,991,708,458 bytes, `bbc9e4a6…f376`), the only one it signs. Both have the same kernel,
`xnu-13432.42.3~28` (Darwin 27.2.0).

## Sources

- Apple publishes no XNU for iOS 27. The newest tag is still `xnu-12377.121.6`, the one
  this port pins (`ac9718fb`), and distribution-macOS stops at macOS 26.0.
- iOS 27 keeps iOS 26's device list (iPhone 11 / A13 and later), so its code should use the
  same instructions as 26's. The arm64e converter and the trap emulator should hold.
- **Scion-Project** runs iOS 27.0.1 and then 27.2.1 on a Galaxy S9, on the same
  xnu-12377.121.6 base (scion-kernel `docs/ios27-starlte.md`, `docs/ios27/UPDATING-IOS.md`,
  `docs/ios27/IOS27-TARGET.md`, `docs/ios27/WIFI.md`; the Scion-Project/xnu fork). Their
  measurements are used here as facts. The code in this repository is written here.

## Kernel: done in round 118 (patch 0075)

| What iOS 27 asks | Without it | Fix |
|---|---|---|
| Darwin 27's eight system calls: `pipe2` 148, `dup3` 149, `fchflagsat` 214, `getumask` 215, `aio_readv` 246, `aio_writev` 247, `fsctlat` 249, `guarded_ftruncate_np` 352. 27.2 adds no other call or trap. | `nosys`: the process gets SIGSYS. | Written over xnu's own helpers. `pipe2` returns its descriptors as `pipe` does (Scion measured that the library stores them). The two aio calls answer ENOTSUP. Test: `tests/test_darwin27_syscalls.py`. |
| A shared region larger than 6 GiB. The cache of 27.2.1 for the iPhone 11 is `0x187948000` bytes. | dyld cannot map the cache: nothing starts. | `SHARED_REGION_SIZE_ARM64` is 8 GiB on B2L. |
| `security.mac.lockdown_mode_state_public` | libsystem_darwin aborts. | Same value as `lockdown_mode_state`. |
| Two MIG routines: `io_service_get_wait_info` (2891) and `mach_memory_entry_region_info` (4904). | `MIG_BAD_ID`: the caller gets an error. Only `ioreg -z` was seen to use them. | Nothing to do until a log says otherwise. |

The three changes do not hurt iOS 26, so they can be tried on 23G90 first.

## Already right for 27

- **IOSurface attachments** (selector 27): iOS 27 sends a 0xa0-byte struct, attachments at
  +0x34 of the state page, 22 fields. That is iOS 26's layout, which `B2LSurface.cpp`
  already takes. Scion had to move from iOS 16's.

## Needs the 24B119 files (in order)

| # | What | Where | Why |
|---|---|---|---|
| 1 | Core Animation's display hooks: 33 QuartzCore addresses and their check words (sw_renderer, push_surface, fb_swap_set_layer, GLES get, blur, ...) | `userspace/b2l-gpu.c` | Every cache address moves; QuartzCore grew 31 KB in 27.2. The hooks check the cache UUID and refuse another, so iOS 27 would run without them: most likely a black screen. Find each function again by symbol (`$S/gfx` tools on `dyld_shared_cache_arm64e.symbols`), then a table per build. |
| 2 | The Metal device's selectors | `userspace/b2l-metal.c` | A selector that 27.2's QuartzCore or Metal sends and we do not answer aborts backboardd. Compare the selectors 27.2 uses with the ones we implement. |
| 3 | AIR translation and the shader caches | `scripts/mesa/air/*`, `S:\s10-xfer\cache-23G90` | New metallibs, possibly a newer AIR. Translate QuartzCore's 27 metallib offline before booting. |
| 4 | Apple80211 layouts | `bsd/net/b2l_hakios_apple80211.c` | Scion found these sizes for iOS 27.0.1 (iPhone 11): SCAN_RESULT and CURRENT_NETWORK 2280 bytes (ours: 1164), ASSOCIATE 656 with 32-bit authentication fields (ours, iOS 26 on iPhone17,2: 908), SCAN_REQ 5528 (the same). Check 27.2's IO80211 for iPhone17,2, then take both layouts by request length. Without this: no scan, no join. |
| 5 | The extension cache's cdhashes | `iokit/Kernel/arm/b2l_amfi_cache_pins.h` | Pinned for 23G90's `extensions.plist`. 27's will not match: ExtensionKit extensions (widgets) would not load. |
| 6 | IOMobileFramebuffer, IOGPU, IOSurface clients | `B2LFramebuffer.cpp`, `B2LMali.cpp`, `B2LSurface.cpp` | All changed in 27.2 (ipsw-diffs, via Scion). Check the selectors and struct sizes our user clients answer. |
| 7 | Sandbox extension layouts, AppleKeyStore | `b2l_sandbox_*.h`, `B2LKeyStore.cpp`, `b2l_aks_core.c` | libsandbox and AppleKeyStore changed. AppleKeyStore gained key-state fields. |
| 8 | powerd's battery keys, brightness | `B2LBattery.cpp`, `B2LBacklight.h` | Read from 23G90's powerd and backboardd. |
| 9 | The device tree | `uefi/XnuLoader/DeviceTree.c` | Checked against 26.6.2's DeviceType initializer. Compare with 24B119's d94ap tree. |
| 10 | The GLES dispatch layout | `scripts/mesa/b2l-target/gen-gli-dispatch.py` | It stops the Mesa build if QuartzCore's GLESContext layout differs from 23G90's. |
| 11 | The native cache and the arm64e precompiler | `tools/b2l-precompile.c`, `init-native-cache.py`, SYSTEM's `b2l-cache.bin` | Rebuild over 24B119's cache. 27.2.1's has 80 subcache files, among them `.dyldreadonly` and `.dyldlinkedit`. Check that the tools take them. |
| 12 | Daemons without hardware | `scripts/disable-unsupported-daemons.py` | New in 27.2: `appledepthd` (depth camera: a likely crash loop), `healthcontentd`, `speechmodeltrainingd`, Core AI. `aggregated` is gone. |
| 13 | The root | `prepare-ios-root.py`, HFS image | 26's root was 20.28 GB in 32 GiB. 27's restore image is about the same size, so it should fit. `LastSystemVersion` must be 24B119, or backboardd migrates at the first boot. |
| 14 | `system-app-bootstrap` | `userspace/system-app-bootstrap.m` | Done in round 118: it takes 23G90, 24B119 and 24B156, and keeps its receipt per build. |

## Steps

1. Round 118's kernel on iOS 26 (23G90): the three kernel changes must not break it.
2. The owner downloads the 24B119 restore image (13 GB) to S:. Then, in the macOS VM:
   decrypt the AEA images, mount them read-only and copy the shared cache to
   `S:\s10-xfer\cache-24B119`.
3. Items 1–12 offline, against that cache, with tests. Then build a kernel and Mesa.
4. Build the root (HFS, 32 GiB) in the VM. Keep 23G90's root image to go back.
5. First boot: USB console. Read the crash loops, the MIG routines, PosterBoard,
   AppleKeyStore and Wi-Fi from it.

**Disk:** S: has 53 GB free. That is enough for the restore image (13 GB), the decrypted
images (about 16 GB) and a 32 GiB sparse root (about 21 GB used), with little to spare.
