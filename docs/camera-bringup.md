# The cameras

Round 144. **Written and tested on a computer only: no camera has been
switched on by this kernel yet.** Until now iOS's Camera app showed a test
pattern. The way from the sensor to `/dev/hakios-camera` is ios-b1lte's, seen
working on this phone's model with the wide camera
([third-party](third-party.md)); the picture is made from it by Scion's library
in cameracaptured, which was here already (`userspace/camera27`).

| Piece | File |
| --- | --- |
| The driver: power, sensor, link, DMA, exposure, lens | `xnu-overlay/bsd/dev/b2l_camera.c` |
| What is known of the four cameras, as plain C | `bsd/dev/camera/b2l_cam_model.h` |
| The sensors' register tables: their place and the script that fills it | `bsd/dev/camera/b2l_cam_slot.h`, `scripts/attach-camera-tables.py` |
| The power chip shared with the flash LED | `iokit/Kernel/arm/B2LTorch.cpp`, `b2l_s2mpb02_model.h` |
| `/dev/hakios-camera` | `bsd/kern/b2l_hakios_dev.h` |
| The picture, exposure, white balance and focus | `userspace/camera27/camera_isp.c`, `camera_device.c` |
| Tests | `tests/test_camera_model.py`, `test_camera_slot.py`, `test_camera_driver.py`, `test_camera_isp.py` |

## The four cameras

| | Sensor | Identity | Link | Picture taken | What has been seen, and by whom |
| --- | --- | --- | --- | --- | --- |
| Wide | S5K2L4 | 0x20C4 | CSIS0 | 2016x1512 | everything, by ios-b1lte: frames in iOS's viewfinder, exposure, focus |
| Telephoto | S5K3M3 | 0x30D3 | CSIS2 | 2016x1512 | that it answers with its identity (ios-b1lte); no frame |
| Ultra-wide | S5K3P9 | 0x3109 | CSIS1 | 2304x1728 | the same |
| Front | S5K3J1 | 0x30A1 | CSIS2 | 1824x1368 | nothing, by nobody but Samsung's kernel |

The front one is the S5K3J1 by the phone's own device tree. Its numbers (pins,
supplies, the order they come up in, the link's rate) are Samsung's driver's and
the device tree's; its identity is what a Linux driver for the same chip expects,
so a front camera that answers with another one is refused, and the log says
which.

Telephoto and front share the third link through a switch (gpg4-3). One camera
is on at a time.

## The way of a frame

The sensor is told its registers over a bus driven by the pins, sends RAW10 over
four D-PHY lanes to the camera link, and the link's DMA writes it, 16 bits a
pixel, into a ring of four frames. What this tree does its own way:

- **Memory.** The DMA goes through the domain's SysMMU, as the video block's
  does here: 24 MB in any pages, taken when the camera is opened and given back
  when it is closed. ios-b1lte needs it in one piece below 4 GB, which was not
  there any more when Camera was opened, so it is kept from the boot on.
- **Waiting.** The reader sleeps until the frame is due and then looks twice a
  millisecond, rather than spinning.
- **Exposure.** What a sensor is told shows two frames later. A frame says the
  exposure it was taken with, not the one written last; told the new one too
  early, the auto exposure corrects twice. No frame is longer than 400 ms, though
  the sensors' registers would take 1.5 seconds: a reader gives a camera up after
  one second.
- **A copy overtaken.** The ring goes round in four frames. If copying one out took
  as long as three, a part of a newer one may be in it: it is not given, and the
  next read has a whole one.
- **Pins and the power chip.** The banks are shared with the hub, Wi-Fi's power,
  the torch and Bluetooth, so they go through the one lock (`b2l_pins_rmw`). The
  S2MPB02's bus has a lock of its own now, and lets the cameras write only their
  supplies, each at the one voltage the device tree gives it, or off.

## The register tables

A sensor needs some thousands of register values, which are Samsung's. They are
not in the repository nor in a public build. `scripts/attach-camera-tables.py`
finds them in the owner's own original kernel by their shape (threes of register,
value, bytes, with the markers of a burst and of a pause), checks a mode's table
for the size and the timing it has to have, and the whole of each by its SHA-256.
In the owner's backup (G973FXXUHHXJ1) it finds the nine it wants:

| Sensor | Table | Entries | SHA-256 |
| --- | --- | --- | --- |
| S5K2L4 | patch | 2009 | f02e0510... |
| S5K2L4 | global, mode | 472, 214 | 674f7129..., 81ef3190... |
| S5K3M3 | global, mode | 456, 55 | 99d4cd90..., 5a159476... |
| S5K3P9 | global, mode | 328, 53 | b6dd70e6..., e187cefe... |
| S5K3J1 | global, mode | 228, 356 | af2e9518..., bebbeae9... |

50,196 bytes of the slot's 65,536. An image without them is an image as before:
no camera is powered and the test pattern is shown.

```
python3 scripts/attach-camera-tables.py --check backup/boot.img
python3 scripts/attach-camera-tables.py --boot boot-wifi-bt-mfc-shub.img \
    --kernel backup/boot.img --output boot-wifi-bt-mfc-shub-cam.img
```

The step goes after the sensor hub's and before the image is padded.

## What keeps the phone safe

- Nothing is touched at boot, nor in its first 45 seconds: cameracaptured looks
  at its cameras at every start of iOS, and is told to come back.
- The panel's power domain, which feeds the cameras', and the cameras' own are
  looked at before any register behind them. If the panel's is off, not now
  (EAGAIN, and no failure is counted).
- **The mark on the disk** (`/usr/local/lib/.b2l-camera-N`) is there while a
  sensor this kernel has not seen through is switched on or off. A start or a
  stop that ended, well or badly, puts back what was there before; only two
  seconds of frames and the stop after them write "done". So a phone that hangs
  leaves the mark, also when an earlier start of the same boot had failed in good
  order, and after two that never ended this kernel leaves that sensor alone.
- Every wait ends. Whatever fails, all that was switched on is switched off. The
  wide and front cameras are tried three times in a boot, the others once: the
  reader gets EAGAIN while there is another try, after a tenth of a second, and
  EIO when there is none. Two seconds of frames forgive the failures before them.
- **Supplies found on.** The cameras' supplies are nobody else's (the device tree
  gives them to no other part, and lets none be on by itself), so one found on at
  its own voltage was left by a restart that cut a camera off: by the keys, or
  after a panic. They are looked at once in a boot, at the first start or two
  minutes after the kernel's, and switched off; one still on when a camera needs
  it is off with that camera. One at another voltage is not touched, and the
  camera that needs it is refused. BUCK2 with one of its two bits set is switched
  off before it is told its voltage.
- **The power domain** is switched off again if this driver switched it on, in
  Samsung's order (the monitor's call, then the power). If the monitor does not
  let it go it stays on; if it is neither usable nor off, no camera until the
  next boot.
- A DMA that does not stop keeps its memory, and there is no camera until the
  next boot.
- Nobody reads for five seconds: off.
- **The phone goes off or restarts:** `b2l_camera_quiesce` says so, wakes whoever
  waits for a camera, who switches it off, and waits for half a second at most.
  After a panic it is not called: a camera's registers may be what brought the
  kernel down, and the next boot looks at the supplies.
- `/dev/hakios-camera` is open to all, so that cameracaptured has it; an app
  that opens it itself, without iOS's question to the user, is refused, and so is
  a program the kernel cannot name.
- The sensors' and modules' EEPROMs are neither written nor read.

## Boot arguments

| Argument | |
| --- | --- |
| `b2l_camera=0` | the test pattern, no camera powered |
| `b2l_camera_lenses=` | the sensors offered, a bit for each: 2 wide, 4 front, 8 ultra-wide, 0x10 telephoto. 0x16 by itself |
| `b2l_camera_rear=N` | the back camera's frames from sensor N (3: ultra-wide, 4: telephoto), to look at one in the Camera app |
| `b2l_camera_focus=0` | the lens motors are left alone |
| `b2l_camera_bayer=` | the order of the colours: 0 RGGB, 1 GRBG (by itself), 2 GBRG, 3 BGGR |
| `b2l_camera_black=` | the black level, 64 by itself |
| `b2l_cam_ios=0` | as before: neither camera nor flashlight for iOS |
| `cam_early=1` | the library reads the camera as soon as cameracaptured starts, as before this round |

## Colours

Samsung's drivers say for all four sensors that the first line begins with green,
then red (GRBG). The black level of 64 is an assumption: usual of these sensors
at 10 bits, in no source that was read. Both can be checked in the log: a frame's
means over the four places of the cell are written for the first two frames, the
60th and every 1800th. With a finger over the lens they are the black level. With
the camera on a red thing the second is the highest, on a blue one the third, if
the order is GRBG.

## Speed

There a frame took 40 to 50 ms of processor time: 4 to copy it, 5 for the
statistics, 38 for the picture. The picture was made pixel by pixel with a square
of neighbours each. Here it is made plane by plane in lines the compiler turns
into vectors, with the colour worked out once a cell: on a PC, one thread,
2016x1512 to 1572x1178, 6.3 ms instead of 16.6, within one step of 255 of plain
sums. What that makes on the phone is not measured; by the same ratio it would be
about 15 ms of the 38, under the 33 of a frame with the rest.

ios-b1lte's scaler driver (the MSCL block, 2.6 ms for a picture of 1440x1920) was
not taken: it scales a finished picture and does not do the part that costs, which
is colour from RAW.

## What fails, and how

- **Photos and video.** There is no JPEG, scaler or video encoder service of the
  kind iOS asks for, so the shutter and recording end with iOS's own error. That
  is outside this driver, and nothing here answers in their place. A frame kept by
  the driver for a photo (command 2) is refused with ENOTSUP.
- **Lenses.** iOS 27 is offered one back camera. From 2x on the library asks for
  the telephoto; the picture stands still for about a second while one sensor goes
  off and the other comes on. If the telephoto does not start, the wide camera
  comes back, magnified, and it is not asked again in that boot. The ultra-wide
  has no button (0.5x): `b2l_camera_rear=3` shows it in the wide one's place.
- **Two cameras at once**: not possible with one ring; the last one asked for is
  the one that is on.
- **Optical stabilisation**: not driven. A small processor of its own does it
  under Android; here the lens is left as it hangs, as in ios-b1lte.

## What to look for in the log

`B2L CAMERA:` lines, in the order a good start has them:

1. `9 register tables, 50196 bytes; sensors offered 0x16...` at the boot. `no
   register tables in this image` means the script was not run.
2. `supplies as this boot finds them (a bit each): on 0, switched off 0; ...`, once,
   two minutes in or when Camera is opened before. Anything but 0 after `on` means
   that a restart had left a sensor under power.
3. `clocks: bus mux ... SysMMU version ..., translates`, when Camera is opened.
4. `wide S5K2L4 on: 2016x1512...`, with whether the lens motor was found.
5. `frame 1 after ... ms, slot ...`, then `a cell's means`.
6. `off (...)`: how many frames were given, how many came late, the errors of the
   link and of the DMA.

A start that fails says at which step (a supply, `identity ... want ...`, a table's
entry, `no frame in a second`) and writes the link's, the PHY's and the DMA's
registers (eight times in a boot at most). `TWO STARTS OR STOPS OF CAMERA N NEVER
ENDED` means that the phone hung twice with that sensor, `A SUPPLY MAY BE LEFT ON`
that a power chip did not take the last word.

## Found on the way

- `B2LTorch.cpp` and `B2LBluetooth.cpp` changed shared pin banks without the lock:
  a write of one could undo the other's. Corrected.
- The S2MPB02's bus had no lock. Corrected.
- cameracaptured read the camera at every start of iOS, with nobody looking.
  Corrected (`cam_early=1` for the old way).
- The auto exposure waited for ever for an exposure the kernel had held to the
  sensor's limits. Corrected.
- The picture took the black level written in the library, not the frame's own.
  Corrected.
- A worker of the library that ended by itself, after a fault, left its stream
  marked as running: iOS's next start made no worker, was told that all was well,
  and no frame came until cameracaptured was started again. Corrected.
