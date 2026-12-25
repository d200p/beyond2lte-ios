# NFC

The S10 has a Samsung S3NRN82, at 0x27 on the bus of USI08. Round 151 is the first that speaks to it. Nothing of it has run on the phone yet.

## The kernel's side

`bsd/dev/b2l_nfc.c` (the wires), `b2l_nfc.h` (what is said), `tests/test_nfc.py` (a made-up chip on a made-up bus).

- **At every start** the pin that holds the chip off is driven. The stock kernel does the same before anything else; until now it stayed as
  S-Boot leaves it, and it is not known whether the chip was listening for a card the whole day. Its 1.8 V stays on, as in the stock kernel.
- **Once in the life of a build**, 90 seconds after the start: supply (LDO22M, only if it is set to 1.8 V), clock (the PMU's CLKOUT1), 20 ms, on;
  `CORE_RESET`, `CORE_INIT`; the log says which NCI it speaks, who made it, its program and how many kinds of tags it can talk to; off again,
  with every register as it was found.
- Nothing is written that the chip keeps. Its program and its radio's figures stay Samsung's, as Android left them.

`b2l_nfc=0`: chip and pins left alone. `b2l_nfc=2`: asked at every start.

| Fact | From |
| --- | --- |
| address, pins (gpp6-2 off when high, gpp6-3 wake, gpa1-2 has something to say, gpa2-6 wants its clock) | the phone's device tree |
| the order and the times | the stock kernel's `sec_nfc.c`, read |
| CLKOUT1: source in [13:8], **off** when bit 0 is set | the stock kernel's `clkout_exynos9820.h` and `ra.c`, read |
| what is said | NCI, as Samsung's public HAL (`android_hardware_samsung_nfc`, Apache-2.0) uses it |

## iOS's side

`nfcd` is there and ends its start early with "NFC/SE not supported on this device". It asks nothing of a driver in the kernel's own terms:
it calls some ninety functions of `libPN548_API`, a library for the NXP chips of iPhones (`NFDriverOpen`, thirty callbacks set one by one,
`NFDriverLoadStack`, `NFDriverGetControllerInfo`, then polling, tags, routing). To give iOS tags to read, that library would have to be
written anew over NCI, with its structures found out one at a time and against a running chip. And `nfcd` then asks for its secure element
and what is in it. The S10's is Samsung's, with Samsung's keys: payments, transit cards and car keys are not to be had, whatever is written.

What could be had is reading tags. It needs, in this order: the lines above from the phone; a device that carries NCI between the chip and a
program; the library; `nfcd` told that it has a radio and no secure element.
