# iOS 27.2.1 on the S10: what changes, and the plan (rounds 118 and 119)

Written 17 December 2026, brought up to date on 18 December with the files at hand. The target
is iOS 27.2.1, build **24B156**, iPhone17,2 (12,991,708,458 bytes, SHA-256 `bbc9e4a6…f376`),
the only one Apple signs; the first version of this page was about 27.2 (24B119). Both have the
same kernel, `xnu-13432.42.3~28` (Darwin 27.2.0). Nothing here has run on the phone yet: what
follows was checked against the restore image's files, not in a boot.

## Sources

- Apple publishes no XNU for iOS 27. The newest tag is still `xnu-12377.121.6`, the one
  this port pins (`ac9718fb`), and distribution-macOS stops at macOS 26.0.
- iOS 27 keeps iOS 26's device list (iPhone 11 / A13 and later), so its code should use the
  same instructions as 26's. The arm64e converter and the trap emulator should hold.
- **Scion-Project** runs iOS 27.0.1 and then 27.2.1 on a Galaxy S9, on the same
  xnu-12377.121.6 base (scion-kernel `docs/ios27-starlte.md`, `docs/ios27/UPDATING-IOS.md`,
  `docs/ios27/IOS27-TARGET.md`, `docs/ios27/WIFI.md`; the Scion-Project/xnu fork). Their
  measurements are used here as facts. The code in this repository is written here.

## Kernel: round 118 (patch 0075)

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

## Checked against the 24B156 files

The numbers are those of the first version of this page. Everything answers both builds:
the code picks by cache UUID, by length or by selector, so iOS 26 goes on as it was.

| # | What | Result |
|---|---|---|
| 1 | Core Animation's display hooks (`userspace/b2l-gpu.c`) | Found again in 24B156's QuartzCore; a table per build, chosen by the cache's UUID (`gles_builds[]`). |
| 2 | Metal selectors (`userspace/b2l-metal.c`) | Two new ones: `newSharedEventWithOptions:` and `gpuCoreCount`. The new compute blur (`BlurStateCompute`) asks `supportsFamily:` Apple4, which our device answers NO to: the classic path stays. |
| 3 | Shaders | AIR is `air64_v29` (26: v28) in the same container and the same bitcode records. All 249 QuartzCore and 109 RenderBox functions read. Three things were missing: see below. |
| 4 | Apple80211 (`b2l_hakios_apple80211.c`) | SCAN_RESULT and CURRENT_NETWORK are 2280 bytes (26: 2272): the answer takes the request's length. |
| 5 | The extension cache's pins (`b2l_amfi_cache_pins.h`, `b2l_amfi_detached.h`) | 24B156's added beside 23G90's; 27 has only the SHA-256 CodeDirectory. |
| 6 | Display, IOGPU, IOSurface clients | SwapEnd (IOMobileFramebuffer) is 1760 bytes instead of 1416: `B2LFramebuffer.cpp` takes both. The others did not change for us. |
| 7 | Sandbox extensions, AppleKeyStore | No change needed. |
| 8 | Battery, brightness | powerd 27 reads the cell from a child of AppleSmartBattery, `AppleSmartBatteryPack` (`BatteryData`, `BankCount`, `ID`): `B2LBattery.cpp` publishes it. |
| 9 | Device tree | No change needed. |
| 10 | GLES dispatch layout | Same as 23G90's. |
| 11 | The cache and the precompiler | `b2l-precompile` takes the 82 files: 48.8 million words to convert, no errors. With `b2l_precompiled=1` the UEFI loader skips the native cache. |
| 12 | Daemons without hardware | The labels disabled on 26 all exist in 27; `com.apple.appledepthd` (depth camera) joins them. |
| 13 | The root | A second root, beside iOS 26's: see below. |
| 14 | `system-app-bootstrap` | Takes 23G90, 24B119 and 24B156. |

**The wallpaper store.** PosterBoard marks every directory of its store purgeable with APFS's
`fsctl()`s (group `J`: 3, 68, 109, 111, 113), whatever the volume is. HFS answered ENOTTY, and
Scion-Project measured on a Galaxy S9 that iOS 27 then makes no store and shows no wallpaper.
`scripts/stage-hfs.py` (revision 4) accepts the five and keeps nothing;
`b2l_hfs_purgeable_noop=0` goes back. The numbers were read in 24B156's PosterFoundation.

**Data inside the code.** Scion's other finding, tables in `__text` that a rewrite by bit
pattern damages, does not touch us: this CPU has LSE and FP16, so `b2l-precompile` leaves them
alone. Of 937 million words in 24B156's code sections, the only one it could take for an
instruction and that is data (an `LDRAB` in libsystem_m's table) has no converted form.

Also `scripts/patch-ca-software-surface.py` (the software-surface abort in QuartzCore) has
24B156's addresses.

### Shaders: what was missing

- **The number of mipmap levels.** `variable_blur_frag_lpf` and `_lph` ask for it
  (`air.get_num_mip_levels_texture_2d`). Panfrost never lowers that query on Bifrost and its
  compiler ends in `unreachable`: backboardd would have crashed. `patch_pan_query_levels.py`
  passes the number beside the texture's size.
- **`custom_blend`.** 34 RenderBox fragment functions call a function that only a pipeline
  with linked functions has, behind a bit that does not fold here. The translator refused the
  whole shader, so widgets and controls would have stayed empty. The call now answers the
  colour it was given (`unlinked_visible_call` in `scripts/mesa/air/air_to_nir.c`).
- **`llvm.umax.i32`** in `stroke_arc_instanced_vert_lpf` and `_lph` (`air_intrinsics.c`).

Not supported and not used: `backdrop_capture_compute_tile_*` (tile shaders, only for the
compute blur).

## Two roots in USERDATA

iOS 27 does not replace iOS 26. USERDATA is 110.9 GiB and iOS 26's volume takes the first
32 GiB. The second volume stands at 33 GiB and may be 48 GiB. Sixteen bytes at 32 GiB,
between the two, say which one boots (`xnu-overlay/bsd/dev/b2l_root_slot.h`):

| At 32 GiB | What boots |
|---|---|
| `B2L-ROOT-SLOT=0\n` | the first root |
| `B2L-ROOT-SLOT=1\n` | the second, or the first if there is no HFS volume there |
| anything else | one root, the whole partition, as before |

The selector is written from the recovery, so going back to iOS 26 needs no new BOOT image and
erases nothing. `tests/test_ufs_disk.py` covers it. `scripts/pull-b2l-unified-logs.py --slot 1`
reads the second root.

## Steps

1. **Done on 18 December.** The root, built in the macOS VM: the system and the two cryptexes
   copied into a case-sensitive HFS+ volume of 48 GiB (mount the sources with `-owners on`, or
   every file gets the wrong owner) and every file compared with its source; then
   `prepare-ios-root.py`, the launchd overrides, the staged apps, `b2l-precompile --pacga-mask`
   (68.6 million words in 4,095 programs and the cache, none left) and the Core Animation
   patch. 25 GB used; `fsck_hfs` finds nothing.
2. Build the kernel and Mesa with everything above, and boot **iOS 26** with them first: none
   of these changes may break it.
3. With the phone in the recovery: check that the first volume ends at 32 GiB, write the second
   root at 33 GiB block by block with a readback, then the selector.
4. First boot of iOS 27, read over the USB console: crash loops, MIG routines, PosterBoard,
   AppleKeyStore, Wi-Fi. If it does not come up, selector 0 and iOS 26 is back.

## Known unknowns

- Which MIG routines and IOKit selectors 27 calls that nothing answers: only a boot tells.
- Two launchd jobs changed: `batterytrapd` now runs at load, `driverkitd` is started again when
  it fails. Neither was seen on this port yet.
- The shader translation was checked by reading; the translator is compiled on GitHub only.
- Shaders compile from nothing the first time (about two minutes for iOS 26's first image).
