# iOS's data on APFS (round 142)

The system stays on the HFS+ root; `/private/var` is an APFS volume mounted over it.

## Why

HFS+ cannot do what iOS takes for granted on its data volume: exchange two folders in one step
(`renameatx_np` with `RENAME_SWAP`), clone a file, answer for a volume group. Seen on the phone:

- a wallpaper is saved by exchanging a folder with the new one: refused, so it could never be changed;
- `dirs_cleaner` empties `/private/var/tmp`, `run`, `mobile/tmp` and `boot` the same way at every boot: refused
  with 45, so what was temporary stayed for good;
- the installer of apps asks for `apfs` by name before anything else (`hfs-apfs-installation.md`).

## Where it is

USERDATA, 110.9 GiB, with iOS 27's root of 48 GiB at 33 GiB (`ios27-port.md`):

| From | To | What |
|---|---|---|
| 0 | 32 GiB | first piece of the container (iOS 26's root until then) |
| 32 GiB | + 16 bytes | the root selector, unchanged |
| 32 GiB + 4 KiB | + 4 KiB | the description: which pieces, and a CRC (`bsd/dev/b2l_data_volume.h`) |
| 33 GiB | 81 GiB | iOS 27's HFS+ root |
| 81 GiB | the end | second piece |

The two pieces are one device, `/dev/disk1s2`, 61.9 GiB. A description that is missing, damaged, or names a block that
belongs to the root means no data volume, and the system starts on `/private/var` of the root as it did.

## The driver

`xnu-overlay/bsd/miscfs/apfs/` is HakiOS's read-write driver at af2c289 (APSL 2.0), from the published format. Our
changes are marked "S10 port". Two were defects that show only on a container of this size:

- "the free queues are full" counted every chunk bitmap of the container and not those changed: with 496 chunks every
  operation was a transaction of its own (31,719 for 3 GB of small files; 12 now);
- giving back blocks scattered over all the chunks at once passed the limit of the internal pool's queue, and the volume
  went read-only. What is given back in a transaction is now limited by the chunks it touches; the rest waits its turn.

A transaction is closed at most 5 s after it began (`b2l_apfs_commit_ms`), so a forced restart loses at most that. Volumes
are unmounted in order by a normal restart and by the restart into the recovery. The swap file stays on HFS
(`/private/b2l-swapfile`): the pageout of the driver refuses while the volume's lock is held.

`bsd/kern/b2l_data_volume.c` mounts it before `launchd`. Boot argument `b2l_data_apfs=0`: do not. Checks that asked "is
it on the root?" for a system program ask `b2l_on_system_volumes()` now.

## The move

`scripts/data-volume/data-volume.py`, phone in the recovery the whole time:

1. `check`: reads what is where and says what `push` would write over. Reads only.
2. `pull WORK`: `/private/var` out of the HFS+ root. Reads only; refuses a root that was not put down in order.
3. `make WORK BUILDER BLOCKS`: the volume, made on the computer by the driver's own writer (`b2l-data-image.c`).
4. `verify WORK`: read back by a second, independent reader (`apfs.py`): every name, mode, owner, flag, time, byte, extended
   attribute and link; and every block of the container accounted for (`apfs_space.py`).
5. `push WORK`: **erases the first root for good**, writes both pieces, reads all of it back, and writes the
   description last. Before that last step the phone starts as it did.

Not copied, on purpose: the unified log and its texts, the swap file, the symbolicator's cache, `mobile/tmp`, what
`dirs_cleaner` had set aside, the old crash reports. The folders are kept. `ls` and `get` read files of the volume from the
recovery.

Files kept compressed (`com.apple.decmpfs`) are stored as they are: `unpack.py` knows zlib, LZVN, LZFSE and LZBITMAP
(`tests/test_unpack.py`; on a Mac against Apple's libcompression). The driver itself reads zlib and LZBITMAP only.

A name's hash is of the name decomposed and with its letters folded. `fsck_apfs` found the first rehearsal's `café 日本` with
none: the builder has no XNU to decompose with, and stored zero. Now a name that cannot be decomposed is hashed as it is
written, one that is not UTF-8 is refused, and step 4 works out every hash again by itself. A volume made before round 143
must not be used: pull and make it again.

The HFS+ `/private/var` stays under the mount, untouched: with the description erased, or `b2l_data_apfs=0`, the phone is
back at the day of the move.

`tests/test_apfs_volume.py`: 62 GiB filled, emptied and filled again, a small root moved and compared, and on a Mac Apple's
own `fsck_apfs` and driver on the result.
