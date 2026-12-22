# The Galaxy S10's sensors

Round 136, on the phone since build 129 (boot 140): the hub starts, runs its
program and gives readings. The interface did not turn, see below. The accelerometer, the gyroscope, the magnetometer, the
barometer, the light sensor and the proximity sensor hang on a Broadcom
BCM47752, a satellite receiver with a small processor in it (`SHUB`), on an
SPI bus. The driver is Scion's for the Galaxy S9
([third-party](third-party.md)), brought to this phone.

## The pieces

| Piece | File |
| --- | --- |
| The hub: bus, start, program, sensor protocol, `/dev/hakios-orientation` | `xnu-overlay/bsd/dev/b2l_shub.c`, `ssp/hakios.bcm_shub.h` |
| Rules without hardware: rates, units, the phone's orientation, the mark on the disk | `ssp/b2l_shub_model.h`, `ssp/hakios.ssp_*.h` |
| The program's place in the kernel image, and the script that fills it | `ssp/b2l_shub_slot.h`, `scripts/attach-shub-firmware.py` |
| iOS's four sensor services | `xnu-overlay/iokit/Kernel/arm/hid/B2LHIDSensors.h` |
| The orientation for backboardd | `userspace/b2l-orientation.c` |
| Tests: the whole driver against a made-up hub, 18 scenes, 29 broken variants | `tests/test_shub.py`, `tests/test_shub_slot.py`, `tests/ssp/` |

The hub's program is Samsung's. It is in no public build: the kernel has an
empty slot of 448 KiB, and the owner's computer writes the phone's own file
(`bcm47752_shub.patch`) into the private image. With an empty slot the hub is
left alone.

## What happens in a boot

1. The device `/dev/hakios-orientation` is made before launchd. The hub is
   not touched for 40 s.
2. The bus (USI16, `spi@10970000`) gets its clocks: the 26 MHz oscillator,
   6.5 MHz on the wire. No supply is switched: LDO21 is always on. The chip is
   held in standby 20 ms and let go.
3. Its ROM is woken (autobaud, a sync), given the program (486 writes, each
   acknowledged), and started. The program is asked who it is (0x55) and told
   where the sensors sit on the board.
4. iOS gets a service for each sensor the hub found: accelerometer,
   gyroscope, magnetometer, barometer.

A small file (`/usr/local/lib/.b2l-shub-start`) is written before step 2 and
again when the hub has run for five seconds. A kernel that finds its own try
unfinished twice leaves the hub alone; another build tries again.

A sensor runs only while something in iOS listens to it. The exception is the
accelerometer at 60 ms, for the orientation. Two seconds after the screen goes
dark everything stops but an accelerometer iOS asked for, at 200 ms. A hub
that falls silent is started again, three times at most.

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

## Boot arguments

| Argument | Meaning |
| --- | --- |
| `b2l_shub=0` | the hub is left alone, no sensors |
| `b2l_shub_hid=N` | the sensors iOS is given: 1 accelerometer, 2 gyroscope, 4 magnetometer, 8 barometer, 0x10 light, 0x20 proximity (default 0xf) |
| `b2l_shub_turn=N` | 1 swaps the two landscapes, 2 leaves the orientation out |

Light and proximity are not given to iOS by default. The light sensor sits
under the panel and reads the panel's own light too, so auto-brightness would
follow itself up and down; for now its readings are written to the log with
the panel's level (40 lines at most), which is what a correction needs. The
proximity sensor's lamp shines through the panel and would be seen.

## Two drivers, one register

A pin bank of the Exynos has no "set this bit" register. The hub's bus is on
GPH0 beside the amplifiers' I2C, and its standby pin on GPG0 beside the Wi-Fi
chip's power: a change is a read and a write of the whole bank, and two
drivers at once could undo each other's. All three now go through one lock
(`b2l_pins_rmw`).

## Not here

- **GPS.** The same chip. Scion has spoken to its satellite side on the S9
  and has no position yet: the chip only measures, and the engine that makes a
  position of it is Broadcom's closed program on Android.
- The magnetometer's scale is Scion's inference from the size of the earth's
  field, not checked against a compass.
- The step counter and gestures the hub offers: iOS takes those from its own
  coprocessor.
