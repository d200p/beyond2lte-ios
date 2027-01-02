# iOS's data on APFS (round 142)

`/private/var` is an APFS volume mounted over the root. The root itself was HFS+ until round 152: see the end.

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

A transaction is closed at most 5 s after it began (`b2l_apfs_commit_ms`), so a forced restart loses at most that; what a
program saves with `fsync(2)`, `F_FULLFSYNC` or `F_BARRIERFSYNC` is on the flash when the call returns. Since round 157 that is a
transaction of its own only when the file has other blocks, another length, name or attribute than in the last one: bytes
written over others in the same blocks (sqlite's log, most of the time) need the flash's cache flushed and no more. Only the
time of such a write waits for the next transaction. In 13 minutes of boot 169 there were 9799 transactions for 10452 of these
calls, of some 130 KB each ([who asks in the dark](#round-183-who-writes-in-the-dark)). `b2l_apfs_spare=0`: a transaction each, as before; at the unmount the log says how many were spared. Volumes
are unmounted in order by a normal restart and by the restart into the recovery. The swap file stays on the root
(`/private/b2l-swapfile`).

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

## Round 144: the driver read again

Twenty-three places reported by a reading of the driver. The ones in this table were made to happen on the computer first
(the driver as it was, over a model of the kernel: `tests/test_apfs_rw.py`). None was seen on the phone, and none of the
corrections has been on it yet.

What could lose files, or stop the volume (nothing more written to it until the next start):

| Fault | Now |
|---|---|
| A folder moved into one of its own folders: all of it out of reach | refused, `EINVAL` |
| A name that is not UTF-8, a clone of a file with many attributes, any refusal the list of harmless ones forgot | the volume stops only when an operation failed after it had changed something |
| A full volume was found out when the pages went out, the bytes already accepted | `write(2)` asks for the room and says `ENOSPC`; a page that finds none waits in memory |
| More chunks touched by one transaction than the internal pool's queue holds | committed before |
| Two threads appending, or writing the pieces of a new file: one's bytes gone | one at a time when the length moves |
| Remove and rename acted on what the name says now, not on the file that was looked up | they are the same or the operation is asked again |
| A length of 2^56 or more | `EFBIG` past 2^55 |
| A file of too many pieces deleted in one transaction; left by a crash, no mount succeeded any more | in steps; and a mount goes on without the ones it cannot purge |
| A `truncate` that was refused had already dropped the pages | asked first |
| `fsync` did not say that a page had not gone out, and did not empty the flash's cache when there was nothing to commit | both |
| What a write put past the end just before a crash was in the file when it grew again | given back, or zeroed |

And besides: what a deletion frees comes back with its own commit, and a full volume can be emptied; `Perché` typed on the
phone finds the `Perché` HFS+ kept decomposed; a byte written far past the end leaves a hole; a clone is copied 4 MB at a
time, and the others wait for no more than that.

Left as it is: after a power cut a file that nobody called `fsync` for may have the length and not all the bytes; pages
changed through `mmap` are promised no room.

`tests/test_apfs_rw.py` also runs programs at random, on a volume that is often full, with the power cut at any write;
after each cut the volume is mounted again, read, and every block accounted for.

## Round 149: every page written again, for ever

Boot 157 wrote 400 GB to the flash in 3.6 hours, at 28 MB a second and never less, with the display off too. The boots before the
move (HFS+) had written about 1 GB each; every one since then between 6 and 60, by its length. Each commit, one in five to ten
seconds, wrote the same 230 to 290 MB, a little more as the day went on: all that had been written since the start and was still in
memory.

A commit first asks every file for its modified pages (`rw_push_cb`, `ubc_msync`). XNU finds a page's "modified" mark, takes it off,
and has the page written; a mark that is there again when the write is over is a change made meanwhile, and the page is written once
more (`vm_object_upl_request`; the end of the write leaves the mark alone, on purpose). And a page that the kernel maps for itself
*writable* gets the mark at once, because no fault would tell of a later change (`pmap_construct_pte`). `b2l_strategy_now` has no DMA to
the pages themselves: it maps them, and copies. It mapped them all with `buf_map_range`, which is writable. So the act of writing a
page out marked it as one to be written.

Pages on their way out are now mapped to be read (`buf_map_range_with_prot`); what comes in still needs to be written. An iPhone's driver
never maps the pages at all, so nothing in XNU says that it matters.

On HFS+ it did less harm, because nothing asks every file every few seconds, but a page that had been written once was written again
when its memory was wanted.

`tests/test_ufs_shared_pages.py` keeps the mark in its model of the pages and must find the old code out. On the phone: the `MB` written in
`B2L UFS PERF`, which should stand almost still in the dark.

## Round 152: the system too

iOS's own files, 528,000 names and 22 GB, live in a second APFS container, `/dev/disk1s1`, and the kernel takes its root
there (`apfs_mountroot`).

**Its place is inside the data volume.** The flash is full: the data volume's two pieces and the HFS+ root leave nothing,
and the root is the way back. So the data volume keeps 26 GiB as one file, `/private/var/.b2l-system-volume`, that nobody
may write, rename or remove (`SF_IMMUTABLE`, `UF_HIDDEN`), and the system's container is in the blocks of that file. The data
volume never gives them to anything else, and its free space is the smaller by them (50.6 GiB became 24.6). A second
description at 32 GiB + 8 KiB, of the same form as the first, says where they are.

At every start `b2l_data_volume.c` asks the data volume where the file's blocks are and compares: a root whose place the data
volume does not keep would be written over one day, and the start stops there instead.

**The move** (`scripts/data-volume/system-volume.py`, the phone in the recovery):

1. `keep` works out the one transaction of the data volume that makes the file, by the driver's own writer
   (`b2l-data-keep.c`) over the phone's container read from afar. It then counts every block of the result, and checks that
   apart from that file only the first folder's entry changed. `keep-write` writes it: 250 blocks, the superblock last.
2. `pull` reads the names, attributes and links of the HFS+ root, and where its files lie. The files stay on the phone:
   the cable would need half an hour each way.
3. `make` builds the container with everything but the files' bytes, and a list of copies: from which place, to which.
4. `verify` reads it back by the independent reader: every name, mode, owner, flag, time, attribute and link, every name's
   hash, every block; and that the copies of each file go from exactly its pieces to exactly its extents, in order.
5. `push` sends the container (418 MiB) and has the phone copy the files (`b2l-copy.c`, no library, for the recovery), each
   step read again from the flash and compared byte by byte. The description comes last.

**The way back (until round 176, see the end: it is gone).** Nothing of the HFS+ root is written. `system-volume.py off` takes the description away and it starts
again; so does the boot argument `b2l_root_apfs=0`; and if the volume does not mount, the kernel goes on to the HFS+ root by
itself. While the APFS root is in use the old one can only be read. What was changed in the system since the move does not go
back with it; the data are the same for both.

**Memory put on the disk.** The swap files are on this volume. The kernel frees memory by writing there, so writing must not
need memory or wait for a transaction: at its creation a swap file gets all of its blocks, their places are kept in one table,
and page-outs of the kernel go straight to them, without the volume's lock.

## Round 153: what iOS asks beside reading and writing (boot 163, the first from the APFS root)

The system starts from APFS (25 December 2026, boot 163). Its log had four things this driver refused or did wrong:

- **Compressed files.** iOS writes what it downloads compressed (decmpfs, kinds 7 to 14) and reads it back at once; this driver gave it
  as an empty file, and Siri's voices were thrown away and downloaded again at each start. They are read as they are now
  (`apfs_unpack.c`: zlib, LZVN, LZFSE, LZBitmap, plain). A look at every record of the volume found no such file left behind.
- **Folders given up.** `deleted_helper` removes a folder of `dirs_cleaner` with one call, `AT_SYSTEM_DISCARDED`; it was refused
  3,811 times and the folders stayed. It takes all that is in it now, a piece at a time.
- **Pages asked for in advance.** `F_RDADVISE` and `F_SPECULATIVE_READ` come to the file system as ioctls; refused, RunningBoard
  could not read an app's pages before it starts, as it had done on HFS+. They start a read now.
- **Room.** The levels at which iOS is told that the room runs out (`HFSIOC_GET_LOW_DISK` and its kin, for Camera and `deleted`) are
  kept, and crossing one is announced after the commit. Since round 179 they are those iOS 27 takes for a volume that cannot say
  them (500 MB, 700 MB, 1 GB, and 2 GB or a hundredth of the volume), and a fifth is answered (`_IOR('J', 134)`): 200 MB under the
  last, below which `VQ_IDLE_PURGE_NOTIFY` has `deleted` clear the caches once the phone is at rest.

What a file system is asked and does not know is counted (`B2L MISS: fsctl`). Snapshots: there are none, and the list of them is empty (`fs_snapshot_list`, `patches/0118`, round 179). What a volume takes (`ATTR_VOL_SPACEUSED`) is its own count of blocks, as Apple's, and not all that is not free in its container; asked of `/private/preboot`, `/private/xarts` or `/private/var/hardware`, which are volumes on an iPhone and folders here, it is nothing (`patches/0120`, round 180): Settings adds the four up, and iOS was 121 GB large in boot 198.

**Round 179: every question of the last boots.** All the calls of `fcntl`, `fsctl` and `ioctl` of iOS's libraries and of 593 of its programs were
read beside that count. Answered now:

| Asked by | Question | Answer |
|---|---|---|
| CacheDelete, a thousand times a day | is this file a clone, and of which group? (`0x40104a0e`) | yes when every block it has belongs to another file too, and the same number for the files that have the same blocks. What it still has in memory goes out first, or a file just copied and changed would pass for a copy |
| CacheDelete, SpringBoard | may the system throw this file away? (`0x40084a47`; `0xc0204a49` to take the mark off below a folder) | no file has the mark |
| Files' providers | the root of a synchronised folder (`0x40044a48`, `0x40084a4a`) | there is none |
| deleted, routined | when was the volume made? (`0x40086804`, and `f_create_time`) | the birth of its root folder; it was the time of the mount |
| Journal, routined, Health, Mail, Spotlight | `F_ASSERT_BG_ACCESS`, `F_RELEASE_BG_ACCESS`: I shall read a closed file in the background | yes: no class of files is closed here |
| LaunchServices | is this folder a graft? | no |
| Files' providers | `F_DIRLSEEK`: go on in the folder after the entry of this name | the place after it: a page of a long folder no longer begins again. (Until round 180 it did, for `getattrlistbulk`, which the kernel does for this volume out of a buffer of its own: `patches/0121`. `fileindexerd` read the same two names for ever in boots 198 and 199) |
| runningboardd | several pieces to be read ahead in one call (`fcntl` 116, `patches/0119`) | each goes the way `F_SPECULATIVE_READ` goes |

`case_twins` of `tests/apfs_rw_test.c` holds the first and the last but one. Left without an answer, each followed to who asks: the preboot and xART volumes
(launchd and dyld go on without), keys of single files, the kernel's own authentication of the system, snapshots' sizes, statistics, defragmentation.
Not written and worth it one day: holes (`F_PUNCHHOLE`, `SEEK_HOLE`, `SEEK_DATA`: disk images and sparse copies are only slower), the identity of a
document that an app saves by replacing it (`0x80046820`, `0xc0104a5d`: the earlier versions of a document that was moved), and files that are
only in somebody's cloud (the third-party providers of Files).

## Round 154: Files stood still on a tap (boot 164)

Touching an `.ipa` in Files froze it. FileProvider's helper, ResolverService, ended each time Files asked it for the document, and Files asked again
for ever. Two causes, both of this driver:

- **The volume's device number was negative.** `vfs_getnewfsid()` puts the filesystem's type number in the top byte, and with ours `st_dev` came out
  below nought, which the helper takes for a disk that cannot be. `f_fsid` is now the volume's own device number, as APFS and HFS have it.
- **Three requests were refused**: `FSIOC_CAS_BSDFLAGS`, a file's flags changed only if they are still what the program read (FileProvider and
  PosterBoard use it), and the two about counting what a directory holds, for which iOS's own "nobody counts here" is now the answer.

`tests/test_apfs_rw.py marks`. What iOS still asks in vain is in the kernel's log as `B2L MISS: fsctl apfs`.

## Round 161: only the files that have something to write are asked

A commit, and `sync(2)`, first want every changed page on the device. Both asked for them of every file the kernel holds, tens of thousands,
nearly all of them only read, page by page: with the phone at rest that was launchd's `sync(2)`, 0.8 to 0.95 s of a processor in every
30 (boot 176), on both volumes; in use the commit's every five seconds.

A page becomes changed in two ways: `write(2)`, and a shared mapping that may be written. Such a file is put in the mount's list
(`rw_mark`) and leaves it once all of its pages are out and nobody has put it there again meanwhile; one that is mapped stays until its last
mapping is gone. XNU tells the file system the protection a mapping can ever have, not the one it has, so `mprotect(2)` hides nothing.

What the list had missed would be a page that a crash loses though a program believed it safe with `sync(2)` (`fsync(2)` does not go by the
list). So all files are still looked at every five minutes when something was written, and before the phone goes off; a page found that way is
written, counted and said (`had pages to write and was not in the list`). `b2l_apfs_marks=0` asks all files every time, as before.

`tests/test_apfs_rw.py listed`, stores through mappings in the random programs, and fifteen drivers broken on purpose; one of them, which only
counts wrongly, was not told and is harmless.

Boot 177 (round 163): 99 files of the data volume in half an hour (`kern.apfs_rw`; the lines stopped at eight), and one of the system's at
every look, with the display off. One way out of the list was
found: a write put the file there before the file's length said so, and a commit in between pushes a file up to its length and takes it off,
the new pages still in memory. The mark comes after the length now. That is a matter of microseconds and does not explain so many, so the line says since then which volume and which file it was, and how often it had been in the list. Pages that
only came in from the disk are not the cause: the kernel maps them writable for that, which marks them, but in boot 176, where every file was
asked every five seconds, 2.2 GB read had left 0.18 GB written, and of all the system volume's files, read in 87,000 requests, one was found.

Round 165, with the phone's files read: **nothing had been missed.** All eight files told of on the data volume are databases' logs (`-wal`) cut
to nothing, and the system volume's is the kernel's own memory file. The look at all files leaves both kinds alone, and then took the mark of
their last write for a page that had just gone out. It does not count them any more. The writes of the system volume in the dark are that file's.

## Round 172: a clone waits for the last writes

In boot 184 two of four apps downloaded in Safari were some 1 % short, and the installer rightly called them damaged; in boot 168 another was,
and iOS's own log says that the network had delivered every byte of it. When a download ends, WebKit's helper clones the file into
Downloads while the last one or two writes of the program that saves it are still on their way. Apple's clone takes no time, and nobody
had noticed. This driver's copies the bytes, a second for 47 MB, and holds the file meanwhile: the writes wait for it, land in the
original alone, and that is then thrown away. (That it is a clone is read from the times in the log; Apple's service was not read.)

`rw_clone_hold()`: while a program has the file open for writing and wrote to it less than 50 ms ago, the clone waits, half a second at
most. A closed file, or one left alone, waits for nothing. `apfs-rw: a file was cloned while a program wrote it: N us waited ...`, eight
times at most. `tests/test_apfs_rw.py settled`: two late writes are in the clone, a writer that never stops holds it half a second.

## Round 174: what a commit costs

- The blocks of a commit are written in the order of their addresses, and the look for them stops at the last one.
- A parent node that did not change is not written again. The hash that finds a block has 16,384 chains.
- Fletcher-64 takes its sums in larger steps. The system volume's cache is trimmed too, by the thread that commits.
- `tests/test_apfs_rw.py`: 25 cases (`deep` is new) and 960 volumes with the power cut at any moment, on a PC.

## Round 176: a clone writes nothing

In two hours that nobody touched the phone (boot 190, 23:39 to 01:59) 1 GB was written, 284 MB of it by mobileassetd with not a byte
downloaded; it does as much at each start. A clone is made of the blocks of what it is a clone of: clonefile(2) of a gigabyte takes no
time and no room. Ours read the bytes and wrote them again.

**What it is now.** The extent-reference tree counts who uses a run of blocks. A clone is given the extents of the first file, and each
run one user more (`apfs_fs_share_data`, 96 runs a step, the volume's lock let go of between two); the long attributes too, where a
compressed file keeps its bytes (`xattr_share`). Taking blocks away takes one user off, and the last one frees them (`refs_change`);
a record is cut where only a part of it changes hands.

**Who writes gets a copy first** (`stream_own`): the blocks written, and up to 64 around them when there is room, are copied to new
ones, the extent moved there, and the write goes where every write goes. So it is for the last block of a file cut in the middle, and
for an attribute written in the middle.

**What had to be right**, each with a broken variant that a test catches:

- A run kept in memory was only ever a place to read *and* write. For a file that has clones it says which (`n_map[].ours`); a clone, or
  a copy made near it, drops what was known.
- A block that two files had and one has now is not written over until the other's letting go is on the disk: a crash before that
  brings the other back, and it would find the first one's new bytes (`apfs_w_lone`).
- New blocks are not joined to a record that two files count.
- A file mapped for writing is copied, as before: a page of it may be on its way to the disk at any moment. It cannot be mapped while
  it is being cloned.
- The pageout daemon neither reads nor writes for it: the page stays, and the committer does it.

**Old kernels.** Up to build 164 every block of a file is taken for its own: they would write over the other's, and free it. So a volume
says that it has such files, with a bit of `apfs_incompatible_features` that is ours alone, and those kernels refuse it instead. It is
off until somebody turns it on: the console's `clones on`. `clones off`, or boot-arg `b2l_apfs_share=0` at a start, gives each file blocks
of its own again and takes the bit away: then an old build can be flashed. `clones` alone says how many there were and how much was
copied; so does the log's line of who writes.

`scripts/data-volume/apfs_space.py` holds the count of each block to the number of files that name it. Tests: `tests/test_apfs_rw.py`,
cases `shared` and `apart`, and the runs at random `cloned`.

## Round 176: the old root's 48 GiB (done on the phone, 31 December 2026)

`scripts/data-volume/grow-volume.py` gives the room of the HFS+ root, which nothing has started from since round 152, to the data
volume, as a third piece after its two: no block of the container changes its number, so nothing of it is moved, the system volume
inside it included. No kernel is needed for it: builds from 146 on read three pieces and start from the APFS root. The ones up to 145
start from the HFS+ root, and are lost with it.

A container is as large as its space manager says, and that keeps a bitmap for each 128 MiB. More of them need a larger pool
(3 x (chunks + their lists)), and a pool lies in one run: the new one is at the start of the new room, with every bitmap copied into
it, and the old one becomes free. That, a new checkpoint and the superblock are some thirty blocks of 4 KiB on an empty volume, and
one more for each 128 MiB in use.

`try WORK COPIER` makes all of it here over what the phone has, and counts every block before and after: it writes nothing. `push
WORK` writes it, each part on the flash and read back before the next: the pool, in room no description names yet (from here on the
HFS+ root is lost); the root's volume header, which from then on says 4 MiB -- the kernel wants an HFS volume there to believe in two
roots, and holds the pieces to its size; the description, longer than its container, as the kernel allows; the checkpoint; block 0;
the superblock. Up to that last block the phone starts with the volume as it was.

`apfs_w.c` took a container's size from block 0, which is written before the superblock here: now from the live superblock, as the
reader always did. Test: `tests/test_grow_volume.py`, on containers the driver has used at random.

On the phone: 428 blocks written, each read back, in half a minute; from 61.95 to 109.93 GiB, 69 free. The next start mounted three
pieces in 38 ms, and nothing ended that had not before. **There is no HFS+ root any more: `system-volume.py off` and `b2l_root_apfs=0`
must not be used, and builds up to 145 do not start.**

## Round 177: Settings > General > iPhone Storage

"-74.49 GB of Zero KB used", and no list of apps, since the first day. Two faults, both for want of an answer:

- **The size of the flash.** iOS asks the registry, not a device: the service whose `BSD Name` is `disk0`, its `Size` (MobileGestalt's
  `NANDSize`, CacheDelete, the software update). There was none. Now there is one, with what the flash says of itself, and the disk and
  the container of the system volume below it (`iokit/Kernel/arm/B2LStorage.cpp`): properties only, nothing to open or to mount.
  diskarbitrationd is started for media that can be taken out, and this is none.
- **The size of each app.** `spaceattributiond` measures them, and was never started: launchd starts it only where the device tree's node
  `filesystems` has `e-apfs`. The tree does not say it now either, because the key store, usermanagerd and mount read the same property
  and would look for an encrypted volume with its keys; launchd asks through a call that nobody else makes, and that one is answered
  (`patches/0116`). Until then every program that spoke to it (six) was told that the connection was invalid.

What spaceattributiond, CacheDelete and containermanagerd know of a directory's size is **APFS's own sum of what is in it**, asked of the
file system (`APFSIOC_DIR_STATS_OP`, 272 bytes); in iOS 27 none of them walks a tree any more. It was answered with zeroes. Apple's driver
keeps the sums as files change; `rw_dir_stats` counts when it is asked: the tree is read 64 names at a time, with the volume let go of in
between. A file of several names counts once, where its first is; a compressed one with the attributes that hold its bytes; one that
shares its blocks with a clone counts whole in each place, and the part that is shared is said to be none, because nobody counts it.

The log: `B2L STORAGE: disk0 of 127943 MB in the registry, with the system volume; the sizes of the apps are measured`, once at a start, and
`B2L APFS: a directory's sum was asked, number N: ... names, ... KiB, counted in ... us; ... ms for them all` for the 1st, 10th, 100th, 1000th
and each 10,000th. Boot-args: `b2l_disk0=0` (none of it), `b2l_app_sizes=0` (the disk, without spaceattributiond), `b2l_dir_sums=0` (zeroes
again). Seen in boot 197 (build 166): the size of the flash was right and the apps' list never came. spaceattributiond ends at once on a volume that does
not say that it can tell a clone (`VOL_CAP_FMT_CLONE_MAPPING`), who asked it asks on, and launchd started it 7,637 times in a day. Since round 179
the volume says so, and can (`apfs_fs_clone`: `ATTR_CMNEXT_CLONEID` and `_CLONE_REFCNT` by the file's first block; `b2l_clone_map=0` leaves it out). What
it goes on to ask is answered with what there is: no purgeable files, no lists of a group of clones (ENOTSUP, which it has a branch for). CacheDelete's
"say so when more than this is purgeable" is heard, and never comes true. Tests: `tests/test_apfs_rw.py`, cases `sums` and `mapped`, and `broken`: the driver with a fault put in, which the case has to find;
`tests/test_storage_registry.py`.
## Round 177: our own old libraries, off the system volume

Each build writes its libraries into `/usr/local/lib` under names that carry their hash, each file with two names: `.b2l-KIND-HASH`, where it
is written, and `b2l-KIND-HASH.dylib`, linked once it is whole. Nobody took those of earlier builds away: 235 names on 31 December, 1,077 MB as
`ls` counts them, half of that on the flash if the two names are still one file. `xnu-overlay/bsd/kern/b2l_old_copies.h` does, ten minutes
after the start, one a second, at most 48 a start, the oldest first. Of each kind this build's own stay and the newest others, the last
build's; an older image still writes what it lacks. Only names of exactly that form are looked at: eight kinds, twelve hexadecimal digits. The marks
beside them (`.b2l-lens-0`, `.b2l-gpu-rest` ...) are none, a kind of which this build's own is missing is left alone, and so is a file in use or not root's.

    B2L OLD COPIES: 218 names of ours in /usr/local/lib, 190 of builds before the last: 48 gone, 260 MB free again, 0 not (in use), 142 at the next start

The megabytes count a file when its last name goes. No line: nothing to take away. `b2l_old_copies=0`: never; `b2l_old_copies=N`: at most N a start.
Not looked at: the keyboard's library in `/usr/lib`, the Metal and audio bundles (small, and folders). Test: `tests/test_old_copies.py`.

## Round 179: files sealed under the unlock code

A volume may have such files, if the owner switches that on: [vault.md](vault.md). What it changes here: each extent says by its `crypto_id` whether it is
sealed, the superblock has an incompatible bit (`0x2000000000000000`, which earlier kernels refuse) and 256 bytes behind its fields, and a file may have a data stream
of another number than its own, since it exchanged it with its sealed copy. Without that nothing of it is on the disk.

## Round 183: who writes in the dark

Boot 202, display off and no cable for five and a half hours: 1042 MB, 190 an hour. It is not what the programs have to say, it is how often they want it
safe. The whole boot had 17,381 transactions of 136 KB each that are the volume's own (bitmaps, trees, the checkpoint; the format wants each of them anew), and
`B2L WRITERS` puts them down to whoever asked:

- cfprefsd, 30 MB an hour, two of them (19 and 11): some 220 files saved an hour. A program's preferences changed are a new file, `fsync(2)`, and the new name
  (`_CFPrefsWritePlistToFDThenClose`): a few KB, and a transaction for them. Its log does not name the files. When this boot ended the open ones were
  `com.apple.bg.system.task` (dasd's list of jobs: some 80 changes of their state an hour, the most likely one), `com.apple.AuthKit` (akd asking again),
  `com.apple.CloudSubscriptionFeatures.diagnostic` (13 an hour), and those of batteryintelligenced, assetsd, photos, spotlightknowledged. Whose the 11 MB of the
  second one are (`com.apple.cfprefsd.daemon.system`, one file every 40 s, very regular) was not found out. None of those named is this port's.
- launchd, 13 MB an hour: nothing of its own. It calls `sync(2)` every 30 s, and what the others have changed by then goes out as its transaction.
- the kernel, 42 MB an hour: the transaction that is closed 5 s after something changed; the new name of a saved file is one of those.

Nothing was changed: an `fsync(2)` that returns before the bytes are safe would be a lie, and the swap of a small transaction for a large one is the format's.
