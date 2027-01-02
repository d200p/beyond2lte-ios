# What the phone draws

Every stretch with the display on or off gets a line, `B2L BATTERY: the display was off for ...`, with the mean current and how
busy the processors were (`B2LBattery.cpp`, round 136).

## Boot 155: five percent in seven minutes

The phone was used in the car, on battery, from a start.

| Part | Mean current | Processors |
|---|---|---|
| the first two minutes (display off from the first) | 733 mA | all eight busy, then 39 % |
| CarPlay asked for again and again, display on | 1018 mA | 23 % |
| display off, nothing to do | 430 to 570 mA | 11 %, often under 2 % |

About 100 mAh in all. The gauge gives this battery 2201 mAh when full, out of 3273 as designed, so each percent is worth a third
less than on a new one: 5 % shown, about 3 % of a new battery. In the first two minutes every service of iOS starts, as on any
phone. The last line is the one that is wrong.

## Round 147

- **The memory's clock comes down with the display off.** It stayed at 2093 MHz whenever Wi-Fi was on: round 113 suspected its
  change of a stop which was found, one round later, to be something else (`docs/wifi-bringup.md`), and the rule was never
  undone. Now 421 MHz while the panel sleeps, whatever Wi-Fi does, and back to 2093 before the panel wakes.
- **It goes up again, with the processors, when there is work** although the display is off: 30 % of all the processors, or two
  looks in a row that find the GPU at work, which is CarPlay's picture on a locked phone. Three seconds with nothing drawn end it.
  Until now such a picture would have been drawn and encoded at 442 to 520 MHz.
- **A line says which blocks of the chip have power** a minute into each stretch: `B2L BATTERY: with the display off, ... blocks
  with power: ...; without: ...`. Stock switches off the ones nobody uses; what the boot chain leaves on here is not known yet.
  Only read (`b2l_domains.h`).

Lines: `B2L ACPM: memory 421000 kHz, panel asleep`, `display off and drawing for another one`. `b2l_mif_standby=0` keeps the memory
up as before.

## Boot 156: five percent in seventeen minutes with the display off

Build 141, no charger, 1040 s with the display off: **383 mA on average** (359 to 435), about 111 mAh, the processors busy 3 % of
the time, the memory at 421 MHz, the battery at 30 C. 111 mAh is 5 % of the 2201 mAh this gauge gives a full battery. The floor is
the same when the chip is cool, so it is not work: it is what is on. All sixteen blocks of the chip had power, the nine that
nothing here uses among them.

(A stretch of the same boot said +269 mA. That is current going *into* the battery, with the charger attached: no measure of a
drain, as the line itself says.)

## Round 148

- **The nine blocks without a user are switched off**, two and a half minutes into the boot, for the rest of it: npu0, npu1, dspm,
  dsps, isphq, isplp, vra2, iva, g2d (`b2l_blocks_off.h`: the order and the monitor's call are the stock phone's). One that does not
  go off comes on again and ends it. `B2L BLOCKS: without power now: ...`; two starts that stop within a minute of it leave them on
  until another build (`/usr/local/lib/.b2l-blocks-off`); `b2l_blocks_off=0` leaves them as found.
- **Two more clocks rest with the display**: the interconnect's (534 to 400 MHz) and the display block's own (640 to 134), up again
  before the panel wakes, and the interconnect also with the memory for work done in the dark. Stock lets the interconnect go to
  200 while neither storage nor USB is at work; nothing here says when that is, so it stays at what storage asks for.
  `b2l_int_standby_khz=`, `b2l_disp_standby_khz=`, 0 leaves a clock alone.

- **The Wi-Fi radio may sleep between beacons in the dark** (`b2l_wifi_doze.h`, docs/wifi-bringup.md): after ten quiet seconds, and
  never while a car's screen is drawn. `b2l_wifi_doze=0` leaves it listening; since round 171
  it does so with the display on too when nobody touches it, `1` keeps that to the dark.

What each gives is not known before the next boot's lines (`the display was off for ...`) are beside boot 156's 383 mA.

The GPU was looked at and is not one of them: its cores and its cache lose their power a moment after the last job.

In that boot's 1040 dark seconds the processors were at work about 3 % of the time, at their lowest clocks: what counts is what stays
powered, not what runs. Of that work the kernel (1.4 to 3.3 s in 30) and launchd (0.6 to 2 s) were the most and nothing said why.
Now the kernel's log does: `B2L KTHREADS` has the kernel's threads that worked, `B2L DARK` with `B2L STACK` what the busiest programs
were at (threads at work only; a program once, eight at most). The rest is known: `seputil` started again every ten seconds,
`airplayd` and wifid asking each other for a peer-to-peer interface every two, wifid asking for an iCloud account every five.

What is left, likely larger and harder: the processors' own deep idle (a core that has nothing to do only waits, with its power on:
stock switches it off through the monitor after 2 to 3.5 ms), and the Wi-Fi chip's own deep sleep beyond the radio's.

Not done in that round: a memory clock that follows the load with the display on, as stock has; the processors' deep idle; the
whole Wi-Fi chip's sleep; the flash's (hibern8). Round 151 has the first two and the last one, below. (Boots 33 to 35 blamed the
memory's clock for the stripes after a wake; it was not that: the panel had lost the memory of S-Boot's mask in its sleep.)

What starts the same program for ever is named too: `B2L RESPAWN` (`b2l_respawn.h`) has the job's label and arguments at the fifth
start and at each doubling. With the label a job can be told to stay off by launchd's own list.

## Boot 157: three and a half hours, nearly all in the dark

Build 142, no charger, display off, stretches of 520 to 1801 s: 318, 319, 335, 338, 339, 340, 347, 349 and **383 mA** (boot 156: 383).
The processors were busy 3 to 5 %. With the display on: 814 to 1389 mA. A full battery is 2070 to 2090 mAh by its gauge, of the 3273
it had when new, so 340 mA empties it in about six hours. Switching nine blocks off and resting two clocks gave some 40 mA; the floor
is somewhere else. Three things were found:

1. The storage was written without end: 230 to 290 MB every five to ten seconds, some 400 GB in that boot. Solved in round 149
   (docs/apfs-data-volume.md). It kept the storage, the interconnect and one processor from resting.
2. The USB link was started again 425 times with nothing in the socket.
3. The rest is what neither kernel below leaves on.

## How the stock kernel rests, and how Apple's does (read before round 149's changes)

| | the stock phone's kernel | Apple's kernel on an iPhone | this port until round 149 |
|---|---|---|---|
| a core with nothing to do | waits; after 2 to 3.5 ms it is switched off through the monitor | waits; the core switches itself off | waits, power on |
| clusters | the big one off when both of its cores idle for 10 ms | the performance controller takes cores and clusters out of use | all on |
| all idle, display off | after 10 ms: the memory at rest, most blocks without power ("SICD") | the same by its power controller | - |
| nothing to do for longer | suspend: memory refreshes itself, everything else off; woken by the clock, keys, modem, Wi-Fi | "system idle sleep": the whole system suspends; short dark wakes for alarms and the network | forbidden (`sleep-disabled`): always awake |
| clocks nobody uses | about 110 registers written at start let each unit stop its own clock | by the hardware | as the boot chain left them |
| USB without a cable | its analogue part off | off | on, started again twice a minute |
| storage | link asleep (hibern8) | the same | link up |
| interconnect | 200 MHz | - | 400 MHz |

The large one is the suspend: every driver here would have to put its device away and bring it back. It is a piece of work of its own
and not in this round. The other rows are.

## Round 149: four measures, one after the other

They do not all come at once: `b2l_dark.h` waits until the display has been off without a charger for 80 s, takes six readings of the
current (two minutes), and then puts the next measure in, from four minutes after the start. So one boot of twenty minutes in the dark
says what each is worth:

    B2L REST: in the dark, 1 of 4 measures in (the last: the USB at rest without a cable): 312 mA on average over 120 s (...); the stretch before 338

Each stays in force from then on, with the display on too where it applies.

- **The USB at rest without a cable** (`b2l_usb_gadget.c`, the charger's chip says when there is one, `b2l_battery_cable`): the
  controller stopped, its analogue part asleep and isolated; a cable brings it back within a second. `b2l_usb_rest=0`.
- **The clocks that stop by themselves** (`b2l_clock_gates.h`): what the stock kernel writes at start for the blocks this port uses.
  Audio, the storage's own gate and the droop protection are left as they are. `b2l_gates=0`.
- **The interconnect at 200 MHz** in the dark (`B2L_INT_REST_KHZ`), back up with the memory for work. `b2l_bus_rest=0`.
- **The four larger processors down** (`b2l_cores.h`, `B2LCPU.cpp`, patch 0097): by the way Apple's kernel has for it
  (`sched_perfcontrol_update_powered_cores`: threads and timers move off, the processor says good-bye, and starts again like at boot),
  with the stock kernel's words to the power controller and the monitor's CPU_OFF. After five seconds with nothing to do (longer when
  they were hardly gone), back at once for work and before the panel wakes. A trial of three times comes first. `b2l_cores=0`.

The first, second and fourth have a mark on the disk (`/usr/local/lib/.b2l-usb-rest`, `-clock-gates`, `-cores-down`): a start that stops
within the trial counts, and after two the measure is left out until another build.

Left (the three in the middle are round 151's): the suspend; the small cores' own switching off; the storage's hibern8; the Wi-Fi
link's; the blocks isppre, mfc, vts, aud and the
display's in the dark. `seputil --daemonize-reseed` (com.apple.prngseedd) is still started every ten seconds.

### Who launchd and the busy kernel thread were

Boot 157's sampler caught launchd in one system call for 254 of 255 looks at work: number 36, `sync()`, which it calls by itself. And
the kernel thread that took one to three seconds in thirty came in steps of about 965 ms, which fits the data volume's own commits
(every five to ten seconds). That thread has no name in the log, so this is reckoned, not seen. Both wrote the same 230 to 290 MB again
each time, for the reason corrected in this round (pages the kernel maps writable were found changed after every write). launchd was
4.5 % of a processor over the whole boot and the kernel 7.8 %, of 38 % for everything. In boot 159 both should nearly be gone from
`B2L CPUTOP`; if they are not, the reason above was not the only one.

## Round 149: the questions that are answered are no longer asked

A diagnosis that has given its answer costs time, battery and room in the log for nothing. Gone from the kernel and from the
Metal layer:

- the sampler of SpringBoard's main thread, every 4 ms while the picture stood still after a finger (round 142), and the one
  of the programs at work with the display off (round 148): the answers were SpringBoard's own work, and launchd's sync();
- the GPU's figures of each job by kind, of each call, of each wait (rounds 121 to 130): a read of the job's memory and
  several of the clock for each chain. What is left of the GPU's lines comes every 5000 jobs, not every 500;
- the look at the letters of Maps (rounds 130, 131), with a second copy of the small textures that every write went into too;
- the line of each finger, with its place on the screen: it also told which keys of the keyboard were pressed;
- a clock in SpringBoard that woke each minute to count frame rates; IOKit's "busy=0" and each change of the memory's clock.

Kept: crashes and exits, `B2L FRAMES`, `B2L CPUTOP`, `B2L KTHREADS`, `B2L UFS PERF`, and what this round's own changes need.
New: `js=` in `B2L LIVE`, the number of JavaScript conversions (FJCVTZS) made by trap: the only instruction still emulated.

### Two more that woke the phone in the dark

- `seputil --daemonize-reseed` (com.apple.prngseedd) ended at once and was started again every ten seconds, 46 ms of a processor
  each time. It stays now, asleep in its last call, as the daemon it is on an iPhone (`b2l_respawn.h`, patch 0098).
- Without a network `locationd` asked `timed` for the time once a second, and `timed` never had one: docs/rtc-bringup.md, round 149.

## Round 151: what is measured, and what rests now

Written and tested on the computer; the phone has not run it yet.

**Measured.** Both PMICs have a power meter that iOS and this port never asked (`b2l_power_meter.h`): eight supplies of the main
one, three of the second. Which supply feeds what was found on this phone by loading one part at a time. `B2L POWER` says at the end
of each stretch with the display on or off what each drew, in milliwatts; the GPU's goes to iOS too, on the accelerator and as an
energy channel of IOReport (`B2LReports.cpp`). `b2l_meters=0`, `b2l_ioreport=0`.

**Heat.** iOS thought the phone cool whatever happened: on this model it reads the level from AppleSMCSensorDispatcher, which was not
there. It is, with the level made from the battery's thermistor and the chip's own sensors (`b2l_heat.h`), and the eight temperatures
are HID sensors as on an iPhone. All its trips are above what was seen in three weeks of use, so nothing is slowed that was not
before. `b2l_heat=0`.

**The battery.** Its nominal capacity was taken for what the gauge can give at the load of the moment (2070 to 2200 mAh). The gauge
keeps the cell's own capacity too, 2254 mAh, of 3300 when new: 68 %, the same as Samsung's kernel says. So the short days are half the
cell's: at 340 mA it lasts six and a half hours where a new one lasts nearly ten.

**The panel's frames stand still with its picture** (`B2LFramebuffer.cpp`). The display controller fetched the whole picture from
memory sixty times a second whether it changed or not. The panel keeps what it was sent last and shows it by itself, so 100 ms after
the last new picture the trigger of the frames is shut, and the next picture opens it. `b2l_still=0`.

**The memory's clock follows** (`B2LMali.cpp`): 676 MHz instead of 2093 once the picture has stood still for 400 ms, no core is
loaded, nobody touches and the GPU is off; back before the GPU's first job. `b2l_mif_still=0`.

**Three more measures of the dark**, after round 149's four, 200 s apart, each with a trial of its own, a mark on the disk and a boot
argument. All seven take about half an hour in the dark to be measured (`B2L REST`).

| | what rests | mark | leave out |
|---|---|---|---|
| 5 | the disk's link (hibern8), 200 ms after the last request (`b2l_ufs_link.h`) | `.b2l-disk-rest` | `b2l_ufs_rest=0` |
| 6 | the radio's PCIe link (L1.2) between two looks at the chip (`b2l_wifi_link_rest.h`) | `.b2l-wifi-rest` | `b2l_wifi_rest=0` |
| 7 | a processor that waits for long enough goes without power (`b2l_idle_down.h`), all but the first | `.b2l-idle-down` | `b2l_idle_down=0` |

And no wait writes the first level of a processor's cache out any more: Apple's kernel does that before every wait on a chip that is
not Apple's, for processors whose caches do not see each other. Here they do.

**Video is encoded by the block made for it** (docs/video-decoder.md): the processor took two and a half to three cores, 84 degrees
and 1.4 to 1.8 A for CarPlay's picture. `b2l_mfc_enc=0`.

Still not here: the suspend of the whole phone (every driver would have to put its device away and bring it back), the power of a
whole cluster and of the chip's core when all processors wait (stock's "cpd" and "sicd": only once the seventh measure has held on
the phone), and the Wi-Fi chip's own deep sleep beyond its radio's and its link's.

## Round 153: the battery's health in Settings

Settings shows it only for a battery that has proved to be Apple's. On an iPhone a chip in the battery is asked by `AppleBatteryAuth`, and
`AppleAuthCPRelay` below it says `isTrustedForUI`: powerd wants that one with the pack's `ID` above it, and Settings
(BatteryUsageUI) the relay below an `AppleBatteryAuth` of the pack's `PackIndex`, or it drops the pack. This battery has no such chip.
That it is said to be trusted is the decision of the phone's owner; the capacity (2299 of 3273 mAh, 70 %) and the cycles are the
fuel gauge's own, and `TrustedBatteryEnabled` is no, so nobody asks for the figures an iPhone's battery signs. `b2l_batt_trust=0` leaves it out.
In boot 164 powerd took the battery for a trusted one, and Settings showed a wheel all the same: see below.

## Round 154 (boot 164): and why it still did not show

Settings read the battery without one complaint: capacity, cycles, state. Then it asked whether the phone is slowed down because of an old
battery (`getManagementState`), heard 0, "Unknown current state", and took that for "no data yet". Three places can answer: the peak power manager
of the iPhone 16 Pro Max (`ApplePPM`, a chip this phone does not have), the notification
`com.apple.thermalmonitor.ageAwareMitigationState`, and what PerfPowerServices last kept of it (0, read on the phone). On iPhones without that
manager thermalmonitord publishes the notification's state; for this model it does not.

backboardd's library says it now (`userspace/b2l-aging.c`): 2, "not slowed down", which is so, because nothing here lowers a frequency for the battery's
age. To read: `battery's age: the phone is not slowed down because of it: said to iOS`. Settings should then say 70 % and, below 80, that the
battery wants service. Not seen on the phone yet.

## Round 167: "this iPhone cannot determine" the battery's peak

Boot 177: the health is there, 71 %, and below it Settings cannot say whether the battery still gives the phone its peak. powerd's own log has
the reason: `flags=34603012 state=5`, and before it `Battery P0 threshold is not set`. It holds the cell's inner resistance (`WeightedRa` of
the pack) against a limit it is told in the state of `com.apple.system.batteryHealth.p0Threshold`, by the peak power manager of an iPhone,
and with a limit of 0 the flag 0x2000000 makes state 5 of it: not to be determined.

The resistance is measured here: the fuel gauge works it out from how the cell's voltage falls under load (RCell, register 0x14), and the
kernel publishes it now. To read: `the cell's inner resistance is N mOhm (register 0x14 = ...)`: 221 on boot 179.

## Round 169: and where powerd looks for it

Boot 179: still "cannot determine". powerd's log has two different reasons, before and after second 31. Until then no limit; then
thermalmonitord tells it one, Apple's own for a battery whose chemistry it does not know (849), so round 167's limit from this side was
one too many and is gone. From then on `Failed to read battery weightedRa`: iOS 27 takes the resistance from the pack's first bank,
an `AppleSmartBatteryBank` below `AppleSmartBatteryPack` with a `BatteryData` of its own, and this kernel said `BankCount` 0. There is one
bank now, the phone's one cell.

## Round 161: the disk's supply drew 460 mW all night, and why none of the seven measures had ever run

Written and tested on the computer; the phone has not run it yet.

**What the meters said.** In the dark the phone draws 620 to 750 mW by its own power chips (boots 162 to 176), and 435 to 500 of them
on one supply, the main chip's 2 V, the same in every stretch of every boot, whatever ran. The other supplies read as they do under
Samsung's kernel, so the scale is right. Under that kernel, in the recovery, on this phone:

| | that supply |
|---|---|
| nothing asked of the disk | 37 mW |
| 38 reads of 4 KB a second | 320 mW |
| reading at full speed | 542 mW |

It is what the disk hangs on, and what costs is not the reading: it is the link being awake. Samsung's kernel puts it to sleep 16 ms
after the last request; here it was awake from the start to the end.

**Why.** Its sleep has been written since round 151, as the fifth of seven measures that come one after the other in the dark. They
waited for a phone without a charger, since the battery's current was all there was to judge them by; and this phone lies on its cable
nearly all the time. In no boot that was kept did even the first of them come into force. So the order of things changed
(`b2l_dark.h`):

- with a cable in too: what is measured is what the power chips say, the battery's current beside it when there is no cable. Two
  readings let go by and four taken, 20 s each;
- the disk first, then the radio's link, the clocks, the interconnect, the four larger processors, the processors' own deep idle; the
  USB's rest last, and only without a cable;
- a measure that this kernel has come to the end of in an earlier start (its mark on the disk) is in force at once in the next, the
  disk's four minutes after the start and with the display on too, the others when the display first goes off.

      B2L REST: in the dark for 80 s, after the disk's link asleep when nothing is asked of it: ... mW in all, ... on the disk's supply; a cable is in; before that ... and ...

**Sooner.** The link sleeps after 25 ms, not 200, and does not stay awake for the later flush of written data (half a second): waking it
costs a few tenths of a millisecond. The tests are the ones of round 151 (`tests/test_ufs_queue.py 4` to `7`), with the driver broken in ten ways.

**The jack.** Without a line that tells of it the jack is asked every two seconds while the display is on, and each look kept a processor
for some 50 ms: the codec's wires are moved by hand, a microsecond for each half of the clock. The codec takes 25 MHz; now a read of the
pins is the wait. A codec that does not say who it is that way is asked slowly as before, once and for the rest of the boot.

**No longer asked** (their answers were given long ago): a line each second for the first five minutes, the clock of each processor
measured by 56 runs of additions, twice at the start and once more every 30 s; who keeps IOKit busy, with the stacks of configd and timed, at
60 and 120 s, in the thread that sets the clocks; the words of the power firmware's channels.

The kernel's own threads have names now, so `B2L KTHREADS` says whose the work is. `sysctl kern.apfs_rw` can be read from the USB console.

## Round 164: half an hour without a cable, and the half that no meter sees

Boot 177 (build 155), 30 minutes on a table with the display off and no cable, all seven measures in force: 100 to 97 %, 149 mA on
average, **633 mW**. The power chips told of **316**. The processors were busy 2 % of the time, so it is not work: it is what is on.

What the meters do not see hangs on the battery itself: the Wi-Fi and Bluetooth chip, the touch chip's 3 V, the display's own supplies,
the amplifiers; and what is lost in the conversions. Which of them it is was not measured: that can only be done by putting each to
rest. What is known is how this port differed from the stock kernel, which does all four of these:

| | what rests | how | leave out |
|---|---|---|---|
| touch | the chip's two supplies go (`b2l_touch_power.h`) | it was only told to sleep; it is started again before the display is on | `b2l_touch_rest=0` |
| GPU | the block around the cores, its clock tree and its PLL (`b2l_gpu_power.h`) | 47 mW on its supply with nothing drawn for half an hour: these are measured | `b2l_gpu_rest=0` |
| Wi-Fi | the whole chip, told that the phone sleeps, in D3hot, its link in L1.2 (`osfmk/arm64/b2l_wifi_sleep.h`) | awake it kept its link awake: the measure of round 151 was left out in every start ("0 looks of 40") | `b2l_wifi_rest=0` |
| Bluetooth | the chip between two messages, and its scans cut (`b2l_bt_rest.h`) | see below | `b2l_bt_rest=0` |

**The meter for them.** The battery's gauge (MAX77705) knows the whole phone's current, with a cable in too: the charger tells it what it
lets in. `B2L REST` says it first now, and `B2L BATTERY: the display was off for ...` has it as well.

**Wi-Fi.** The chip is told over its control ring, answers, its configuration is kept and it goes to D3hot. It wakes the phone with a pin
when something comes for it; until the pin has proved itself, and in the trial, it is looked at every 10 s, then every 60. While it
sleeps it lets through what is addressed to this phone, the ARP requests for its address and its IPv6 neighbours' questions. Other
multicast (the announcements of printers and televisions) does not reach iOS in the dark. Never with a Bluetooth link or a car's
screen. **If it does not come back** there is no Wi-Fi until the phone starts again; after two such starts this kernel leaves it alone.

**Bluetooth.** iOS never sends this chip the vendor's command that lets it sleep: an iPhone's has its own arrangement. And iOS lets it
listen for Low Energy devices 75 to 100 % of the time (its log: `Main:30ms/40ms`, `Main:30ms/30ms`), the display off or not: on an
iPhone that is a second, small receiver's work. In the dark, with nothing linked, the scan is cut to 30 ms of every 300 (iOS's own
figure for what may wait), and the pin that keeps the chip awake goes low 100 ms after the last byte. The commands for it are our own;
iOS's wait meanwhile, and the answers are kept from it. With the display on, or a link, all is as iOS asked within some 50 ms.

Each has its mark on the disk and is tried once in the dark, after a stretch in which the phone is measured as it is. One that does
not work is left out by itself. Tests: `test_touch_power.py`, `test_gpu_power.py`, `test_wifi_sleep.py`, `test_wifi_gen1.py`,
`test_bt_rest.py`, `test_bt_serve.py`, `test_dark.py`. **Not on the phone yet: what each is worth will be in the log of the next start.**

## Round 165: the touch chip needs its time

Boot 178 tried it for the first time. Given its power again the chip was asked every 10 ms, each question cut off after 3 ms, for
0.7 s: three times nothing, and it kept its power for the rest of the boot. Left alone for a second it answered at the first
question. The stock kernel lets a question end, asks 20 ms after the last one and waits up to 2 s; the trial does the same now and
says how long the chip took. If that is more than 300 ms the first touch after the display would be lost, so the power stays and
the chip is told to stop looking for fingers instead ("sense off"); the set-up of every start brings it back.

## Round 171: a night of 17 hours and 49 minutes, and the supplies nobody ever measured

Boot 183 (build 159), no cable from 01:11:11 to about 19:00, the display lit five times for some 23 s in all: 100 to 33 %, 3.8 % an hour,
**340 mW** on average (322 to 356 in stretches of half an hour). Build 155 drew 633.

It is not work. All the processors' supplies together drew 5 mW, three of the four small cores were without power 90 to 96 % of the time, the
Wi-Fi chip slept 97 % of it and the disk's link 29.5 s of every 30. The eleven supplies the two meters follow told of some 60 mW, once their
own error is taken off (85 counts of the main chip's with nothing to measure). The other 200 to 250 hang on the battery itself or on supplies
no meter was ever pointed at: the two chips have 56.

- **All 56 were read once**, in the dark of boot 185 (`B2L RAILS`, gone since round 173). Counts, not milliwatts: the unit differs from supply to supply.
- **The panel without power** (`b2l_panel_power.h`, `B2LPanelPower.h`). In the recovery, with the display off, the stock kernel has the display's three
  supplies (1.6, 1.8 and 3.0 V) off. This one had the panel asleep with all of them on. Now, when the panel has slept, the link goes to its
  lowest state, its reset goes low and the supplies go; for the next picture they come back, and what the panel had been told is told again.
  First a survey (which supplies, whether the panel's own measured colours can be read back and are the same after it), then one try in the dark, behind a mark
  (`/usr/local/lib/.b2l-panel-rest`); two failures leave it off. `b2l_panel_rest=0`. Waking takes some 25 ms more.
- **The interface iOS looked for all night.** AirPlay's server asked for the interface with the part "awdl" every two seconds, 6897 times in under four
  hours, and Wi-Fi's daemon answered each: with the keychain's question below a quarter of all the work in the dark. `awdl0` is there now
  (`b2l_awdl.h`), says what it is and that it is down: the radio's firmware is Samsung's and does not speak Apple's protocol, so AirDrop does not begin to work by
  this. `b2l_awdl=0`.
  Round 179: boot 197 had the question still, all night, and wifid first among the programs in the dark. CoreWiFi ties itself to an interface before it
  asks for its part, and the tie ends with request 12, what the card can do, which `awdl0` refused. It is answered: nothing, no bit is set. To be seen
  in the kernel's log: `awdl0: wifid gets 12`, then `96` and `97`, each `answered`.
- **The keychain's question**, every five seconds: Wi-Fi's daemon asks whether iCloud's keychain is on, and is told that nobody is signed in. That is so. An
  iPhone without an account says the same, and nothing here is missing: left alone.
  Round 179, the gate: it is the help iOS's devices of one account give each other in joining networks (the switch `NearbyAutoJoinAssist`). An account ends it,
  or an override in iOS's own feature switches; not done, for it would stay lost to an owner who signs in later. It costs some 4 s of securityd in 600 s.
- **The log.** After ten minutes of dark what is told again and again comes every ten minutes and not every thirty seconds, and the disk is written every
  20 s, not 5 (`b2l_report_apart`). The night's was 3 MB, half of it numbers that had not moved.
- **The sensor hub** is looked at every 0.1 s in the dark, not every 25 ms: somebody in iOS keeps the accelerometer on all night, and it has five readings a second.

Looked at and left: the keys every 30 ms and the Bluetooth UART every 30 ms (5 mW is what *all* processors draw; the second would touch a car's link), and the
whole chip's sleep of the stock kernel (SICD), a large change for perhaps 30 to 50 mW.

**Nothing of this has been on the phone yet**: what each is worth will be in the log of build 160.

### And with the display on

The rounds before looked at the dark. Boots 182 and 183 read with the display on, supply by supply: somebody reading costs about 1000 mW
at the power chips and 2200 to 2350 mW in all; somebody scrolling 2100 to 3000 mW at the chips. What was found there, none of it on the
phone yet:

| What was seen | What is done now |
| --- | --- |
| the picture still, the processors nearly idle, and their clocks at the boot rates (1053, 1222, 1378 MHz) all the same | after half a second of it they go to the stock kernel's lowest (442, 377, 520 MHz). A finger, a key and the GPU's first job bring them back at once, a busy processor at the next look (`b2l_acpm_calm`, `b2l_cpu_calm=0`) |
| 15 % of work anywhere took all three clusters up. Of 234 looks at raised clusters 104 found the middle one with next to nothing to do, 79 the little one, 26 the large one | a cluster goes up for a finger, for a processor of its own that is busy, or for the whole phone's work if it has a part in it (`b2l_acpm_level`). The highest rates are the same |
| the GPU stayed on for 500 ms after its last job: on for 26 to 99 % of the time for 1 to 3 % of work | 60 ms (stock: 50). Pictures that follow each other, a film's 24 a second too, keep it on. The memory's lower clock comes after 200 ms of a still picture, not 400 |
| the Wi-Fi radio listened all the time | it sleeps between beacons with the display on too, once nobody has touched it for ten seconds and next to nothing passes (docs/wifi-bringup.md) |
| after a new build the disk's link stayed awake until the phone had lain in the dark for some minutes: its supply at 540 mW, against 150 to 180 | the mark of the build before lets the new one begin its own trial four minutes after the start, display on or not. Its own mark is written all the same |

`B2L ACPM` now says how much of its time the processors spent at the lowest clocks with the display on.

Looked at and left as it is:

- **The panel's emission supply.** Samsung lowers it by level, some 5 % of what the light costs, but together with a gamma for each
  level. This port changes only the lit part of a line. The supply alone would move the colours for some tens of mW.
- **The memory's clock by the work.** Left until round 177: see "The memory's clock with the GPU's" below.
- **Processors 4, 6 and 7** almost never lose their power with the display on. Their thresholds are the stock kernel's; 30 to 50 mW.
- **The charger.** With a cable in, the battery was never seen to take more than 560 mA: nothing in this kernel set the charger's
  limits. That was the state when this was written; what came of it is the next section.

### Round 171, after both kernels were read (`two-kernels.md`)

- **Charging by what the cable gives** (`b2l_charge.h`, `tests/test_charge.py`): the port, then the temperatures of battery, charger and socket,
  then what a weak charger can hold. At most 1500 mA (`b2l_charge_most=`, 2100 is stock's); a computer 550 as before. To read: `B2L CHARGE`.
- **The charge limit** of Settings > Battery (`b2l_smc.h`, `tests/test_smc.py`): `B2L CHARGE: iOS wants the battery charged to N%`.
- **Low Power Mode**: SpringBoard tells the kernel (`kern.b2l_low_power`). With the display on the two larger clusters stay at 1222 and
  1378 MHz under a finger too, and the GPU works at 572 MHz at most; a car's pictures are let alone. `B2L POWER: Low Power Mode on`.
- **The display's clock** 333 and 200 MHz for 640 (`docs/brightness-bringup.md`), the panel off by its own supply chip in the dark.
- **Five chips without a use, and the video block**, have no power: `B2L IDLE`, `B2L BLOCKS: mfc`.
- **The GPU's block without power** under a lit picture that stands still (`b2l_gpu_lit_rest=0`: as before).
- **Two radios that raise a line** where they were asked 20 and 33 times a second (`b2l_wake_pins=0`), a radio that hears one announcement in
  three and answers the router by itself.
- **The battery's gauge** is told the battery's temperature: it reckons resistance and what is left by it.

None of it has been on the phone: build 160 will say what each is worth.

## Round 174: a clock without its voltage, and the car in the dark

- **The cameras' bus** (`b2l_rate_camera()`): it ran at 666 MHz by its multiplexer alone. That clock belongs to the firmware's domain `dvfs_cam`, which wants
  0.72 V for it, and nobody asked. Until round 171 the display's 640 MHz kept the shared line at 0.71 V; at 333 MHz it is 0.58 V, and from build 160 on
  sites were written wrong now and then: groups of eight, aligned to eight, the odd ones a copy of the even (boot 185, two photographs of four). Asked for
  before the bus is made fast, given back once it is slow.
- **The video block** at 267 MHz for 134: the same voltage (0.58 V), half the time. `b2l_mfc_khz=0`: as before.
  Since round 177 a 4K film asks for 400 to 666 MHz, with their voltage, while it plays ([video](video-decoder.md)).
- **CarPlay with the phone's display off** (boot 187: 2651 mW, 550 of them the two faster clusters, raised 97 % of the time for 8 % of work): a cluster
  goes up for a busy processor of its own alone, and is back after 0.3 s. `b2l_cpu_car=0`: as before.

## Round 175: a display that did not come back, faster processors, and a weak cell

**The display's own supplies.** Build 163 was the first to switch them off in the dark (round 174), and in boot 189 the display stayed black after half an
hour in a pocket: the phone lived, sounds and all. What was wrong, each found in the log and in Samsung's driver, `dsim_reg.c`:

- The link's two requests, to enter its sleep and to leave it, were given in the wrong order on the way back: the one to enter has to be taken away first.
- The panel's reset was raised while the link was still asleep, so the panel saw its lines move.
- A panel that did not answer was asked again the same way, for ever. From the second try on there is a whole new start now: supplies off, a wait, on, reset, and
  the panel's words from the first ("BROUGHT BACK" in the log, or "STILL SILENT").
- A trial that failed was marked as done, and the next night did it again. There are three marks now (`b2l_try.h`): not tried, well, refused. A refused one is
  never repeated by itself.

The trial goes in three steps, the least first, and after each the panel is set up, asked and compared: the link down and up with the supplies on; the supplies
off for 0.4 s; the same with the link's own PLL off. What was good before a step that is not stays good. `b2l_panel_rest=0`: never.

*Round 177.* Build 165 (boot 192) ended at the first step, with the panel's power never touched: "2 of its 112 bytes were gone, 2 are missing now", then "BROUGHT
BACK after 1". The panel had answered all along. Its own sleep costs it two bytes, the lit part of a line: every wake sends them again and the trial's first step
did not. A model of a panel with that habit gives the same refusal (`tests/test_panel_power.py`). Now every step is given what a wake gives, and the line names
the registers that had lost something (`registers 0xb1`, or 0xcab1b5f4 after the power was away: the first four). If it is not 0xb1 after the first step, this
explanation is wrong and the line says so.

Read against Samsung's driver once more (order and times only): 3.0 V, 1.8 V and 1.6 V up in this order and down in the other; 10 ms; the reset up; 5 ms, and 5 more before
the first word; 10 ms after the word to wake; 120 ms after the word to sleep before anything is taken away. Ours are the same or longer. One thing differs: there the reset
goes up while the link's wires are still off and they wake after it, here they are awake first. Ours is what brought the
panel back in boot 192; the stock order is now the third and last thing a silent panel is offered. The chip's guard against a short is set for a lit panel by the boot
loader and never touched.

**The processors.** The little and the middle cluster stopped at 1586 and 2002 MHz, their last clocks at a low voltage. Samsung's own limits are 1950 and 2314
(`/cpufreq` in its device tree), and the firmware brings the voltage with the clock (1.06 and 1.03 V for 0.89). They are given
(`b2l_acpm_raised`) to a cluster with a processor of its own that is busy, with the chip under 69 degrees and the cell under 38, taken back at 76 and 39;
never for a finger alone, for a car's picture, in the dark or in Low Power Mode. `b2l_cpu_top=0`: as before. The large cluster stays at 2080: over that Samsung
switches cores off and watches the current with a circuit of its own (`exynos-ocp`), which this kernel does not drive.

**A weak cell** (`b2l_battery_weak_step`). On 29 December 2026 the phone went dark with 16 to 18 percent left: 2995 mV at 2.9 A. The cell holds 2250 mAh of 3300 and
loses 0.19 ohm times the current inside, more in the cold. So each reading of the gauge is taken to a load of 2.9 A:

| | processors | GPU |
|---|---|---|
| under 15 percent, no charger | the two larger clusters at 1222 and 1378 MHz | 572 MHz at most |
| less than 3100 mV left at 2.9 A, at any charge | all three at the boot chain's clocks | 433 MHz at most |

The second ends after three good readings (3200 mV, a minute), and is told on the display (`b2l_weak_notice.h`, `userspace/b2l-weak-cell.h`): once each
time, with the display on, half an hour apart at least, as one of SpringBoard's own notices. Of 346 readings of a month without a charger it would have been 12, all under 30
percent. `b2l_weak_notice=0`: no notice.

None of it has been on the phone: build 164 will say.

## The GPU's clock with little to do (round 176, b2l_gpu_ease.h)

Until then 702 MHz for any work at all. The firmware's own table for this phone: 702 MHz 662 mV, 572 631, 433 606, 325 575. The same work
costs 9 % less at 572 and 16 % less at 433, and so does the clock that beats while the cores wait for the next picture. It comes down for a
film, a small thing that turns, the camera's picture; never with a finger there or in the 1.5 s after it, nor while a car's picture is
encoded. Down a step after 0.8 s under a fifth (433 MHz) or three tenths (572) of the GPU's time, up to the top after 7 ms of work
without a pause: a heavy picture among light ones takes 14 ms instead of 11. A change takes 0.18 ms (boots 189, 190).
`b2l_gpu_ease=0` is the rule off, and `ease off` over the cable on a running phone. Read `B2L GPU EASE`. Boot 191: 44 s at 702 MHz, 1 at 572, 8 at 433.

## The memory's clock with the GPU's (round 177, b2l_gpu_ease.h, memoryFollows)

The memory stood at 2093 MHz whenever anything on the display moved, whatever the GPU did. The stock kernel pairs the two: with the GPU at 572 MHz it asks for 1794, at 433
for 1352. Now so does this one, with the steps of the section above: a film without a video block, a small thing that turns, a clock with its seconds.

- Only with the display on, and only where nobody else would feel it: no finger on the glass or in the last 1.5 s, no cluster of processors loaded, no camera, no video
  being decoded or encoded, no car. The clusters' thread says so ten times a second, and at once when a finger comes.
- Up before the GPU's clock, down after it. A change takes 0.2 ms, and there are two or three in a film.
- The display controller reads 1.05 GB/s; at 1352 MHz the memory moves 21.6. It changes under the controller's reading, as the stock kernel has it all the time; here it had been
  done only at the start and under a picture that stood still. So its link is asked (`b2l_fb_link_errors`): one complaint within a second of the memory being slower, and it
  is off until the next start (`B2L GPU MEMORY: OFF`).

It begins after the trials of the GPU's chains, behind a mark of its own (`/usr/local/lib/.b2l-mem-ease`, taken away after 20 changes). `b2l_mem_ease=0`: never. To read:
`B2L GPU MEMORY: 12400 ms below its highest clock with the display on and the GPU at work, down 3 times` (made up). What it saves the battery's meter has to say. `tests/test_mem_ease.py`.
NOT yet seen on the phone.

## The shader cores between a car's pictures (round 177, `b2l_gpu_car_rest=1`; NOT on by default)

While a car's screen is drawn the GPU has power 95 % of the time for 27 % of work: its pictures come closer together than the 60 ms after which the whole of it goes
off, and those 60 ms have to stay. With this argument the twelve shader cores alone go off 3 ms after the last chain and come back before the next one; the L2, the
tiler, the address space and the clock stay as they are. Only while pictures are encoded and no camera runs (so a car, not a film made here), never between the chains
of a picture, never with a chain on. The caches are cleaned first: ARM's list of this GPU's faults wants it. `B2L GPU CAR: the shader cores rested 240 times, 3100 ms;
back in 40 us, 90 at the most` is said with the other numbers of every 5000 chains; if the last figure goes over 500 it is not worth it. Cores that do not come back:
a reset, as after a fault, and none of it until the next start (`B2L GPU CAR: OFF`). Expected: a part of 55 mW. To be tried in the car by somebody who
is not driving, and only after a day on which CarPlay was well. `tests/test_gpu_car_rest.py`. NOT yet seen on the phone; the numbers above are made up.

## iOS's own pictures on the panel, enlarged by the display controller (round 176, B2LPages.h)

iOS draws 1179 x 2556, the panel has 1440 x 3040, and the GPU drew every picture a second time for it: 1.55 ms of its time and 35 MB of
memory traffic each. The controller can enlarge while it reads (its channel 1, `b2l_scaler.h`), eight pixels weighed across and four down
where the GPU's sampler has two by two. For that iOS's pages lie in one piece of memory (`B2L SURF: the window server's page`), and iOS is told the truth
about when a page may be drawn into again. One picture may wait in front.

On the phone (boots 191 and 192, `pages on` for a while) it worked without an error and gained nothing: of 1646 pictures of one try 583 went without a
copy and 1061 were copied because iOS's second or third page lay in pieces: it makes them a minute or more after the start. Of the pictures
whose page was in one piece more than half were copied too: a "busy" was followed by eight copies. Round 177:

- three pieces of 12144 KB below 4 GB are put by while the kernel starts, next to the panel's own buffers (`B2L PAGES: 3 of 3 pieces ... put by`),
  and go to backboardd's surfaces of that size that carry no name or the name "CA Framebuffer" (`B2L SURF: the window server's page 2, "CA Framebuffer",
  ... in a piece put by`). It costs nothing: iOS's three pages take that memory anyway, with pages off as well. What iOS has not asked for
  after 10000 pictures goes back (`B2L PAGES: iOS has taken 3 of the pieces put by, 0 given back`), and a piece whose surface is gone serves again;
- iOS's question now waits for the refresh that sets the page free, 17 ms at most and not 2, and nothing is copied after a "busy". When a
  picture more than enough has waited for twelve questions in a row, one is answered soon and iOS leaves a refresh out that nobody misses;
- a controller that takes nothing for two hundred questions (seconds) ends it: `off until the next start`, and the GPU copies.

Against the model of the controller and of a window server with three pages (`tests/test_scaler.py`), seven loads by five clocks: 51300 pictures seen of
52500, every one without a copy, and 50700 with copies; with the GPU near its limit 1494 of 1500 and not 1439. The worst case is 6 % fewer: an iOS
whose question comes 11 ms after the refresh, with one picture in nine that takes the GPU 26 ms.

Off at the start: `pages on` over the cable begins, `pages` counts, `b2l_pages=2` has it on from the beginning and 0 does not even make the memory in
one piece. The first word of the hardware that something is wrong ends it until the next start, and the GPU copies again. NOT yet seen on
the phone.

## Round 177: a wireless pad

What happened until now with the phone on a pad: the receiver of the coil (IDT P9320) speaks Qi by itself, and the charger's second input stands
open as the boot loader leaves it (its registers, read at every start: 525 mA at most, 550 to 900 to the battery). So it did charge, and iOS showed
it, as a cable of 15 W. But the battery's temperature, iOS's own limit and a cell that is too high were only looked at with a cable in, and the
receiver told the pad what arrives without this phone's own correction (the twelve figures a pad needs to tell a phone from a coin under it).
None of it is among the chips `b2l_idle_chips` switches off: that is the coil of the old card readers.

Now (`b2l_pad.h`, `bsd/dev/b2l_pad.c`, called where the cable's own rule is):

- 1.5 s after the pad's voltage comes the receiver is asked who it is, given its figures and 5.5 V, each read back; then the pad is asked for 475 mA, 100 more
  each second, up to 800 (4.4 W: what Samsung asks of a plain pad). A receiver that does not answer, or is another chip: 525, as before.
- The battery gets 1500 mA at most, less by its temperature, by the stock phone's rows for pads, which are lower than a cable's: 1000 from 38 degrees (and 600
  mA of the pad, 450 with the display on), 750 from 41 and nothing over 4.0 V, nothing from 45; 750 under 15, 330 under 5, nothing at 0.
- It stops at iOS's limit; the phone then lives on the pad and the battery is left alone.
- With a cable in as well the cable has the word and the pad's limit is at rest (425 mA).
- iOS is told that it is wireless, 5 W.

What it does not do: the faster ways (9 V and more), which want Samsung's words to Samsung's pads; charging something else from the phone's back.

    B2L PAD: the receiver knows this phone's figures (it says 20 .., the pad is of kind 2): 5500 mV out, ... mV from the coil
    B2L PAD: 800 mA of the pad now, 1500 to the battery (a plain pad); battery 2714 hundredths of a degree, 3942 mV
    B2L PAD: gone

`b2l_pad=2`: the receiver is not spoken to, 525 mA at most, the temperatures all the same. `b2l_pad=0`: as it was before this round.
## Round 177: what still looked, looks no more

With the display off and no cable the phone drew 324 mW, the processors busy 1.2 % of the time. Part of what woke them was the port's own:
the keys, the headphones' socket and the touch chip looked at 33 times a second, the sensor hub four times a second. All have a line that
says it. Now they are believed.

- **Keys, socket, touch chip** (`b2l_input_rest.h`, `B2LInput.cpp`, `B2LWakePins.h`): in the dark, with no key down and nothing under way, the
  pins are opened (either way they move) and the thread sleeps; whatever moves shuts its own pin and calls it, and it looks as before. It looks
  every 2 s all the same: a pin that has moved three times without its interrupt ends this until the next start. In the log: `B2L INPUT: the
  pins' interrupts: ...`, then once `asleep until a key, the jack or the touch chip says so`. `b2l_input_irq=0`: 33 times a second as before.
- **Sensor hub** (`b2l_shub.c`): its thread waits for the hub's line, or for somebody who calls (an interval changed, the display on). Steps are
  counted by the hub, which tells when there are some. `b2l_shub_irq=0`: as before. The line's own row is `B2L POWER: wake pin gpa1-7: it tells
  by its interrupt`.

`b2l_wake_pins=0` turns every such pin off, the radios' too.

## Rounds 177 and 179: the phone's sleep (off; the console's `sleep on`, `sleep chip`, `sleep off`)

An iPhone in a pocket is asleep as a whole: the programs stopped, the processors off, woken by a key, the radio, or a clock that powerd has set
for the next alarm or upkeep. Here the root domain was told never to (`sleep-disabled` in the device tree), so a hundred daemons went on all
night. ios-b1lte did all of it on this same phone (`Documentation/OPEN_QUESTIONS-sleep.md` there): it works, back in 77 ms, but each sleep
writes 168 to 273 MB first (its processors lose power, so the disk's data must be safe), the sensor hub was mute afterwards, and what it saves was never measured.

**What is done here** stops one step earlier. The root domain goes its normal way: it tells the programs, stops them, and calls the platform's
`sleepKernel()`. That one waits instead of switching the processors off (`B2LSleep.h`). The kernel's own threads go on: they feed the chip's
watchdog, answer the network, keep its keys, read the battery. Nothing is lost, so nothing is written, and nothing has to be set up again. The
processors go without power between two wakes as they already do, only that now there is hardly anything left to wake them.

When it may (`b2l_sleep.h`, `tests/test_sleep.py`): display off for a minute, no cable or pad (nor one of which nothing is known), no Bluetooth link,
no car (its screen drawn in the last five minutes, or its touch screen and buttons there), nothing played or recorded, no camera, more than 5 % of
battery, five minutes after the start, and nothing that came in during the last 15 s. Between two sleeps 30 s, as an iPhone; after one that something
cut short within two minutes twice as long as before, up to eight minutes. iOS's own reasons to stay awake count as on an iPhone.

For how long: until 2 s before the first of the times powerd has set (alarms and timers, upkeep, mail), an hour at most, five minutes
if it set none. What ends it: a key or two taps, the socket, a cable or pad, somebody who calls over Bluetooth, and a frame from the network that is for
a program (data or the beginning or end of a connection, or UDP, to this phone; not what is for everybody, not what the kernel answers alone).

### The switch, and the trial (round 179, `b2l_sleep_trial.h`)

On the console, kept over restarts in `/usr/local/lib/.b2l-sleep` (12 bytes with a sum; what makes no sense counts as off):

    sleep on          the programs                  sleep             how it is, the trial, the sum of the day
    sleep chip        and the chip around them      sleep 60 [chip]   once, 60 s at most, whatever is chosen
    sleep off

`b2l_sleep=0` as a boot argument is stronger than what was chosen. `b2l_sleep=1` and `2` switch it on without a choice, for that start, until something
else is typed. The note is read two minutes after the start; before that nothing sleeps, and the console says so.

It earns its length: a minute at most, then five, then as long as iOS wants. Each step takes three sleeps of 10 s or more **and** the display
on for 3 s after one of them. `sleep chip` after `sleep on` begins anew.

Before each sleep the programs' last writes are brought to the disk, then the note that the phone sleeps. Ten seconds or more after it, with the
programs going, the note written and the Wi-Fi chip not lost, the sleep counts as good; during the first two steps, and for the console's single ones, the
note stays until the display has been on as well. A start that finds it there switches the sleep off until the console is told otherwise. An
empty battery during the trial looks the same. So do two keys held for 10 s, which is what one does with a phone that stays dark.

Programs that stay stopped while the kernel goes on: after 100 s the note is written, after 140 s the phone starts again by a panic that says so.

### What it says

    B2L SLEEP: as chosen on the console (...): known in two minutes              at the start
    B2L SLEEP: on, the programs; the trial's step 1 of 3, 2 well in it           two minutes later
    B2L SLEEP: begins, for 60 s at most; iOS wants to be woken in: an alarm -1 s, its upkeep 243, its mail -1 (-1: not)     (the trial only)
    B2L SLEEP: awake after 60 s: it was long enough                              (the trial only)
    B2L SLEEP: the 3. of them: 241 s of 241, ended by: iOS's own upkeep is due; 310 mW before, 190 in it (12 readings), 420 after; Wi-Fi as it was; step 3, 0 well
    B2L SLEEP: a day: asleep 21000 s of 30000 in the dark on the battery, 96 times (80 to the end, 14 the network); iOS had nothing against it for 29800; 190 mW asleep, 320 awake in the dark
    B2L SLEEP: SWITCHED OFF: ...                                                  and why

(The numbers are made up.) The gauge is read every 20 s, for the whole phone: a sleep below 20 s may have no reading in it. `before` is the mean of
the last three in the dark, `after` the first one 10 to 30 s after the wake. Sixty of these lines a day at most; the sum once in 24 h, and on the console at
any time. It is kept with the sleep off as well: "iOS had nothing against it for" is how long powerd let the phone go to sleep.

### Does iOS ask for it?

Yes. On boots 185 and 187 the root domain refused iOS's wish 109 times in 12,745 s and 72 times in 11,712 s, always for the one reason
that was ours, `sleep-disabled`. Of those who say so in the logs, nobody else held it for 97.7 and 99.5 % of that time (boot 197 has no such lines). Those who did, for seconds: runningboardd for a program at work, audiomxd after a
sound, SpringBoard around the display, transfers of cloudd. mDNSResponder was not among them. A real iPhone17,2's device tree has no `sleep-disabled`; ours keeps it,
because without this driver's word nothing may sleep here.

Who ends it early is locationd: every 190 to 215 s it asks to be woken four to five minutes later. So expect sleeps of some four minutes, not of
an hour. With round 177's rule each of those would have doubled the wait before the next.

**What it cannot do.** The clocks do not stop, unlike on an iPhone: for a program the time has passed in one step. One that watches others by that
clock could think them stuck. watchdogd, which would start the phone again for it, does not run here. Setting the clock that they see back is not
possible while the kernel's own threads go on by it. Notices that iOS plans by itself without asking powerd for a wake come when the next sleep ends. A step does not wake it, the hub counts them meanwhile; raising the phone does, with its switch on ([raise to wake](raise-to-wake.md)).

**The way back.** Volume down and the side key for 10 s, as always; the next start has the sleep off. The root domain's watchdog is stopped during the wait, as for a real sleep. The chip's (30 s) is not: a kernel that stands still is started again.

### `sleep chip` (`b2l_sleep=2`): and the chip around the processors

At night the processors' supplies draw some 5 mW of the 324; 200 to 250 hang on supplies without a meter: the memory, the interconnect, the
PLLs. The power firmware's own counters say why: "the chip went down 0 times, the memory 0". Two hold the memory up: the processors, and the audio block.

Facts, from the published kernel and the phone's device tree. When the last processor goes, it may ask for the whole chip with it (SICD): the
interconnect stops and the memory refreshes itself, the units keep their settings. The tree allows it if all are without power for 10 ms, the
last one is not a big one, and the big ones' shared part is off, which takes another word at the last big one's CPU_OFF. Before: which pins and
units may wake it; after: those words taken back. `b2l_chip_rest.h` has the sequence, `tests/test_chip_rest.py` its model.

In force only during a sleep, and only if the disk's link, the Wi-Fi chip and the Bluetooth chip are asleep at that very moment. The first processor,
which never went without power until now, may go then too (`patches/0117`, `start.s`). The audio block's hold on the memory is given back first
(ABOX, offset 0x10, bit 0) and taken again before a program runs. **Tried once, and it stopped the phone (round 183, below).** The first time has a mark on the disk around it
(`/usr/local/lib/.b2l-chip-rest`): after two that never came back the same build leaves it out.

    B2L SLEEP: the chip rested 412 times, 1630.2 s in all (3 cut short); not: 90 times something ran, 41 a timer was near

`cut short`: the monitor gave the processor back at once. The guard's row about how often the chip and the memory went down (`B2L GUARD`) has to grow with it.

On the console: `sleep 60` (the programs, once, a minute at most), `sleep 60 chip`. The cable has to come out for it: within ten minutes the first dark without one begins it.

## Round 177: 10.8 MB that only the start needed

XNU gives back what only its start uses through `ml_static_mfree()`, which refuses addresses below the physical aperture; on this board the whole
kernel lies there, so nothing ever was. Three pieces go back now (`b2l_static_mfree()`, `patches/0115`, `tests/test_static_memory.py`): the start's
data and first stacks (0.9 MB), the symbols (4.4 MB: the loader no longer passes `keepsyms=1`; a panic's addresses are read on the PC) and
the kernel's copies of the libraries it writes to the disk (5.5 MB, in a section of their own, `__DATA,__b2l_payload`), once they are there.

    B2L MEMORY: the kernel's start-up data given back: 880 KB
    B2L MEMORY: the kernel's symbols given back: 4544 KB
    B2L MEMORY: the kernel's copies of the libraries given back: 5632 KB

`b2l_static_free=0`: nothing is given back. Somebody who still used one of these pages would show as a panic or odd corruption in the first minutes.

## Round 177: 2730 MHz, looked into and left out

The large cluster's last clocks are not only a number. Samsung's device tree (`exynos_mode_changer`) and drivers (`exynos-ocp`, `exynos-hiu`; read for
facts) allow them so:

| who is on | large cluster's most | a change takes |
|---|---|---|
| all eight | 2080 MHz (today's) | 15 ms |
| the four little ones and the two large | 2340 MHz | 30 ms |
| the four little ones and one large | 2730 MHz | 30 ms |

And over 2080 MHz only with these, none of which this kernel has:

- the power chip's over-current warning, switched on in one of its registers before the clock is let up, and the clock brought down before it is switched off;
- a control block of the cluster's own, which holds the clock back by itself on that warning and then interrupts (SPI 0xb6): the clock's limit goes one
  step down at once, and up again only after 15 ms at under 53 % of the cluster's work. It has to be told its threshold at every change of clock, from the
  cluster itself: its registers are only there while the cluster has power, and it sleeps here at every pause;
- from 2080 MHz on the clock is asked for through that block and not of the power firmware as today, with the cluster kept from sleeping meanwhile.
  Samsung's kernel stops the phone at an error of that path.

What it would give: at most 31 % (2730 for 2080) to one thread, while nothing else needs a middle or a large core. Drawing a picture is not that: the
app, backboardd and the GPU's queue run beside each other, and losing three cores for 30 ms is two refreshes. What it risks: the current's peaks are
the very thing the guard is for, and this phone's cell, worn to 2250 of 3300 mAh, already fell to 2995 mV at 2.9 A and went dark on 29 December. A guard that
does not work shows as nothing until the phone goes off. So the large cluster stays at 2080 MHz, and there is no `b2l_cpu_2730`. The next step, if ever: read
the block's registers with the cluster awake, see whether the boot chain left the warning on, and only then write.

## Round 183: six hours in the dark with build 169, and what the panel was worth

Boot 202, no cable from about 15:03 to 20:51 on 2 January 2027, the display lit four times for a few minutes: 100 to 81 %, 3.3 % an hour of a cell that
holds 2449 of its 3273 mAh. In eleven stretches of half an hour **308 mW** on average (297 to 333). Build 166 drew 305 over 22 hours.

- **The panel without power is worth nothing that the gauge sees.** It works (tried three ways, back as it was), and the sum is what it was with the
  panel only asleep. The fall seen on boot 200 (513 to 423 mW) was Spotlight coming to the end of its work at the same time.
- **The programs are not the matter either.** The processors were busy 134 ms a second (build 166: 160), for some 45 of the 308 mW by the
  difference between the mean (74 mA) and the lowest reading of each stretch (61 to 64 mA). The other 260 are there with nothing running.
- **Writes** in the dark fell from 305 to 190 MB an hour: akd 56, the kernel 42, cfprefsd 30, launchd 13.
- "NOT TAKEN AWAY: they only wait" (`B2L CORES`) was no fault of the processors: work had called them back before the trial looked. The row says now
  how many of its three looks found them gone. The running count, "power still on when wanted back: 0x0", is the one that proves it.

So the next step in the dark is the phone's own sleep (`sleep 60`, above), not one more block.

**The first one** (boot 203, build 169, `sleep 60`): the root domain stopped the programs 711 s after the start and the platform waited 22 s, because iOS
had an alarm in 24. They went on by themselves, Wi-Fi as it was, nobody ended, and the display came on at the next key. iOS had nothing against a sleep
for 882 of the 1002 s in the dark. What it saves is not known from it: one reading, with the phone still at its work after the start. Stopping the programs
can take away the 45 mW that they cost and no more; the rest needs the chip asleep with them (`sleep 60 chip`).

**The first with the chip** (boot 203, build 169, `sleep 60 chip`): it never got as far as the chip. The programs stood, the four larger processors went,
the last two with their shared part, and that part was still on after 50 ms; so the chip was left awake, as it should be. Then `cpu 6 failed to come online
..., waited 1 seconds`, all within two seconds of the beginning. What the orders in the code say: the governor looks four times a second and wants all
eight while there is work, or for 5 to 60 s after it, and a program had kept one processor busy for half a minute just before. Nothing kept it from
having them back while their shared part was on its way out; the monitor takes such a start, and it never ends. That this is what happened is a
conclusion, no reading shows it. Changed in round 183 (`B2LCPU.cpp`):

- while the chip rests nobody has the processors back; who wanted them gets them when the sleep is over;
- the two big ones are started again only once their shared part is off. If it is still on after 200 ms the phone goes on with the other six until the next
  start, and the log has the power controller's words: `B2L CORES: THE BIG ONES' SHARED PART KEEPS ITS POWER`;
- while that part has no power nobody reads or writes the big processors' block: the clocks that stop by themselves are set once after every start, in the
  dark, and in boot 203 that fell into the first sleep. Nor is their clock asked for.

`tests/test_cores.py` plays it: a governor that wants them at every look, a shared part that takes its time or never goes, a start in between.
