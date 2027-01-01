# Two kernels read from one end to the other (round 171)

On 28 December 2026 the two kernels this port stands between were read as a whole, not looked things up in: Samsung's for this
phone (4.14, the published source, and the image of the phone's own firmware beside it) and Apple's (the published XNU this kernel is
built from, and iOS 27's own kernel as a picture of what a real iPhone has switched on). What follows says how thoroughly, what
came of it, and what did not. Samsung's code is GPL and nothing of it was copied: addresses, numbers and orders of steps are facts,
written here in our own words and code.

## How it was read

Nobody read every byte, and this page does not say so. Every file that is compiled for this phone was opened; how far each was read:

| part | files | read | the rest |
|---|---|---|---|
| Samsung: power, clocks, heat | 373 | 94 | opened and skimmed; of 167 written for several chips the parts for this one |
| Samsung: display and touch | 179 | 73 | in part, or the first lines where they were another chip's |
| Samsung: charging and USB | 286 | 67 | skimmed |
| Samsung: sound and vibration | 51 new or changed | 42 | skimmed |
| Samsung: cameras | 127 new or changed | 41 | skimmed |
| Samsung: GPU and video | 626, and 170 more that the first list had missed | 89, and 123 | skimmed; of 11 firmware files the ends only |
| Samsung: sensors, fingerprint, NFC, modem | 168 | 92 | skimmed |
| Samsung: Wi-Fi and Bluetooth | 233 | 14, 16 in part | what is compiled, skimmed |
| Samsung: memory, disk, core, headers | 485 and 522 | 68 and 277 | skimmed |
| Apple: XNU's source | 4406 | 181 in the places that count, with all of our patches | 2630 by a program that took out every condition, boot argument and sysctl; 1595 by name only: manuals, Intel, tests, the monitor this chip has not |
| Apple: iOS 27's kernel | 305 parts | 3 by eye, by their strings and names | 255 skimmed, 42 by a program, 5 without a word in them |

What is compiled for a DEVELOPMENT kernel and not for the RELEASE one an iPhone runs was found by a program over the whole tree, and
each of our options was taken out only after another program had shown that no line left uses a name that goes with it.

## What came of it

**The kernel as an iPhone's** (`patches/0110-b2l-as-an-iphone.patch`, `config/MASTER.arm64.b2l`). No check of every sum for an
overflow (8277 calls of a handler), no questions before every mutex, no DTrace, lock statistics, zone leak finder, I/O trace, micro
stackshots and the like; the console's third mode off; the log's ring 24 MB smaller. SHA-256 with the processor's instructions: Apple's own
routine was linked in and called by nobody; its first block is compared with C's. launchd marks groups of threads as efficient or as
best effort: the scheduler's first choice of a cluster now asks for the mark, so those start on the small and middle cores
(`b2l_light=0`: as before), with this port's own service threads beside them. LRCPC is not announced: the two large cores have none and
each use was a trap.

**What Samsung does for this chip's own faults.** A broadcast TLB invalidation after each local one, a barrier after each line of the
instruction cache, and a TLB conflict abort cured by a flush instead of a panic.

**613 MB more memory** (`docs/ram-profile.md`). Two pieces the stock kernel keeps for itself, one for the camera's launch and one it
lends as a cache, were nobody's here.

**The disk** (`docs/native-ufs-transport.md`). Reads before writes, a flush that is given 20 seconds, a refused command given again.

**The chip's own safety nets** (`iokit/Kernel/arm/b2l_guard.h`, `B2LGuard.cpp`, `tests/test_guard.py`). None of them was spoken to before:

- the watchdog: 30 s, fed every 8. A phone nobody runs any more restarts by itself, and the next start's log says
  `B2L GUARD: why this start: THE WATCHDOG`. Fed through a panic's text, stopped for a phone switched off on its charger. `b2l_watchdog=0`;
- the interconnect's 37 watchers: a request nobody answers ends in an error with an address, not in a processor that waits for ever.
  A panic says what they kept (`B2L PANIC BUS`), what the M4's or the ARM cores' error registers say, and the power firmware's own last
  twelve lines. `b2l_bus_watch=0`, `1` to look only;
- the temperature units' own switch-off at 115 degrees: only read and said, whether it is armed;
- the power chip's line that halves the processors' and the GPU's clocks for some microseconds when the battery's voltage falls under
  a mark: made for a phone with an old battery. `b2l_droop=0`, `1` to look only;
- the 2 MB cache before the memory, which the power firmware switches: on, for the small and middle processors, as stock, and emptied
  before every restart, as stock. `b2l_llc=0` leaves it as the boot chain did, `2`…`8` give it to others;
- who keeps the memory awake: the firmware's own count, for the modem, the sound, the voice block and the processors, said at the start
  and after one and fifteen minutes in the dark.

All but the watchdog are under one mark on the disk (`bsd/dev/b2l_try.h`): a kernel that stops under them twice leaves them out.

**The GPU's heat** in steps, 650, 572, 433, 325 MHz, one at each look from 85 degrees on, the boot chain's clock only at 90. It fell
from 702 MHz to the lowest at 85 and stayed there until 75.

**Charging** (`b2l_charge.h`). Nothing had set the charger's two limits since the boot loader: the battery took 560 mA at most, whatever
was at the other end, and only the chip's own protection knew heat from cold. The limits follow the port, the battery, the charger and
the socket now: a computer as before, a wall charger 1500 mA at most (`b2l_charge_most=`; stock 2100), less from 39 degrees with the
display on, none in the frost. `b2l_charge=1` only says what it would do. The float voltage is never touched.

**The charge limit of Settings > Battery** (`b2l_smc.h`). powerd writes it to a service of an iPhone's power chip, one key of two
bytes; that service is here for powerd alone and with that key alone. The charge stops at the limit and begins again two percent under
it. A battery above the limit is not emptied on the cable, as an iPhone's is.

**The display** (`docs/brightness-bringup.md`). Its current limit, its light after its first picture, 10 ms after sleep out instead of
120, its clock by what it shows, its temperature told, and iOS's colour matrices: Night Shift, colour filters, the white point.

**True Tone** (`iokit/Kernel/arm/hid/b2l_light_colour.h`, `docs/sensors-bringup.md`).

**Low Power Mode** (`userspace/b2l-low-power.h`). On an iPhone it takes the whole chip to a budget of 2000 mW; here it only dimmed and
stopped mail. The two larger clusters stay at the boot chain's clocks under a finger too, the GPU stops at 572 MHz.

**Chips that lie idle.** The grip sensor, the secure element, the card's coil, the fingerprint reader and the heart rate sensor lose
their supplies (`b2l_idle_chips=`), and the video block has power only while a film plays (`docs/video-decoder.md`).

**Radio** (`docs/wifi-bringup.md`, `docs/bluetooth-bringup.md`). Networks without a key; one announcement in three heard in the dark; the
chip answers for the phone's address; both radios raise a line when they have something, where they were asked 20 and 33 times a second.

**Cameras** (`docs/camera-bringup.md`), **sensors**, **touch**: a bus whose data wire a chip holds is freed by hand, a chip that starts
again is set up again, the hub hears its board's numbers.

**Apps** that require an accelerometer, a gyroscope or an autofocus camera were refused at installation, though all three are here and
work: MobileGestalt looks for a node or a property of that name in the device tree (`uefi/XnuLoader/DeviceTree.c`). Since round 179 the
same for those that require a satellite receiver (`gps`), which is here since round 175.

## What was looked at and left

- **Sixteen bits of address-space number.** Samsung uses them; with eight, more than 255 processes share numbers and lose translations
  when two of a pair follow each other. Apple's files do not compile with them outside SPTM, so that path has run on no machine.
  The three kinds of core can do sixteen (`ID_AA64MMFR0_EL1` 7:4 = 2 in all, read on the phone in round 171).
- **Cache-coherent disk and radio.** Samsung lets both see the processors' caches. Every transfer here cleans them by hand. A round of
  its own, one device at a time.
- **Link-time optimisation.** Apple uses it. 66000 calls go to functions of eight instructions or fewer. Alone in a build.
- **The GPU's and the memory's clock by the work**, the interconnect's priorities, jobs queued two at a time, tiler memory that grows:
  they need measuring on the phone, one after the other.
- **The GPU's compression of layers**: tried in round 167, slower.
- **The charger's 9 volts**, the panel's brightness table in its flash, encryption by the disk's controller, raise to wake, the Bixby
  key as an action button, 239 MB kept for the modem: each is the owner's decision.
- **Partial updates of the panel, the scaler and the JPEG block**: large, and no fault behind them.

**Nothing of round 171 has been on the phone yet.**
