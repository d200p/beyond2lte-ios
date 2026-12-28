# Native UFS transport

The B2L transport uses the live Exynos 9820 UFS link left by the working EFI
driver. It runs independently of EFI after `ExitBootServices`. Successful host
tests and compilation do not establish successful device DMA or disk access.

## Entry contract

`b2l_ufs_transport_init()` returns the actual device block count, block size and
BOOT-derived LUN. The LUN must come from `/chosen/b2l,boot-ufs-lun`, decoded by
the loader from the selected BOOT partition's Exynos vendor device path. There
is no default LUN and no EFI callback or old descriptor pointer is reused.

The transport maps exactly the HCI page at `0x13d60000` and vendor page at
`0x13d61000`. It requires a running, ready controller, empty transfer and task
doorbells, 64-bit DMA capability, and the inherited Samsung byte-granular
descriptor configuration. It never resets HCE, PHY, link, regulators or clocks.
Controller interrupt enables are cleared for synchronous polling.

Fresh contiguous kernel memory contains a transfer-list page, stopped task-list
page, nine command/response/PRDT pages, eight 128 KiB bounce buffers and one of
16 KiB for a panic (round 140; one of each before). Every physical page
is checked for contiguity and inclusion in one of the EFI-allocated owned RAM
spans. The primary bootstrap arena is not the only valid DMA bank. Physical
holes, reservations and buffers that cross a span boundary are rejected before
controller takeover. Cache lines
are cleaned before DMA and cleaned/invalidated after completion, with barriers.

## Read contract and failures

`b2l_ufs_transport_read(lba, blocks, out)` uses **native device blocks**, not BSD
512-byte sectors, and accepts at most `B2L_UFS_MAX_TRANSFER_BYTES` (512 KiB) per
call. The BSD adapter provides any smaller-sector view. All accesses are checked
against actual device geometry and copied out of private DMA memory. Up to round
139 they were serialized, 64 KiB each; see "Several commands at once" below.

Build 0012 allowed only TEST UNIT READY, REQUEST SENSE, READ CAPACITY and READ.
The 0013 extension additionally permits bounded WRITE(10)/(16) and actual
SYNCHRONIZE CACHE(10). Write requests are admitted only through the BSD layer's
validated HFS SYSTEM capability. Whole-LU and other partition views remain
read-only. Samsung UTRD lengths and offsets use the working
firmware's byte units; generic UFS DWORD-offset descriptors are not substituted.
The start of the driver uses slot and task tag 0, with one outstanding command.

Every command has a five-second deadline and validates OCS, response transaction,
LUN, task tag, SCSI status, residual count and overflow/underflow flags. A pending
transaction or fatal controller error poisons the transport: its permanent DMA
memory stays pinned and cannot be reused for a new command. A failed command is
never treated as a successful disk read. A bounded initial REQUEST SENSE sequence
can clear a pending UNIT ATTENTION before reading capacity.

Cold initialization, power management and link recovery are outside this
transport. If the inherited link is unavailable, initialization fails
explicitly. GPT validation and BSD device publication are separate from this
transport; neither a successful capacity read nor a GPT read proves an HFS mount.

## Host validation

Run `python3 tests/test-ufs-owned-ram.py` for native initializer tests with
mocked allocation/translation: low DDR, extra upper DDR and the primary bank
are admitted; reservations, crossing extents, overflow and physically fragmented
mappings are rejected before takeover.

Run `bash scripts/test-ufs-transport.sh` for ASAN/UBSAN tests of the actual
descriptor builder and polling state machine, including high DMA addresses,
byte offsets, data-in/data-out direction, write CDB bounds, real flush commands,
timeout/wraparound, fatal status, response
mismatches, and bounds. The same tests validate EFI vendor-path decoding and
reject truncated, malformed, unknown-controller and invalid-LUN paths. Apple DT
tests additionally check the exact four-byte LUN property and its omission for
filesystem fallback.

## Write completion and durability (0013)

Data-out requests copy CPU input into the kernel-owned bounce buffer before
cache cleaning and the doorbell write. WRITE(10)/(16) uses the actual Samsung
byte descriptor layout, UPIU write flag and UTRD data-out direction. Strict
completion/error checks and poisoned outstanding-DMA handling are unchanged.
No discard, query modification, firmware update or format opcode is admitted.

FUA capability has not been measured. Up to round 139 every successful native
write therefore issued non-IMMED SYNCHRONIZE CACHE(10) before reporting success,
and so it still is with `b2l_ufs_queue=0`. The separate sync operation issues
the same real command; unsupported/failed flushing returns an error. The first
completed write plus cache flush produces a single proof line without data or
addresses. A passing descriptor test or an enabled write permission is not
physical device-write proof.

## Several commands at once (round 140)

Opening an app that is not in memory takes 1.2 to 2.3 s on this phone (boot
143). Part of that is this driver: one command of 64 KiB at a time, a core that
turned in a loop until it ended, one lock for the whole disk, and a flush of the
device's cache after every write. The device itself does better. Read at random
places from the recovery, without the page cache:

| one read of | 4K | 16K | 64K | 128K | 256K | 512K | 1M |
|---|---|---|---|---|---|---|---|
| takes (us) | 449 | 548 | 811 | 1136 | 1676 | 2902 | 2845 |

and each of four readers at once is as fast as one alone.

`b2l_ufs_queue.h` therefore:

- has eight commands of 128 KiB on their way at once, each with a place of its
  own in the controller's list (every fourth, so that no two share a cache line),
  its own descriptors and its own bounce buffer; at most half are writes, so a
  read never waits behind a queue of them;
- cuts a request of up to 512 KiB in pieces that travel together;
- lets the thread sleep until the controller's interrupt (GIC INTID 281). If
  eight commands in a row end and no interrupt came, it says so and looks every
  100 us instead;
- flushes the device's cache when somebody asks (HFS does, before and after its
  journal header, and so does `F_FULLFSYNC`), at the latest 500 ms after the
  first write nobody asked about, and before a power off or a restart. Threads
  that ask together share one flush, and one with nothing written since the last
  is spared.

**What this gives up:** cutting the power, or the restart held on two keys, can
lose the last half second of file contents that no program asked to have on the
flash. The file system's own structures are in its journal, which does ask.

A command that is never answered keeps its slot for good and stops the
transport, as before: its memory may still be written by the controller.

A panic closes the queue, waits up to one second for the commands on their way,
and writes the log with descriptors and memory nobody else ever has.

In the BSD layer, requests of whole device blocks run side by side; one that
begins or ends inside a block reads it, changes a part and writes it back, and
has the disk alone. Requests that nobody waits for (`B_ASYNC`: read ahead, pages
on their way out) are done by six threads instead of holding up whoever asked.
(`spec_strategy` and `buf_strategy` still write a time and a vnode into such a
request after the driver has it. XNU never frees these headers, only uses them
again, and nothing on this phone reads either field: left as they are.)

At every start, before the queue is trusted with anything, eight places of the
disk are read by the old path and then four times by the queue, all together
(`queue_check`). The log says how long each way took. If one byte differs or one
command fails, the old path stays in use for that boot.

`b2l_ufs_queue=0` is the old path. The log says "B2L UFS: 8 commands at once" at
the start, and "B2L UFS PERF" beside the other periodic lines: how many reads,
writes and flushes, how long each took and the longest since the line before,
how often a slot was waited for, and ends that came without an interrupt.

`tests/test_ufs_queue.py` runs the whole transport with real threads against a
model of the controller which answers in any order, has caches that are not
coherent (memory the CPU did not clean is not seen by the device, nor the other
way round), a volatile write cache whose contents go at a power cut, lost
interrupts, failing commands and one that is never answered.

**Boot 144 (build 133): what the threads found.** The queue itself passed its check on the phone (1024 KB in 3.9 ms one
command at a time, in 1.6 ms all together, the same bytes), and the kernel stopped as launchd started, in
`pmap_assert_free`: pages freed while still mapped. The pieces of one long request share one list of pages (a UPL), and
XNU can map such a list once at a time. `buf_map` maps all of it, which was right as long as the disk did one thing at a
time; with two threads on two pieces the second was refused, its piece failed, and its pages were freed while the first
thread had the whole list mapped. The strategy routine now uses `buf_map_range`: this piece's pages only, one thread
after the other for the same list (requests with lists of their own still go side by side).
`tests/test_ufs_shared_pages.py` runs the adapter with real threads against a model of such a list, and checks that the
code of boot 144 fails there.

**Round 171, from the stock kernel.** Four things it does and this driver did not:

- *Reads before writes.* Two lists: the reads go first, one write goes after every eight reads, and no more than four of the eight
  threads carry a write at a time. A program that opens while another writes no longer waits behind everything that was written.
- *A priority the device understands.* Reads carry the command priority flag, the flush the head of the queue.
- *Time.* 10 s for a command, 20 s for a flush, as stock (a device that tidies up its cells may take that long).
- *Again.* A command the device answers with "busy", "queue full" or "unit attention", or that a link error broke, is given again up
  to five times, 1 to 16 ms apart, instead of failing the file system's request. "B2L UFS: ... came back undone" says so, and
  "the link sent something again" when the link's own five error counters move.

`tests/test_ufs_queue.py` has scenes for each, and 13 drivers broken on purpose.
