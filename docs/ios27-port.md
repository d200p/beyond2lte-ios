# iOS 27.2.1 on the S10: what changes, and the plan (rounds 118 to 120)

Written 17 December 2026, brought up to date on 18 December with the files at hand. The target
is iOS 27.2.1, build **24B156**, iPhone17,2 (12,991,708,458 bytes, SHA-256 `bbc9e4a6…f376`),
the only one Apple signs; the first version of this page was about 27.2 (24B119). Both have the
same kernel, `xnu-13432.42.3~28` (Darwin 27.2.0). The first boot was on 18 December (boot 119,
below); the tables before it were checked against the restore image's files only.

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

## The first boot (boot 119, build 112) and round 120 (patch 0076)

iOS 27 starts: launchd 7.0.0, the cache, 150 daemons, backboardd with our Metal device, which
read Core Animation's 249 functions and was compiling shaders. No kernel panic. Then no
picture: 153 processes were killed, in two waves, and logd at every new start, so everything
that logs waited for it.

The kernel killed them itself. iOS 27's `struct _posix_spawnattr` is 256 bytes instead of 248:
`psa_sec_flags` became 32 bits wide and a byte was added after it, so the fields that follow
moved by 8. Read with iOS 26's layout, launchd's restart throttle (1, 3, 5 or 10 seconds) is
the limit of kqworkloops. At the eleventh one (the second one for logd) the kernel sends a
notice that carries a "fatal port", and the process dies when the notice is dropped. The
second wave was the processes whose notices were still queued when their reader went away.

| What | Fix |
|---|---|
| The moved fields: security flags, crash count, throttle, kqworkloop limits, conclave limit | `b2l_spawnattr27.h`: when the argument descriptor says 256 bytes, they are read again from where iOS 27 writes them. iOS 26's 248 bytes go on as they were. Test: `tests/test_spawnattr27.py`. |
| Only 14 process names were traced | `B2L EXIT` for every other one that ends badly (160 at most), the whole trace of the first 24 that took an exception, `B2L LIMIT` when a process has too many kqworkloops. |

Every exported function of libsystem_kernel was then compared between 23G90 and 24B156
(constants, structure offsets, calls): 1,494 are the same and 76 differ. Besides the spawn
attributes, the differences that reach the kernel are `vm_region_recurse` (two more words in
the answer; the caller takes a shorter one) and one more host special port. `posix_spawn`'s
other structures (file and port actions, coalitions, persona, credentials) have the same sizes.

Not a fault: `Debugger entry (no message)`, eight times, is a stackshot (one line for each CPU).
Still open: terminusd stops itself in NetworkRelay and locationd calls a null pointer. Both
run without that on iOS 26; the next boot's log will have their traces.

## The second boot (boot 120, build 113) and round 121 (patch 0077)

iOS 27 reaches the Home screen: the logo after 12 seconds, two minutes of first-boot work,
then SpringBoard, posters, widgets, Settings, Spotlight, touch and Wi-Fi with its address. No
kernel panic, no GPU fault, no wave of killed processes. What is left, and its fix:

| What | Cause | Fix |
|---|---|---|
| The CPUs 94% busy, the big ones at 87 C | 2.5 million emulated instructions a second: 498 pages of stubs that `b2l-precompile` had refused (`docs/arm64e-precompile.md`) | The page test; the pages of the root already on the phone are converted in the recovery, no build needed |
| appleaccountd, axassetsd, duetexpertd, familycircled, StatusKitAgent and others ending again and again | XPC asks the kernel whether a peer meets a lightweight code requirement; iOS 27's are whole expressions, and ours knew only one form | `b2l_lwcr_eval.h`: the requirement is evaluated. What is not understood is still refused, and traced. `tests/test-lwcr.py` |
| Widgets drawn in part: six RenderBox shaders refused 335 times | `[[color(expression)]]`: the target number is computed by the module's static constructor, and the interface is read before it; and a visible function table handed on to a function | `air_to_nir.c`: `md_attr_int`, `md_gated_off`. The evaluator was compared with a second one over the 23,850 cases of iOS 26's and iOS 27's modules: no difference |
| STExtractionService (it unpacks what iOS downloads) ending 33 times, on iOS 26 too | The only plain ARM64 program of iOS: the emulation was for ARM64e programs, and the shared cache is ARM64e's for everyone. Third-party apps are plain ARM64 | Patch 0006's condition |
| Weather ending when it opens, Maps without its map | They ask for the Metal device and get none (Weather goes on with a null pointer) | `b2l-metal.c` shows it to them. Their shaders (VFX, VectorKit) were never translated here: the next log tells what is missing |
| Photos stuck when a picture is opened | It asks for the device too; that this is why it waits is a guess | The device, and the console's `stack Photos` |

Patch 0077: `kern.bootargs` carries the list of the console's `metal` command, and the trace of
ended processes is limited for each name instead of in all (Weather's was lost to daemons).

Showing the device to every app (`b2l_metal=3`, or `metal all` on the console until the next
boot) waits for the widgets' shaders: SwiftUI draws with the same ones in every app.

Not looked at yet: mediaplaybackd ends (abort) when a video or a song starts; terminusd; and
locationd's one jump into data.

### The end of boot 120: the GPU's memory

After 24 minutes the screen went, and from then on every time it slept. Three things, one after
the other:

1. backboardd held 1466 MB in 3704 objects and 1535 of the 1536 MB allowed were gone: 6299
   creates refused. Nothing was found that is never let go. iOS 27's Core Animation keeps the
   layers it has flattened up to 50 MB for each GB of memory (400 MB here), on top of what
   iOS 26 kept (1222 MB at most, boot 117). Creates under the limit failed too: every object was
   mapped in the kernel, in IOKit's one pageable map of 1536 MB.
2. One of the refused creates was an 80 KB block of Mesa's own: a NULL pointer, and backboardd's
   end.
3. Our kernel then withdrew the brightness service, as it did whenever backboardd ended. iOS 27
   switches the display off through it: each sleep ended SpringBoard ("BLS CB_DM watchdog:
   transitionToDisplayMode:Off"), until a restart.

Round 121: the limit is 2560 MB and 256 MB more for objects up to 256 KB; the objects have no
mapping in the kernel; the second GPU window is 4 GiB; a process may hold 1792 MB of textures and
buffers before a texture is refused (Core Animation goes on without it); past 1408 MB backboardd
asks its render server to let its caches go and logs how much came back; the census also groups
the textures by Core Animation's names; the brightness service is withdrawn only when backboardd
ends in its first two minutes. `tests/test_metal_memory.py`, `tests/test_mali_bo_range.py`.

Not explained: why the textures went from 635 to 1106 MB in the last minutes. The census by name
is there to tell.

## The third boot (boot 121, build 114) and round 122 (patch 0078)

The GPU's memory held, the display went off and on, the Wi-Fi stayed up. What the owner found
wrong, and its cause:

| What | Cause | Round 122 |
|---|---|---|
| Black widgets | RenderBox binds constant buffers at any multiple of 4; the Mali's descriptor drops the low 4 bits of the address (`docs/metal-on-panfrost.md`) | Copies that begin at a multiple of 16 |
| Weather ends | Metal Performance Shaders aborts on a device of no Apple family; then its resampling kernels were refused | One family, for that library only; the translator decides branches on function constants |
| Maps without its map | Everything is drawn with 4 samples and the end of the pass did not bring them together; 8 shaders refused | Multisample resolve, clip distances, depth bias, `median3`, arguments behind a constant that is off |
| Photos ends | Its one fragment shader takes arrays of textures | Arrays of textures and samplers |
| Measure, Games, Fitness, Freeform, Apple Vision Pro | They go on with the missing Metal device | Named in `b2l-metal.c`; patch 0078 gives the device, until the next boot, to any app that ends badly |
| Music ends (TV and Books would too) | Our sandbox refused the extension class `com.apple.tcc.kTCCServiceMediaLibrary`. The same refusal stopped the share sheet's extensions, siriactionsd, callservicesd and mobileassetd's fonts | Every well-formed class (`b2l_sandbox_extensions.h`) |
| Journal ends | See below | The images for a P3 display |
| Battery icon half under the camera | Not iOS's fault: the S10's hole is where iOS puts the battery when the Wi-Fi icon is there | 44 points more of inset in the status bar (`b2l-kbd.c`, `b2l_hole_points=N`) |

Found in the same log, without a report:

- network delegation refused 6000 times: the privileges now follow the caller's entitlements
  (`b2l_sandbox_priv.h`; `b2l_priv=0` goes back to none);
- 5100 faults of backboardd for `IOSurfaceQueryTransactionList` (selector 58); surfaces used
  again kept the attachments of their last picture (traps 8 and 9);
- `VirtualTemperature` of the battery (5700 messages) and `kern.monotonicclock` (locationd).

### Images for a wide-color display

An iPhone17,2 has a P3 display, and Apple thins its apps for it: some images exist in their P3
form only. Our display says sRGB, the apps ask for sRGB, and CoreUI falls back from P3 to sRGB
but not the other way. Journal's `UIImage(resource:)` got nil for "EmptyJournalIcon" and
stopped; Photos' widget missed an icon too.

Where UIKit takes the gamut from: `UIScreen` <- `FBSDisplayConfiguration` <- `CADisplay`, a flag
backboardd's render server sends. `artwork-display-gamut` of the device tree is used only by the
color picker. Making the display itself P3 would also make UIKit and the image renderer draw in
10 and 16 bits for each color, formats our Metal layer does not all have. So only the lookup
changes: `b2l-kbd.c` replaces the one method of CUICatalog that all lookups by name go through,
in apps and SpringBoard, with iOS 26 and 27. When it finds nothing for sRGB it looks again for P3;
what is found today stays as it is (`b2l_gamut=0` turns it off). App extensions, so widgets, do not load that library yet.

### Not explained, or not tried

- Measure needs the camera and ARKit: it should open, not more.
- callservicesd, chronod, contextstored and replicatord ended once each in Core Animation's
  first question about displays, at the start.
- locationd's kqueue error, terminusd, fileindexerd, spotlightknowledged.updater.
- thermalmonitord finds no HID sensors; SpringBoard's `setGPURole` with nil.
- AMFI operations 0x5f and 0x60 are refused.
- The GPU's memory went from 491 to 1607 MB in the evening, under its limit.

## The fourth boot (boot 122, build 115): every app ended at its start, and round 123

A mistake of round 122's. The library that goes into every app (`userspace/b2l-kbd.c`) waited for
the status bar's class with `objc_addLoadImageFunc`. That callback runs with the Objective-C
runtime locked, and `objc_lookUpClass` in it takes the same lock: the runtime ends the program
(`_os_unfair_lock_recursive_abort`). SpringBoard has the class from its start and never waited, so
the Home screen came up; WidgetRenderer, which iOS starts again at once, ended eleven times a
second and left no CPU for the rest. Nothing else of round 122 could be tried.

Round 123:

- no waiting: only SpringBoard draws the status bar, and only there is anything changed;
- `tests/test_kbd_library.py` inserts the library into two real programs on the build's Mac,
  one without the classes it looks for and one with them, and the build stops if they do not
  end well. Compiling never showed this;
- the kernel leaves the library out until the next boot when 30 apps start in 20 seconds
  (`b2l_kbd_guard.h`), and the USB console has `library on|off`.

### Sleeps that end at once: Swift's 24 MHz

axassetsd kept 1.4 cores busy for all of boot 121 and again in boot 122, in a loop of
TextToSpeech that sleeps three seconds each time round. Swift's concurrency runtime turns
deadlines into counter ticks with a fixed 125/3 (24 MHz); this counter runs at 26 MHz, so a
deadline is already past once the phone has been on for 12 times the wait. Every
`Task.sleep(for:)` of every program is concerned, on iOS 26 too. `scripts/fix-swift-clock.py`
corrects the two sums in the cache (one page); `tests/test_swift_clock.py` runs them. The
fix is data on the phone, not kernel: written to iOS 27's root on 19 December, not to iOS 26's. CoreAudio, caulk and the
other audio libraries hold 24 MHz constants as well: to look at when audio is worked on.

## Boot 123: round 123 on the phone, and what is slow (19 December)

Apps start again. iOS 27 is faster than with build 115 and still slower than iOS 26, several
apps end or freeze. The crash reports were read in the recovery; round 124 (build 117) answers
them.

**A mistake of round 122.** `supportsFamily:` answered no for Apple 1 too, where Metal's own
class says yes. Core Animation and RenderBox took slower ways, the widgets stayed black, and the
Photos share sheet hung. The device now gives Metal's own answer, and Apple 2 to Metal
Performance Shaders alone.

**Where the time went**, all measured on this boot:

| What | Found | Round 124 |
|---|---|---|
| Unmapping GPU memory waits for the GPU's queue | 82 % of the time inside Mesa; 28 ms of CPU a frame against 4 ms of GPU | mappings kept, frees put off, each caller in turn for the lock (`b2l_drm.c`, `B2LMali.cpp`) |
| Pointer authentication this CPU lacks, emulated by a trap | 270,000 to 390,000 a second, in our own libraries' stubs | `scripts/plain_calls.py` writes plain calls when they are built |
| The touch panel's bus | about 52 kHz, so each read took milliseconds | 400 kHz |
| CPU clocks | rose only after the load was there | a touch raises them at once |
| The log | floods from single programs | `b2l_say_limit.h` |
| A thread waiting on a workloop did not lend its priority | Maps and locationd could not end | `patches/0079-b2l-workloop-owner.patch` |

**The apps:**

- Fitness, Freeform, Journal's drawing: *pipeline libraries*. Fifteen frameworks have one (PencilKit,
  the stickers, the keyboard, Siri, Wallet too). Metal asks the device which chip it is
  (`targetDeviceInfo`) and reads the answer without looking; ours was NULL;
- Weather: Metal Performance Shaders keeps its encoders in the command buffer's `userDictionary`,
  which answered nil, and used a freed array; then a layer of the ten-bit extended range, which
  Core Animation refuses with an exception on a device without it;
- Apple Vision Pro: `newCommandQueueWithDescriptor:` was nil;
- Journal and Notes were not shown the device at all; Journal, Photos and the widgets then asked
  for a stencil texture without end, until the watchdog;
- Photos: pictures and video in two planes whose rows are not multiples of 64 bytes were refused,
  so they were not drawn;
- `presentDrawable:` was missing. Nothing had asked for it yet; RenderBox and the wallpapers do,
  once past the points above.

Known and not corrected: the particles of Weather (argument buffers with structures inside), lskdd
and seputil started again by launchd all the time, terminusd, the rest of the missing services.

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
2. **Done on 18 December.** Kernel and Mesa built with everything above (build 112), iOS 26
   booted with them (boot 118): nothing broken.
3. **Done on 18 December.** The second root written at 33 GiB in the recovery, every block read
   back, then the selector. iOS 26's area was not touched.
4. **Done on 18 December, no picture yet** (boot 119, above).
5. **Done on 19 December.** Build 113 with round 120: iOS 27 at the Home screen (boot 120).
   Selector 0 brings iOS 26 back.
6. **Done on 19 December.** The stub pages converted on the phone, then Mesa and build 114 with
   round 121 (boot 121, above).
7. **Done on 19 December, and wrong** (boot 122, above): build 115 with round 122.
8. **Done on 19 December.** Build 116 with round 123, the same Mesa (boot 123, above).
9. Build 117 with round 124 and a new Mesa.

## Known unknowns

- Which MIG routines and IOKit selectors 27 calls that nothing answers: only a boot tells.
- Two launchd jobs changed: `batterytrapd` now runs at load, `driverkitd` is started again when
  it fails. Neither was seen on this port yet.
- The shader translation was checked by reading; the translator is compiled on GitHub only.
- Shaders compile from nothing the first time (about two minutes for iOS 26's first image).
