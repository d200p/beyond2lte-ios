# The unlock code

Round 177. **Written and tested on a computer; no phone has had a code yet.** None is set: until the owner sets one in Settings the phone
is as it was, without a file, a question or a slower start.

Settings > Passcode sets it, changes it and turns it off; the lock screen then asks for it when the display was off and after a restart.

## What it protects, and what not

| | Protected by the code? |
|---|---|
| The screen: lock screen, Settings, what iOS asks the code for | **Yes** |
| The screen and the finger over the USB cable (`scripts/usb-remote.ps1`) | **Yes**: neither until the code is entered |
| Passwords and keys that apps put into the keychain **from then on** | **Yes**, by their class: "when unlocked" is shut at every lock, "after first unlock" until the first code after a restart. "Always" is not, by its meaning |
| Keychain items from **before** the code | **No**, until iOS writes them anew. They were wrapped with a pattern anybody can undo, and have to stay readable |
| **Files**: photographs, messages, apps' data, the keychain's file itself | **Not by the code alone.** Who can read the phone's storage reads them, until the owner switches the vault on (round 179, [vault.md](vault.md)) |
| The phone against somebody who writes other software to it | **No.** The bootloader is open; `b2l_code=0` opens the screen without the code (not the keychain items above) |

There is no Secure Enclave in this phone that this kernel could use. On an iPhone the code cannot be tried outside of it; here whoever copies
the storage and knows the chip's number can try codes on a computer of their own, one Argon2id with 32 MB each. **A code of six figures
falls in hours. A long one with letters does not.** What a code of six figures gives is a phone that is of no use to who finds it.

## How it is made

`xnu-overlay/iokit/Kernel/arm/b2l_code.h` (the engine), `b2l_code_crypto.h` (the arithmetic, our own, without tables that a secret
indexes), `B2LKeyStore.cpp` (disk, clock, locks, chip).

    the code + salt + the chip's number --Argon2id, 32 MB, 4 passes--> a key --AES key wrap--> seven keys, one for each keychain class
    a number in the file + the chip's   --HKDF----------------------> a key --AES key wrap--> those of them that need no code

- **The file** is `/private/var/keybags/.b2l-code`: two places of 4 KB, written in turn, each with a number that grows and a SHA-256. A power
  cut in the middle of a write leaves the other. Mode 0600, and the fence round the apps keeps them out of that folder.
- **The class keys are random and stay the same** when the code is changed or removed: only what wraps them changes. So a removed code
  leaves everything readable, and new items are again written the old way.
- **A code is looked at** on the thread that brings it, about a third of a second, and with no lock held that SpringBoard needs. The kernel says once how
  long the first took. The 32 MB are wiped and given back.
- **Bound to the chip**: the number is in the chip and not in the file, so the file alone, on another phone or a computer, needs it too. It is no
  secret to who runs software on this phone.

## Wrong codes

Apple's waits: none up to the fourth, 60 s after the fifth, then 300, 900, 900, and an hour after the ninth and every later one. **Never
longer, never for good, and nothing is ever erased**, whatever "Erase Data" says. A code is counted on the disk before it is looked at, and a
restart begins the wait anew. While it lasts even the right one is not looked at, and not counted.

iOS is told of nine at most: at the tenth it would say "iPhone unavailable" for good. And SpringBoard, which on a phone without a Secure Enclave
counts by itself, with its own end and its own wipe, is given the object that asks the key store (`userspace/b2l-code-lock.h`).

## Locked out? The ways out

TWRP cannot mount the phone's APFS volume, so they are boot arguments:

| Boot argument | What it does | What is lost |
|---|---|---|
| `b2l_code=0` | The whole piece is off, AppleCredentialManager with it. No code is asked for; the file stays | Nothing for good. Items written under the code are "not permitted" until a boot without it. **The first thing to try** |
| `b2l_code_forget=1` | The code is taken away, once; the log says `FORGOTTEN`. Take the argument out again: at the next boot it would forget a new code too | **Every keychain item written while there was a code, but those of class "always"**: saved passwords and sign-ins of apps, Wi-Fi networks joined since. Their apps ask again. Files: nothing |
| `b2l_code_chip=0` | A code set with it is not bound to the chip; for a chip number that cannot be read | Nothing. One that is bound does not open with it |
| `b2l_acm=0` | No AppleCredentialManager | Settings cannot set a code; one that is set still unlocks |

With both places of the file damaged the phone is **open**, the log says `BOTH RECORDS ARE DAMAGED`, and the keys are lost. That is a choice: who can
spoil the file can as well remove it, and an owner whom a fault of ours keeps out has nothing. If the disk does not answer at all, the phone is open
too, and no new code can be set over the one that is there.

**Going back to a kernel from before this:** turn the code off first. An older kernel asks for none, but does not know what was wrapped under one
(it answers "bad argument"; Scion found that iOS keeps such items and shows them again with the newer kernel).

## What iOS asks for

keybagd changes a code, on a device without a Secure Enclave, in four calls; all else is one each. Numbers and shapes were read from iOS 27.2.1.

| Selector | With a code | Without one |
|---|---|---|
| 15, 3, 5, 105, 4 | prepare a change (the old code is looked at here), the bag's bytes for keybagd's file (64, no key in them), **put it in force**, over, drop the name | the same: this is how the first is set |
| 7, 17, 35 | locked, entered since the start, wrong ones, seconds to wait | as before, byte for byte |
| 8, 32 | locks at once | refused, as before |
| 9 | unlocks | refused, as before |
| 42 | is it the code? Opens nothing; the context named with it has had one | only an empty one is right |
| 10, 11 | the class's own key, `B2cw`; `B2wr` items open for ever; what does not open is "not permitted" | `B2wr`, as before; `B2cw` items open too |
| 26, 27, 100, 101 | an assertion: only while unlocked; the keys then stay for it for so long (ten minutes at most), the phone locks all the same | as before |
| 30, 31 | grace period and number of tries, kept and handed back | 31: none and 10 (new: it was refused for a fault of ours) |
| 40, 102, 103 | 0; keybagd's own note that it has told of the first unlock | 40, 102, 103 refused, as before |
| 139, 135, 43, 57, the rest | refused: a Secure Enclave's | the same |

A call by an app (what the fence holds) neither tries codes, nor changes, nor locks. Programs that listen are told with IOKit's messages: another
state, and the first unlock.

An item that does not open must be "not permitted" and never "damaged": securityd deletes a damaged one. Only what was wrapped with a key that
`b2l_code_forget=1` has replaced is called damaged, since nothing will ever open it and its app could otherwise neither read it nor write another.

**The grace period** ("Require Passcode after ...") is kept and not applied: the code is asked for at once, sooner than chosen and never later.

**AppleCredentialManager** (`b2l_acm.h`): Settings does not pass the code to profiled but the name of a "context" that has it. So there are contexts, in
memory alone. One has "had the code" only if the key store has just looked at it and found it right, and for five minutes; anything that asks for a
face, a finger or a watch is not supported. It has been missing until now: coreauthd logged a failure hundreds of times a day.
A context ends when who made it has it destroyed; who was only given its name never says when it is done. Until build 166 that was waited for: after
some hours all 128 places were taken (`ACMContextCreate failed: -4`, boot 197) and Settings could not have set a code until the next start.

## With the phone locked

- **CarPlay, Wi-Fi, Bluetooth**: what is in the keychain for them is of the class "after first unlock" or older than the code: it is there while the phone is
  locked. **After a restart it is not until the first code**, as on an iPhone: Wi-Fi networks joined since the code was set, and a car paired since,
  wait for it. What was there before opens at once.
- **Alarms, calls, the camera from the lock screen**: as on an iPhone they work while it is locked, and nothing was found that would ask the key store for
  something that is shut. Not tried.
- **At an ear, on a call**, the display is off and nothing is locked: `b2l-code-lock.h` looks whether the lock screen is up.

## From the PC

`pwsh scripts/usb-remote.ps1 -Key KEYFILE -Code ...` asks for the code and enters it over the cable, through the same door and counted like any other.
While the phone is locked `screen`, `tap`, `swipe`, `pinch` and `send` are refused, `press` and `wait` are not. The code is in no log. The serial port's own
words (`log`, `ps`, `stat`) are open as before: the log names programs and networks.

## Lines in the log

| Line | Meaning |
|---|---|
| `B2L CODE: none is set: as before` | read, and there is no code |
| `B2L CODE: set, and asked for; wrong ones so far: N, 0` | a start with a code |
| `B2L CODE: a code is set; Argon2id's KiB and passes: 32768, 4`, `no code any more` | a change is in force |
| `B2L CODE: a code takes N ms to look at` | once a start |
| `B2L CODE: a wrong code; in a row, and seconds to wait: N, S` | each wrong one |
| `B2L CODE: THE CHIP'S NUMBER IS NOT THE ONE ...`, `one of the two records is damaged`, `the disk does not take a record` | faults |
| `B2L ACM: ... contexts for a code`, `command 0x.. is not supported` | the contexts are there; what is still missing in them, the first 24 |
| `B2L SB CODE: wrong codes and their waits are the key store's` | SpringBoard has the right object |
| `B2L SB CODE: the display is off and the phone was still open: locked` | the relock was needed, the first four times |

## Tests

`test_code_crypto.py`: the standards' vectors. `test_code_engine.py`: set, changed, removed, wrong ones and their waits over restarts, the power cut in every write of
every change in ten ways, damage, another phone's chip, the way out, contexts, many threads at once, and 200,000 calls that a phone without a code answers as it
did before. `test-aks-client.py`: the kernel's classes with a made-up IOKit. `test_usb_gadget.py`: the cable. `test_code_lock.py`: SpringBoard's part. Each engine test has
broken variants it must notice.

## Not there

- Files are encrypted only once the vault is switched on, and only those of a protected class: [vault.md](vault.md).
- Items from before the code are wrapped again only when iOS writes them.
- Face and fingerprint: `what-remains.md`.
- Escrow for a computer that backs the phone up, and what a company's management asks for.
