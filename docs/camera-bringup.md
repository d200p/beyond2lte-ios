# The cameras

Round 144, run on the phone in boots 151 and 152 with build 138: the front camera
gives frames (its first by anybody but Samsung's kernel), the wide one three in
boot 151 and none in 152, and the viewfinder stayed black.
[What was wrong](#boots-151-and-152) is corrected in the next build, **tested on a
computer only**. Until round 144 iOS's Camera app showed a test pattern. The way from the sensor to `/dev/hakios-camera` is ios-b1lte's, seen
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
| The picture on its way to the viewfinder | `userspace/camera27/camera_transfer.c`, `camera_transfer_check.h`, `m2m_core.h` |
| Tests | `tests/test_camera_model.py`, `test_camera_slot.py`, `test_camera_driver.py`, `test_camera_isp.py`, `test_camera_transfer.py`, `test_metal_shown.py` |

## Boots 151 and 152

The front camera gave 381 and 196 frames, iOS's session ran and the pictures
reached the preview's scaler; nothing came to the screen.

| Seen | Why | Now |
| --- | --- | --- |
| Viewfinder black, no error from iOS | CMCapture asks for a Metal device as it builds the preview, and without one it leaves the viewfinder out and calls that a success. cameracaptured was "not shown the device" | `b2l-metal.c` shows it the device, only while it runs with the camera library (`b2l_metal=2`, as by itself) |
| The same, one step further on | iOS holds a picture to what its scaler can enlarge, and asks Apple's scaler driver, which is not here: 0 times, so an empty rectangle | The library answers 16 for that 0 |
| Not known yet: whether VideoToolbox's transfer into the viewfinder's surface is right on this GPU | It has no scaler block; its Metal way was never seen here | The library looks at the first results. Two that are right: iOS's way is kept. Two wrong ones or three errors: the processor makes them all, with ios-b1lte's scaler core on four threads |
| Wide camera "no answer at 0x10" in boot 152, but not in 151 | Samsung's kernel keeps the S2MPB02's BUCK1 (1.3 V) and buck-boost on always; iOS's side left them as found. In 151 the recovery's Linux had run just before, 152 was a start from nothing (BUCK2 and the flash block at the chip's own defaults). The wide camera's cores are taken to hang on BUCK1: **an inference, not measured** | Both are put on as under Android before a camera starts, and stay on |
| Wide camera "does not begin to stream" at the first try of boot 151, well at the second | Not known | Samsung's 23 ms after the reset instead of 3; 300 ms between two tries instead of 100; a failed start writes every supply, the pins and the clock to the log |
| 275 of 381 frames "late" | Two things. The reader slept to a millisecond before a frame's end, and iOS lets a sleeper lie up to a millisecond longer. And a frame found ended already had its own beginning taken for the next one's, so **the frame before it was given again** | Woken 3 ms before; the DMA's pointer says whose beginning it is; two frames never have the same time |
| 1.5 to 3.7 s from tapping to the first frame | The registers told over a bus driven by the pins, at some 120 kHz | Half a clock is 1 us instead of 2; Samsung runs these buses at 400 kHz and 1 MHz |

What is no fault: "graph finished starting with error" ends in error 0, and
FigMotionProcessingUtilities' -12780 and -12783 are of the lens's data beside each
frame, which the callers do without.

## The four cameras

| | Sensor | Identity | Link | Picture taken | What has been seen, and by whom |
| --- | --- | --- | --- | --- | --- |
| Wide | S5K2L4 | 0x20C4 | CSIS0 | 2016x1512 | everything, by ios-b1lte: frames in iOS's viewfinder, exposure, focus |
| Telephoto | S5K3M3 | 0x30D3 | CSIS2 | 2016x1512 | that it answers with its identity (ios-b1lte); no frame |
| Ultra-wide | S5K3P9 | 0x3109 | CSIS1 | 2304x1728 | the same |
| Front | S5K3J1 | 0x30A1 | CSIS2 | 1824x1368 | frames, here (boot 151): 30 a second, the lens motor found, no error of the link |

The front one is the S5K3J1 by the phone's own device tree. Its numbers (pins,
supplies, the order they come up in, the link's rate) are Samsung's driver's and
the device tree's; its identity is what a Linux driver for the same chip expects,
and what this phone's answered. Another one is refused, and the log says which.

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
  supplies, each at the one voltage the device tree gives it, or off; and what
  Samsung's kernel keeps on, BUCK1 at 1.3 V and the buck-boost, on and never off.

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
- The sensors' and modules' EEPROMs are never written. (Read since round 171: below.)

## Boot arguments

| Argument | |
| --- | --- |
| `b2l_camera=0` | the test pattern, no camera powered |
| `b2l_camera_lenses=` | the sensors offered, a bit for each: 2 wide, 4 front, 8 ultra-wide, 0x10 telephoto. 0x1e by itself, 6 for the two of before |
| `b2l_camera_app=N` | the Camera app: 3 told of the cameras there are, Video too (by itself since round 149), 1 without Video, 0 Apple's own answers |
| `cam_turned=MASK` | the sensors mounted turned by half, a bit for each. 4 by itself: the front one |
| `b2l_camera_rear=N` | the back camera's frames from sensor N (3: ultra-wide, 4: telephoto), to look at one in the Camera app |
| `b2l_camera_focus=0` | the lens motors are left alone |
| `b2l_camera_iris=` | the wide lens's two apertures: 1 used, and tried 50 s after the start (by itself), 2 without that test, 0 left alone |
| `cam_hdr=0` | no darker frame for what is white in a photograph |
| `cam_hdr_film=` | films in HDR: 1 offered, for who turns them on in Settings (by itself), 2 on for who has not chosen, 0 not offered |
| `cam_look=0` | a photograph without its own black, contrast and sharpness, and with its lights as pale as the curve leaves them, as before round 170 |
| `cam_super=0` | a photograph's missing colours guessed from its neighbours alone, not from what the other frames saw there, as before round 170 |
| `cam_stage=0` | a frame's pictures drawn by the thread that reads the next one, as before round 152 |
| `cam_pool=N` | the threads that draw the viewfinder's pieces: 7 by itself, 0 dispatch's, as before round 154 |
| `b2l_camera_bayer=` | the order of the colours: 0 RGGB, 1 GRBG (by itself), 2 GBRG, 3 BGGR |
| `b2l_camera_black=` | the black level, 64 by itself |
| `b2l_cam_ios=0` | as before: neither camera nor flashlight for iOS |
| `cam_transfer=` | the viewfinder's transfers: 2 made by the processor (by itself), 1 iOS's first and looked at, 0 left to iOS; the cut-outs for the search of codes stay off the GPU with 1 and 2 |
| `cam_codes=` | the reader of QR codes: 1 its algorithm 2, on the processor (by itself), 0 iOS's choice, a neural network |
| `cam_scale=0` | a photograph's cutting and scaling left to VideoToolbox, which cannot do it: no photographs |
| `b2l_metal_apps=-cameracaptured` | cameracaptured without the Metal device, as before: no viewfinder |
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

- **Video.** Offered in the Camera app since round 149, never seen to work: a
  1920x1080 format at 30 a second cut and scaled from the photo stream's frames
  (`b2l_cut_profile`), the presets High and 1920x1080 on it, and iOS's software
  encoders. To read after a try: what cameracaptured says from the press of the
  button on (`FigCaptureMovieFileSink`, `VTCompressionSession`). A frame kept by
  the driver for a photo (command 2) is refused with ENOTSUP. Photographs: see
  round 148 below.
- **Lenses.** The ultra-wide and the telephoto are cameras of their own since
  round 148 (below). With `b2l_camera_lenses=6` iOS 27 is offered one back camera,
  as before; with 0x16 the telephoto comes in by itself from 2x on.
- **Two cameras at once**: not possible with one ring; the last one asked for is
  the one that is on.
- **Optical stabilisation**: since round 168 for the wide camera (at the end of this page); the telephoto's lens is still left as
  it hangs.

## What to look for in the log

`B2L CAMERA:` lines, in the order a good start has them:

1. `9 register tables, 50196 bytes; sensors offered 0x16...` at the boot. `no
   register tables in this image` means the script was not run.
2. `supplies as this boot finds them (a bit each): on 0, switched off 0; ...`, once,
   two minutes in or when Camera is opened before. Anything but 0 after `on` means
   that a restart had left a sensor under power.
3. `clocks: bus mux ... SysMMU version ..., translates`, when Camera is opened.
4. `BUCK1 as found 58 40: on now, and it stays on` (after a start from nothing), or
   `on` (after the recovery), and the same of the buck-boost.
   `wide S5K2L4 on: 2016x1512...`, with whether the lens motor was found and how
   long it took to tell it.
5. `frame 1 after ... ms, slot ...`, then `a cell's means`.
6. `off (...)`: how many frames were given, how many were found ended already
   (`late`: a few), the errors of the link and of the DMA.

And of the viewfinder, in cameracaptured: `M3: cameracaptured shown the device too,
for the viewfinder`; `the scaler's greatest enlargement is 0 x 0 (no scaler here): 16
taken`; `B2L transfer 1: ...`, with the two rectangles, the verdict (right, flat,
turned, wrong), who made it and in how many microseconds.

A start that fails says at which step (a supply, `identity ... want ...`, a table's
entry, `no frame in a second`) and writes `did not start: supplies ...`, each
supply's register as it reads then, and the link's, the PHY's and the DMA's
registers (eight times in a boot at most). `TWO STARTS OR STOPS OF CAMERA N NEVER
ENDED` means that the phone hung twice with that sensor, `A SUPPLY MAY BE LEFT ON`
that a power chip did not take the last word.

## Round 147: slow, late, dark and upside down (boot 154)

Both cameras were seen by the user in iOS's viewfinder. What was said of them, and what was behind it:

- **Opening and changing were slow**: 3.3 to 3.7 s for the wide camera, 1.5 s for the front one, nearly all of it spent telling
  the sensor its registers. Every bit of the bus was followed by `delay(1)`, and here `delay()` sleeps: a microsecond asked for
  is eighteen. The bus now waits by looking at the clock (`rest_ns()`: 0.7 us a half bit for the sensors, 2 us for the lens,
  5 us for the power chips). Expected 0.2 to 0.3 s and 0.1 s; not measured on the phone yet.
- **The first pictures came late**: iOS tried its own transfer into the viewfinder first, 1.9 s, before ours. Ours is now made
  from the first (`cam_transfer=1` for iOS's first).
- **Focus was slow**: 13 to 20 moves of the lens, and a second and a half of waiting before each search. `camera_af.h` measures
  while the lens walks, and goes to the top of the curve through the three sharpest places: 22 to 34 frames in the tests, where
  it took 39 to 67. Before a wall it looks once, and again only when there is more to see.
- **The slider of the brightness did nothing**: iOS sends it as ExposureBias, in 256ths of a factor, and nobody read it. Now the
  exposure follows it, from the next frames, and also the place tapped (AEWindowParams) and the lock (LockAENow). What the
  frames say of the exposure and the focus is what they are.
- **The front camera stood upside down**: its sensor is mounted turned by half, and only the back one's table said so.

Tests: `tests/test_camera_driver.py` (the faster bus, against the sensors' minimum times), `test_camera_af.py`, `test_camera_ae.py`.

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

## Round 148: the shutter

Every photograph of boots 151 to 156 was lost after it had been taken. The
sensor's picture (4032x3024, 420f) reached cameracaptured whole; 45 ms later
`BWStillImageScalerNode` cut it to what the viewfinder shows and gave it to a
`VTPixelTransferSession`, which found nobody to scale it: `BuildChain: Failed`,
-12902, and -11800 in the app. An iPhone has a scaler chip for this; VideoToolbox's
code for the processor only copies between pictures of one size.

`userspace/camera27/camera_scale.c` stands at the entry of
`VTPixelTransferSessionTransferImage`, in cameracaptured only. iOS goes first.
When it cannot, the processor does it (`camera_scale.h`, over the same
`m2m_core.h` as the viewfinder's): the session's source and destination
rectangles, 4:2:0 to 4:2:0 or to the BGRA of the preview, a file's small picture
(25 times smaller) by a step of 8. What it cannot do ends with iOS's own error, as
before. The function's first four instructions are compared with 24B156's; any
others and nothing is touched.

The rest of the way is iOS's: it asks for a JPEG, and CMPhoto has its own encoder
for the processor (`__encodeSW`), which it takes when there is no
`AppleJPEGDriver`. **Not seen on the phone yet:** how long that takes for 12
megapixels, and whether Photos then keeps the file. In the log: `B2L scale 1: ...
iOS could not (-12902), the processor did (0), NN ms`.

## Round 148: the four cameras in iOS

What was said before of a "2x button" was wrong: there were no zoom buttons at all.
The Camera app asks AVGestalt what the model can do, this phone names no model,
and every answer was no, the back camera included (300 to 600 lines a boot,
"change to mode Photo with an unsupported device").

- **The kernel** offers all four sensors and says so in `kern.b2l_camera_lenses`.
- **cameracaptured** (`camera_lenses.c`, `camera_device.c`) makes a camera of each:
  back 26 mm, front, telephoto 52 mm, ultra-wide 13 mm. Neither of the last two has
  ever given a frame in this port. A lens that does not start gives the wide
  camera's frames in its place, cut to the same view; one that brings
  cameracaptured down twice is not offered again under that kernel (a mark in its
  temporary folder, taken away after 30 good frames).
- **The Camera app** (`userspace/b2l-camera-app.h`, in the library every app has)
  is told which cameras there are and where one takes over from another. There is no
  "triple camera": the app has a case for lenses that are cameras of their own, and
  then changes camera itself when the zoom passes 0.5, 1 and 2.
- Video is taken out of the list of modes until something records it.

To be seen on the phone: whether the two sensors start, which way up they are
(`cam_turned`), and whether the buttons change them. In the log: `B2L lenses:`,
`B2L CAMERA APP:`.

Tests: `test_camera_lenses.py`, `test_camera_app.py`, `test_camera_driver.py` (four
cameras, one after another), `test_kbd_library.py` (the app's part, on a Mac).

## Round 148: what the pictures look like

There is no colour tuning of the S10's four sensors to be had, and until now that
meant none: a sensor's red, green and blue overlap, so everything looked washed
out, and the corners stayed as dark as the lens leaves them.

- **Colours and corners** (`isp_general()`): the matrix that is typical of a phone's
  sensor of these years, half of it in the dark, and corners raised 1.4 times, about
  half of what such a lens loses. In the viewfinder too.
- **Tones** (`isp_tone()`): where the exposure is held back for something bright, the
  darks are raised by as much as that took from them; a little more contrast.
- **Photographs** (`camera_still.h`): green along the edges and not across them, the
  other two as differences from it, noise lessened by how much of it there should be,
  broken sites put right, sharpened, scaled by a cubic. Beside a made-up scene that
  is known at every point (`tests/test_camera_still.py`), the error in brightness is
  half of what it was and in the colours a tenth.

A photograph is still made of 2016x1512 sites: the sensors are read two by two.
Their whole 12 megapixels need another mode, which has not been tried.

## Round 148: QR codes

The Camera looked for codes all the time and never found one: in boot 156, 244
pictures and 244 times `None allowed compute device types`. The Camera's
`BarcodeScanner` asks Quagga, iOS's reader of codes, for its algorithm 3.0. That
one finds the codes with a neural network and by itself allows only the neural
engine and the GPU; here cameracaptured has neither for it. Below 3.0 the same
library uses no network at all and does everything on the processor. In
cameracaptured `MRCDecoderCreateWithOptions` now gives 2.0 to whoever asks for
3.0 or more (`camera_transfer.c`). To be seen on the phone: the log's
`B2L codes: a reader of codes, algorithm 3.0 asked for, 2.0 given`, no more
`MRCErrorDomain`, and the yellow frame with the link when a code is shown.

## Round 149: the colours, and a sharper viewfinder

Until now all four sensors had one colour matrix, "typical of a phone's", and a white balance that started from no gains and only
looked at what was nearly grey with the gains it had. By daylight it never got there: a colour chart came out up to 168 steps of
255 off in its greys (`tests/test_camera_colours.py`, which has the old way beside the new).

- `camera_sensors.h`: what Samsung publishes of each sensor, under daylight and a filament lamp. `isp_own_tuning()` makes from it
  the line of the lights people use (2300 to 10000 K) as this sensor sees them, and the matrix to sRGB, between the two by the
  light's temperature. A check from the phone: 1.19 and 2.16 measured under the lamp at home, 1.16 to 1.27 and 2.14 to 2.33 made here.
- The white balance looks for a heap, not for a mean: which light would make the most of the picture grey, the bluer of two heaps
  nearly alike (wood and skin are warmer than white), no lamps where there is as much light as outdoors. The first frame at once; a
  change of camera keeps the light. The chart: the light within 1 %, the patches 1 to 7 steps off.
- The preview was one point for four of the sensor's pixels, 1008x756, blown up. The green pixels' own detail is added to its
  brightness (`detail_row()`, `fine_row()`): lines two pixels wide have a quarter more contrast. About 5 ms more of one core of the PC a frame.

Not yet: the lens shading of these lenses (the same gentle one for all), the sensor's full 12 MP mode, several frames merged into one.

## Round 149: the processor's own bus controllers

In boot 157 the wide camera took 874 ms to be told its registers, the greater part of what opening it takes, with a processor
kept at it. The wide, ultra-wide and front camera now use the controllers the stock phone uses (HSI2C at 0x10860000, 0x10870000 and
0x10880000, as in Samsung's `i2c-exynos5.c`), fed from the 26 MHz crystal: 867 kHz, and bursts of up to 60 bytes a message. The
telephoto's is another block's, on another clock, and stays by hand, as the lens motors and the S2MPB03.

Those registers had never been read on this phone: the first opening of a boot looks at them behind a mark
(`/usr/local/lib/.b2l-camera-bus`), before any camera's own. A controller that does not take its settings, does not reach a sensor
that answers by hand, or stops in the middle of a table is left alone for the rest of the boot, and the pins are driven by hand as
before. `b2l_camera_bus=0` never touches them. Lines: `bus controller 0: ... used`, `... ms to tell it by its bus controller`.

## Round 149: a photograph out of several frames

The worker keeps the last five frames before the one at hand (nothing is copied: the next one is read into the oldest's place). At
the shutter up to six, four in good light, are laid over each other and made one (`userspace/camera27/camera_merge.h`, from the
published method of Hasinoff and others, 2016): tile by tile, each colour apart, averaged where they differ by noise only and left
as the first one has it where something moved. `camera_still.h` goes on from there and takes off only the noise that is left.
Against the made-up scene of the tests, one frame's error being 100: in a field without edges 43 in a room and 56 in the dark;
nobody who walks through leaves a ghost. Not seen on the phone yet. `cam_merge=1` goes back to one frame.

Lines: `6 of 6 frames made one in N ms, like number K: the noise's square is P% of one frame's, measured X times what was reckoned;
moved M sites`. X is worth reading: it says how far `STILL_GRAINS` and `STILL_READ`, which are reckoned, are from this sensor.

Still missing: each lens's own shading, the sensor's true 12 megapixel mode, and frames of different exposures for bright skies.

### One start that failed, and a lens gone for the day

Boot 157, after two hours: the telephoto "did not start" and was refused until the next boot. The S2MPB02 had taken the write and the
I2C controller had said so (`int=0x80`, both FIFOs empty); the thread that waited had been kept away for more than its 20 ms and looked
at the clock before it looked at the bus. `B2LTorch.cpp` and `B2LBattery.cpp` look once more when the time is up (as `B2LInput.cpp`
does since long), and a lens that has given frames in this boot may fail three times, like the wide camera, instead of once.

## Round 150: why no photograph was saved (boot 159)

With build 143 the shutter worked, six frames became one in 0.3 s, and nothing reached the album. The still image scaler asked
VideoToolbox for `504*4032,0 3024*4032x3024*3024` of a picture of 4032x3024: a crop multiplied by the size twice.

- iOS measures the two rects of a frame's metadata differently. `ValidBufferRect` is in pixels, `FinalCropRect` in parts of the
  picture (0,0 1x1 is all of it). Both were given in pixels since round 126. Now the second is 0,0 1x1; `cam_crop_pixels=1` as before.
- The viewfinder had the same mistake: its scale came out as 1/1178 (`B2L stitch: scaleFactorApplied`). It should say 1 now.
- It is very likely why build 142's photographs were green too: a place outside the picture reads as 0, which is green.
- Whatever crop is asked, one from outside the picture gives its middle instead of losing the photograph (`cs_inside`), and says so.

To read: `B2L scale N: 4032x3024 '420f' 0,0 4032x3024 -> ...: by the processor`, and no `is asked of a picture of`.


**The film was lost for the same reason.** The recording ran for seven seconds and left a `.MOV` of 5 KB: "primary video: inf--inf". CMCapture's
pixel transfer node multiplies `FinalCropRect` by the picture's size as well, saw a source thousands of times too wide for 1920x1080,
and since a scaler goes down 16 times at most it wanted a picture in between of 30720x17280, for every frame. The kernel refused each
one ("B2L SURF FORMAT: '420v' 30720x17280 ... NOT MADE"). With the crop in parts of the picture there is nothing in between. What is not
known is whether the software HEVC encoder keeps up with 1080p. (Round 177: such films go to the video block,
[video-decoder.md](video-decoder.md).)

The one photograph that was saved in that boot is a corner of the scene, a few dozen pixels, enlarged to 4032x3024: the same mistake.

## Round 151: a film with its pictures and its sound

Boot 161 (build 144): the photographs are saved, from the main, the wide, the tele and the front camera, six frames made one in 0.35 to
0.43 s with the noise's square at 4 to 5 % of one frame's. A film of six seconds was saved too, 1920x1080, 87 frames, all green and
without a sound, and the time stood in the middle of the screen while it was taken. Three causes:

- **Green.** The film's pictures go through `BWPixelTransferNode`, whose session is one for turning (`VTPixelRotationSession`) even when
  it turns by nothing. Round 149 had led only `VTPixelTransferSessionTransferImage` to the processor; this one still went to
  VideoToolbox's Metal program, which says it did it and writes nothing (55 ms a picture on top: 14 a second instead of 30). Both of its
  doors, `...RotateImage` and `...RotateSubImage`, come to `camera_scale.c` now, turns and flips included. A picture that keeps its size,
  as a film's does, has loops of its own (`cs_same_run`). A session that names other colours is no longer left to iOS: the picture keeps
  its own names. `cam_scale=2` is round 149's again.
- **No sound.** The list of devices is cut to this phone's lenses (`b2l_cut_profile`), and the microphone is a device of that list. It is
  kept now, without stereo, spatial sound and wind removal. `cam_mic=0` leaves it out.
- **The time in the middle.** The Camera app puts it below the front camera, whose place it asks MobileGestalt for:
  `front-cam-offset-from-center` in the device tree, which was not there, and no answer is the middle of the screen. It is there now,
  from the hole's place in Samsung's own words (`uefi/XnuLoader/DeviceTree.c`).

Not tried on the phone. To read: "B2L film 1: 1920x1080 ... by the processor", "B2L profile: the microphone is kept"; then the .MOV itself:
sizes of its frames that change with the scene (boot 161: 218 bytes each), and a 'soun' track.

What the photographs still lack: the sensors are read at 2016x1512 and doubled, so there is no more detail than that in 4032x3024;
1/30 s is long for a hand; the wide camera's corners are dark (no shading table for each lens); no ISO nor focal length in the file.

## Round 152: daylight, the iris, the lights, and a quicker focus (boot 162)

Boot 162 (build 145): eleven photographs, most of them out of doors. Too dark, the ultra-wide's corners black, the focus slow, the
viewfinder jerky, and a photograph at 10x showed what 50x would. What was found, and what is done now; **none of it has been on the
phone yet**.

- **Dark.** The brightness was a fixed curve on a mean that a white sky pulls down. `isp_tone()` lays the curve by the picture itself:
  the level of what is not sky (`key`), a gain for each part of the picture (up to 2.5), and only as much of it as the noise allows.
  The user's own photographs, turned back into a sensor's levels and made anew: means of 74, 46, 71 become 114, 86, 110.
- **Corners.** A shading for each lens (`isp_own_tuning()`): 1.4 and 0.9 (wide), 2.8 and 1.0 (ultra-wide). Fitted by eye to those
  photographs, not measured on a grey field.
- **Zoomed twice.** iOS cuts the photograph's middle out itself; the camera did it too (`still_zoom()`).
- **The iris.** The wide lens has two apertures, f/1.5 and f/2.4, moved by a small processor (I2C 0x51 on gph0-4 and 5, beside the
  stabilizer it also drives, which is left alone). The kernel switches its two supplies, waits for it and tells it where to go
  (command 5); frames that were exposed while it moved say 0xffff and are shown to nobody. `isp_iris()` closes it when f/2.4 would do
  with 10 ms at the least gain and opens it again beyond 30 ms, with three seconds between two moves. `b2l_camera_iris=0` leaves it out.
- **Its test.** 50 seconds after every start, if no camera has been open: open, closed, open, slowly enough to be seen in the lens,
  and each time where the sensor beside its blades finds it. One that answers and does not move is not used in that boot: every
  exposure would be wrong by 2.6 times. `b2l_camera_iris=2`: without the test. In boot 163 it failed for want of the lens motor's 3.3 V,
  which moves the blades and which only a stream had on: the processor obeyed, the sensor said 16 each time. It is switched on now.
- **Two exposures in one photograph.** Where something is white in the picture, one more frame is taken with a quarter of the light
  (half, under a lamp that flickers), a tenth of a second before the photograph is made. `camera_merge.h` puts it where the
  others are full, and the picture's white goes up to eight times the sensor's, drawn into what is there from a third of white on.
  In the made-up scene, two thirds of it over the sensor's white, the levels there are off by 2 %, by 12 without it. `cam_hdr=0`.
- **The focus.** Three things. The lens was sought from one stop to the other: now between the places its maker wrote into the
  module's memory (I2C 0x50, on the motor's own bus; 194, 229 and 391 of 511 for far, half a metre and the nearest; the telephoto's
  280 and 343), with 50 to spare on the far side: out of doors it was sharpest 25 to 30 below its maker's place. The details it is judged by
  were four cells wide, and one step off the focus lost a sixth: two cells now lose two fifths, in good light. And a search that has
  seen the sharpness fall on both sides goes straight there: 15 frames on average for 22, 26 at most for 31.
- **Jerky.** Read, measured and drawn one after the other took up to 40 ms: 1185 of 2757 frames came to nobody. The drawing has a
  thread of its own (`camera_stage.h`), one frame behind. `cam_stage=0` as before.

To read: `the iris's test: ... it opens and closes`, `the iris to f/2.4`, `its lens, as its maker measured it`, `focus: the lens at ...
after N moves, M frames`, `and a darker one for the lights`, `the photograph's white is X times the sensor's`, and at the end of a
stream how many frames were late.

Still missing: 12 megapixels in one frame (the telephoto shows it most), a measured shading. (The stabilizer: round 168, at the end.)

## Round 153: every pixel, one light for all the lenses, and what iOS wants of each frame (boot 163)

Nothing of this has run on the phone yet.

- **Every pixel.** The viewfinder's frames are one pixel for four, and a photograph was made of them and blown up: 3 of the wide
  camera's 12 million, 4 of the ultra-wide's 16, 3 of the telephoto's 12, 2.5 of the front one's 10. A photograph is now made of four
  to six frames of the sensor's whole mode and a darker one. The kernel takes the sensor there and back while it streams, with the
  sensor's own registers only (`b2l_cam_slot.h`, `mode_to()`), into a ring of its own; the viewfinder stands still for about a
  quarter of a second and the picture is made on another thread. A mode that does not work costs one restart and is not
  tried again in that boot. Out: `b2l_camera_whole=0` (the kernel offers none), `cam_whole=0` (none asked for).
- **One light.** Each lens is a stream with a white balance of its own, and took the first frame it saw whole: the same street was 3770 K, then
  9986 K and 2856 K as the lens changed, and a photograph taken at once had a yellow or a cyan sky. A lens now starts under the light another
  one on the same side saw in the last half minute (but for the telephoto's word), and goes from there with time (`isp_light()`, `light_from()`). Fewer than 16
  levels above black say less, 4 say nothing: one level of error in the black is a tenth of them.
- **Two facts of each frame.** iOS wants `ISPMotionData` in every frame's metadata; without it it wrote five errors a frame (some 10,300 of the 52,800 of
  that boot) and left the frame without its lens's matrix. It is given with no samples in it, which is the truth. The lens's place too.
- **The iris** obeyed and did not move: its force is the 3.3 V of the lens motor, on only while a stream runs. The test waits for one.
- **Green in Photos** although the thumbnails were right: [Metal](metal-on-panfrost.md), Round 153. Not the new storage's doing.

To read: `every pixel: N frames of WxH`, `a photograph of ... made of a sensor's ...`, `the photograph is given, of every pixel`,
`camera N does not give every pixel`, `the light another lens has just seen`.

What of iOS's own processing can come: Deep Fusion, night mode and the portraits are programs for Apple's Neural Engine (`.hwx`),
machine code for a processor this phone does not have; Samsung's own takes only what Samsung's closed tools made. What
is in RawCamera with its weights in the clear (a U-Net for the sensor's mosaic, 20 MB) could run on the GPU: about 2,400
billion multiplications for 12 megapixels, 400 in its quarter version, so seconds for each photograph. Not tried.

## Round 154: the first minute, and the noise as it is (boot 164)

Boot 164 was the first with photographs of every pixel. The owner's words: much noise, burnt lights, no details, and a viewfinder that
goes by jerks for the first minute. Nothing of this has run on the phone yet.

- **The first minute.** 718 of the first 917 frames were late, 35 ms each where later they took 15. The threads that read and draw
  were born at priority 31, the pieces they hand out were held at 37 by iOS, which lets no daemon higher, and the interface runs at 47: with
  all eight cores busy after the start, they waited. They ask for 47 by itself now, as CoreMedia's own capture threads do, and the pieces go to seven
  threads of ours (`camera_pool.h`). Photographs stay at 37. `cam_pool=0`: the pieces to dispatch, as before.
- **What a frame costs.** The 15 ms in the log are of the clock, on eight cores: about 108 ms of processor, 75 to draw, 16 to turn, 5 to read, 5
  for the statistics, or 3.3 cores at 30 frames. (An iPhone has a block for it.) The step of the colours works in whole numbers now, eight cells
  at a time, 32 instructions a cell for 61: a quarter off the picture. Drawing it on the GPU would take most of the rest away; not begun.
- **The noise was thought four times too large.** One number was measured for all levels, never below a quarter of what was reckoned, and all
  four photographs were at that quarter: what was calmed as noise was the picture. It is measured level by level now (`merge_measured()`), in
  the quickest cosines of the tiles where nothing moved.
- **Every pixel in the dark too.** Above twelve times the gain a photograph was of one pixel for four. Now it never is.
- **Around lights.** Colours were made of sums of levels, and beside a lamp those are all the lamp's: pink and green dots. They are made of the
  levels' roots. In a room at night, where what is white is a lamp, the darker frame has an eighth of the light, not a quarter.

On scenes made of the owner's photographs, the error against the truth goes from 905 to 646 (a lamp in the dark), 1561 to 787 (a dark room), 2465 to
1066 (the telephoto in the dark), 861 to 473 (by day); the noise alone from 392 to 134 by the lamp. Fine detail kept in the dark: 54 to 64 %, for 10 to 35.

To read: `the viewfinder's pieces: 7 threads of ours, at 47`, and at the end of a stream how many frames were late.

## Round 155: a zigzag over the picture, and three photographs of four lost (boot 165)

What boot 165 showed. Nothing of what follows has run on the phone yet.

- **The zigzag.** The table of the wide sensor's whole mode (S5K2L4) turns on an exposure of their own for part of the pixels
  (register `0x021e`, 0x0100; the viewfinder's table has 0), and a photograph came out with every other step of the pattern nearly
  black. The log had said it: `a cell's means 65 100 / 124 133` with the black at 64. Samsung's driver puts that register to 0
  at each exposure unless its own wide-range mode is on; ours never wrote it. It does now (`struct b2l_cam_whole`, `alike`). The other
  three sensors do not turn it on in the tables of the phone.
- **Lost photographs.** Three of four were asked for just before another lens was chosen. iOS's graph waits one second for what is in
  flight (`-[BWStillImageCoordinatorNode willStopGraph:]`), calls the request off, and only then stops the stream; a photograph of every
  pixel took 3.6 to 8.5 seconds. `stream_stop()` had waited for them, for nothing: whoever wanted them had gone. `camera27.c` stands before
  that method now and waits until the photograph has left the graph's queue (`hakios_camera_graph_stops()`), up to 12 seconds;
  meanwhile the viewfinder, which nobody sees, is not drawn.
- **Quicker.** Joining the frames works on eight levels at a time and divides by the processor's own estimate: on a PC 84 million cycles
  for 141, with the same results to the last digit in all seven of the bench's cases.

To read: `B2L stills: the graph's stop waits for a photograph`, `the graph's stop waited N s for a photograph, and it has taken it`,
and the four means of a cell of the wide sensor, which have to be near each other on something grey.

## Round 158: photographs saved sooner, a wider focus, and each module's own white (boot 174)

Boot 174's four photographs were all saved, one of each kind, but slowly, and three things were wrong with them. On the phone since build 153:
boot 175's two photographs, both in a dark place, were given 2.0 s after they were asked for (merge 0.35 and 0.32 s, development 0.61 and
0.65; the rest is the six frames being taken), and the wide camera's memory answered: red 0.478 of green, blue 0.575.

- **2.9 to 4.5 s from the shutter to the photograph.** Of the 2.9 by day: 0.3 the frames, 0.8 making them one, 1.8 developing it; iOS then took another
  0.8 for the JPEG and the library. Developing was cut into 32 pieces, each with 48 of the sensor's lines around it that it threw away
  again, and each plane of each piece in memory of its own: 470 MB asked for, blacked and given back. It goes down the sensor once
  now, a few lines at a time through all the steps, with only the lines somebody still needs (`still_step()`); eight workers take
  48 rows at a time and go on with the next ones, if nobody has them, from where they are. What was done one by one (the lens's shading,
  the tone curve, the colours between their sites) is done by eights. On a PC 540 million cycles for 1580, and the same picture: one step of 255
  apart in a pixel or two of some hundred thousand. Making the frames one waited for the slow processors' last pieces (a frame's
  coarse pictures, 16 rows of tiles): it is cut finer, in the same manner, and gives the same bytes.
- **Soft by day.** The wide camera's photograph was taken with the lens at 288, the very end of where it is let go (`af_range()`: 100 below the maker's
  place for far things), and the telephoto stood at its own end. There are 200 now.
- **The telephoto teal, the ultra-wide a little yellow.** Two causes. No two modules are alike: their makers write down what each gives
  for one lamp, and this phone's telephoto gives a seventh less red and a tenth less blue than what is published of its sensor, its ultra-wide a
  sixth less blue. The kernel reads those eight bytes once in a boot (`white_measured()`, from the module's memory, only read) and
  hands them on in the frame's header (`module_red`, `module_blue`); the library moves its reference lights by them. And the telephoto had been handed
  the ultra-wide's last word about the light, 6200 K, of a street the wide camera had at 8400: what is handed on now is what they have all said,
  over seconds (`light_moved()`). Together red x1.33 and blue x0.91 for that photograph; the same things in the wide camera's ask for 1.28 to 1.34 and 0.90 to 0.93.

To read: `white, as its maker measured this module`, `a photograph of ... made ... in N ms; camera C, white by K, the lens at P`, and
`the photograph is given ... N ms after it was asked for`.

## Round 168: the wide lens held against the hand

`bsd/dev/camera/b2l_cam_steady.h` (what is told, and what of the module's memory is believed), `b2l_camera.c` (`steady_...`),
`tests/test_camera_steady.py` and the scenes `steady-...` of `test_camera_driver.py`. On the computer only so far.

The processor that moves the iris is the stabilizer's too: it reads the gyroscope by wires of its own and pushes the lens the other way.
After the iris and the lens motor it is told how far this very lens goes for what it is told (two numbers its maker wrote into the module's
memory at 0x7550, and two at 0xb625), how the gyroscope sits (the device tree's `ois_gyro_list`), where the focus is, again at every
move of it, and to hold. Before the supplies go it lets go and shuts the gyroscope's second door. Numbers that cannot be a gain (an
empty memory's) are not used, and the lens hangs as in every build before.

Once in a boot, after the iris's test, the maker's own: the lens is sent round, and the processor says whether it went there. A lens that
nobody pushes is not held in that boot.

- `b2l_camera_steady=0` leaves it out.
- To read: `the lens against the hand, its test: it goes where it is sent (00); too far off N and N times, by N and N at the most`, and with
  the camera open `the lens against the hand: held`.
- Not done: the telephoto (its lens hangs on the same processor, but what feeds its driver is not known yet), and the processor's other
  ways for films; it holds as for a photograph all the time.

## Round 170: a cyan patch, a lens one step off, and what a photographer's camera does (boot 182)

Four photographs taken out of doors by the phone's owner, looked at one by one. Written and tested on the computer; what the phone says of it
goes below.

**The cyan patch in the sky (ultra-wide), and cyan lines along a railing (telephoto).** The "darker" frame was not darker: the sensor had not
taken the shorter exposure yet, and what it had seen was multiplied by four all the same, in the colours that were burnt out and not in the one
that was not. Now the frames themselves say how much darker one is (`isp_lighter()`: the middle of the ratios, site by site), one that is as
bright as the others is passed over for the next (`whole_take()`), and what is taken from the darker frame is never brighter than what the
others saw well beside it (`merge_agree()`), which was the lines.

**The wide lens's photograph was the softest of all.** The search had found 330 and the lens stood at 386: its frames were two orders late, so
each sharpness was written down one place too far. The kernel now says with each frame where the lens stood in the middle of its exposure, or that
it was moving (`focus`, `HAKIOS_CAMERA_FOCUS_MOVED`); the search goes by that, measures standing still at the end, and looks once more when
what it settled on is less sharp than what it had seen. The shutter waits for a search that is under way, 20 frames at most. On made-up scenes with
late frames: 2 to 4 wrong of 1275, 388 before.

**What a camera for photographers does that this did not** (`camera_look.h`, `isp_look()`; `cam_look=0` leaves it out):

- *Its own black.* The tone curve raises the darks up to four times, and with them the light the lens scatters: nothing was darker than 26 of 255.
  Black is now where the photograph's own darkest 0.2 % are (three thousandths to three hundredths of white), and the curve is bent
  so that the middle stays as bright as it was. In the deepest shadows the colour fades: there it is noise.
- *Contrast near by.* A curve that shows ground and sky together flattens what lies on either. What a place has over what is around it (a
  guided filter's, so that nothing glows beside a great edge) is made larger by as much as the curve takes away, and not where it is noise.
- *Sharpness by measure.* How wide the sharpest tenth of the photograph's own edges are says how unsharp lens and sensor made it (made-up edges
  of 0.5 to 1.6 sites: found within 0.08). That is undone in linear light, before anything else is done to the picture, three rounds of it, less
  where noise would grow, and never past what its neighbours have. An edge of a lens unsharp by 0.8 sites: 2.0 sites wide before, 1.4 after.

What it costs, measured on a PC with one of the photographs of 4032 x 3024: drawing it takes 1.45 to 1.5 times as long, and looking at it before,
on one thread, half as long as a plain drawing on eight. Boot 182 drew one in 0.30 to 0.37 s of the 1.2 to 1.4 s a photograph takes, so some 0.2 s
more are to be expected; the lines `its edges are ...: seen in N ms` and `a photograph of ... in N ms` will say.

**What the other frames saw, in place of guesses** (`camera_super.h`, `merge_fine()` in `camera_merge.h`; `cam_super=0` leaves it out). A sensor's
site sees one colour of three; the other two were guessed from the sites around it, and a guess is wrong on writing, on a hair, on a weave: that is
where the coloured dots come from. A hand is never still, so the next frame has another colour's site at that place, or one halfway between two.
The way is the one published for hand-held bursts (Wronski and others, "Handheld Multi-Frame Super-Resolution", 2019), cut down to what this phone
can do in a fraction of a second:

- *Where each frame lies, to a part of a site.* The merge knew it to two sites. From there every place of 32 sites is led on by the light's own slopes
  (Lucas and Kanade's), the whole picture's common movement helps where a place has nothing to go by or repeats itself, and neighbours agree. On
  the owner's photographs moved by known amounts: 80 of 100 places within a tenth of a site, nearly all of the rest within a fifth.
- *What it says.* The merged picture gives the first answer, as before. Then, block of 8 by 8, every frame says how far the answer is from what it saw,
  each site at the place where it lay; the mean of that, as far as it is more than noise, is put right in the answer. A block in which a frame saw something else
  (who walks by), or that is near white, is not asked; bare walls are left as they are, which is half of the time saved.
- The last sharpening is half as strong where this was done.

Squared error against the true scene, light: the owner's garden 380 to 225, the same in the dark 552 to 438, a chart's hairs 1016 to 254, its small writing 7374
to 1675 with half of the false colour. (Part of it is the smaller sharpening: with every frame lying alike, on a tripod, there is that part alone.) The
picture stays one of 12 million points: iOS wants that, and what the lens has blurred together no frame can tell apart. It needs three frames
or more. Drawing takes 1.4 to 1.6 times as long, laying the frames a tenth more: some 0.2 s, to be read in `a photograph of ... in N ms` and
`the frames' own sites in place of guesses in N blocks of M`.

**The sky was pale** (`still_lights()`, `look_lights()`). The owner photographed the same garden with a Galaxy S25 Ultra: its sky was 160, 199, 238, ours 207,
221, 232. The blue was on the sensor -- red half of it -- and the curve that raises the ground lost it, because it draws each colour's lights
together by itself. Now, as much as the photograph's own curve does that more than an ordinary one would, what is above the middle comes down by up to 14 of 255 (white
stays white) and its colours are made stronger again, the reds least. An ordinary photograph is left as it is. The darkest hundredth of that
photograph went from 35 to 15 (the S25's: 9). Its picture is darker as a whole (65 in the middle, ours 100); that is a matter of taste and was left.

A photograph's line said `white by 0 K`: the number got lost on the way to the thread that draws, the colours did not.

Not done, and why: the coloured fringes (less than half a site on all three), the ultra-wide's
bent lines (iOS straightens nothing either unless asked), raw files, a gain map for bright screens.

To read: `B2L CAMERA`'s `every pixel: ... (N said to be it were not)`, `the lights by a frame N times darker`, `its edges are N hundredths of a site
wide, its black is at N thousandths of white`. Tests: `test_camera_look.py`, `test_camera_super.py`, `test_camera_merge.py`, `test_camera_whole.py`, `test_camera_af.py`,
`test_camera_model.py`, `test_camera_driver.py`.

## Round 171: what the stock driver knows of these cameras

- A frame that lost something on its way (the link's or the memory writer's own error bits) is not given to iOS, three in a row at most.
- Under lamps on the mains an exposure from 10 ms on is a whole number of the light's beats, so that the picture does not pulse
  (`cam_beat=8333` where the mains have 60 Hz, `0`: not minded).
- The telephoto's window is centred where its maker measured the lens's middle (its EEPROM says it). The module's reference white is said.
- Each lens's shade, a table of its maker's, is read once and left on the phone (`/usr/local/lib/.b2l-lens-N`) to be understood; it is not
  used yet, and it stays private.
- The wide sensor counts lines by four when it joins them, by two otherwise; the memory's clock does not fall while frames come; the iris
  is told its place twice, as the stock driver does.

## Round 177: what an iPhone's camera does that this one did not

### Night (`camera_night.h`, `camera_moon.c`; `cam_night=0` leaves it out)

The viewfinder keeps thirty frames a second in the dark, so a photograph was six frames of a thirtieth of a second at 16 times the gain and up to
four on top. Now the Camera app has its own moon, with the seconds beside it. It shows it where three things say so: the model has a night
mode (`userspace/b2l-camera-app.h`; no question of MobileGestalt's), the camera's format has `DigitalFlashSupported` (the list of formats
`camera27.c` writes), and cameracaptured gives notice of a night scene with the least and the most seconds a photograph takes. iOS makes those
photographs with a network this phone has no hardware for, so CMCapture is told that a plain picture is wanted and `camera_device.c` makes it:

- *When.* From 8 times the gain on (the picture's own in it) there is a moon, from 24 times it is lit by itself. It has to be so for 12 frames, and
  goes back at three quarters of that: a light in between does not flicker.
- *What.* The sensor is asked for every pixel, then for frames of 160 ms (wide), 120 (ultra-wide), 100 (front) or 60 (telephoto), or with the
  slider at its most 400, 300, 250, 120: only the wide lens is held against the hand. Always whole beats of a lamp. The gain is as much less, and what
  the viewfinder lacked to be as bright as it should is made up for, up to twice. The usual merge makes the six one, and a seventh with an
  eighth of the light brings the lamps back. A frame that says it is long and is not lighter is not taken.
- *How long.* 1.4 s (wide) with the least, 2.8 s with the most, all in; the merge and the drawing after it are the usual 1.3 to 2.4 s, beside the
  viewfinder, which stands still for the first part only. The app counts down what `photoProcessingTimeRange` says, and that is this plan's time.
  Under 3 s, because from there on the app offers a button to stop, which nobody here would hear. No more memory than any photograph (7 frames of 15 MB).
- The colours' matrix, the white balance and the tone are the viewfinder's: a room under violet lamps stays as violet as it is.

`cam_night=2`: every photograph where the moon would be lit by itself is one, for apps that know nothing of it. To read: `the night: the moon by itself;
1.4 to 2.8 s`, and of each photograph `the night: 6 frames of 160 ms at 6.6x, 1.0 times over, where the viewfinder has 30 ms at 16.0x, 2.2 times over ...; N s in
all, N s told`. Tests: `test_camera_night.py`, `test_camera_whole.py`, `test_camera_app.py`. Not seen on a phone.

### Live Photos (`camera_live.h`, `camera_live.c`; `cam_live=0` leaves them out)

iOS makes the film of a Live Photo itself: the session keeps the viewfinder's frames and the sound of the last 1.5 s, and a photograph takes those and
the 1.5 s after them, with one mark in both files. Until now the film was refused (`camera_refuse.c`), because on the Galaxy S9 cameracaptured
ended while it built that part ("Output can't be nil": no video output). Here films have had their pictures since round 149. What was missing:

- *Those that wait.* iOS squeezes each as a JPEG with Apple's hardware. Here each is a copy in memory of our own: about a millisecond, 2.8 MB (1572x1178),
  some 130 MB for the 1.5 s and never more than 75 frames (210 MB); all given back when the camera closes. The frames are the viewfinder's own: nothing
  more is drawn. The film is 1440x1080, H.264 by the phone's video block.
- *The middle.* For the half second in which the sensor gives every pixel there are no viewfinder frames. The photograph's own frames, four pixels made
  one, are those of that moment (`whole_half()`), each with its own time. They are given while the sensor goes back, when nobody has anything to do: about
  10 ms and 24 MB for the time of it before the photograph is handed on. Two gaps of a tenth of a second stay, where the sensor changes over.
- *When it is offered.* The format's `IrisSupported`, and the app's two variables (`b2l-camera-app.h`), to which cameracaptured says so with the state of the
  notice `org.hakios.camera.live`. Only from the start of cameracaptured after the first film whose sound started (`film_sound.h`): iOS's writer waits for a
  sound that does not come for ever. And it is on trial as the lenses are: written down before the graph is built and before the first film is made, taken
  back after 60 frames and after 6 s; twice not taken back, and this kernel does not offer it any more.

`cam_live=2`: without waiting for a film with a sound. To read: `live photo: offered`, or why not; `the frames before a photograph wait: 1572x1178, 2.8 MB
and 0.9 ms each`; and of each `a film of 84 frames, 2.97 s, at most 120 ms between two`. A photograph at night (above) is one without a film: the app sees to that.
Tests: `test_camera_live.py`, `test_camera_whole.py`, `test_camera_lenses.py`. Not seen on a phone.

### Films held steady (`camera_steady.h`; `cam_steady=0` leaves it out)

The formats for films say `VideoStabilizationSupported` now: AVFoundation's "standard", and none of the others. CMCapture goes on being told that nobody asks
(its own way needs Apple's ISP), but who asked is remembered, and `camera_device.c` holds the pictures of that graph, the viewfinder's too. A program
that asks for none gets them as they are: ARKit reckons with where the lens looks.

*By the picture, not by the gyroscope.* The wide lens is already pushed against the hand by the processor of its own (round 168), and nothing it is known to
say tells where it has put the lens. The sensor hub's turn rates are the whole of the hand's movement; taking them out after the lens has taken out most
would shake the picture the other way. What is left is in the picture, so it is measured there: each frame is laid over the one before, 70 pieces of it
followed to a hundredth of a pixel of a small copy, and what most agree on is the hand; somebody walking by is not. The part that is shown, a tenth
smaller each way, goes with it, and back to the middle by and by, so that a slow turn is followed. On a made-up hand of three speeds 3% of the shaking is
left, 4% with somebody walking through a quarter of the picture. No delay, no frame kept: 1 MB, and two to five milliseconds a frame of one
processor (reckoned). Nothing is drawn twice: the same drawing begins at another place.

What it does not do: the roll is measured and not taken out (the drawing works in whole rows); the blur of a long exposure stays; a thing that fills
the picture and moves while the phone stands still pulls the picture along for a moment. For that last one the gyroscope would be the judge: the
kernel has its samples (`b2l_shub.c`, where `b2l_shub_event()` is called) and could add up the turn between two frames for the frame's header.

To read: `a film held steady is asked for`, and every ten seconds `the film is held: of 0.40% of its width a frame that the hand moved it 0.02% are left; 0 of 300
frames had nothing to hold on to, 0 were at the edge`. Test: `test_camera_film_steady.py`. Not seen on a phone.

### RAW photographs (`camera_raw.h`; `cam_raw=0` leaves them out)

For programs that ask for one (`AVCapturePhotoOutput.availableRawPhotoPixelFormatTypes`; Apple's Camera app asks for ProRAW alone, which is made by neural
models and is not offered). The device's photo format names the sensor's Bayer order (`grb4`, the front one's `gbr4`) and size, the stream's StillImage output
the same (`SushiRawPixelFormat`, Apple's name for a RAW beside a photograph). When a photograph is asked for with `AttachSushiRaw`, the first of its
frames of every pixel goes along as an attachment of the picture: ten bits in fourteen, sixteen steps for one, turned half round for the front
sensor. It is not merged with the others.

The file's facts are ours and not Apple's: its own would come from the iPhone's lens and noise tables. Black, the colour matrices of `camera_sensors.h` for a
filament lamp and for daylight, what is grey by the photograph's white balance, how many stops lighter the photograph is, what the lens loses to the corners
(the estimate of round 152, as DNG's `FixVignetteRadial`), and a name that no program takes for an iPhone's sensor. No noise profile: there is none measured. On the iPhone
whose lists these are they are written by a node of the graph that ours has not, so `gnr_render()` puts them where the session looks for them.

If the sensor does not give every pixel, or another lens stands in, there is no RAW, and iOS tells the program that its photograph failed. On trial like the
lenses: a first graph that never gives 30 pictures, twice, and it is not offered any more (`b2l-lens-6`).

Found on the way: before a photograph of more pictures than the last, CMCapture writes only the new `RetainedBufferCount` to the StillImage
output, and the stream took that for the whole configuration, which then had no pool. It is merged into what there was now.

A RAW costs about 15 ms (reckoned) and 24 MB (the ultra-wide's 32), nothing when none is asked for. To read: `RAW photographs: offered`, `a RAW with the photograph:
4032x3024, 24.4 MB, black at 1024 of 16383, +0.5 stops, in 14 ms`, or `no RAW with this photograph: ...`. Test: `test_camera_raw.py`. Not seen on a phone.

### Each lens's own shade (`camera_shade.h`; `cam_shade=0` keeps the estimate)

The tables the kernel has left on the phone since round 171 (`/usr/local/lib/.b2l-lens-N`; those of the wide camera are there, their sums right: boot logs) are
read when a sensor's frames first come. How they are written is reckoned from their size alone, 33 by 25 places of four colours in two bytes and 52
bytes more, so every order that could be meant is tried, and one is believed only when it is smooth, no other is, and what comes out is this very
lens's shade within reason (compared with the estimate of round 152). The front camera's table is of another size and is not read. Whether a table lies as
the picture does is not known: each place is the mean of the four that mirror it. Red and blue get the same, as nobody says which is which. Of all of it five sixths
are made up for, as before. The wide camera has two, for its two apertures: the one with more shade is the larger one's.

To read: `camera 1: its lens's shade by its maker, table 0: 3.21 times the light in the middle for the corner (the estimate has 3.30); at most 6% uneven`, or `...
is not used: ` and why. If it is much uneven, photograph a grey wall with `cam_shade=2` (as it lies) and `3` (turned half round): the more even one is right.
Costs nothing a frame; some 20 ms a table, once (reckoned). Test, on made-up tables: `test_camera_shade.py`. Not seen on a phone.

### Films of sixty frames a second (`camera_sixty.h`; `cam_sixty=0`, or `b2l_camera_fast=0` in the kernel, leaves them out)

No new register table was needed. The wide sensor's mode with its pixels joined, which every viewfinder uses, reads its 1512 rows in a quarter of the
frame's 25280 lines and rests for the others (four lines a row: Samsung's public driver has 5112 lines for the 1134 rows of its mode of 240 a second,
with the same joining); with a frame of 12640 it gives sixty. The ultra-wide's table is a mode of sixty by itself, which the kernel has always slowed
down to thirty. The telephoto and the front camera read for the whole thirtieth of a second and stay at that. The link's rate, the clocks and the
voltages do not change: the same rows come as fast as before, with less rest between two pictures.

- **The kernel**: `kern.b2l_camera_fast` names the sensors, command 6 (60 or 30) changes the frame's length with the exposure; the stream does not stop.
  Closing the device brings thirty back.
- **cameracaptured** offers a device format `1080p60` (stream format `Video-60`) of those two cameras. No preset names it, so who does not ask has
  thirty, and the dark still has thirty in every other mode; at sixty an exposure is 16.6 ms at most, so the picture is noisier in the dark. It is asked for by
  what the frames say, up to five times. `isp_ae()` then shares the same brightness out anew between time and gain: without that a dim room that was well
  exposed kept its long exposure, and with it thirty frames a second. Not steadied (it would add 2 to 5 ms to a thread that has 16.7).
- **The Camera app** is told by a notice's state, and for each lens: 1080p at 60 with the wide one and the ultra-wide, not with the telephoto (iOS asks for each lens whether it has the
  chosen kind of film, and should then stay with the wide one: read in its code, not seen). The switch is `HD 30` / `HD 60` in the corner of Video.

What it takes, from what the phone's logs measured at thirty: 6 to 7 ms of one processor for each frame to read and measure it and 6 to 10 ms beside it for the
pictures, out of 16.7; the video block needs about 11 ms for a picture of 1920x1080 (6.4 ms for CarPlay's 1920x640). So it should keep up, with little to
spare: a hot phone with slowed processors will miss frames. That is said: `sixty frames a second: the sensor gives 60.0; of 312 so far 12 came while the one before
was still worked on, and are not in the film`. No more memory. The kernel's: `wide S5K2L4: 60 frames a second from here on (12640 lines, 7588 of
them exposed)`. On trial as the lenses are (`b2l-lens-7`). Tests: `test_camera_sixty.py`, scenes `sixty` and `sixty-off` of `test_camera_driver.py`. Not seen on a phone.

### Studied and not made

**4K.** 3840x2160 needs every pixel (2016 across is all the joined mode has). Samsung's list for this sensor has 4032x2268 at 30 (2054 Mb/s a lane) and at 60
(2177 Mb/s); neither table is among those `attach-camera-tables.py` takes, which has 4032x3024 at 30, and that would do for 4K30. What stops it is the
processors: a picture of 1920x1080 is drawn in 6 to 10 ms from a quarter of the pixels, 3840x2160 would be four times that, 25 to 40 ms of 33, with reading 15 MB a
frame out of memory that is not cached (3 to 4.5 ms for 3.8 MB now) before it. Samsung's image processor (FIMC-IS) does this in hardware; it runs a
firmware of its own that this port neither loads nor may publish. The video block would have taken about 43 ms a picture at round 177's clock (reckoned from
its 5.2 ns a pixel); since round 179 its clock follows a film that is encoded (534 MHz for 4K30, about 22 ms). What is left is the drawing: round 179, below.

**Focus by phase.** The wide sensor sends its focus pixels beside each picture, 2016x378 of them, on the link's second channel; the kernel sets the channel up
and stores nothing (`vc1_width`, `vc1_height`). To use them: a DMA for that channel with a ring of its own (0.95 MB a frame packed), the
order of left and right in a row, and how many steps of the lens a shift means. The last is in the module's memory by its maker's measurement in a form that
is not published, or can be learnt by moving the lens through its range in front of something still. Not near: the search by contrast stays.

**Portrait.** iOS's still path wants a depth picture with a quality on the photograph; without it, or with a poor one, it refuses the blurred picture itself
(`DepthMetadata`, `Quality`). Three things are in the way. The depth: iOS's own disparity between two lenses (`DisparityV3`, `V5`) works on
two pictures of one moment, and this port gives the frames of one sensor at a time -- wide and telephoto one after the other are a tenth of a
second apart at best (96 to 136 ms for a change within one sensor, more between two), in which a hand can move the picture by as much as the disparity
to be measured (some eight pixels at two metres, reckoned). The person's outline: hair and shoulders come from networks for Apple's Neural Engine. The blur: the renderer's Metal
program ends cameracaptured with this port's Metal (that is why `FigCapturePreloadShaders` is skipped). A blur of ours over a guessed depth would be no
portrait, so nothing is offered. What would change it: both sensors at once (two links and two DMAs are there; the supplies, the clocks and the
memory's bandwidth for two are not tried).

**HDR films** were on this list until round 179: below.

## Round 179: films in HDR

`cam_hdr_film=0` leaves them out; `1`, as it is without the argument, offers them: a film is one only for who has turned on *HDR Video* in Settings, Camera,
Record Video; `2` is as on an iPhone, where who has never touched that switch films in HDR. 1920x1080 at 30 a second, every lens, HEVC Main 10, HLG,
BT.2020. Written and tried on the PC; **not seen on a phone** -- but the offer alone took the whole camera away on one: round 180, below.

- **What iOS is offered** (`camera_films.h`, `camera27.c`, `camera_formats.c`): a stream format of its own, `Video-HDR`, as large as the photographs', whose scalers give
  'x420' and nothing else. iOS makes an HDR graph when the device's format is of ten bits, and looks then only at outputs that have ten bits; an output with
  none ends cameracaptured. The formats of the other films are what they were.
- **The picture** (`camera_isp.c`, `isp_render_hlg()`): the same drawing with ten bits a sample. Up to half of a film's white the light is what eight bits would
  show; from there on the lights are not pressed together but go on over white. White is at 203 nits (HLG 75%, as BT.2408 has it), the sensor's own at
  two to three times that (HLG 86 to 88%). On this PC it takes 1.14 times as long as the picture of eight bits.
- **Colours** (`camera_colour.c`). The source node compares what the stream says of each output with its own idea before it starts. The scalers say BT.2020 with HLG;
  the photograph's are the node's own question, answered with itself, remembered, and the photographs taken during such a film are made over into
  that (`still_colours_rows()`), or they would be sRGB under another name.
- **The encoder** ([video-decoder.md](video-decoder.md)). Without the block's (`b2l_mfc_enc`, `b2l_mfc_enc_hevc`, `b2l_mfc_enc_ten` or `b2l_mfc_10bit` 0) nothing is offered. Should the
  block's own test of ten bits fail on the phone, that film goes to iOS's software encoder, which may not keep up: the log says so, and then it is `cam_hdr_film=0`.
- **Does it keep up?** The phone measures: after the first 15 pictures, the next 150 are timed, all of a frame's together. Over 28 ms on average of the 33 a frame lasts, and this
  kernel does not offer HDR any more, from cameracaptured's next start on. So also after two graphs that came to nothing (`b2l-lens-8`; round 180 has the rule).
  Reckoned from the phone's logs for eight bits: 12 to 22 ms for the viewfinder's picture and the film's.
- **The Camera app and Settings** (`b2l-camera-app.h`) are told by a notice's state, `org.hakios.camera.films`. Settings gets CameraUI with the camera's page, long after its start: it is
  told then. The page was quicker (boot 200: no *Record Video* row at all the first time); since round 182 it is told when the page's list is
  made (`PSListController`'s `init`), which is before it asks.

To read:

    films in HDR: offered, 1920x1080 at 30
    stream: colour space 4 (3 and 4 are HDR's)
    colour: a film in HDR: the scalers' pictures have properties 6 (6 BT2020/HLG/BT2020, 5 P3/HLG/709)
    PrimaryScaler: a film in HDR: ten bits a sample, HLG, BT.2020's colours
    a film in HDR: its pictures take N ms a frame: the processor keeps up
    B2L MFC: encoder: HEVC of ten bits: RIGHT: films go to the block

Tests: `test_camera_hdr.py`, `test_camera_films.py`, `test_camera_app.py`.

### 4K: not made, not offered

The block's side is ready: the clock, level 5.0 and room for three copies, tried at 3840x2160 with eight bits on a made-up block (ten bits are refused over
2048x1152: a picture of 24.9 MB does not fit the block's places of 16). The sensor's side is there too, 4032x3024 at 30, which the photographs
use. The drawing is not: at the 3.1 to 5 ms a million pixels takes on the eight processors, 3840x2160 is 26 to 41 ms, and the frame is read before
that (5 to 6 ms at best) and the viewfinder drawn beside it: 33 ms do not hold it. What it would take: a drawing without the cells' interpolation (each pixel of the
sensor is one of the film there), light and focus measured on a quarter of the frame, two buffers of 24.5 MB for the frames and some 12.4 MB for each picture of
iOS's pools; then the measure above, behind a boot argument until a phone has passed it. Nothing of this is written.

## Round 180: no camera at all, because HDR was offered (boot 199)

With build 167 no viewfinder, no photograph and no film: every graph was given back at the same place, more than a thousand times, at full speed. The log had it:
`stream: colour space 1`, `colour: the source node's update FAILED (-12780): node colour space properties 3`. Nobody had asked for HDR.

**Who chose P3** (read in CMCapture, AVFCapture and CameraUI of 24B156; told in our words):

1. cameracaptured describes the cameras once. One has *wide colour* if its profile says so -- the iPhone's whose profile is used here does -- and the
   stream's `SupportedColorSpaces` has **more than one entry**. Which ones is not looked at. Round 179 had added 4, HLG in BT.2020's colours, to the 0 of before.
2. Every format of 420f of such a camera then lists sRGB and P3. One of 'x420' lists HLG and nothing else, whether the camera has wide colour or not.
3. AVCaptureSession, inside the app, takes P3 for a camera with wide colour whose format lists it, unless the app has said that it chooses itself. The Camera app
   leaves it to the session for all that is not HDR or ProRes; so do most others.
4. The source node makes its *properties* out of that: P3 with BT.601's matrix (3) here. It compares them with what the stream says of each output, and ours are sRGB.
   For a camera without wide colour the properties are 0, and nothing is compared: that is why it worked until build 166.

It is the same for the front camera, the ultra-wide and the telephoto: the same answer, the same profile. Nothing of it is in a format's own keys or in the x420 format.

**What was done.** `SupportedColorSpaces` is sRGB alone again, so iOS is told to the letter what build 166 told it. No camera has wide colour, no 420f format lists P3, and an app
that sets `activeColorSpace` to P3 without looking gets AVFoundation's own "not supported", as on an iPhone without it. HDR needs wide colour at one place only, step 4,
where a source in HLG would get 0 as well. All of cameracaptured asks one class method there, which is told the source's colour space: for HLG, and for nothing else, it is now told that the camera
has wide colour and BT.2020's space (`camera_colour.c`, `w_wide()`). Should the method not be as it is known, films in HDR are not offered.

**The net** (`camera_graphs.h`). A graph has come to nothing when it is given back before any output was switched on, or after running for two seconds without a picture. Two of those, if
nothing has worked since cameracaptured's start, or two in HDR if none in HDR has, and the offer is taken back for this kernel: the mark `b2l-lens-8` is written, the Camera app hears of it, and
cameracaptured ends itself once, to start again without (what it told the programs at its start cannot be unsaid). Whoever leaves early counts for nothing. And from the third
graph without a picture on, the next one waits: 50 ms, then twice as long each time, a second at most; the lines of each are not said any more after the eighth.

To read: `films in HDR: offered`, then **no** `colour space 1` and **no** `FAILED`, and `PrimaryScaler: the first picture given`. If something else is wrong: `a graph came to nothing (format N): ...`, twice,
then `films in HDR: TAKEN BACK for this kernel: two graphs failed and none has worked; cameracaptured starts again without them`, then `films in HDR: not offered: this kernel has tried it`.

Tests: `test_camera_spaces.py` (iOS's four steps in our words, with the phone's case: they come to the log's numbers), `test_camera_graphs.py`, `test_camera_films.py`.

### P3, as on the iPhone: work to do

The sensors see more than sRGB, and an iPhone's photographs are in P3. What it takes, all of it together, because iOS turns everything over at once:

- `SupportedColorSpaces` { 0, 1 } (and 4, with HDR): then every automatic graph is in P3, of 420f. One of 420v stays in sRGB, and has properties 1 (its longer side under 960) or 2, sRGB with **BT.709's** matrix: another
  picture than ours, which are all BT.601's. Apps that ask for 420v ask for that too, and this is the first thing that would go wrong.
- The picture: the matrix from the sensor's colours to sRGB (`isp_set_ccm()` and what the white balance makes of it) followed by sRGB to P3, before the curve; the curve is the same. One matrix instead of another
  costs nothing in the drawing. But what the photographs get after the curve (round 170's look, the colour of their lights) was tuned on sRGB's numbers, and a colour that is
  cut at sRGB's edge today would not be: that is the gain, and the part that wants looking at on a phone's screen.
- What is said of it: properties 3 for the scalers, the tap and the photograph (P3, BT.709's curve, BT.601's matrix) in `VideoOutputsColorInfo` and on each picture; the photograph's own question as with HDR.
- Who takes the pictures: the viewfinder's transfer (`camera_transfer.c`) hands the attachments on and does not convert, and the scaler (`camera_scale.c`) keeps the picture's colours where a session
  names others, which is right only if they all say the same; the block's encoder writes
  primaries 12 into the stream; iOS's JPEG and HEIC writers put P3's profile into the file from the attachments; the RAW's preview and the thumbnails are made of the photograph.
- To be shown before it is offered: a chart in sRGB's colours comes out the same by either way on every one of those paths, and the net above.

None of this is written.
