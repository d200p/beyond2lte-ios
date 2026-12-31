# Real 16 KB pages: a study (round 177, no code)

iOS wants pages of 16 KB and gets them. The processors' tables hold four entries of 4 KB for each, because this kernel is built for the 4 KB granule. All
three kinds of core can do the 16 KB one: `ID_AA64MMFR0_EL1` is 0x101122 on two kinds and 0x101124 on the third, and bits 23:20 = 1 say so.
Samsung's kernel uses 4 KB on this chip: that the hardware does it is a register's word, and nobody has seen it run here.

## What it would give

| | today | with 16 KB |
|---|---|---|
| translations for one page of iOS | 4 | 1, so a TLB of the same size reaches four times as far |
| a TLB invalidation of one page, broadcast to eight cores | 4 instructions | 1 |
| table that maps 1 GB, densely used | 2 MB | 0.5 MB |
| the least table for a lonely page | 4 KB a 2 MB region | 16 KB a 32 MB region |
| `PAGE_SHIFT` in the kernel's code | a variable, read each time | a constant |
| steps from the root to a page (39 bits) | 3 | 3 |

What 16 KB pages save elsewhere (fewer faults, shorter page lists, larger reads) this phone already has: XNU's VM counts in 16 KB. Google's figures
for Android's change (apps start 3 % faster, 4.5 % less power while they do) are for both together. **Here expect one to three per cent
of the processors' time where memory is touched widely (starting an app, WebKit, Mesa's compiler), and nothing in the dark**: an estimate, not a measure.
It can be measured first, on today's kernel: the cores count the walks of their tables (PMU events 0x34 and 0x35 on the A55 and A75; the large cores' must be
looked for). Under one per cent of the cycles in walks, it is not worth the risk.

## How XNU builds it

`__ARM_16K_PG__` in the board's header (`pexpert/pexpert/arm64/B2L.h`); Apple's own boards all have it. From there `proc_reg.h` takes the granule in `TCR_EL1`,
the levels' sizes, the hint's length; `pmap.c` takes `pmap_pt_attr_16k`; `pmap_data.h` one table a page and not four; `tlb.h` steps of 16 KB; `vm_param.h` the
constant. `__ARM_MIXED_PAGE_SIZE__` and `ARM_PARAMETERIZED_PMAP` stay out: they are for programs with 4 KB pages, of which iOS has none.
No line of the generic code would change. The path is the one every iPhone runs, more trodden than ours of four entries.

## What of ours assumes 4 KB

An L2 block is 32 MB and no longer 2 MB. Nearly everything follows from it.

1. **Where the kernel lies.** The start maps it with L2 blocks, so its physical and virtual base must be equal modulo 32 MB. The loader aligns both to 2 MB:
   `B2L_ALIGNMENT` (`uefi/XnuLoader/Arena.h`) and `virtual_base` (`MachO.c`). The kernel is linked at 112 MB from a round 256: 16 MB before it stay free, and
   `arm_vm_prot_finalize()` gives them to the VM, as today with less.
2. **`top_of_kernel_data`** (`XnuLoader.c`) is rounded to 4 KB. The first tables are taken from there and a table must lie on its own size: 16 KB.
   Left as it is, three starts in four would die without a word.
3. **The display's memory** (0xCA000000, 20 MB) is smaller than one block. `start.s` would refuse to map it (no text on the panel until the C code runs), and
   `b2l_map_early_framebuffer()` would panic. It must be mapped with L3 pages in both places, never with a block: the 12 MB behind it are ordinary memory, and
   the same page as device memory and as cached memory is not allowed.
4. **`B2L_BOOTSTRAP_TABLE_PAGES`** is 16: 256 KB, and too many: 32 MB blocks need one L2 table for 64 GB. Five are enough, one more for the display's L3.
5. **The aperture over fourteen ranges of memory.** `arm_vm_init()` keeps one L2 block for each of the 136 places of `PTOV_TABLE_SIZE`, for the ranges that do not
   lie evenly: 4352 MB of addresses and no longer 272. The kernel has some 48 GB of them, so there is room; the rooms of `docs/kernel-room.md` get smaller by it.
6. **Blocks at the edges.** `b2l_ram_contains_range(..., ARM_TT_L2_SIZE)` already asks for whole blocks and takes pages otherwise. Right as it is; more of the
   memory will lie in pages.
7. **`b2l_static_mfree()`** (round 177) and `ml_static_protect()` work by `PAGE_SIZE`: right as they are, and no longer four entries a page.
8. **Not touched**: the owned ranges (`B2L_RAM_PAGE` is 16 KB, checked at the start), the GPU's tables and the devices' translation (their own 4 KB, from
   physical addresses), the disk, the compressor, swap, the APFS driver: all count in `PAGE_SIZE`. Nothing on the disk changes, so an older image starts after it.

To look at closely: the chip's TLB faults. Samsung adds a broadcast invalidation after each local one, and this port cures a TLB conflict abort by a flush
(patch 0110); both were seen with 4 KB, and are to be kept. And the change of an entry's size on a live mapping: `kva_active` guards it in Apple's code.

## How to try it

1. Measure the walks (above). Stop here if they are few.
2. Points 1, 2 and 4 alone, with the 4 KB granule: they are right for both, and can go into any build and be seen to do no harm.
3. A build of its own behind a switch of the build, not of the start (`B2L_16K`: a granule cannot be chosen by a boot argument, the kernel is compiled for
   it). `start.s` reads `ID_AA64MMFR0_EL1` on every core before the MMU goes on, and stops with its text on the panel if the granule is missing.
4. In an emulator first: QEMU's `virt` board with a core that has the granule runs `start.s` as far as "ENTER C", which is where most of the above would fail.
5. On the phone, over a build that is known to be good, with the user there: it either reaches the home screen or dies in the first second. The way back is the
   recovery (volume keys and side key) and the image before; nothing on the disk has to be undone.
6. Compare the same three things on both images: Settings' first opening, a page of Safari, `B2L FRAMES` while scrolling. No gain, no change.

A round of its own: two days of work, most of it in points 3 and 5, and a start that cannot be proved from here.
