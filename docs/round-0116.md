# Round 116: the GPU's addresses (boot 115)

Boot 115 ran build 109 (round 115). Wi-Fi held, and the user watched a video
in Safari. After Safari was closed the animations went wrong: opening an app
zoomed the whole home screen out before the app came, and the app switcher
showed the app in tiles until the animation ended.

## What the log says

- **The GPU's address range for Mesa's objects ran out.**
  - More than 8800 creates were refused with "no free GPU address range",
    the first a texture of 7104 KB.
  - backboardd (pid 62, which draws the screen) held 813-860 MB in about 2300
    objects; all together 900-946 MB of the 1024 MB limit, plus 223 MB of
    imported surfaces, in the 1.5 GiB window `0xa0000000-0x100000000`.
  - The textures refused were the animations' own, at screen size
    (1179x2556, 1216x2560, 1152x2496, 1179x1536). Drawn without them, and
    16 jobs stopped on a GPU page fault: what the user saw.
- **It grew with each app opened**: about 150 MB, then 300, 500 after Maps,
  760, and 900 after Safari and the keyboard.
- **Where it went**, in backboardd's Metal objects: about 1500 textures (391-430
  MB) and 350 buffers (200-213 MB).
  - QuartzCore's `MetalContext::copy_image_to_texture` gives every image as a
    `newBufferWithBytesNoCopy` buffer with a linear texture on it, and keeps
    both while the image lives.
  - On an iPhone that costs nothing. Here each image had a GPU copy that
    nothing on the GPU read, then the texture, then a malloc'd copy of the
    pixels.
  - Whether there is also a leak, or only growth with the apps that stay
    open, the log cannot say: no census of what was alive.
- Mesa 25.0.7's `panfrost_bo_create` already empties its cache and tries
  again when an allocation fails; the cache was not the cause.

## The fix

| What | Where |
|---|---|
| A second window of GPU addresses, `0x200000000-0x280000000` (after the surfaces' slots), for data objects and imports when the first has no room. Code and heap objects stay in the first window. | `B2LMali.cpp`: `boReserve`, `boReserveIn`, `b2l_bo_page_va`, `b2l_bo_va_page` |
| Page tables: 3072 (12 MiB), else 2048, else the 1024 of before, as contiguous memory allows. | `B2LMali.cpp`: `runtimeBegin` |
| Limit on resident objects: 1536 MiB instead of 1024. | `B2L_RT_BO_LIMIT` |
| A refused import is logged; refusals say the tables used and the objects in the second window. | `boImport`, `boRefused` |
| NoCopy buffers: no GPU copy until the GPU uses the buffer as one (vertices, constants, storage, indices, a copy, a fill). Their linear textures read the caller's memory. About 200 MB less. | `b2l_mtl.c`: `buffer_new_shared`, `buffer_ready` (API version 6); `b2l-metal.c`: `device_new_buffer_nocopy` |
| A refused texture or buffer: the GPU's work is finished and the create tried once more. | `texture_new_bind`, `buffer_gpu_locked` |
| A census of what is alive: textures grouped by size, format, levels and kind, buffers by kind and size, with count, MB and age. At the first refusal and every 500th, and at 512 MB alive and every 256 MB after. | `census_say` |
| Mesa's workflow can run on the Intel Mac (`runner`); a push uses it. | `.github/workflows/mesa-panfrost.yml` |

The MMU already takes 48-bit addresses (`B2L_MALI_AS_TRANSCFG`) and the
surfaces already live above 4 GiB. Objects above 8 GiB are new on the phone:
the log says when the first one is placed there ("the first window is full").
A fault after that line points here.

`tests/test_mali_bo_range.py` compiles the allocator as it is in `B2LMali.cpp`.
A churn like boot 115's, up to 1536 MiB: 9218 refusals with the first window
alone, none with both. Both windows mapped whole take 1798 of 3072 tables.

## Wi-Fi

- host_cap was the cause of boot 114's stopped sending. At 360 s: 33671
  frames received, 9830 sent, none in flight, none given up on.
- The first link ended after 46 s with reason 15. The firmware had moved by
  itself to another access point of the same network (event 9); the new one's
  message 1 came from another address and was not taken. iOS joined again at
  once and held.
- Round 116 sets `roam_off` 1 at each join: the firmware no longer moves on
  its own, and a lost link is joined again by iOS.

## USB console

The phone's side came up whole (PHY, controller, pull-up), then nothing
from the PC: line J, no reset, no request, five restarts. The USB-C switch in
the MAX77705 is most likely not set to the processor's USB at boot. In
ios-b1lte the PC saw the phone only after the cable was plugged in again, and
the pull-up stays on after the restarts, so unplugging and plugging the cable
again once iOS runs is the next test. Nothing is written to the MAX77705.

## Milestone

M4 (Metal for backboardd). Wi-Fi mode 26.
