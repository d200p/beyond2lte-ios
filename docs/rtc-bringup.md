# The calendar from the PMIC's clock (round 111)

Until round 110 the calendar started at 1970. `IOPlatformExpert`'s
`getGMTTimeOfDay` returned 0, and nothing set the time before the
network.

The S2MPS19 PMIC keeps a real-time clock on its own battery-backed
supply. Its registers are reached through ACPM's MFD channel. The AP
does not touch the PMIC's bus itself: the APM firmware does it for
requests left in its SRAM.

- **The channel**: ACPM IPC channel 2, speedy bus 0. A request's word 0
  holds the register type (the RTC is 0x02) and the register. Word 1
  holds the function (read 0, write 1, bulk read 3) and a written byte
  in bits 8 to 15.
- **A reply**: the status is in word 1 bits 24 to 31, and a read byte
  in bits 8 to 15. A bulk read's bytes are in words 2 and 3.
- **The reading**: the update register (0x02) is read, then written
  back with its update bits cleared and RUDR (bit 0) set. That latches
  the time into the buffer registers. 1 ms later, the seven registers
  from 0x05 are bulk-read: seconds, minutes, hour, weekday, day, month
  and year. Their values are binary, not BCD. A reply the bootloader
  left on the channel is dropped first.
- **The answer**: a date before 2025 or out of range is not used.
  `B2LPlatformExpert::getGMTTimeOfDay` reads once and answers that
  time plus the seconds since. XNU's `clock_initialize_calendar` then
  starts the calendar from it.
- **The log**: only the year and the verdict are logged. The boot-arg
  `b2l_rtc=0` turns it off.

The client is `xnu-overlay/iokit/Kernel/arm/b2l_rtc.h`, over this port's
ACPM client (`b2l_acpm.h`). `tests/test_rtc.py` runs it against a
simulated APM firmware.

The way to the clock (MFD channel 2, the latch, the registers) follows
malthiscode/ios-b1lte's build 0207 (BSD-2-Clause, APSL-2.0 and MIT
files). Its own code is not copied here.

## Round 144: the clock is set

The chip counts from the battery, with the phone off too, but nothing had
ever told it the date: it said 2019. So every start was at the build's
date until the Wi-Fi was there, 65 to 72 s in, and then jumped forward by
hours; without a network it stayed there.

- **When**: XNU calls the platform's `setGMTTimeOfDay` after iOS sets the
  time (`timed`, once it has the network's). When the chip is 2 s off or
  more it is written. A date from before the kernel was made is not.
- **How**: as Samsung's driver does. The control register must say 24
  hours, binary; else nothing is written. The seven registers from 0x05
  are a buffer; WUDR (bit 1 of 0x02) moves them into the counters. Then
  they are latched and read back. The PMIC's channel is taken by turns
  with the other callers (`b2l_pmic_take`).
- **The log**: "B2L RTC: iOS has set the time; the PMIC's clock was N s
  off: set, the next start has the date". At the next start: "calendar
  set from the PMIC".
- **Off**: the boot-arg `b2l_rtc_set=0`.
- `kern.monotonicclock` goes on from the chip, so at the first start
  after this it is years ahead of the last one, once.
- `kern.monotoniclock_offset_usecs`, where `timed` keeps the date's
  distance from `kern.monotonicclock_usecs`, is there now, from 0 at each
  start.

## Round 149: iOS's own clock goes on through a restart

`kern.monotonicclock_usecs` counted from the start of the phone, so what `timed` kept on the disk (its clock next to a date it
was sure of) meant nothing at the next start, and round 145 emptied that file each time. With a network nobody notices. Without
one iOS has a date and no time it is sure of: in boot 157, away from home, `locationd` asked `timed` once a second for 3 h 48 min
with the display off (26265 times); together about 2 % of a processor, and a phone that never rests for more than a second.

- The clock counts from the PMIC's now, as an iPhone's does from its power chip's (`b2l_monotonic_usecs`).
- timed's file is kept when its pair is of that count (`b2l_timed_pair.h` reads `TMLastRtcTime` from it), and emptied when not:
  a pair of an older build, or the PMIC's clock set since. That is told from one start to the next by a mark,
  `/usr/local/lib/.b2l-clock-moved`, on the disk before the chip is written; without the mark the chip is not written.
- So the chip is set at 5 s off, not 2.
- The log: `B2L DATA: timed goes on from its pair of the last start, N s ago`. The first start with this build says
  `emptied ...; it is of another count`.
- `b2l_clock_kept=0`: as before.

## Round 157: never a count from the start of the phone

The change of round 149 had a cost nobody saw for two days. iOS's diary of power (`PerfPowerServices`, `PowerlogCore`) dates its rows
by `kern.monotonicclock_usecs` and keeps one archive for each day between the first and the last row of its battery table. At the start
that brought round 149 the table had rows of a count from the start of the phone and rows of one from 2000: 9856 days apart. It put
9856 archives in its queue, each a copy of the whole database, cut down and packed: 10 MB/s written and three quarters of a CPU, some
19 hours of it, going on at the next start where it had stopped.

- The count is the PMIC's, or, when the PMIC is not read or says a date from before the kernel was made, the kernel's own date
  (`b2l_count_from`): days off at the worst, not years. `kern.monotonicclock` too.
- A count that is not the chip's own is near enough to it to be taken for it at the next start, so the mark is made whenever the chip is
  set. `b2l_clock_kept` says whether the count is the chip's.
- The queue on the phone was taken out of the database from the recovery (9706 made-up archives; the two real ones and all other
  tables as they were).
