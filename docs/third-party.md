# Code from other projects in this tree

Each file keeps its own notice; this is the list. Nothing here is Apple's or
Samsung's, and no binary of another project is used: everything is built from
these sources by this repository's own workflow.

| Where | From | Licence |
| --- | --- | --- |
| `xnu-overlay/iokit/Kernel/arm/B2LBluetooth.cpp`, `B2LAudio.h`, `b2l_soc.h` | malthiscode/ios-b1lte, branch `ios-27` at 8063f4d (the Galaxy S10 itself) | BSD-2-Clause |
| `userspace/b2l-bluetool.c` | the same (its `userland/bluetool`) | BSD-2-Clause |
| `userspace/hakios-audio/` | HakiOS's audio plug-in (oosexgang/hakios-xnu-kernel), with ios-b1lte's changes for this phone | APSL 2.0 (`LICENSE.APSL-2.0.txt` there) |
| `userspace/camera27/` | Scion's camera library (Scion-Project/hackios-xnu-kernel), as ios-b1lte builds it | MIT, MIT-0 where a file says so (`NOTICE`, `LICENSE.MIT.txt` there) |

Facts only, no code: `scripts/mesa/b2l-target/b2l_ycc.h` (how Metal's
two-plane YCbCr formats read a surface) follows what Scion measured on Apple
GPUs and wrote down in the comment of its `mali-metal/src/ycbcr.h` (MIT, in
ios-b1lte's `gpu/scion27`); the arithmetic and the code are this tree's.

Likewise facts only: that iOS looks for a `flash` property in `/product/camera`
and for `camera-front` and `camera-rear` in `/arm-io/isp` (round 127,
`uefi/XnuLoader/DeviceTree.c`) is in ios-b1lte's and Scion's device trees;
what each one is for was read here in MobileGestalt's logic.

What this tree changed in them is marked "S10 port" in the files. The designs
of `xnu-overlay/bsd/kern/b2l_exec_devices.h` and `b2l_hakios_dev.h` follow
ios-b1lte's `b2l_exec_bluetooth.h`, `b2l_exec_camera.h` and
`b2l_audio_seed.h` (BSD-2-Clause); the device names and their protocols are
HakiOS's and Scion's.

Not taken from ios-b1lte: its Wi-Fi driver and its display code (other
licences), its microphone, camera sensor, autofocus and scaler drivers (they
need its PMIC and battery-bus code, which this tree does differently), and any
of its prebuilt payloads.
