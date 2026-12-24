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

Not done: a memory clock that follows the load with the display on, as stock has (a change under a running panel left stripes in
boots 33 to 35); Wi-Fi's own power saving; switching blocks off.
