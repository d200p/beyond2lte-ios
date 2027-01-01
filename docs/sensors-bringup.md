# The Galaxy S10's sensors

Round 136, on the phone since build 129 (boot 140): the hub starts, runs its
program and gives readings. Round 144 (a hub that starts after a real power-on,
proximity, the motion sensors for programs) is not on the phone yet.

The accelerometer, the gyroscope, the magnetometer, the barometer, the light
sensor and the proximity sensor hang on a Broadcom BCM47752, a satellite
receiver with a small processor in it (`SHUB`), on an SPI bus. The driver is
Scion's for the Galaxy S9 ([third-party](third-party.md)), brought to this phone.

## The pieces

| Piece | File |
| --- | --- |
| The hub: bus, start, program, sensor protocol, `/dev/hakios-orientation` | `xnu-overlay/bsd/dev/b2l_shub.c`, `ssp/hakios.bcm_shub.h` |
| Rules without hardware: rates, units, the phone's orientation, the mark on the disk | `ssp/b2l_shub_model.h`, `ssp/hakios.ssp_*.h` |
| The program's place in the kernel image, and the script that fills it | `ssp/b2l_shub_slot.h`, `scripts/attach-shub-firmware.py` |
| The hub's supply on the PMIC | `ssp/b2l_hub_supply.h`, called from `B2LMali.cpp`, which has the PMIC's channel |
| iOS's sensor services | `xnu-overlay/iokit/Kernel/arm/hid/B2LHIDSensors.h` |
| iOS told which motion sensors there are | `userspace/b2l-motion.h`, in `b2l-kbd.c` |
| The orientation for backboardd | `userspace/b2l-orientation.c` |
| Tests: the whole driver against a made-up hub, 32 scenes, 63 broken variants | `tests/test_shub.py`, `tests/test_shub_slot.py`, `tests/ssp/` |
| Tests: supply, times, the proximity service; the motion types | `tests/test_sensor_service.py`, `tests/test_motion_types.py` |

The hub's program is Samsung's. It is in no public build: the kernel has an
empty slot of 448 KiB, and the owner's computer writes the phone's own file
(`bcm47752_shub.patch`) into the private image. With an empty slot the hub is
left alone.

## What happens in a boot

1. The device `/dev/hakios-orientation` is made before launchd. The hub is
   not touched for 40 s.
2. The bus (USI16, `spi@10970000`) gets its clocks: the 26 MHz oscillator,
   6.5 MHz on the wire. The chip is held in standby, its supply is looked at
   and switched on if it is off. Only then are the bus's pins and AP_SLEEP
   driven, and 20 ms later the chip is let go. With the supply off and not to be
   had, the pins stay low and there is no start.
3. Its ROM is woken (autobaud, a sync), given the program (486 writes, each
   acknowledged), and started. The program is asked who it is (0x55) and told
   where the sensors sit on the board.
4. iOS gets a service for each sensor the hub found: accelerometer,
   gyroscope, magnetometer, barometer, proximity.

A small file (`/usr/local/lib/.b2l-shub-start`) is written before step 2 and
again when the hub has run for five seconds. A kernel that finds its own try
unfinished twice leaves the hub alone; another build tries again.

A sensor runs only while something in iOS listens to it. The exception is the
accelerometer at 60 ms, for the orientation. Two seconds after the screen goes
dark everything stops but an accelerometer iOS asked for, at 200 ms, and the
proximity sensor during a call. A hub that falls silent is started again;
after three starts in a row it rests for a minute, and that three times. A hub
that ran for ten minutes has all its starts again.

An event carries the hub's own time for the sample. The hub's clock is set from
the phone's once a minute; a time of the future, older than half a second or
not after the one before is not believed, and the time of the reading is taken.

## The supply (round 144)

**Seen:** in boot 149, after a real power-on, the hub's ROM said nothing in all
three starts, and the hub was given up until the next boot. iOS's own logs of
boots 148 and 149 have the orientation as unknown throughout. In the seven boots
that came from TWRP the same code started it at the first try.

**Known:** the hub's node in the phone's device tree names its supply,
`vdd_mcu_1p8`, LDO21 of the S2MPS19, 1.8 V and no other. It is marked always
on, which is an order to Linux: under TWRP and Android the kernel switches it
on, and iOS then finds it on.

**Inferred:** that the boot loader alone leaves it off. The driver now reads the
rail before every start and logs it (`B2L SHUB: supply: LDO21 ..`). When it is
off it sets 1.8 V, reads that back, switches it on and waits 50 ms. A rail that
is on is left as it is at any level, and no other register is ever written.
`ec` in the log is on at 1.8 V.

What the driver switched on it switches off again when the hub is given up for
the boot, with the pins low first. A PMIC that has never answered says nothing
about the rail, and then the start is tried as it was before this round. One
that answered "off" and does not take the change ends the try.

## The motion sensors for programs (round 144)

**Seen:** no program ever asked the kernel for a reading, in any boot;
CoreMotion and locationd write "Unsupported HW type".

**Why:** the frameworks do not look for sensors. Each works out a number from the
product's name, once, and that says which sensors there are and who runs them.
This phone gives no product name, so the number is 0: no sensors.

Two answers hang on that number, and among the numbers iOS 27.2.1 knows 0x20 is
right for one of them:

- **The set of sensors.** With 0x20: accelerometer, gyroscope, compass and
  barometer as plain HID services, which the program reads and fuses itself.
  These are this phone's parts.
- **A word of abilities**, one bit each. With 0x20 it says that there is Apple's
  older motion coprocessor: walking and driving recognised, a phone felt on the
  body, fusion beside the processor. That is false here, so the word is written
  down on its own, as 0, which is what it is today. (Until the review of this
  round it was left to 0x20, and apps would have been told that activity is
  available.)

  locationd's word has one bit since round 145, the one that makes the object it
  talks to the coprocessor through. Boots 151 and 152: started again with the
  library and with 0, it fell four times in a row. A client asked for the absolute
  height, `CLBarometerCalibration registerClient:forNotification:` reached for that
  object and it was null; the kernel then left locationd without the library, and
  there was no heading. Its code takes for granted that who has a barometer has the
  object (259 places take it, 205 without a look). The object alone promises
  nothing: it finds no service, and what is asked of it fails and is logged. The
  locationd without the library, which has that bit because it is told the model,
  served the same request in the same boots and lived.

  Round 174: its satellite receiver hangs on the same number. For 0x20 locationd writes
  `CLGnssUnknownDevice` and never opens ours. The number is 0x9c for it since round 175 (0x23 in
  round 174, which has a modem and hangs on it): the same sensors, a receiver and no modem
  ([location](location.md)). The programs keep 0x20.

The library in the apps writes the word and the number where the frameworks keep
them, before they first ask. It writes only in the images it was made for, by
their UUID, so another build of iOS is as it was. SpringBoard is not told yet: it
has no need of it, and it is the interface.

A program asks the kernel once, when it starts, and the kernel says that there
are sensors only when the hub has started and they are found, some 45 s after the
phone's start. Said earlier, a program would wait for readings from a hub that may
never come up. So an app that was already there, also one that iOS had started by
itself in the background, has no motion sensors until it is closed and opened again.

locationd, which works out the heading, gets the same library for this alone.
Its start with the phone is as it always was. When SpringBoard has lived for four
minutes, with the hub running, locationd is ended once, and launchd starts it
again with the library. It is SpringBoard's life that counts and not the phone's
clock: in boot 150 the Home Screen was at work until about 90 s and locationd was
asked for at 105 s, and a first start after the data has moved takes longer. A
mark on the disk (`/usr/local/lib/.b2l-motion-start`) says whether the phone lived
two more minutes with that; it is closed then, also when the hub has fallen
meanwhile. Two tries unfinished, or four quick starts in a row, and locationd is
left as it was. Until it has started again there is no heading; the other motion
sensors do not wait for it.

**From its first start (round 177).** Ended at the fourth minute, locationd writes some 55 MB again (it wrote 52 in its first minutes), takes nine
seconds of a processor, opens the satellites a second time, and a map has no position meanwhile (boot 192). It need not be: locationd
takes a sensor's service whenever it comes. The first one of boot 190 asked for the steps' from the 45th second and had it at the
62nd, as soon as the hub was up. So a kernel that has once gone through the fourth minute well (its mark is closed) tells locationd before launchd
is there: `kern.b2l_sensors` says the four sensors to locationd alone (0x21f), and to the apps nothing until the hub runs, as ever.

- The first start of a new kernel is as before; from the second on, locationd is not ended.
- A mark of its own, `/usr/local/lib/.b2l-motion-early`, closed two minutes later. Two starts of the phone that do not get there, more
  than two starts of locationd in that time, or a hub without its four sensors, and this kernel goes back to the fourth minute for good.
- A hub that does not come leaves locationd with sensors that never speak for that one boot. Until now it was told the model, which promises them too.
- To look at: `B2L SHUB: locationd told of the sensors at its first start: 1 starts in two minutes, the sensors are there; it is not started again`,
  and no `locationd is told of the sensors: 1 started again`. `b2l_motion_early=0`: as before.

Checked on the computer only: every function that reads the number, in the three
images, was run in an emulator with 0 and with 0x20. What differs, beside the word
of abilities, is the set of
sensors, an antenna's number for a satellite receiver that is not there, one
number in CoreLocation whose use is not known, and locationd's list of position
providers. The library writes that list itself: empty, or, when the kernel tells
locationd the model, what an iPhone has but the cells (until round 173 it was
Wi-Fi alone: [location](location.md)). Thirteen readers
(eight in locationd, all of satellite positioning, five in CoreLocation) could
not be followed to their end.

**The gyroscope's unit (round 165).** Seen on the phone, build 156: the level follows a turn seconds late. iOS takes degrees a second:
CoreMotion turns what comes from the service into radians itself, in both of its filters and in `CMGyroData` (read in 24B156). It was
given radians, so every turn was 57 times too slow for it, and what an app sees followed the accelerometer alone, which the filter
trusts only over seconds. Now it is degrees. With that the axes begin to matter, and nothing had ever tried them: the hub writes its
turn rates twice, half a turn about the phone's length apart. Until round 179 the driver checked them against the accelerometer at each
start; now it is known that they are right (below). Tests: `tests/test_gyro_frame.py`.

| What | With 0x20 |
| --- | --- |
| Accelerometer, gyroscope, magnetometer, device motion | expected to work in any app |
| Heading (Compass, Maps) | expected; locationd's own calibration has to settle first |
| Altimeter, relative altitude | expected: CoreMotion works it out from the barometer's service. The correction it asks locationd for was not followed |
| Altimeter, absolute altitude | "not available" |
| Steps, activity (walking, driving), floors | "not available": wants the coprocessor |

The hub does count steps, and iOS has no way in for them but the coprocessor's
own protocol. Pretending to have one would be an invented answer.

The magnetometer's scale and axes were never compared with anything. The driver
logs twelve readings with their strength (`B2L SHUB: field: x y z uT, strength N`).
In Italy it should be about 46 away from metal and magnets, much the same
whichever way the phone is held. A strength that changes a lot with the direction
is the phone's own iron, which iOS calibrates away; the figure of eight is for that.

## Proximity (round 144)

The sensor is a lamp under the panel, so it is lit only while iOS wants it.
backboardd says so with the service's `DetectionMode`; 2, "active", is what a
call and an app that watches the sensor come to. The hub is not told that the
phone sleeps while the screen is dark for an ear. When the lamp goes out, or
the hub falls, a last "near" is taken back: a screen kept dark by it would stay
dark. If backboardd ends within two minutes of being given the service, or within
ten seconds of asking for the lamp or of an event of the sensor, the service is
withdrawn until the next boot.

Not tried on the phone. The distance at which "near" is said is the hub
program's own; Android's driver has commands to change it, not used here.

## Light: the brightness follows it (round 149)

Until round 148 the readings (about 230 lines, all from dim rooms, 0 to 35 lux)
did not show how the sensor under the panel reads by day. Boot 157 was outdoors
in the afternoon: 107 lines from 0 to 711 lux, in step with where the phone was.
The panel's own share stays under about 8 lux and shows only in the dark (0 lux
with the panel at its brightest, blue 83).

So iOS gets the service (0xFF00/4). CoreBrightness of 27.2.1 asks for nothing
more: `ALSSensorType`, `Placement`, `Orientation`, `Calibrated` and the
integration times are read if they are there. Two precautions:

- Below 60 lux the lowest of the last eight readings (1.6 s) is what iOS hears,
  so the brightness does not breathe with the picture (`b2l_lux_outside`).
- backboardd reads it. If backboardd ends within two minutes of getting it, or
  twice within a minute, the service goes until the next boot.

The sensor runs five times a second while the screen is lit, not in the dark.
Settings > Accessibility > Display & Text Size has iOS's own switch for it.
`b2l_shub_hid=0x2f` leaves it out. (Since round 171 the hub is told the panel's
brightness, command 0x91: below.)

## The interface turned with the phone

iOS takes the orientation from Apple's motion coprocessor, which this phone
does not have; Scion found the four methods of `CMDeviceOrientationManager`
through which backboardd hears of it. The kernel works the orientation out
(the axis with more than 0.75 g, held for 300 ms) and the library in
backboardd hands each change on, so nothing in user space polls.

With the interface on its side Core Animation asks Metal for a *turned*
texture over the panel's surface. Refused, as until this round, the panel
kept its last upright picture. See "Turned textures" in
[metal-on-panfrost.md](metal-on-panfrost.md).

Which landscape is which was taken from Apple's documentation: 3 is the top
of the phone to the left. `b2l_shub_turn=1` swaps the two.

**Boot 142: it turned, upside down on both sides.** The orientation was right
(3 on the left side, 4 on the right side in the log); the picture was stored
half a turn round. That is corrected where the picture is stored (round 139 in
[metal-on-panfrost.md](metal-on-panfrost.md)). Swapping the two landscapes
would straighten the picture and leave the touches the wrong way round. Not
on the phone yet.

**Boot 140: it never turned.** The part inside backboardd first asks which
program it is in, and gave the call 256 bytes for the path. iOS's kernel
refuses anything shorter than 4096, so the answer was no path, and the part
left without a word. It has the room now, and whatever stops it is said in
the log (`orientation: ...`). The kernel says when the orientation is read and
the first 24 changes (`B2L SHUB: the phone is ...`). Test:
`tests/test_orientation_start.py`.

## Steps (round 159)

`bsd/dev/ssp/b2l_steps.h`, `b2l_shub.c` (`steps_tell`), `B2LHIDSensors.h` (`message`), `b2l-motion.h`; `tests/test_steps.py`,
`test_shub.py`, `test_sensor_service.py`, `test_motion_types.py`. Read in locationd of 24B156; not yet seen on the phone.

An iPhone's motion coprocessor counts the steps by itself, also with the phone asleep in a pocket, and tells locationd in messages of its
own over a HID service (vendor page 0xFF0C, usage 1). The first byte says what the rest is. The one with the steps, number 4, is 64 bytes:
the steps since the start, how many of them are new, the length of a step, how long they took, the pace. From there iOS does what it
always does: distance, its database, Health.

The S10's hub counts steps too (its sensor 18): 4 bytes, the steps since it last said so. Here each of its reports is added up, and at most
every 2.56 s one message in the coprocessor's words goes out.

- The steps are the hub's, none is made up. The length of a step is: 17 cm and 30 more for each step a second, a usual man's or woman's
  figure, where the coprocessor has measured. So the distance is an estimate.
- iOS takes the first message after a start as where to count from: those steps are not counted, as on an iPhone.
- With the display off the hub may keep its reports until something wakes it. The steps are all there then, but dated at that moment.
- Not told: the kind of motion (standing, walking, driving: message 3), floors, and the pace to programs that ask for it live. With the
  pace locationd begins to measure each person's step with the satellites, which this phone gives it only while somebody asks for a
  position.

In the log: `B2L SHUB: the hub counts steps`, `B2L HID: step counter's first message`.

## Boot arguments

| Argument | Meaning |
| --- | --- |
| `b2l_shub=0` | the hub is left alone, no sensors |
| `b2l_shub_ldo=0` | the hub's supply is looked at and never switched; if it is off there is no start |
| `b2l_shub_hid=N` | the sensors iOS is given: 1 accelerometer, 2 gyroscope, 4 magnetometer, 8 barometer, 0x10 light, 0x20 proximity, 0x40 steps (default 0x7f; 0x3f until round 159, 0x2f until round 148). Without all of the first four no program is told of motion sensors |
| `b2l_motion_early=0` | locationd is told at the fourth minute in every start, and started again for it |
| `b2l_motion=N` | who is told of the motion sensors: 1 the apps, 2 locationd, 3 both (default), 0 nobody |
| `b2l_shub_turn=N` | 1 swaps the two landscapes, 2 leaves the orientation out |
| `b2l_shake=0` | iOS is told of no jolt: nothing is undone by shaking the phone, as until round 179 |
| `b2l_raise=N` | the gestures of [raise to wake](raise-to-wake.md): 1 "wake up motion", 2 "pick up", 3 both (default), 0 there is no such switch |

## Shake to undo (round 179)

It never worked, and nothing in the kernel's list of refusals said so: the wish was taken and nothing came of it. While an app is on the
screen UIKit asks backboardd to be told of a jolt of more than 1.9 g, and backboardd writes that on the accelerometer's service as a
property, `Shake` (`setInterruptEventThresholds:1.9` in its log, 14 times in two starts). Apple's sensor then speaks up
by itself when it is jolted, with nobody listening to its readings. backboardd compares the reading with each app's
measure and tells the app; only then does UIKit ask for the readings, look for the to and fro of a hand, and say "Shake detected".

Now a reading of more than 1.5 g on any axis goes out while iOS has that wish, marked as a jolt (CoreMotion leaves those alone). The sensor
runs at 60 ms while the display is lit as it did, for the orientation: no more current. A short knock can fall between two readings; a hand
that shakes goes to and fro for longer. `B2LHIDSensors.h` (`setProperties`), `b2l_shub.c` (`b2l_shub_shake`); `tests/test_shub.py`,
`test_sensor_service.py`. In the log, once a start: `B2L SHUB: a jolt, which iOS asked to hear of`. Read in backboardd and UIKitCore of
24B156, not seen on the phone.

## Two drivers, one register

A pin bank of the Exynos has no "set this bit" register. The hub's bus is on
GPH0 beside the amplifiers' I2C, and its standby pin on GPG0 beside the Wi-Fi
chip's power: a change is a read and a write of the whole bank, and two
drivers at once could undo each other's. All three now go through one lock
(`b2l_pins_rmw`).

## Not here

- **GPS.** The same chip. Since round 151 there is (`b2l_gnss=0`: not) a way to its
  satellite side for one program, with this driver's thread as the only one
  that speaks to the hub ([location](location.md)). Nobody has a position from
  it without Broadcom's closed program.
- The gestures the hub offers, but for the one that wakes the phone when it is raised (round 177: [raise to wake](raise-to-wake.md)):
  iOS takes those from its own coprocessor.

The rest of the phone's sensors, by its device tree:

| Part | Where | Why it is left |
| --- | --- | --- |
| Heart rate and blood oxygen, MAX86915 | I2C at 108E0000, address 0x57 | reachable, but iOS on a phone has no use for it: Health takes these from a watch |
| NFC | the same bus, 0x27 | round 151: switched off at every start and asked once who it is; iOS's NFC speaks to Apple's own controller and its secure element; round 177 answers in its place for the reading of tags (`nfc.md`) |
| Grip, SX9330 | I2C at 104F0000, 0x28 | only lowers the modem's transmit power, and there is no modem here |
| Cover magnets, two hall switches | GPA3-6, GPA0-2 | for a cover that closes, which no iPhone has |
| Fingerprint, under the panel | not in the device tree's normal part | belongs to the secure world, which gives it to nobody else |
| Thermistors by the processor, the Wi-Fi chip and the power amplifier | ADC at 15C40000, channels 0, 2, 7 | the kernel already watches the processor's own sensors; iOS's thermal daemon has a table for each product, and a sensor under the wrong name would slow the phone down or dim it |
| Battery's temperature | the charger's and the gauge's driver | given to iOS already |

## Round 171: what the hub is told, and the light's colour

- The hub's first command now has this board's revision (it was the first prototype's), the light sensor's seven numbers, the limits
  of the proximity's lamp. The panel's brightness and the panel's own count of the picture above the sensor go to it as they change
  (`b2l_panel_told=0`), so that it takes the panel's share out of what it sees.
- What the hub learned of the gyroscope and the compass is kept on the disk and given back at each start.
- Asked for that count (command 0x90) the phone's hub never answers (build 160, boot 184): not asked any more since round 172.
- Four commands in a row without an answer: it is started again.
- **True Tone.** The hub gives a colour temperature with the lux. iOS wants X, Y and Z and a property `crgb` on the light sensor; then
  True Tone is in Settings > Display. The temperature's point comes from daylight's curve from 4000 K up and the glowing body's below. Under
  60 lux, where the panel's own picture is part of what the sensor sees, and for lamps that have no temperature (2700 to 8000 K are
  believed), the last good colour stays. `b2l_true_tone=0`: no True Tone. `hid/b2l_light_colour.h`, `tests/test_light_colour.py`.
- The grip sensor, the fingerprint reader and the heart rate sensor lose their supplies: iOS has no use for them (`b2l_idle_chips=`).

## Round 172: the light in time, and the level

**A warm flash when the display comes on, and a slow automatic brightness.** CoreBrightness waits a quarter of a second for the first
reading after the display is on, then goes on without one, with a white point of its own of about 3950 K: True Tone's correction, shown until a
reading came, 1.1 s later in the log of boot 183. The hub's thread slept up to half a second in the dark, asked for the light last, and gave
only readings that were different. Now the display wakes the thread, the light sensor is asked for first and every 100 ms, every reading is
given while iOS asks, and if none has come after 150 ms the last one before the dark is given, once. A lamp switched on counts at once: more
than 24 lux above the lowest is more than the panel's own light can add. At 0 lux the colour is still said.

**The level, and the gyroscope's axes (settled in round 179).** The driver's own comparison of the gyroscope with the accelerometer said "not
clear" in every one of 75 lots of steps, so builds 161 to 166 wrote down 160 samples of a turn (`a turn, N: ...`). Boot 185 has two such
turns. Tried on the PC: every way the three axes can lie (48), each with seven scales, against how the ground moved in the accelerometer's
reading. Over the two together the best is what iOS is given, axes as sent and in degrees a second: 0.34 and 0.72 of the movement is left. The
hub's other way, half a turn about the length, leaves 1.34 and 1.10 at the scale that suits it best: worse than no gyroscope at all. (One more
comes as near as ours, y and z changed for one another as in a mirror; no chip can be mounted so.) What is left is the hand's own push, which
the accelerometer feels too; that is why the check in the driver never had an answer. Both the check and the recorder are gone. Whether the level looks right is for an eye on the phone: nobody
has looked at it since iOS gets degrees.
