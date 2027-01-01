# NFC

The S10 has a Samsung S3NRN82, at 0x27 on the bus of USI08. Round 151 was the first that spoke to it, and on the phone it answered (starts
190 and 191): NCI 1.0, maker 0e, three ways of speaking to a tag. Round 177 puts iOS's own reader of tags on top of it. **That part has
not run on the phone yet**, though build 166 had it: the kernel made `/dev/hakios-nfc` only if the PMIC said that the chip's supply is at
1.8 V, and at that moment of the start the PMIC cannot be asked (its channel opens seconds later, just before nfcd starts). In every
start the log said "its supply not read", there was no device, and nfcd went without the library. Since round 179 the device is there in
any case, and the supply is looked at each time the chip is switched on, which is refused as before if it is not 1.8 V. Should nfcd fall four times with it, thirty seconds or less from one start to the next, it goes without it until the phone's next start.

## The switch

| `b2l_nfc=` | What |
| --- | --- |
| 0 | the chip and its pins are left alone |
| 1 | switched off at every start; asked once by each build who it is |
| 2 | asked at every start |
| 3, or not said | as 1, and **nfcd reads tags for the apps that ask** (CoreNFC; Shortcuts' own scan) |
| 4 | as 3, and iOS looks for tags by itself while the screen is lit, as an iPhone does. It polls the whole time: for a try, not for every day |

An iPhone of this kind (iPhone 16 Pro Max) has no NFC button in Control Center: the background reading of 4 is there in its place.

## The kernel's side

`bsd/dev/b2l_nfc.c` (the wires), `b2l_nfc.h` (its first words), `tests/test_nfc.py` (a made-up chip on a made-up bus).

- **At every start** the pin that holds the chip off is driven, as the stock kernel does before anything else. Its 1.8 V stays on, as
  there; were it off, it is switched on a minute and a half later, when the PMIC can be asked.
- **Once in the life of a build**, 90 seconds after the start: supply (LDO22M, only if it is set to 1.8 V), clock (the PMU's CLKOUT1), 20 ms, on;
  `CORE_RESET`, `CORE_INIT`; the log says which NCI it speaks, who made it, its program and how many kinds of tags it can talk to; off again,
  with every register as it was found.
- **`/dev/hakios-nfc`** (3 and 4): for `/usr/libexec/nfcd` alone, by its path, one at a time. The chip is on between the program's POWER 1 and
  POWER 0; when the program closes it, ends or falls it is off, with every register as it was found. One read or write is one message.
  A POWER 1 that comes before the PMIC answers waits for it, ten seconds in all in the life of a start; then it is refused.
  The heart rate sensor's rest and the look, on the same two wires, wait until it is over.
- Nothing is written that the chip keeps. Its program and its radio's figures stay Samsung's, as Android left them.

| Fact | From |
| --- | --- |
| address, pins (gpp6-2 off when high, gpp6-3 wake, gpa1-2 has something to say, gpa2-6 wants its clock) | the phone's device tree |
| the order and the times | the stock kernel's `sec_nfc.c`, read |
| CLKOUT1: source in [13:8], **off** when bit 0 is set | the stock kernel's `clkout_exynos9820.h` and `ra.c`, read |
| the clock told first (2f 28 01 12), the second try after sleep, "say that again" (6f 01), protocol 0x80 for ISO 15693 | Samsung's public HAL for it (`android_hardware_samsung_nfc`, Apache-2.0) and its configuration, read |

## iOS's side

`nfcd` runs and says "NFC/SE not supported on this device". Every app and every part of iOS asks it and nobody else. It speaks to the
chip through 89 functions of `libPN548_API`, a library for the NXP chips of iPhones: not NCI and not a driver in the kernel, so nothing in
the kernel could be shaped as it wants. `userspace/nfc27` therefore answers those functions, in nfcd alone:

| File | What | Tested by |
| --- | --- | --- |
| `nci.c` | the chip: start, looking for tags, one tag on, messages and their answers | `tests/test_nfc_reader.py` |
| `ndef.c` | the message on a tag of type 2, 4 or 5 | the same |
| `nfcd_driver.c` | what nfcd asks: found, connect, is it there, read, a raw message, let go | the same |
| `b2l-nfc.c` | the library: put in the place of Apple's functions by dyld | its names; the rest on the phone |

The kernel inserts it (`b2l_exec_devices.h`), with the guard the others have: four starts of nfcd within 30 s of each other, and it goes
without until the next start of the phone. It knows nfcd by its UUID (24B156's) and does nothing in any other.

nfcd is told two things more. That there is a radio: it asks for Apple's chip in the kernel's registry. And its method that asks the secure
element what it is says "done" with nothing found: as long as that one fails, nfcd takes the whole NFC hardware for broken and refuses the
readers too. With 3 its background reading stays "not started", which is also what it then says of itself.

**What it reads.** Type 2 (NTAG, Ultralight, the first 1024 bytes), type 4 (ISO 14443-4, of A and of B), type 5 (ISO 15693): their message, and
whatever raw message an app sends them. Several tags at once are told apart. A MIFARE DESFire is recognised as iOS wants to know it.

**What it does not, and says so.** Writing a message through iOS (`writeNDEF`): a tag is shown as read only; an app's own raw commands can
write. FeliCa (type 3), MIFARE Classic (no iPhone reads it either), Kovio. Being a card: the secure element is Samsung's, with Samsung's keys;
payments, transit cards and car keys are not to be had, whatever is written, and every such question is refused with "no secure element".

Two things of the chip that no public source says are found out from the tag: whether a byte of how it went follows the answer of an ISO
15693 tag (block 0 is read, and its length tells), and where its number is in the chip's words about it (it ends in e0).

## The log

- `B2L NFC: /dev/hakios-nfc for nfcd made`: the device is there (3 or 4). Up to build 166 this line never came.
- `B2L NFC SEED: … error=0`: the library is on the disk. `B2L DEVICES: library selected for /usr/libexec/nfcd`: nfcd started with it.
- `B2L NFC: nfcd reads tags with this phone's chip (b2l_nfc=3)`: the library answers. Without this line nfcd is as it was before.
- `B2L NFC: off again: 2 tags found, 1 messages read`: the end of an app's reading that found something.
- `B2L NFC: the chip did not start (-1)`: it could not be written to; `-2` and lower: see `enum nci_error` in `nci.h`.
- `B2L NFC: the chip was lost 3 times: …`: it stopped answering, and is left off until an app asks anew.
- `B2L NFC: nfcd gives up on its driver`: nfcd wanted a fault report of the driver; the next lines of its own log say why.
