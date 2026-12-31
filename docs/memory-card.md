# The memory card (round 177)

The phone's tray has a place for a microSD card, on a controller of its own: the third DesignWare one of the Exynos 9820
(`dwmmc2`, `0x13D00000`). iOS and TWRP live in the UFS memory, so nothing of this port had ever touched it.

`xnu-overlay/bsd/dev/b2l_sd.h` is what is said to the controller and to the card, `b2l_sd.c` the wires and the disk,
`xnu-overlay/iokit/Kernel/arm/b2l_card_power.h` the two supplies. `tests/test_sd.py` runs the whole driver over a made-up phone.
**Nothing of it has run on the phone yet.**

## What it does

* A minute after the start, and whenever the tray goes in, the card gets its supply, is asked who it is and how big, moved to four wires and
  25 or 50 MHz (at 2.8 V: 12 or 23 MB/s at most), its first sector is read, and its supply goes off again five seconds later. The tray's switch
  says only that the *tray* is in, so with the SIM alone the same question is asked once, nobody answers, and it is quiet until the tray moves.
* The disks: `/dev/b2lsd0` (the whole card) and `/dev/b2lsd0s1` (the volume on it), with `rb2lsd0` and `rb2lsd0s1` beside them. The first
  sector somebody asks for gives the card its supply back (some 0.3 s); five seconds after the last it is off again.
* The switch is an interrupt (gpa1-5, either way), so an empty tray costs nothing. When the tray comes out the supplies go at once, a
  transfer under way ends within a millisecond or two, and what was open answers "no such device" until it is closed, even with another card in.
* Three tries for a transfer. A card that gets two wrong at 50 MHz goes on at 25, also after its next sleep.

## The facts it stands on

From the phone's own device tree and Samsung's published kernel (GPL: facts only, no text copied):

| What | Where |
| --- | --- |
| card's supply, 2.8 V | S2MPS19 LDO15M, register `0x54`; `0x28` is 2.8 V, bits 7 and 6 on |
| its wires' supply | S2MPS19 LDO2M, register `0x47`; the same |
| wires | gpf1-0 clock, -1 command, -2 to -5 data (`0x13C40000`), function 2 |
| tray | gpa1-5, low while it is in; SPI 18 |
| clock | PLL_SHARED2 (800 MHz) by CMU_TOP `0x106C`/`0x2004`, CMU_FSYS1 `0x0120`, `0x1004`, divider `0x1804`; the controller takes a quarter |
| gates | CMU_FSYS1 `0x2028`, `0x202C`, `0x3030` |

`b2l_pmic_rw` writes 2.8 V, on or off, to those two registers and refuses every other value. The PLL is only looked at: not at 800 MHz, and
the card is left alone. The 1.8 V modes (up to 104 MB/s) would need LDO2M changed under a running card and a search for the listening moment.

## The log

    B2L SD: a card of 30436 MB, 50 MHz, 4 wires, only read; on it: exFAT, 30420 MB from sector 32768 (the supplies were 28, 28)
    B2L SD: the tray is in, no card to use: nobody answers (the supplies were 28, 28)      the SIM alone, or no card
    B2L SD: the tray is out (the card's supply was 28)
    B2L SD: the tray is out: 512 sectors read, 0 written, 0 wrong, met 3 times             a card that was there
    B2L SD: 8 sectors at 40000 not read: its data did not come (...)                       eight of these a card at most

"The supplies were" are the two registers as the boot loader left them. Other reasons in the second line: "its clock's source is not at
800 MHz", "a supply does not go on", "not the controller this is for" (with its version before it), "locked with a password".

## Switching it off

`b2l_sd=0`: nothing is touched. `b2l_sd=1`, as it comes: the card is only read. `b2l_sd=2`: the disks can be written. The first try of each
build has a mark on the disk around it (`/usr/local/lib/.b2l-sd`): a build that twice does not come back from it leaves the card alone.

## What is missing for the Files app

The kernel has a disk; iOS does not know of it yet. For an external disk iOS 27 goes this way, and each step is needed:

1. `diskarbitrationd` waits for an **IOMedia** object in the registry: one for the whole card, one for the volume, with their BSD names, sizes,
   `Removable`, `Ejectable`, `Whole`, `Leaf` and the partition's type. This kernel has no IOStorageFamily. The names in `/dev` must then be the
   ones it is used to (`disk2`, `disk2s1`, and the raw ones): one line in `b2l_sd_init`.
2. It asks FSKit's modules (`com.apple.fskit.exfat`, `com.apple.fskit.msdos`) whether the volume is theirs. These are programs: they read the
   raw disk by themselves, and what their sandbox and their entitlements want from this kernel is not known.
3. `userfsd` then serves the volume, and **mounts it through a kernel file system called `lifs`** (LiveFS), which passes each file operation
   from the kernel to that program. It is a closed extension of Apple's kernel, with no public source: this is the real gap. Without
   it the Files app may list a volume but no program gets a path to a file.

The other way is a small file system of our own in the kernel (FAT32 and exFAT, read only), mounted in a folder that the Files app shows
under "On My iPhone". Whether that app's provider goes across a mount point is not known, and can only be seen on the phone.
