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
