# Code from other projects in this tree

Each file keeps its own notice; this is the list. Nothing here is Apple's or
Samsung's, and no binary of another project is used: everything is built from
these sources by this repository's own workflow.

| Where | From | Licence |
| --- | --- | --- |
| `xnu-overlay/iokit/Kernel/arm/B2LBluetooth.cpp`, `B2LAudio.h`, `b2l_soc.h` | malthiscode/ios-b1lte, branch `ios-27` at 8063f4d (the Galaxy S10 itself) | BSD-2-Clause |
| `xnu-overlay/iokit/Kernel/arm/B2LMic.h` | the same (its `drivers/audio/B2LMic.h`), modified: powered only while iOS records (round 144) | BSD-2-Clause |
| `xnu-overlay/iokit/Kernel/arm/b2l_mic_level.h` | Scion-Project/scion-kernel at c6d7c0fd5, `drivers/audio/hakios.mic_level.h` (round 144) | MIT-0 |
| `userspace/b2l-bluetool.c` | the same as `B2LMic.h` (its `userland/bluetool`) | BSD-2-Clause |
| `userspace/hakios-audio/` | HakiOS's audio plug-in (oosexgang/hakios-xnu-kernel), with ios-b1lte's changes for this phone; the refused formats' lines from scion-kernel at 52ef477ea | APSL 2.0 (`LICENSE.APSL-2.0.txt` there) |
| `xnu-overlay/bsd/dev/b2l_camera.c`, `bsd/dev/camera/b2l_cam_model.h` | malthiscode/ios-b1lte, `ios-27` at 8063f4d: `drivers/camera/B2LCamSensor.h`, `B2LCamStream.h`, `B2LCamFocus.h` (round 144) | APSL 2.0 (the text: `userspace/hakios-audio/LICENSE.APSL-2.0.txt`) |
| `userspace/camera27/` | Scion's camera library (Scion-Project/hackios-xnu-kernel), as ios-b1lte builds it | MIT, MIT-0 where a file says so (`NOTICE`, `LICENSE.MIT.txt` there) |

| `xnu-overlay/bsd/dev/b2l_shub.c`, `bsd/dev/ssp/hakios.bcm_shub.h` | Scion-Project/scion-kernel at b5d1759, `drivers/input/ssp`, `drivers/soc/exynos/hakios.exynos_spi.c` (round 136) | APSL 2.0 (the text: `userspace/hakios-audio/LICENSE.APSL-2.0.txt`) |
| `bsd/dev/ssp/hakios.ssp_*.h`, `iokit/Kernel/arm/hid/B2LHIDSensors.h`, `userspace/b2l-orientation.c` | the same and Scion-Project/xnu (`scion/xnu-12377` at 0c97181a): the samples' units, the HID services, `tools/ios27/sensors/orientation.c` | MIT-0 |
| `bsd/dev/b2l_mfc.c`, `b2l_mfc_dec.c`, `bsd/dev/mfc/hakios.*`, `userspace/mfc27/`, `tests/mfc/mfc_session_test.c`, `tests/mfc/mfc-session/` | the same two: the Exynos video codec's driver, its session and its decoder library | MIT-0 |
| `bsd/dev/b2l_haptic.c`, `bsd/dev/haptic/`, two of the tests in `tests/haptic/` | the same two: the MAX77705's vibration motor | MIT-0 |
| `bsd/miscfs/apfs/`, `scripts/data-volume/apfs.py`, `mkapfs.py` | oosexgang/hakios-xnu-kernel at af2c289, `fs/apfs` and `tools/apfs` (round 142) | APSL 2.0 (the text: `userspace/hakios-audio/LICENSE.APSL-2.0.txt`) |
| `bsd/miscfs/apfs/libdeflate/` | Eric Biggers's libdeflate, as HakiOS has it | MIT (`COPYING` there) |
| `bsd/miscfs/apfs/libzbitmap/` | Corellium's libzbitmap, as HakiOS has it | MIT (one of its two licences) |
| `bsd/dev/ssp/b2l_shub_gnss.h` | Scion-Project/scion-kernel at 87eb1fbed, `drivers/input/ssp/hakios.ssp_gnss.c`: the sensor hub's satellite side | APSL 2.0 (the text: `userspace/hakios-audio/LICENSE.APSL-2.0.txt`) |
| `userspace/gnss27/` | the same, `tools/ios27/gnss/` and `userland/src/gnss_chip.*`: the words of locationd's older client, NMEA, the receiver's start | MIT-0, and MIT for `gnss_chip.*` (`NOTICE`, `LICENSE.MIT.txt` there) |
| `userspace/b2l_h264_tables.h` | cisco/openh264 at d6f1960cd: the tables of the H.264 standard (CABAC contexts, scans), as that project has them (round 162). The decoder beside it is written here | BSD-2-Clause |
| `iokit/Kernel/arm/b2l_surface_ref.h` | scion-kernel, `hakios.sweetsurf_ref.h` (round 174); the fault was found by danstronics/ios27-s9plus-exynos | MIT-0 |
| `iokit/Kernel/arm/b2l_mali_irq.h` | scion-kernel, `drivers/gpu/mali/hakios.starlte_gpu_irq.h` | MIT-0 |
| `scripts/mesa/air/` (`as_apple_counts`, `pow`, samplers once, copies' width, counts of bits), `b2l_mtl.c` (`slope_of_the_float`), `userspace/b2l-metal.c` (long names, `__waitUntilScheduledAsync:`) | scion-kernel at d8a3f2b13, `tools/mesa/air`, `pvr-metal/compiler`, `tools/ios27/metal2`: the faults and how they are corrected; written anew here (round 176) | MIT, MIT-0 |
| `scripts/mesa/air/air_locals.c`, `air_choice.c` | scion-kernel, `tools/mesa/air/air_locals.c` at 0d2854505, `air_choice.c` at ee0035d47; what this tree adds is said in them (round 177) | MIT |
| `scripts/mesa/air/air_signature.c`, the stitched libraries of `userspace/b2l-metal.c` | scion-kernel at d8a3f2b13, `tools/ios27/metal2/AirReflect.h` and `KernelLibraries.h`: the shape of the metadata and the way through the base class; written anew here (round 177) | MIT |
| `patches/0114-b2l-after-scion.patch`, `B2LPower.cpp`'s `b2l_shutdown_watch`, `B2LHIDSensors.h`'s `copyMatchingEvent`, `b2l_fence_refuses_setting` | Scion-Project/xnu at b20a94a4 and scion-kernel at d8a3f2b13 (round 176): the lines of the patch theirs, the rest their idea | APSL 2.0, MIT-0 |
| `patches/0117-b2l-consumi.patch`, the hunk in `handlePowerNotification` | malthiscode/ios-b1lte, `kernel/patches/0003-iokit.patch`: how the root domain is made to look again (round 177); `B2LSleep.h` is written here, after reading its `s10_sleep.c` and notes | APSL 2.0 |

Facts only, no code: `scripts/mesa/b2l-target/b2l_ycc.h` (how Metal's
two-plane YCbCr formats read a surface) follows what Scion measured on Apple
GPUs and wrote down in the comment of its `mali-metal/src/ycbcr.h` (MIT, in
ios-b1lte's `gpu/scion27`); the arithmetic and the code are this tree's.

Likewise facts only: that iOS looks for a `flash` property in `/product/camera`
and for `camera-front` and `camera-rear` in `/arm-io/isp` (round 127,
`uefi/XnuLoader/DeviceTree.c`) is in ios-b1lte's and Scion's device trees;
what each one is for was read here in MobileGestalt's logic.
That the haptic server finds the motor's settings by the first name the device
tree's root is `compatible` with (round 139, `B2LPlatformExpert.cpp`) is ios-b1lte's
finding (B1L-0274, BSD-2-Clause).

What this tree changed in them is marked "S10 port" in the files. The designs
of `xnu-overlay/bsd/kern/b2l_exec_devices.h` and `b2l_hakios_dev.h` follow
ios-b1lte's `b2l_exec_bluetooth.h`, `b2l_exec_camera.h` and
`b2l_audio_seed.h` (BSD-2-Clause); the device names and their protocols are
HakiOS's and Scion's.

Round 136, facts from Scion's documents and code, written anew here: the keys
that tell the window server how many layers the display takes
(`docs/ios27/DISPLAY-LAYERS.md`), and how a turned texture over the display's
surface is answered (`docs/ios27/METAL-ROTATION.md`,
`tools/ios27/metal2/TurnShaders.metal`, MIT-0). The direction of its quarter
turns is not used since round 139.

Round 139, the same way: which of SpringBoard's requests for a low frame rate to
raise, by which rule, and what it gains (`tools/ios27/metal/sbfps.m`,
`docs/ios27/PACING.md`, MIT); the two keys of `IOMFBDisplayRefresh`; several
buffers for the panel with the newest picture taking the place of one still
waiting (its xnu fork's display driver at 7f4141a, APSL 2.0; for the Exynos 9810);
and that a panic too early to be saved should still restart the phone. The
registers of this phone's controller are facts from Samsung's kernel.

Round 144, the cameras: the front sensor's supplies, pins, order and rates, the
order of the colours, and the shape of the register tables are facts from
Samsung's kernel (LineageOS's copy for the Exynos 9820 at 5d7843b, GPL-2.0); the
front sensor's identity and most gain are facts from Intel's Linux driver for the
same chip (GPL-2.0). The register tables themselves are Samsung's: not here, taken
by `scripts/attach-camera-tables.py` from the owner's own kernel.

Round 149, the cameras' colours: the numbers in `userspace/camera27/camera_sensors.h`
(how the four sensors see colour, under daylight and a filament lamp) are those
of `ExynosCameraSizeTable2L4_WQHD.h`, `3J1.h`, `3P9.h` and `3M3.h` in Samsung's
`android_hardware_samsung_slsi-linaro_camera`, Copyright 2017 The Android Open
Source Project, Apache License 2.0 (https://www.apache.org/licenses/LICENSE-2.0);
changed: only the numbers were taken, into one table. That file keeps the licence.

Registers, pins, clocks and the sensors' settings of this phone were read as
facts in Samsung's kernel for it (GPL, nothing copied) and in the phone's own
device tree. The firmware of the video block and of the sensor hub is
Samsung's and Broadcom's: it is not here, and the scripts that put it into an
image run on the owner's computer.

Not taken from ios-b1lte: its Wi-Fi driver and its display code (other
licences), its scaler driver (but the arithmetic beside it, `b2l_m2m_core.h`,
MIT-0, is `userspace/camera27/m2m_core.h`), and any of its prebuilt payloads.

Round 151: `xnu-overlay/iokit/Kernel/arm/B2LReports.cpp` (IOReportHub) follows HakiOS's MiniIOReport, APSL 2.0, notice in the file.
HakiOS's list of what can go wrong when a processor gives its power away (`osfmk/arm64/sweet_c2.c`, never run on a phone by then) was
read before `b2l_idle_down.h` was written; no code of it is here. The video block's encoding registers and order, the disk link's and
the radio link's way to rest, the power meters' registers and the processors' timers are facts from Samsung's published kernel for
this phone (GPL, nothing copied).

Also in round 151: `scripts/mesa/b2l-target/b2l_same.h` makes its number the way XXH3 of xxHash does (Yann Collet, BSD-2-Clause):
the idea and the order of the steps, written anew. The NFC controller's address, pins, times and clock are facts from the phone's
device tree and Samsung's published kernel (GPL, nothing copied); the order of its first words is that of Samsung's public HAL
(`android_hardware_samsung_nfc`, Apache-2.0, nothing copied), and so are the four things of the chip's own that round 177's reader of
tags (`userspace/nfc27`) needs; how Android's stack (`system/nfc`, Apache-2.0) reads the messages of NCI 1.0 was read beside the NFC
Forum's words, nothing copied. The headphone jack's and the amplifiers' protection's registers
are facts from the same kernel; the protection program itself is the vendor's and is not here.

Round 177, the unlock code (`docs/passcode.md`): no line of others is in it. The commands of AppleCredentialManager were read from iOS's own library and
compared with TongHuaQWQ/MinimalAppleACM (BSD-2-Clause-Patent); how keybagd changes a code, that securityd deletes an item whose key is "damaged", and that
SpringBoard may not take its unlock back, with Scion-Project's documents (MIT-0); UniXNU/AppleKeyStoreState (BSD-2-Clause-Patent) was read for the choice
between it and an engine of our own. Argon2id, AES, the key wrap, HKDF and GCM are written from their standards (RFC 9106, FIPS 197, RFC 3394 and 5649,
RFC 5869, SP 800-38D). The place of the chip's number is a fact from Samsung's published kernel (GPL, nothing copied).

Round 179, files sealed under the code (`docs/vault.md`): no line of others is in it. AES-XTS is written from IEEE 1619 and the processors' manuals; its test
has that standard's vector 10. The counts of cycles in the document are those that OpenSSL's `aesv8-armx.pl` (Apache-2.0) publishes, nothing copied.

Round 182, `xnu-overlay/osfmk/arm64/b2l_wifi_cell.h`: the layouts of the direct link's action frames are those of Owly's specification
(`docs/SPEC.md` 3.2 to 3.4, [t4t5/owly](https://github.com/t4t5/owly), MIT), written anew in C; no line of its program is here. What a plain card's ad-hoc
cell can do for it was learnt there too. OWL and Nexmon (GPL) were not read for it. The forms of `actframe` and of the event before a received
frame are facts from Samsung's published driver (GPL, nothing copied) and from the firmware file.
