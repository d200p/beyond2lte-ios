# Video: the Exynos 9820's codec block

Round 136. Written and tested on the host only: **the block has not been
switched on on an S10 yet.** Until now H.264 and HEVC were decoded by iOS's
software decoders alone. The driver and the decoder library are Scion's for
the Galaxy S9 ([third-party](third-party.md)); on that phone H.264 has run
under iOS 27, HEVC has not.

| Piece | File |
| --- | --- |
| The block switched on, its address tables, its firmware started | `xnu-overlay/bsd/dev/b2l_mfc.c`, `mfc/b2l_sysmmu.h` |
| Decoding, `/dev/hakios-mfc`, the self-test | `xnu-overlay/bsd/dev/b2l_mfc_dec.c`, `mfc/hakios.mfc_*.h` |
| Frames in IOSurfaces | `xnu-overlay/iokit/Kernel/arm/B2LSurface.cpp` |
| The decoder VideoToolbox sees, in videocodecd | `userspace/mfc27/mfc27.c`, linked into `b2l-vtenc` |
| The firmware's place and the script that fills it | `mfc/b2l_mfc_slot.h`, `scripts/attach-mfc-firmware.py` |
| Tests | `tests/test_mfc_session.py`, `test_mfc_driver.py`, `test_mfc_slot.py` |

What differs from the S9: this block's memory goes through two SysMMUs that
translate, so it can write only to pages it was given and needs no memory of
a special kind; one power bit instead of four.

Nothing of the block is touched at boot. The first program that wants a
video opens the device: the block is switched on, its firmware (Samsung's,
in the private image only) started, and six frames of a test stream decoded
and compared with their checksums. Anything wrong and the device refuses for
the rest of the boot, and video stays in software as before. A mark on the
disk (`/usr/local/lib/.b2l-mfc-start`) keeps a block that would bring the
phone down from doing it at every boot.

Taken: 8-bit 4:2:0 H.264 and HEVC, one stream at a time. Everything else
goes on to iOS's software decoders.

`b2l_mfc=0`: no device. `b2l_mfc=2`: H.264 only. Log lines: `B2L MFC:`.

**Boot 140 (build 129).** Videos above 144p play: 1080p H.264 and others were
decoded by the block. One size was refused, 854x480 (YouTube's 480p): the
firmware gives the least size of a frame for rows of the picture's own
length, and checks it against the longer rows it is then told to use, 896
bytes here. No other common size has longer rows and no spare ones. The least
sizes now grow with the rows (`mfc_min_plane_of`), and the made-up firmware
of `tests/test_mfc_session.py` checks them the same way.

Sites also choose VP9 or AV1 when they are offered them, which this block's
port does not take.

## Round 148: pictures with a side that is no multiple of a block

Boots 153 and 154, thirty times each, from the wallpapers' program:
"Pixel buffer needs to be at least 240x320, but got 240x312", then "OOB
destination for 240x320 tile - offset 0x0 into 240x312 with 0/0 edge", and the
thumbnail stayed empty. HEVC is coded in whole blocks: 312 rows are decoded as
320. Who makes the buffer keeps room for the rest and says so in each plane's
description (`IOSurfacePlaneExtendedPixelsOnRight`, `OnBottom`, `OnLeft`,
`OnTop`); the decoder, another process, reads it back from the plane's record,
four u32 at +0x88 in that order. `B2LSurface.cpp` dropped the numbers.

Now they are passed on when the whole extended plane lies in its rows and in
the surface's memory, else the plane has none, as before: the numbers are the
maker's, and a process with more rights writes by them. The end of the pixels
that a cache clean covers grows with them. `tests/test_surface_layout.py`.

Found in Scion's kernel (24 December 2026, MIT-0), where every HEIC was black.
Of the three faults mended there this port had only this one: use counts are
kept since boot 101, attachments taken away again since round 122.
