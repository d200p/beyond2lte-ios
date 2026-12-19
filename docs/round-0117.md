# Round 117: the surfaces' memory (boot 116)

Boot 116 ran build 110 (round 116). The log came over the USB console, with
no trip to TWRP.

## What the log says

- **Round 116 held:** 3072 page tables, no GPU object refused (peak 624 MB of
  1536), Core Animation's NoCopy buffers without GPU copies, `roam_off` taken.
- **The surfaces' limit was reached.** A YouTube video in Safari: from then
  on `B2L_SURFACE_WIRED_MAX` (512 MB) refused new IOSurfaces with
  `kIOReturnNoMemory`.
  - WebKit's GPU process could not make its 1179x1536 surfaces: the glitches
    in Safari.
  - The user pressed power and volume up together, iOS's screenshot gesture.
    SpringBoard's 1179x2556 screenshot surface was refused, and SpringBoard
    died in its screenshot path (a null pointer, `-[SSMainScreenSnapshotter
    takeScreenshot]` and below): the spinner, then the lock screen.
  - Who held the 512 MB the log cannot say: the kernel kept no count.
- **Wi-Fi:** about 766 MB came in within two minutes without an error, but
  29,907 of the phone's frames (TCP acknowledgements mostly) were dropped
  because en0's queue of 64 was full.
- **USB console:** works. Windows shows "Dispositivo seriale USB (COM10)",
  high speed. The PC saw it at 127 s, after the five restarts had given up
  at about 58 s: most likely when the cable was plugged in again.

## The fix

| What | Where |
|---|---|
| Surfaces may hold 1024 MB instead of 512. | `B2L_SURFACE_WIRED_MAX` |
| A census of the surfaces: those some process holds, by creator, size and format, with how many are in use, imported by the GPU and the oldest's age; and the memory of surfaces no process holds any more (kept by GPU imports or the kernel: a leak shows there). At the first refusal and every 100th, and at 384 MB and every 128 MB after. | `B2LSurface.cpp`: `b2l_surface_census`; `B2LSurface.h`: `creator`, `born` |
| en0's output queue: 256 frames instead of 64. | `bsd/net/b2l_net.c` |

Mesa is not changed: the kernel build takes round 116's library.

In the log: `B2L SURF CENSUS`.

## Milestone

M4 (Metal for backboardd). Wi-Fi mode 26.
