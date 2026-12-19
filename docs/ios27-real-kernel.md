# iOS 27's own kernel, read for what it offers

iOS 27.2.1 (24B156) runs here on a kernel built from xnu-12377.121.6, the
newest source Apple has published, with about twenty drivers of this tree.
The kernel it was written for is in every copy of the firmware: the
kernelcache of the iPhone17,2, the model this port presents. It was read in
round 126 to learn what iOS expects and does not find here. It is Apple's
file: it is not in this repository, nothing of it is copied here, and what
follows are facts about it in this tree's own words.

## What it is

- `Darwin Kernel Version 27.2.0`, `xnu-13432.42.3`, `RELEASE_ARM64_T8140`.
  This tree reports `25.5.0 ... DEVELOPMENT_ARM64_B2L`. No source of
  xnu-13432 has been published.
- One file of 78 MB holding 305 parts: the kernel (9 MB of code) and 304
  drivers, 49 MB of code in all. The largest drivers are the ones for
  hardware an S10 does not have: FairPlay, the video encoder, Thunderbolt,
  the neural engine, the camera's signal processor, Apple's GPU.
- By subject, roughly: graphics and display 19 drivers, video and camera 10,
  audio 38, Wi-Fi, Bluetooth, network and modem 26, USB, Thunderbolt and
  accessories 48, security 20, storage 12, power, heat and processors 37,
  sensors and input 22, the rest 73.

## What its drivers offer to programs

A program talks to a driver by opening a "user client" and calling numbered
methods. Most drivers keep those methods in a table (a function, how many
numbers and bytes go in and come out, whether the call may be asynchronous,
an entitlement). The tables can be found by their shape:

- 92 tables with 1788 methods, in 62 of the 305 parts. Drivers that choose
  the method with a `switch` (the keystore is one) are not in this count, so
  the real number is higher.
- The largest: IOSurface 120 (one table of 60, twice: the second copy is for
  restricted clients), the camera interface 117, IOGPUFamily 112, USB host
  100, the Secure Enclave manager 95, IOMobileGraphicsFamily 93, the SAR
  service 80, IOAVFamily 79, APFS 63.

"Everything iOS's kernel does" is therefore at least 1788 methods, most of
them for devices this phone lacks. What matters is the part iOS's programs
ask for here. Until round 126 only four drivers of this tree said what they
refused; now the kernel's common code counts every request it cannot serve
(the next section), and each round takes the most asked ones, reads what the
real kernel does for them, and does the same.

## The count of what is missing (`B2L MISS`)

`bsd/kern/b2l_miss.h`, `b2l_diag.c` and patch 0081. One table for the whole
kernel; each different request is logged the 1st, 10th, 100th, 1000th and
10000th time it is made (a property: the 1st and the 100th), with the process
that made it, up to 4500 lines a boot:

| Line | What was asked and not given |
| --- | --- |
| `service NAME KEY` | a search for a driver that finds none (the class or name searched for) |
| `open CLASS type error` | a driver that cannot be opened |
| `method CLASS selector counts` | a method the driver's client does not have (`method-bad-argument`: one it refused the shape of) |
| `property CLASS NAME` | a property read by name that the entry does not have (the name only, never a value) |
| `sysctl NAME` | a sysctl that does not exist |
| `syscall number` | a system call that answers "not implemented" |

Boot argument `b2l_miss=0` turns it off. `tests/test_miss.py`.

## IOSurface: 60 methods, 16 here

The table of `IOSurfaceRootUserClient` (numbers in, bytes in, numbers out,
bytes out; `var` is any size):

| | | | |
| --- | --- | --- | --- |
| 0: 1, var, 0, 3176 | 15: 2, 0, 0, 0 | 30: 1, 0, 0, var | 45: 3, 0, 0, 0 |
| 1: 1, 0, 0, 0 | 16: 1, 0, 1, 0 | 31: 3, 0, 0, 0 | 46: 0, var, 2, 0 |
| 2: 0, 12, 0, 3176 | 17: 0, 24, 0, 0 | 32: 0, 0, 1, 0 | 47: 1, var, 0, 0 |
| 3: 0, 12, 0, 4 | 18: 0, 24, 0, 0 | 33: 3, 0, 0, 0 | 48: 1, var, 0, 0 |
| 4: 1, 0, 0, 3176 | 19: 0, var, 0, 0 | 34: 1, 0, 0, 3176 | 49: 1, 0, 0, var |
| 5: 2, 0, 0, 0 | 20: 2, 0, 1, 0 | 35: 2, 0, 1, 0 | 50: 2, var, 0, 0 |
| 6: 0, 32, 0, 3176 | 21: 4, 0, 0, 0 | 36: 1, 0, 2, 0 | 51: 2, 0, 2, var |
| 7: 2, 0, 0, 3176 | 22: 2, 0, 0, 0 | 37: 2, 0, 0, 0 | 52: 1, 0, 0, 0 |
| 8: 1, 0, 1, 0 | 23: 1, 0, 1, 0 | 38: 1, 0, 4, 0 | 53: 1, 0, 0, 0 |
| 9: 0, var, 0, 4 | 24: 0, var, 0, 0 | 39: 5, 0, 0, 0 | 54: 0, var, 0, 0 |
| 10: 0, var, 0, var | 25: 1, 0, 1, 0 | 40: 0, 0, 0, 0 | 55: 1, 0, 1, 0 |
| 11: 0, var, 0, 4 | 26: 0, var, 0, var | 41: 1, 0, 0, 0 | 56: 2, 0, 0, 0 |
| 12: 3, 0, 0, 0 | 27: 0, 160, 0, 0 | 42: 4, 0, 0, 0 | 57: 4, 0, 0, 0 |
| 13: 0, 0, 0, 40 | 28: 1, 0, 0, 160 | 43: 4, 0, 0, 0 | 58: 5, 0, 3, 0 |
| 14: 2, 0, 0, 0 | 29: 2, 0, 0, 0 | 44: 4, 0, 0, 0 | 59: 1, 0, 0, 0 |

`B2LSurface.cpp` has 0, 4, 5, 9, 10, 11, 13, 20, 21, 27, 34, 35, 54, 58 and,
from this round, 43 and 44.

What boot 126 asked for and was refused, named from where iOS 27's own
IOSurface library calls each number:

- **43, the detach mode code** (backboardd). The library keeps for each
  surface a second shared block, the one this tree calls the timestamps
  block. The method takes the surface, a mask, a value and a time: it
  stores the time at +0x10 of that block when it is not zero, and replaces
  the masked bits of the 64-bit word at +0x28 with the value's. A process
  that has the block writable does it itself; the others ask the kernel.
  A surface that does not exist answers "bad argument". Done the same here.
- **44, the ownership identity** (WebKit's GPU process, when a video
  starts). The second number is the name of a task's identity token; the
  real kernel turns it into the task and moves the surface's memory to that
  task's account with the two other numbers (a ledger tag and options), as
  21 does. Here it is accepted the way 21 is: surface memory is not
  accounted per task in this kernel.
- **17, the surface notifier** (asynchronous): a program asks to be told
  when surfaces change. Not done: answering "yes" without ever sending a
  notification would leave its callers waiting.
- **36, 38, 39, 40, 41 and traps 6 and 7, shared events**: an object with a
  64-bit value that one process raises and others wait on (create, its
  values, notify a listener at a value, add and remove the listener port,
  wait for a value, set it). 40 is asked where the library connects to the
  driver. Not done yet: a listener that is accepted must be woken, and that
  is the whole mechanism or nothing.
- **46 to 49, memory pools** (cameracaptured): create one from properties,
  make sure it has memory, flush it, describe it. Not done.

35 (a port for a surface) takes a second number in the real kernel, options
that this tree ignores, and answers "bad argument" for an unknown surface
where this tree says "not found"; iOS's library treats both as no port.

## The keystore and AMFI

- AppleKeyStore chooses its methods with a `switch`. The ones refused in
  boot 126, named from iOS's library: 142 is the keybag's internal state
  (asked 40 times), 31 its configuration. Their replies are structures that
  have not been read yet; they stay refused.
- AMFI's system call: operation 0x60 asks for the state of AMFI's boot
  arguments and gets one 64-bit word back; none is set here, so the answer
  is 0 (round 126). Operation 0x5f asks whether a code hash is in the trust
  cache: the argument is a pointer to the hash, its length (20 to 64) and
  the place for the answer. There is no trust cache here; it still answers
  "not supported", and the log now names who asks.

## What this is worth, and what it is not

The real kernel says exactly what a method takes and returns, and its
library says what the method is for. It does not say how to do the same over
different hardware: a method of Apple's GPU or camera driver has no meaning
for a Mali or a Samsung sensor. The useful part is the hardware-independent
one (IOSurface, the keystore, AMFI, the registry, sysctls, system calls),
and `B2L MISS` is the list of it in the order iOS asks.
