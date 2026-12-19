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
