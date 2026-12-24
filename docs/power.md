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
  never while a car's screen is drawn. `b2l_wifi_doze=0` leaves it listening.

What each gives is not known before the next boot's lines (`the display was off for ...`) are beside boot 156's 383 mA.

The GPU was looked at and is not one of them: its cores and its cache lose their power a moment after the last job.

In that boot's 1040 dark seconds the processors were at work about 3 % of the time, at their lowest clocks: what counts is what stays
powered, not what runs. Of that work the kernel (1.4 to 3.3 s in 30) and launchd (0.6 to 2 s) were the most and nothing said why.
Now the kernel's log does: `B2L KTHREADS` has the kernel's threads that worked, `B2L DARK` with `B2L STACK` what the busiest programs
were at (threads at work only; a program once, eight at most). The rest is known: `seputil` started again every ten seconds,
`airplayd` and wifid asking each other for a peer-to-peer interface every two, wifid asking for an iCloud account every five.

What is left, likely larger and harder: the processors' own deep idle (a core that has nothing to do only waits, with its power on:
stock switches it off through the monitor after 2 to 3.5 ms), and the Wi-Fi chip's own deep sleep beyond the radio's.

Not done: a memory clock that follows the load with the display on, as stock has (a change under a running panel left stripes in
boots 33 to 35); the processors' deep idle; the whole Wi-Fi chip's sleep; the flash's (hibern8).

What starts the same program for ever is named too: `B2L RESPAWN` (`b2l_respawn.h`) has the job's label and arguments at the fifth
start and at each doubling. With the label a job can be told to stay off by launchd's own list.
