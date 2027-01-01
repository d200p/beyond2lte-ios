# What remains, and why

Round 151, December 2026. Each of these was looked at for the round; what could be done without the phone is done, and what is left is
here with the reason.

## Cellular

The modem is inside the processor (Shannon, "s5000ap"), with a power switch of its own in the PMU (+0x3000 what it is set to, +0x3004 what it
is, +0x3024 what it says). Nobody turns it on here. The log now says so with the first figures of consumption: `B2L POWER: the telephone modem
is off`. Were it ever on, it would be drawing current for nobody.

To use it: its program checked by the secure world and started; Samsung's queues in shared memory (185 MB kept for it at 0xF0000000);
Samsung's own language for calls, messages and data, unpublished; and iOS's `CommCenter`, which speaks only to the basebands of iPhones, given
one that does not exist. **And the modem takes its identity (IMEI, radio calibration) from the EFS partition, and writes there.** A mistake
there is not undone by going back a build. Not begun, on purpose; EFS is never written by anything of this port.

## Apple's identity of the device

Activation, an Apple account, the App Store, iMessage and FaceTime, Apple Pay, push messages: each asks the phone to prove to Apple's servers that
it is the iPhone it says, with a key Apple put into that iPhone's Secure Enclave when it was made. This phone has none. The only ways would be another
iPhone's identity or an answer that says what is not so, and this port does neither: not by lack of code. iOS goes on asking in vain (akd, adid,
ctkd, featureaccessd, networkserviceproxy); for akd that is about 6 ms of processor a second with the display off.

## AirDrop

Studied in round 177: `airdrop.md`. It uses AWDL, Apple's own direct link, which this driver has not and the BCM4375's firmware very
probably has not; iOS 27 asks over Wi-Fi Aware (NAN) too, which this firmware does know. That way is six to ten rounds, each with tries on the
phone, and whether another iPhone answers AirDrop over it is not known.

Round 181: a study of 2026 found AirDrop reachable over `awdl0` only, up to iOS 26.3; the driver asks the firmware for `awdl` at each start, to have its own word.

`awdl0` is there since round 171 and says that it is down (`docs/power.md`), so that iOS need not look for it every two seconds. It changes nothing in the above. Not on the phone yet.

## Files under the code, and the fingerprint

A code can be set since round 177 (`passcode.md`): it guards the screen, the cable's remote control and the keychain items written since. It is not on the phone
yet. Files can be sealed under it since round 179 (`vault.md`), once the owner switches that on over the cable. Left: a class for files that have none, which
nobody has counted yet, and iOS being told that files are protected.

The fingerprint sensor is ultrasonic and belongs to TrustZone: its lines are not reachable from this kernel.

## The old root's place

Since round 152 the system is in APFS too (`apfs-data-volume.md`), in 26 GiB kept inside the data volume. The HFS+ root it came from is untouched and
is the way back; its 48 GiB can be given to the data once the new one has proved itself. That needs the data container grown by a piece in the
middle of the partition, and a kernel that no longer looks for a root there: a write of its own, with the owner's word.

## iOS 27.3

Out since 14 December 2026 (24C69). The port has some thirty addresses and entry words in QuartzCore, layouts of Apple80211 and the
answers of AMFI that are of 24B156 to the byte. Its files (13 GB, from Apple) have to be fetched, then all of those found again and the root
written: a round of its own, with the owner's word for the download and for the write.

## Left out of round 168 on purpose

The owner asked for the whole list at once, done while nobody could press a key. What can shut the phone out, or takes away the way back while
a build is new, waits for the owner to be there: the passcode and the encryption, the old root's 48 GiB. (The 24 MHz clock came in round 170: `clock.md`.) Not begun either:
4K and more than 30 pictures a second, Live Photos, portraits and night, focus by phase, AirDrop with other phones, reading NFC tags (each
several rounds with tries in the hand), and the panel's own scaler in place of the GPU's last step (0.5 ms a picture less at best; nobody can
see over the cable what the panel shows).

## Looked at and closed

- **FSEvents, `fileindexerd`**: went with the move to APFS; alive for the whole of boot 161.
- **IOSurface 17 and 46**: a registration for notices and a pool of memory. Who asks goes on without. Refused, not faked.
- **"Transient surfaces left over"** on the car's display: always the same single surface, used again with each picture. A line in the log.
- **Turned and mirrored films**: `camera_scale.c` does both together now, turning first, as VideoToolbox does (`tests/test_camera_turn.py`).
- **Files**: its daemon no longer falls. The app has not been opened since the data are in APFS.

## Many small commits

Round 157 spares those that a file does not need (`docs/apfs-data-volume.md`, "The driver"). To be read in the first boot with it:
`apfs-rw: unmounted: ... commits ..., ... fsyncs, ... of them without a commit`, and `B2L UFS PERF` against boot 170 (1296 MB in the first
three and a half minutes, 5 to 9 MB each half minute at rest). What is left then: the size of a transaction (the space manager and the bitmaps
are written whole), and several calls in the same moment sharing one.

## Three programs that end at the start (round 168)

- **`analyticsd`**, three times with a bad address, each start. It asks IOReport for the plain numbers of the sort "field" (0x100), and
  gets a list without one; its subscription fails; it takes its sample as made all the same, and looks a word up in a dictionary that is not
  there. Every iPhone has such numbers. The energy of the processors, the GPU and the memory, measured here, is of that sort too now
  (`B2LSensors.cpp`). To read: no `B2L CRASH: analyticsd`.
- **`AppleVisionProApp`**, once, when iOS warms it up: RealityKit, which wants functions of Metal that are not there (`-reflectionWithOptions:`).
  It is for who owns that device. Left.
- **`MauiAUSP`, `KonaSynthesizer`** (LIBXPC 3): said here to be put away when they had done. They are not: launchd ends them for being slow to start
  while the phone starts (round 179, `ios-log-errors.md`). The metrics' extensions (RunningBoard, 15) are put away by iOS when they have done. No fault.
- **`peakpowermanager`** ends with 1 at every start of its own: it finds none of the hardware by which an iPhone limits its peaks. Left.

## Boot 175: every application opened once

Build 153, over the USB remote: some 35 applications, the switcher, both centres, the search. No application ended by itself. What was
wrong, and where it stands (round 159; "corrected" means here, on the PC, and to be seen on the phone):

| Seen | Cause | State |
|---|---|---|
| camera black in Measure and Magnifier, Maps without a map, white cards in the switcher, after some thirty applications | the kernel's room for shared data full at half of what it should hold (`docs/kernel-room.md`) | corrected |
| 212 to 222 ms without a new picture at the start of every application | the picture of the application, unpacked on the main thread in the middle of it | round 159: JPEG in place of PNG; round 162: unpacked on another processor (below) |
| grey rectangles over Weather | particles without their picture (`docs/metal-on-panfrost.md`) | corrected |
| Compass without a heading | iOS had started its compass, the field came in (37 uT), and it asked to be calibrated (`CompassCalibrationViewService`): that wants the phone turned in the hand, and it lay on a table | to be seen with the phone in the hand |
| steps and Fitness at 0 | iOS gets no steps from the sensor hub | corrected: the hub's step counter, in the words of an iPhone's coprocessor (`docs/sensors-bringup.md`); somebody has to walk to see it. The ring for movement may want more: the kind of motion, which nobody tells iOS yet |
| the camera dark in every application until the next start of the phone | the same full room: three times no memory were counted as three failures of the camera | corrected: a shortage is no failure, the camera is asked again until there is room |
| four rows of Settings without their icon (Bluetooth, Battery, Passcode, Emergency SOS), and the page icon of an `.ipa` file | drawn empty by the icon service, each time (below) | half corrected in build 154: it has the GPU, and one of its shaders was refused (below); the rest is in round 160 |
| the keyboard of the search 0.6 s late | the first time the search opens after its program began: 0.55 s until its first picture, then its keyboard is built, 460 keys drawn, in 0.35 s, all of it the program's own work on processors slower than an iPhone's. Nothing waited for this kernel | stays; the second time to be measured |
| three empty squares in Tips | a film with ten bits a sample, which nothing here could read (below) | corrected: seen in boot 177 |
| App Store, iTunes Store, Podcasts, Stocks, Weather's large widget "not available" | they want an activated device, or an account | stays |
| one tap of 60 ms in 49 not taken | the display was being dimmed before it goes off, and iOS takes a touch then for a wish for light (`ignoring touch event ((backlight dim/off))`) | no fault: an iPhone does the same |

Pages of the Home Screen 51.6 pictures a second while they move, Settings 52.7: not the 60 this port aims at. The display's drawing now
goes before other programs' on the GPU (`docs/frame-time.md`, the end).

backboardd had made 41 surfaces of the whole screen, 486 MB, and none was in use: as many as applications had been opened. Who kept them
was found in boot 177 (below, "An application that goes away is black").

### The empty icons

iOS keeps the icons it has drawn (`com.apple.IconsCache`, 422 pictures since 20 December), under a name made from the kind of icon. Of 64
small ones of Settings, 28 points, those of `battery`, `passcode`, `emergency-sos` and `bluetooth` are empty, and so is the page of
`public.data`, which stands for a file nobody knows. They were drawn empty on 20, 23 and 26 December, by three builds; Bluetooth's at 60
points is whole. So the old pictures are not to blame, and throwing them away would change nothing.

`iconservicesagent` draws them with RenderBox, and here without the GPU: the Metal device is shown to few programs, and it is not one of
them. RenderBox then draws with the processor, a road an iPhone never takes. Which step of it leaves nothing for those five is not known.

Round 159 shows it the device. Its shaders (`IconRendering.framework/default.metallib`: the edge's light, the masks, the glow) are functions
that RenderBox joins to its own while it runs; `b2l-metal.c` and the translator do that now (`docs/metal-on-panfrost.md`, the end). Boot 176: the service
draws, its small icons are made again each time (so nothing old is kept), and the four rows were empty still: `custom_effect_fragment`
with `clampToEdges_v1`, the function that closes an icon's edges, was refused some fifty times (`docs/metal-on-panfrost.md`, round 160).
The service ended once over its limit of memory (111 MB) in the middle of these tries; to be looked at again when none is refused.
Boot 177: the function is taken and draws (three draws, three times), nothing is refused, and the four are empty still. Read again beside
RenderBox's shader, the translation has no fault to be seen: the numbers past the end of the declared struct are reached, the two samplers
of the same name stay two. Opened once more half an hour later, Settings got its icons without the service drawing anything. Whether iOS
still finds them transparent (`Central pixel is still transparent even with retry`) or keeps a picture made before is in its own log and
in the dates of the cache's files, both to be read with the phone in TWRP.

**Found (round 167).** The four rows, and the page of `public.data`, are one file: iOS stores an icon under its own content, and all five
point to the same picture, empty, written on 20 December by a build whose translator could not draw it. Nothing draws them again: the cache
knows them by what was asked, not by who drew them, so every later build got the old one back. The kernel moves the cache aside once, at the
start and before anybody has opened it (`b2l_persona_seed.c`: `com.apple.IconsCache` becomes `com.apple.IconsCache.b2l-before-v1`), and iOS
draws all its icons anew, with the shaders that work now. To read: `B2L ICONS: the icons iOS had drawn, error=0`.

**Boot 179 (round 169): drawn anew, and worse.** Photos came out empty, the App Store, Games, Health and Settings without their glass, Podcasts,
Tips and Wallet as the empty grid. The icons there until then had been drawn by the processor. 101 pipelines were refused in that service, all
for one function, `displacementMap_v1`, which is translated now (`docs/metal-on-panfrost.md`, round 169); an icon whose parts are all drawn by it
comes out transparent, and iOS puts the grid in its place. So the cache is moved aside once more, to a new name (`...b2l-before-v2`).
The service's end at 111 MB is iOS's own: 15 MB while it has nothing to do and the 96 this kernel adds; it is begun again when asked.

**Boot 181 (build 158): every icon of the Home Screen whole, nothing refused, and the same four rows of Settings empty** (Bluetooth, Battery,
Passcode, Emergency SOS). Drawn that minute, 28 points at three pixels each, all 84 x 84 pixels zero; the four share one file because the
cache names a picture by what is in it. The service says nothing while it draws them. Not the reason, each looked at:

- the GPU: the processor drew the same four empty on 20 December, before the service had a Metal device;
- the request: the same description as for the sixteen rows that come out right, digest included;
- the kind of icon: Bluetooth's has the colours of Wi-Fi's (blue, white) and the same recipe in `container_recipes.plist`, number by number;
- the symbols: twelve renditions each in `Glyphs.car` like the others (Bluetooth's nine, in `GlyphsPrivate.car`);
- a picture made beforehand: `MobileCoreTypes.car` and `IconFoundation.car` have none for them.

**Found (round 170), by reading what the service had said.** In boot 181 it wrote four errors and four faults, taken for iOS's own warnings: "Failed to
generate CUINamedIconLayerStack for ... graphic variant", and "Central pixel is still transparent even with retry". What the four have in
common is the shape: the battery and SOS are low, the lock and Bluetooth narrow. CoreUI (`CUIEncapsulatedVectorGlyph`,
`rasterizeImageUsingRenderBlock:`) draws a symbol that is less than 32 pixels wide or high twice as large and has CoreImage make it smaller
(`CIAppleSmithGossettScale`), in a context asked for with nothing said, `[[CIContext alloc] init]`. Without a Metal device that is nil, which
is the 20th of December; with ours it is a context that cannot draw, since CoreImage makes its programs with
`newLibraryWithDescriptor:` and an `MTLStitchedLibraryDescriptor`, which was not translated (until round 177: `docs/metal-on-panfrost.md`). No picture, no layer, no icon; and Bluetooth's at 60
points is whole because there it is wider than 32 pixels.

It is not only the icons: Camera, Safari, Maps and `mediaanalysisd` have asked for such a context too and got none ("No Metal renderer available",
"No OpenGLES renderer available" in iOS's log). `scripts/fix-coreimage.py` changes one word of CoreImage: such a context draws with the processor, as
widgets' always do, and as CoreUI asks for its other one, which draws the icons that come out right. A context asked for with a device of its own is left
as it is. The word is written on the phone from the recovery, before the kernel of this round, which moves the icons aside once more
(`...b2l-before-v3`). To look at: the four rows, no "Failed to generate CUINamedIconLayerStack" in iOS's log, `mediaanalysisd`'s use of the processor.

**Boot 183 (build 159): done.** Bluetooth, Battery, Passcode and Emergency SOS have their symbols, a minute after the first start, with the word of CoreImage
written from the recovery and the cache moved aside once more (`...b2l-before-v3`). The analysis of photographs draws with the processor now too; it ended by itself.

### Said thousands of times, and harmless

- `HALS_IOStreamDSP ... failed to run DSP`: iOS's guard for its own amplifiers (`docs/audio-bringup.md`).
- `Failed to parse AD response`: every time for service data of 68 bytes, which iOS takes for too long: one device nearby.
- `CGImageCreateCopyWithColorSpace: image headroom ... not copied`: about pictures with more than white in them.
- `healthappd` ended at 27 MB: iOS's own limit for it while nobody uses it, 25 MB, on every iPhone of this model.

## Boot 176: build 154

Over the USB remote again. No application ended by itself, the map and the camera are there after some twenty-five applications, no surface
was refused, Weather has no grey rectangles.

- **Pictures a second while something moves**: pages of the Home Screen 53.2 (boot 175: 51.6), Settings 54.8 (52.7). What is late now is
  mostly *begun* late, by iOS, after the finger or a pause; without those 59.8 and 58.7. For the GPU waited 8 pictures of 718 and 24 of 1432.
- **The keyboard of the search**: from its second opening on it is there 0.1 s after the field.
- **backboardd's pictures of the whole screen**: 28 after some twenty-five applications, 332 MB, held by backboardd alone and by nobody
  else. Not iOS's own reserve, as was thought here, but a loss (below, "An application that goes away is black").
- **The step counter** is registered and the hub answers it. Somebody has to walk.

### The corners of an app for a second after it opens (round 161)

An application's window is cut with the display's own corners while it grows (30 points here, from `DeviceCornerRadius`), but SpringBoard tells
the application a radius from a table of its own by the kind of display, 55 for one of 393 by 852 points, and the application cuts its own
picture with it until it is told that nothing moves any more: the window is there, square, and what it shows has the round corners of
an iPhone for a tenth of a second or more. In SpringBoard now no window is rounder than the glass (`userspace/b2l-kbd.c`,
`-[BSCornerRadiusConfiguration sbh_initWithCornerMetrics:]`, `tests/test_window_corners.py`). `b2l_sb_corner=0`.

### Tips' empty squares are a film nothing here could read

The film Tips shows is H.264 with ten bits a sample and 4:2:2 color (High 4:2:2 profile, 2880 by 720, 300 pictures). An iPhone's video block
reads it. The S10's does ten bits of HEVC and VP9, but H.264 with eight bits and 4:2:0 only; Apple's decoder in software answers
`codecBadDataErr` for each picture. So this port reads such films itself (`userspace/b2l_h264.h`, `docs/video-decoder.md`, round 162).
HDR films in HEVC with ten bits go to the video block since round 177.

### An application's first 200 ms

SpringBoard shows the picture kept of an application while it starts. An iPhone unpacks it with a JPEG chip when the file is read; here
Core Animation did it on the main thread at the end of the transaction that begins the animation (boot 176: 203 ms without a new picture,
155 of them SpringBoard's own work; 230 to 290 ms where the picture was a PNG). Now it goes on a surface that another processor fills while
the main thread builds the window, and the main thread makes sure that it is there just before the transaction is sent
(`userspace/b2l-picture.h`, `tests/test_app_picture.py`, `b2l_sb_picture=0`, log line `B2L SB PICTURE`). What stays is iOS's own work:
the status bar made anew is a quarter of it, the rest the transition and the layout, on processors about as fast as an iPhone 6s's.

Boot 177: the picture is unpacked in 41 to 81 ms on another processor and the main thread waits a microsecond for it, but the hole is
196 ms on average (nine openings, 180 to 220), against 203. Three samples of the main thread show no unpacking in it any more; its
150 to 160 ms are all iOS's own code now. The 150 ms expected of round 162 were an estimate, and it was wrong.

## Boot 177: build 155

Over the USB remote. The three ticks of Tips are there: 300 pictures of 300 read, none left out, 13.4 ms each on average. With the display
off and the disk's link asleep the phone takes 380 mW, against 923 before it (cable in; `B2L REST`).

### An application that goes away is black (round 163)

On its way to the Home page, and in the switcher, the window of the application just left was black. So it was in boots 175 and 176, where
one picture of each shows it, and nobody had looked.

SpringBoard gives such a window to Core Animation's asynchronous renderer: a thread of backboardd draws the application on a surface of its
own, and the display's thread shows the last one that is ready. "Ready" is said by a block given to the command buffer, called when that
has been submitted. Core Animation commits with `-commitAndWaitUntilSubmitted`, which answers yes or no; after a yes it calls the blocks
itself, after a no it gives them to the buffer, late. `b2l-metal.c` had the method and answered nothing, so a no was read, and handlers
given after the commit were thrown away. The renderer's thread waited for good on the first of them; the display, which found nothing
ready, showed an empty surface; and each window kept its surface of 12 MB in backboardd, 47 after ten minutes (557 MB). At 1536 MB no
surface could have been made any more.

Now the answer is given, and a handler that comes after the commit is called, at once when its moment has passed
(`tests/test_metal_left.py`, `tests/test_metal_answers.py`: every method of the library against what its function gives back; three more
said nothing where iOS reads an answer, the two priorities of a queue and the commit with a deadline). To be seen on the phone: windows
with their contents while they close, cards whole in the switcher, and `B2L SURF CENSUS: backboardd 1179x2556` at a few surfaces, not
dozens.

## Boot 178: build 156

- Windows are whole while they close, and so are the cards of the switcher. The battery's page gives its health (71 %).
- The four empty rows of Settings all name one and the same small picture in iOS's cache, drawn empty on 20 December before any of the
  corrections; those drawn on the 26th are whole. So an old picture is to blame after all: that file has to go.
- The level of Measure followed a turn seconds late: the gyroscope's unit (`docs/sensors-bringup.md`, round 165).
- With the Wi-Fi chip asleep its PCIe link was never found in L1.2 (0 of 248): the next place to look for what the phone draws in the dark.

### The corners, again (round 166)

Round 161's correction works and nobody could see it. Measured on the phone's own pictures of boot 178 with the curve UIKit draws: a card of
Settings, 26 points in UIKit, is 26.0; an app's window that opens is 54 to 55, as in boot 176 before the correction; so are the lock screen
pulled down and the switcher's cards. iOS 27 does not get `DeviceCornerRadius` from MobileGestalt (30 there, read in its cache): SpringBoard
writes the radius of its table by the screen's size into the description of the device it hands to every program and to itself
(`+[UISDeviceContext(SpringBoard) sb_defaultContext]`), and `-[UIScreen _displayCornerRadius]` takes that first.

The same number tells UIKit which screen this is, and the status bar with it, so it stays. What is cut with it says the glass's 30 now, in every
program: the trait `displayCornerRadius` and the shape of the screen that sheets and bars follow (`screen_install` in
`userspace/b2l-kbd.c`, `tests/test_window_corners.py`). To be looked at on the phone.

## Boot 184: build 160

- **The Photos widget says that the library is still being looked at, and will go on saying so.** That work runs only on a phone that charges
  and is left alone, which has happened twice; and then the recognition of scenes and faces fails. iOS brings those models for the neural
  engine alone (`*.H17.espresso.hwx`): a hundred of its 429 networks come without the weights a processor would need, SceneNet and the face
  detector among them. Round 177: macOS has them, and the owner can send them over the cable ([photos-analysis](photos-analysis.md)). To be seen.
- **Internet while CarPlay runs.** The Wi-Fi is on the car's network, and an iPhone uses the mobile network meanwhile. `bluetoothd` has the
  client's side of Bluetooth network sharing (PANU) and asks the kernel for an Ethernet interface (`IOEthernetController...`); that part of
  the kernel is not here. With it another phone could share its connection.
