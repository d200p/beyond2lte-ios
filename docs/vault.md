# The vault: files sealed under the unlock code

Round 179. **Written and tested on a computer; no phone has had it on yet.** Installing a build with it changes nothing: until the owner has set
a code (`passcode.md`) *and* switched the vault on over the cable with its word, this kernel writes the same bytes as the one before. That
is tested, by 50 runs of both drivers whose disks are compared whole.

## What it gives, and what not

| | With the vault on |
|---|---|
| Bytes of files that iOS gave a **protected class** (A, B, C, CX: "after the first unlock" and stricter), their resource forks and attributes longer than 3.8 KB | **Sealed**: AES-256-XTS. Without the code, or the number on paper, they are noise, on this phone, in TWRP or on a chip taken out |
| Memory that the kernel puts on the disk (swap) | **Sealed** from the first start with the vault on, with a key nobody keeps |
| Files of class D and of **no class** | **In the clear.** iOS needs class D before the code. How many of the owner's files have no class is **not known**: those copied from HFS+ on 24 and 25 December may have none. `vault` counts them, before anything is switched on: look at it first |
| Names, sizes, dates, folders, short attributes, where a symbolic link points | **In the clear** |
| The system's volume | In the clear; nothing of the owner is in it |
| A phone that is **on and was unlocked once** | Its files are open to the kernel until it is switched off. Classes A and B, which an iPhone shuts at each lock, are treated as C |
| Somebody who tries codes on a computer of their own | What `passcode.md` says of the code: **six figures fall in hours, a long one with letters does not** |

What was in the clear before is written over, once for each free block. What the flash chip keeps of its own, out of every computer's reach but a
laboratory's, is not. And a file that goes from D to C later leaves its old blocks as they were until something else is written there.

## For the owner, step by step

The cable and the owner's key are needed (`usb-bringup.md`, "The phone from the PC").

1. Set a code in Settings > Passcode, a long one. Use the phone for a day, with a restart or two.
2. `pwsh scripts/usb-remote.ps1 -Key KEYFILE vault` says how many files of which class there are, and **which programs wanted a protected file
   before the code was entered** since the last start. With the vault on those are refused until then, as on an iPhone. If one of ours is among them, or
   most of the files are of class `none`, stop here and say so.
3. Have a copy of what must not be lost. This is new.
4. Unlock the phone, then `... 'vault on'`. It says what it means and the word that does it: `'vault on encrypt'`.
5. **The window shows a number once, nine groups of four. Write it on paper.** With it the files open without the code. It is in no log; if it was
   not read, `'vault paper'` makes another, and the one before is worth nothing any more.
6. The phone goes on as ever. Files are sealed one after the other, then the free blocks are written over: on the whole one write of all that is
   protected and one of all that is free. Minutes, not measured. `vault` says how far it is; it may be switched off meanwhile.
7. After the next start protected files open with the first unlock. Until then alarms, CarPlay and Wi-Fi have what an iPhone has then.

**Back:** unlocked, `'vault off decrypt'`. Every file is written in the clear again, and the last step takes every trace off the volume.

| Ways out | |
|---|---|
| The code is forgotten | `b2l_code_forget=1` once (`passcode.md`). The files stay shut, the log says `its keys are new ones`. Then `... -Paper vault`, which asks for the number on paper. From then on the next code opens them |
| `b2l_code=0`, or the key store is out | Protected files stay shut, or open with the number |
| The code was turned off in Settings | The files stay sealed and open by themselves at the start. That guards only a chip read elsewhere: first `vault off`, or set a new code |
| `b2l_vault=0` | The vault cannot be switched on, and what was begun rests. Sealed files are read as ever |
| **Neither the code nor the number** | **The files are lost.** There is no other way, for anybody |

**Going back to a build from before this one: first `vault off`.** They know the volume's mark as one they do not know and do not mount it (tested: not
a byte changes). The phone then starts with an empty `/private/var`, like a new one: do not set it up, install this build or a later one again.

## Why so, and not the whole disk before the start

**A: everything sealed, the code asked by the kernel before launchd.** There is text on the screen that early (`b2l_early.c`), and the touch driver is the
kernel's. Missing: a keyboard drawn and hit by hand, waits, errors and an emergency way; a start that stands still until somebody comes, without
alarm, call, CarPlay or Wi-Fi after every restart in the night; all 110 GB turned over in place, before the start, with a journal for the power cut; and the
system's volume lies inside the data volume, so it would be sealed with it. A mistake there leaves no phone to repair it from. Estimated, not measured:
1,500 lines and a conversion of an hour.

**B, what is here**: the container's own blocks, the names and class D stay readable. iOS starts, shows its lock screen, and asks for the code itself. That is how
an iPhone does it. Its keys are one for each file; here it is **one for the volume**, since there is no Secure Enclave that would keep them apart, and one
key that is in the kernel's memory or not says the same.

- **The number that goes into each block's cipher is the block's place in the container**, not in the file: a clone shares blocks with its original, and both
  read them the same. Each extent of a file says by its `crypto_id` whether it is sealed.
- **Done by the disk's driver**, on the way to the flash and back (`b2l_ufs_seal.h`): the page cache, `mmap`, paging, clones and sparse files know
  nothing of it. What is read is opened where it is. What is written goes through one of four buffers of 512 KB, kept from the beginning, since the swap is
  written when there is no memory to ask for.
- **A file changes kind by changing places.** Its bytes are copied into an orphan, in new blocks of the other kind, and one transaction exchanges the two
  files' streams. A power cut leaves the one or the other, and the next mount removes the orphan. The old blocks are kept for 30 s for who is still reading
  them. A file mapped to be written waits until it is not.

## The key

    the code --passcode.md--> the class's key (7, after the first unlock) --AES key wrap--\
                                                                                          32 random bytes --HKDF--> two AES-256 keys
    the number on paper (160 bits) --HKDF, with a salt------------------ --AES key wrap--/

The head (256 bytes, `b2l_vault.h`) has both wraps, a state, a number that grows and a SHA-256. It is on the volume twice, behind the fields of the
volume's superblock and as an attribute of a folder nobody reaches, both in one transaction with the mark that old kernels refuse, and **on the flash before the first byte
is sealed**. Before that, one block is written sealed, read raw and read back: a device that did not do what it was told is found out there.
Either copy is enough. With both gone the files are lost, number or not. Changing or removing the code changes nothing here, as the class's key stays.

States: 1 files are being sealed, 2 free blocks are written over, 3 on, 4 being switched off. Each start goes on where it was, once the phone is unlocked.

## What it costs

Processor only. This PC seals 1 GiB in 0.18 s. For the phone's cores there are published counts of cycles for AES-128-CBC (OpenSSL's `aesv8-armx.pl`),
times 1.4 for the longer key, **estimated, not measured**: A55 1.7 cycles a byte, about 1.1 GB/s; A75 1.2 and 1.9 GB/s; M4 under 1.7 and over 1.6 GB/s. So
a page of 16 KB costs 15 µs on the slowest core, beside the 100 and more that the flash takes, and a program that reads 100 MB to start, 90 ms of one core.
`vault` says what the phone really takes, for 1 MiB. Writing has one copy more. Files in the clear cost nothing.

## In the log

| Line (`apfs-rw: `) | Meaning |
|---|---|
| `...: vault: state N, head M (first whole, second whole), shut until the phone is unlocked; the swap is sealed` | a start with a vault. None: there is none |
| `vault: open, in N us` | the first unlock |
| `vault: SHUT: the key store does not open it (N)` | 70: a code was forgotten; 45: no key store. The number on paper |
| `vault: every file of a protected class is sealed: N (M MB) in S s; now the free blocks are written over` | |
| `vault: on: M MB of free blocks written over, S s since it began` | done |
| `vault: N files done (M MB), K could not be for now (E); again in S s` | 16: in use; 28: no room |
| `vault: off, every file is in the clear` | the way back is done |
| `vault: inode N is to be protected and cannot be sealed now (E): later` | a class was changed; the thread comes back |

## The computer's tools

`apfs.py` and `data-volume.py` say `encrypted` beside such a file and refuse its bytes (`get` writes no file and ends with 1); all else of the volume they read as
before. `-Paper` of `usb-remote.ps1` asks for the number so that it stays out of the shell's history.

## Tests

`test_xts.py`: IEEE 1619's vector and a slow twin. `test_vault.py`: the head, the number as a hand copies it, the blocks' way. `test_apfs_rw.py`: `vault` (a phone's
life with it, both ways out, a head damaged), `cuts` (the power gone after each of 99 writes, from `on` to `off`), `kinds` (compressed files, holes, clones, swap), `sealed` (programs
at random, classes changed, vault on and off, crashes), and eight faults that must be found. Every run without a vault ends with a look that nothing says there was one.
`test_code_engine.py`, `test-aks-client.py`, `test_usb_gadget.py`: the key store's side and the cable's.

## Not there

- A key for each file, and classes A and B shut at each lock.
- iOS is not told that files are protected (`MNT_CPROTECT`): some programs may therefore not ask for a class.
- A class for files that have none.
- Nothing in Settings: on, off and the number are the cable's.
- Backup to a computer does not know of it: it reads the files through iOS, in the clear.
