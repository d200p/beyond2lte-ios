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
- the kernel leaves the library out until the next boot when one app starts 10 times in 20 seconds
  (30 apps of any name until round 178: iOS does that by itself with the display off and a charger, boots 186 and 197)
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

Round 145: AVFAudio is one of them, and Voice Memos saved memos of 0 s because of it (boots 151
and 152: the microphone's samples were there, the waveform moved). The application keeps a buffer
once its end, in seconds, is in the past; AVFAudio makes the seconds with 1/24000000, 1/12 of the
uptime too late, so no buffer ever was. The same script corrects its two numbers.

Round 168: CoreHaptics is another, with one number. A program tells the sound server when its vibration is over, and
"now" came out 1/12 of the uptime late: after every vibration the actuator's part of `audiomxd` ran on, a fifth of a processor
with the display off, for as long as that (boot 178: begun 11661 s after the start, ended at 12632.8 = 11661.07 x 26 / 24). It
had looked like the microphone of the Measure application, which only was what had been closed last. Same script, one number.

The counter itself cannot run at 24 MHz: it is the board's 26 MHz crystal. It could be made to
look so: `mach_absolute_time` in iOS 27's libsystem_kernel has two branches this processor never
takes, room enough for a multiplication by 12/13, with the kernel counting in the same unit. Done in round 170
(`clock.md`): from build 159 on the three corrections above are taken back.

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

## Boot 124: round 124 on the phone, and round 125 (19 December)

Build 117 is faster than 116 in the hand. What the first 36 minutes showed, and what round 125
does about each:

| Seen | Cause | Round 125 |
|---|---|---|
| Weather ends soon after it opens | Every Panfrost client reserves a 128 MiB tiler heap in the first window of GPU addresses (1.5 GiB): with eight clients it was full, and a heap may not go elsewhere | `boReserve` takes a kind: code stays low, heaps go low first and to the second window when it is full, large data goes high first (`tests/test_mali_bo_range.py`) |
| Kaleidoscope asks for one object of 1472 MiB | Panfrost sizes a compute dispatch's workgroup memory by the whole grid times 23 core ids | `patch_pan_wls.py`: at most 128 instances, as for an indirect dispatch, and no more than 32 MiB; the kernel refuses one object over 768 MiB |
| AegirPoster ends with SIGSEGV again and again (`emit_image_bufs`) | our unbind of all image units left Panfrost's mask set over empty slots | the units a stage had are set again, empty (`b2l_mtl.c`) |
| YouTube in Safari plays nothing; `mediaplaybackd` aborts at each video | `DisplayPipePlaneBaseAlignment` was a number in the framebuffer's properties: VideoToolbox takes a dictionary from it without asking its type | the property is gone (VideoToolbox's own default is 64); what it does next without a hardware decoder is not known |
| The map of Maps is black | not found: four samples are resolved, presents exist | the first presents of each process and the passes of Maps and Weather are traced, with the pixels |

### The general check before round 125

The user asked for one, of iOS and of the kernel: errors, time lost, what can be made faster.

- **The first minute ran at the boot chain's clocks.** `B2LMali` waited 30 s before its first
  touch of the GPU (build 0124, when that read could have stalled the bus), then 12 s more in
  eight log drains while the runtime started. backboardd was up at second 27 and got its GPU at
  second 61. The thread that raises the CPU and memory clocks is started by ACPM's start, which
  ran at the first client: until second 61 the clusters stayed at 1053, 1222 and 1378 MHz
  instead of 1586, 2002 and 2080. Round 125: 2 s, no drains with the lock held, ACPM started by
  the GPU's thread itself. The caps and the thermal steps are untouched.
- **Everything the kernel still emulates is in libcorecrypto.** 95 million instructions in 36
  minutes, 5 to 8 million in each half minute of the boot, and every one of 71 samples in that
  library's own code: it is left out of the conversion because it measures itself at each boot
  (build 0033). A function of twenty instructions that ends in a trap costs a hundred times its
  own work: trustd, amsengagementd and BackgroundShortcutRunner (211 s of CPU in the first four
  minutes) were all sampled there. The measure is an HMAC-SHA256 with a key of one zero byte
  over `__TEXT,__text`, kept in `__TEXT,__fips_hmacs`: checked on the cache as Apple built it.
  A tool beside the stub one (outside this repository, with its plan) converts 1,500 returns,
  1,379 authenticated branches and 659 signings in 135 pages and writes the HMAC of the result
  in the 136th; nothing is left for the emulator. In precompiled mode the kernel's own cache of
  converted pages is off, so nothing puts the old words back. If the test fails the boot stops
  at the `fips` task, and the tool's `undo` puts the pages back from the recovery.
- **The shader cache is compressed at zlib's level 9** on the thread that waits for the shader:
  17% of backboardd's own samples while the first screens were compiled, and each round that
  changes `scripts/mesa` starts with the cache empty (`fixed_frag_lph_cpf`: 15.6 s).
  `patch_util_compress.py`: level 1.
- **lskdd is started twice every 10 s for ever.** It ends with FairPlay's -42660 (no secure
  enclave) and launchd starts it again: launchd alone takes 0.9 s of each 30 s at rest, of 6 to
  7 s in all. seputil and bluetoothd do the same more rarely. Not corrected: the clean way is
  launchd's own `disabled.plist` (`scripts/disable-unsupported-daemons.py`), which needs the
  root mounted in the VM.
- **Seen and left.** Every process makes the cache's constant data private at its start
  (`triggered unnest`, 144 MiB of addresses): dyld opens it for writing where the CPU has no
  TPRO; page tables only. Each presented frame is copied to the panel's memory in 1.7 ms of
  kernel time (a tenth of a core at 60 frames a second). wifid asks for requests 481, 483 and
  485 a few times a minute and is refused, without effect. No sign of memory pressure.
- Not in the kernel's hands: the caps of the CPU clocks are a choice of safety, not a fault.

### Boots 125 and 126: what the check was worth

Boot 125 is build 117 again with libcorecrypto's pages converted, to see that change alone; boot
126 is build 118 (round 125) on top of it. From the push to the image: 16 minutes, 27 the round
before (Mesa's run 6 minutes, of which the tools 28 s and not 523).

| | Boot 124 | Boot 125 | Boot 126 |
|---|---|---|---|
| `fipspost_post_integrity` | passed | passed | passed |
| All of the FIPS tests | 1036 ms | 83 ms | 83 ms |
| Instructions emulated by second 138 | 24.6 million | 0 | 0 |
| CPU busy in the third half minute | 154 s | 63 s | 57 s |
| GPU self test | second 49 | 49 | 20 |
| CPU clocks at 1586, 2002 and 2080 MHz | after second 61 | after 61 | second 22 |
| backboardd has its GPU | second 61 | 61 | 24 |
| "runtime started in" | 12108 ms | the same | 8 ms |
| Contiguous page tables | 2048 | 2048 | 3072 |
| First frame on the panel | after second 89 | | second 57 |

Boot 126 compiled every shader again (`fixed_frag_lph_cpf`: 17.2 s of those 33). Weather was
open and presenting at second 168; AegirPoster ended once, by SIGTERM. The GPU's job faults are
those of boot 124, sixteen lines in both: address out of range (0x5a), imprecise fault
(0x5b) and translation faults at address 0, from shaders not looked at yet. The big cluster
reaches 84-87 C under the boot's load and steps down to 1820 and 1560 MHz, as before.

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

Round 142: once iOS's data are moved to APFS (`apfs-data-volume.md`) the first 32 GiB belong to
that volume, together with what follows the second root. iOS 26 is gone then, and the selector
must stay at 1.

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
9. **Done on 19 December.** Build 117 with round 124 and a new Mesa (boot 124, above).
10. **Done on 19 December.** libcorecrypto's code converted on the phone from the recovery
    (boot 125), then build 118 with round 125 and a new Mesa (boot 126, above).

## Known unknowns

- Which MIG routines and IOKit selectors 27 calls that nothing answers: only a boot tells.
- Two launchd jobs changed: `batterytrapd` now runs at load, `driverkitd` is started again when
  it fails. Neither was seen on this port yet.
- The shader translation was checked by reading; the translator is compiled on GitHub only.
- Shaders compile from nothing the first time (about two minutes for iOS 26's first image).

## Boot 126 read in full, and round 126 (19 December)

Fifteen minutes of boot 126 (build 118), with Weather, Maps, Journal, Fitness,
Photos, Freeform and a YouTube page in Safari opened one after the other. The
reports: Freeform does not draw, Maps shows no map, the widgets are black,
YouTube stays black after play, and the frame rate is low although the system
is quicker.

What the log says:

- **GPU memory.** The 2560 MB of buffer objects were full from second 315 on,
  and 4454 creates were refused (boot 124: 30). backboardd held about 1130 MB;
  the refusal line could not say whose the other 1400 MB were.
- **Frame rate.** 3 to 11 frames a second in most 30 s windows, 36 to 46 in
  the best ones. Once the memory was full a draw cost 430 to 790 us inside
  Panfrost's `draw_vbo` (6 us in a quiet phase). Of the kernel samples taken
  in backboardd that are not waits, more than a third were cache cleaning under
  `B2LMali::boCreate` and `unmapRange`: `flushTables()` cleaned every GPU page
  table in use (1500 tables, 6 MB) for each object made or freed, with the
  runtime lock that every other client's job waits for.
- **Maps.** The probes of round 125 read the resolve texture: all zero in the
  middle, one corner drawn. That is what a fragment job that faults after its
  first tiles leaves. The kernel logs the first 16 job faults of a boot (all in
  the first minute: 0x5a (address out of range), 0x5b (imprecise fault), translation
  faults at 0), counts the rest without ever printing the count, and resets the
  GPU at each.
- **Freeform.** PencilKit's `sixChannelBlend` pipeline is refused: "an
  air.render_target input without a target". Its `[[color(n)]]` indexes are
  expressions of function constants, computed by the module's
  `air.static_init` with `air.is_function_constant_defined`, which the
  evaluator of such expressions did not know.
- **Weather.** Two pipelines of its background are refused: the argument buffer
  `globals` has the type `global_constants`, which the module does not declare
  under that exact name.
- **Widgets and video.** The widgets' pictures are IOSurfaces of two planes
  ('420f', made by SpringBoard and chronod at the widgets' sizes), the format
  of a video frame. Both are black. WebKit's GPU process is not shown the
  device (b2l_metal=2) and asks IOSurface for method 44, which is not there.

Round 126:

- `b2l_mali_core.h`: the page tables remember which of them were written
  (`b2l_mali_pt_touch`, `b2l_mali_pt_dirty_next`); `flushTables()` cleans those
  and no others. Tested in `tests/test_mali_core.py`.
- `B2LMali.cpp`: each object and each queued job knows its process. A job
  fault is logged for the first 16 of the boot and the first 4 of each
  process, and the totals by process follow every 500 jobs when they changed.
  A refused create is followed by the eight processes that hold the most.
- `air_to_nir.c`: `air.is_function_constant_defined` in the expressions of an
  attribute (Freeform); an argument buffer's struct found under the name LLVM
  gives a second type of the same name, `struct.X.N`, and the refusal lists the
  types that carry the name (Weather).
- `b2l_mtl.c` with `patch_pan_trim.py`: a process that has not run a command
  buffer for three seconds empties Panfrost's cache of freed objects, which on
  Linux the kernel's shrinker takes back and here nobody did.
- `b2l_mtl.c`: the first 32 textures made of a plane of a planar surface say
  what bytes the plane holds, to tell a picture decoded black from one lost on
  its way to the screen.

Not done: the shader that faults in Maps is not known yet (the new lines will
name the process and count the faults); Weather's module has not been read
(the phone was running, and the image of the root is no longer in the VM).

## Round 126, second part: Bluetooth, the speaker, the flashlight, a camera device

Asked for: GPS, Bluetooth, audio and the cameras. malthiscode/ios-b1lte has
most of them working on this phone with iOS 27.2 (24B119), under licences
that allow reuse, so its pieces are taken with their notices
(`docs/third-party.md`) and fitted to this tree's kernel:

| Piece | What is in | Documents |
| --- | --- | --- |
| Bluetooth | chip bring-up, patch RAM from a slot in the image, bluetoothd and BlueTool | `docs/bluetooth-bringup.md` |
| Speaker | amplifiers and ABOX, `/dev/hakios-audio`, the HAL plug-in | `docs/audio-bringup.md` |
| Flashlight | step 3 of the torch driver, `/dev/hakios-torch` | `docs/torch-bringup.md` |
| Camera | Scion's library in cameracaptured and `/dev/hakios-camera`, a test pattern | below |

Patch 0080 registers `B2LBluetooth` and `B2LSound`, calls
`b2l_exec_devices()` at exec, answers audiomxd's read of `/product
product-id` and lowers the smallest realtime computation to 40 us.

The camera library was written against CMCapture's addresses in 24B119. The
24B156 cache has the same ones (`+[FigCaptureCameraParameters
sharedInstance]` at 0x1b0653868, the model name's store at 0x1b05e6d90), so
its fix of the model name acts here unchanged. The kernel has no sensor
driver yet: `/dev/hakios-camera` gives a moving test pattern (1280x960 RAW10,
30 frames a second), so that the log shows how far iOS's capture stack comes
before the sensor is added. The viewfinder is expected to stay black in this
round: CMCapture builds its preview only with a Metal device in
cameracaptured (Scion's finding, `camera_metal.c`), and this tree shows the
device to backboardd and the apps only (boot 126: "cameracaptured not shown
the device"; corrected after boot 152, [cameras](camera-bringup.md)). What the round
gives is the flashlight and that log.
cameracaptured ran without a library in boot
126, so `b2l_exec_devices.h` takes the library away for the rest of the boot
when it starts four times in a row within 30 s of each other.

Boot arguments of this part: `b2l_bt` (0 to 4), `b2l_bt_ios`,
`b2l_bt_platform`, `b2l_audio` (0 to 7), `b2l_audio_max`, `b2l_audio_adt`,
`b2l_audio_ios`, `b2l_product_id`, `b2l_cam_ios`, `b2l_torch` (now 3).

Not in this round: the microphones, the camera sensors with autofocus and the
scaler (their drivers use ios-b1lte's PMIC and battery-bus code), haptics, and
GPS (since then: [location](location.md)). Nobody has a GPS fix on this phone: the BCM4775 hub needs Samsung's
firmware and protocol. The first step proposed is position from Wi-Fi: iOS's
locationd asks Apple's servers with the access points it sees, and the Wi-Fi
scan already works (mode 26).

None of this has been compiled by the real toolchain or run on the phone.

## Round 126, third part: the last log, iOS's own kernel, video frames

Before the round was built, boot 126's log (build 118, 45 minutes of use) was
read again whole for what failed, and iOS 27's own kernel was opened
(`docs/ios27-real-kernel.md`).

**A video is a black rectangle** (YouTube in Safari). backboardd asked 1061
times for a texture of pixel format 500 over the frames' surfaces, and Photos
4 times: "pixel format 500 not handled". 500 is the first of Metal's
two-plane YCbCr formats: one texture over both planes of a surface, read as
colours. `scripts/mesa/b2l-target/b2l_ycc.h` converts the planes on the CPU
(8 and 10 bits; 4:2:0, 4:2:2, 4:4:4; video and full range; BT.601, 709,
2020; since round 139 the GPU does it, see `docs/metal-on-panfrost.md`), and
`b2l_mtl.c` keeps the result as an RGBA8 shadow of the surface
like the ones of round 124, filled again when the decoder writes the next
frame. The log says what a frame costs ("video frames as colours"). Not
done: the packed 10-bit formats, the formats that read the codes
themselves (540 to 545, which widget snapshots may use) and drawing into
such a texture. `tests/test_ycc.py`.

**What the kernel refuses is now counted.** `B2L MISS` lines (patch 0081,
`bsd/kern/b2l_miss.h`): every search for a driver that finds none, every
driver that cannot be opened, every method a driver does not have, every
property, sysctl and system call that is missing, each said the 1st, 10th,
100th, 1000th and 10000th time with the process that asked. Boot 126 showed
only what four drivers of this tree chose to log.

**From iOS 27's own kernel:** IOSurface methods 43 (the detach mode code,
backboardd) and 44 (ownership by identity, WebKit's GPU process at the start
of a video) do what the real ones do; AMFI's operation 0x60 answers 0, as on
a phone with no AMFI boot argument. Left refused on purpose, with their
names now known: the surface notifier (17), shared events (36 to 41), memory
pools (46 to 49), the keybag's internal state and configuration (AppleKeyStore
142 and 31), the trust cache lookup (AMFI 0x5f).

Also seen in that log and not changed in this round: terminusd,
spotlightknowledged, fileindexerd and fileproviderd end during use;
MediaRemoteUI ends when a video starts (it is not shown the GPU device);
lskdd, bluetoothd and seputil are started again and again; wifid's sets and
gets of several apple80211 values are refused (the country code 21 times,
the PHY mode 10).

`tests/test_surface_properties.py`'s second part had not compiled since the
planes of round 117 were added; it does again. None of this part has been
compiled by the real toolchain or run on the phone either.

## Round 127: what boot 127 showed

Boot 127 (build 119) ran 90 minutes without a panic. The user's list, and
what was found:

| Seen | Cause | Where |
| --- | --- | --- |
| Bluetooth missing in Settings | no address in the device tree | `docs/bluetooth-bringup.md` |
| Camera missing on the Home Screen, Flashlight in Control Centre | no camera nodes in the device tree | `docs/torch-bringup.md` |
| the sound is of low quality | very likely the amplifier's analog gain, never set | `docs/audio-bringup.md` |
| widgets and Maps black | Metal's buffer 0 taken for OpenGL's uniforms | `docs/metal-on-panfrost.md` |
| GPU memory full after an hour | handlers past the 32nd dropped | the same |

chronod (the widgets) also had IOSurface method 11 refused more than a
hundred times: an empty key is `IOSurfaceRemoveAllValues`, which keeps the
surface's name and its creation properties. It is done now
(`tests/test_surface_properties.py`).

Correction: 0x5a and 0x5b were named wrongly above until this round. Linux's
table for this GPU has 0x5a as an address out of range and 0x5b as an
imprecise fault.

Still open from that log: cameracaptured ends when the front camera is
chosen (its PrimaryScaler output has no pixel format); terminusd,
fileindexerd, spotlightknowledged and fileproviderd end now and then;
callservicesd and contextstored once, asking for the display before it was
there; lskdd is started again and again.

## Known limits seen in boot 140

- **The Files app is empty.** Its service (`fileproviderd`) keeps only
  volumes on APFS and ends itself when none of them is the user's data; this
  port's data volume is HFS.
- **`analyticsd` ends three times in the first minute**, then stays. It
  subscribes to IOReport, whose hub is in a driver family Apple does not
  publish; this kernel has none. Nothing the owner sees depends on it.
- `chronod`, `contextstored`, `replicatord` and `callservicesd` may end once at
  the first boot after a new image: the display server does not answer while it
  compiles its shaders.

## Round 144: the rest of the kernel, read again

Fourteen places reported by a reading of the kernel's side, each one looked at
again before it was believed. None of these faults was seen on the phone, and
none of the corrections has been on it yet.

Corrected:

| Fault | Correction | Test |
| --- | --- | --- |
| Jetsam kept iOS's memory limit while the ledger had the graphics library's 96 MB more: under pressure such a process went first | the same is added in the three places that compare (patch 0091) | `test_jetsam_graphics_limit.py` |
| A word shared by all CPUs written at every exception from a program | read first (patch 0008) | `test_exception_classes.py` |
| A HID client freed while an event was on its way to it | the record holds its client | `test_hid_client_lifetime.py` |
| The third silence of the sensor hub, however far apart, left it off until a restart | ten minutes of running give the three starts back | `test_shub.py` |
| One clock wire of the amplifiers' bus held low made every later answer an error, the ones that mute among them | the bus is let go, and asked again every second | `test_audio_two_speakers.py` |
| The sound's thread woke 100 times a second in a silent phone | it waits for a write | the same |
| The flashlight looked at the battery's temperature only when asked for | every 20 s while it is lit | `test_torch_heat.py` |
| A page looked for among the fourteen ranges of memory from the first | from the last, which are the large ones | `test_ram_lookup.py` |
| A late reply of ACPM taken for the answer of a later call | the queue is emptied before a request | `test_acpm.py` |

Not faults: the order of `filt_wlupdate()` (iOS 27's kernel has the same one,
`b2l_wl_owner.h`), and the shared region's pager, whose branch for smaller
pages is never taken because this kernel's pages are the slide's, 16 KB.

Left as they are, and why:

- The buttons are asked every 30 ms with the screen dark, and the sensor hub's
  request pin is asked too. Both could be interrupts; nobody has tried these
  two pins as interrupts on this phone, and one of them is the power key.
- Each build leaves its graphics library, 16 MB, in `/usr/local/lib`, and
  nothing takes the older ones away. Taking them away at boot would be a new
  thing done to the system volume at every start; it is better done from the
  computer, and one older library is the way back to the build before.
- `lskdd` and `seputil` are started again and again (above).

## Looking for faults in the kernel without a phone

`kernel-diagnostic.yml` has a switch, `analyze`: every source of the port is
also read by clang's analyzer while the kernel is built, with XNU's own
headers. The findings are in the artifact `kernel-diagnostics`, one file a
source under `analyze/` (`scripts/ci/analyze-one.py`). It never stops a build.

### Network statistics and the validation category (round 145)

Found by reading every error line of the boots 151 and 152 of build 138.

**The report about a TCP connection is 16 bytes longer in iOS 27.** `symptomsd`
logged 28,000 errors "Unexpected extended item type: 0, length: 0" in the two
boots, 81 a second in the car. The first word of one of them was the letters 9
to 12 of a site's name: NetworkStatistics was reading the added information 16
bytes too far. What it reads by, from its own code:

| Structure | XNU 12377 | iOS 27.2.1 |
| --- | --- | --- |
| `nstat_tcp_descriptor`, also used for QUIC | 344 bytes | 360 bytes: `muuid`, 16 bytes at +0x144, between `fuuid` and `persona_id` |
| `nstat_udp_descriptor` | 280 | 280 |
| `nstat_connection_descriptor` | 200 | 200 |
| `nstat_ifnet_descriptor` | 248 | 248 |
| `nstat_counts`, `nstat_detailed_counts` | 112, 448 | 112, 448 |

`muuid` names a QUIC connection that moved from one network to another; null
means it never did, and that is what is given. A plain report was below the
least size (0x350) and dropped. One with an extension was read out of step, so
its interface was garbage: "Don't recognize interface type", "failed
consistency checks", "no route lookup" and "Ignoring TCP source of unknown
interface type" were all this one defect. Patch 0093 adds the field and has the
compiler check every size in the table.

**The category of a program.** `CS_OPS_VALIDATION_CATEGORY` was refused with
EINVAL for every program, because it asks for `CS_VALID` in the program's flags
and nothing sets it here (no signed pages). `CS_OPS_STATUS` has answered "valid
platform binary" for the system's programs since patch 0025; patch 0094 gives
the category that goes with it, and still refuses for any other program. It was
asked by assetsd, for the programs that open the photo library.

Looked at and left alone, because they follow from something else or are normal:

- backboardd's "primary page is zero" for CarPlay's virtual touch screen: it
  looked at the device 6 ms after airplayd had closed it. The usage is published.
- CarKit's "endpoint is not authenticated because it is missing serial data":
  every session is made before the car is verified. The notice that it was
  verified is posted later, and in boot 152 came after the session had failed.
- cfprefsd's "Couldn't open": preferences nobody has written yet.
- `HALS_IOStreamDSP`: the loudspeaker's protection (`docs/audio-bringup.md`).
- Spotlight's "Could not link journal": the file to link was not there yet.
