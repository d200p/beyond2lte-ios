# What remains, and why

Round 151, December 2026. Each of these was looked at for the round; what could be done without the phone is done, and what is left is
here with the reason.

## Cellular

The modem is inside the processor (Shannon, "s5000ap"), with a power switch of its own in the PMU (+0x3000 what it is set to, +0x3004 what it
is, +0x3024 what it says). Nobody turns it on here. The log now says so with the first figures of consumption: `B2L POWER: the telephone modem
is off`. Were it ever on, it would be drawing current for nobody.

To use it: its program checked by the secure world and started; Samsung's queues in shared memory (185 MB kept for it at 0xF0000000);
Samsung's own language for calls, messages and data, unpublished; and iOS's `CommCenter`, which speaks only to the basebands of iPhones, given
one that does not exist. **And the modem takes its identity (IMEI, radio calibration) from the EFS partition, and writes there.** A mistake
there is not undone by going back a build. Not begun, on purpose; EFS is never written by anything of this port.

## AirDrop

With a Mac or an iPhone it uses AWDL, Apple's own direct link; neither this driver nor the BCM4375's firmware has it. iOS 27's `sharingd` can
also use Wi-Fi Aware (NAN), which this firmware does know (`nan`, `nanp2p`, `nanrange`). So the way is there: Wi-Fi
Aware in the driver, then the requests by which iOS drives it through Apple80211. It shares the radio with the
joined network: a work of several rounds, each with tries on the phone.

## A passcode, and the fingerprint

`b2l_aks_core.c` answers what a phone without a passcode answers. Round 151 adds what was still refused and has an honest answer: the
lock state of the user's bag, and the assertions that a bag not lock (it never does). The others stay refused: they ask for things that
are not there (attestation by a secure element, a remote peer's keys).

A passcode needs keys that are made from it, kept, compared, and counted when wrong; the locked state told to every process that asks; and
`AppleCredentialManager`, which on an iPhone lives in the Secure Enclave. Without encrypted storage it would only guard the screen: whoever
has the cable reads the disk. And a fault in it shuts the owner out until the recovery. A round by itself, if it is wanted for what it is.

The fingerprint sensor is ultrasonic and belongs to TrustZone: its lines are not reachable from this kernel.

## The old root's place

Since round 152 the system is in APFS too (`apfs-data-volume.md`), in 26 GiB kept inside the data volume. The HFS+ root it came from is untouched and
is the way back; its 48 GiB can be given to the data once the new one has proved itself. That needs the data container grown by a piece in the
middle of the partition, and a kernel that no longer looks for a root there: a write of its own, with the owner's word.

## The 24 MHz clock

iOS's libraries take a tick for 1/24 000 000 s in some places without asking (`audio-bringup.md`). The complete cure is a clock that does count 24:
the kernel's own times at 24, and `mach_absolute_time` in `libsystem_kernel` multiplied by 12/13. What reads the counter by itself, without that
function, would then disagree with everybody else; those have to be found first, all of them. It changes the time under every process at
once and a page of the system on the disk: a round of its own, never together with something else that touches the start.

## iOS 27.3

Out since 14 December 2026 (24C69). The port has some thirty addresses and entry words in QuartzCore, layouts of Apple80211 and the
answers of AMFI that are of 24B156 to the byte. Its files (13 GB, from Apple) have to be fetched, then all of those found again and the root
written: a round of its own, with the owner's word for the download and for the write.

## Looked at and closed

- **FSEvents, `fileindexerd`**: went with the move to APFS; alive for the whole of boot 161.
- **IOSurface 17 and 46**: a registration for notices and a pool of memory. Who asks goes on without. Refused, not faked.
- **"Transient surfaces left over"** on the car's display: always the same single surface, used again with each picture. A line in the log.
- **Turned and mirrored films**: `camera_scale.c` does both together now, turning first, as VideoToolbox does (`tests/test_camera_turn.py`).
- **Files**: its daemon no longer falls. The app has not been opened since the data are in APFS.

## Many small commits

`apfs-rw: unmounted` after 13 min of boot 169: 9799 commits for 10452 fsyncs. Every `fsync(2)`, `F_FULLFSYNC` and `F_BARRIERFSYNC` closes a
transaction of its own, and a transaction writes the space manager, the bitmaps and the trees it touched however little changed: `locationd`
writes 11 MB of its own at a start and 108 MB reach the flash. Most of these are sqlite writing its log over the same blocks again, where
the only metadata changed are the times. To be measured, then: no commit for a file whose blocks and length are those of the last one,
only the flash's cache flushed.
