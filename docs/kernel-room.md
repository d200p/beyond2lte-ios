# The kernel's room for pictures

Boot 175 (build 153, 26 December 2026): some thirty applications opened one after the other over the cable. After 21 minutes the
camera's preview was black in Camera, Measure and Magnifier, Maps showed an empty map, and the cards of the application switcher
were white or black. It stayed so until the phone was started again.

## What was full

Every picture iOS draws (an IOSurface), and every ring of the camera, is memory of the kernel's that a program is then shown
(`B2LSurface.cpp`). XNU keeps such memory in a room of its own for data that is shared. On this phone each of its rooms is
1913 MB. The driver allows 1536 MB of pictures, and there were 867 when the first was refused: `B2L SURF ... refused`, 436 lines
from SpringBoard, 113 from Maps, 40 from Measure, and `B2L CAMERA: no memory for 4 frames of 5956 KB`. Earlier boots never went
past 513 MB, so nobody had seen it.

XNU surrounds what the kernel allocates with guards (`osfmk/vm/vm_map_store.c`): an allocation gets a slot whose size is a power
of two, and a quarter of the slots of each group stay empty, so that running past the end of one is a fault and not another's
memory. A picture of the whole display is 12 MB and gets 16; one slot of four is lost; 12 of every 22 MB are used.

## Patch 0107

Apple gives large data none of this on small kernels, above 128 MB (`VMGO_MAX_KDATA_SIZE`). Here the limit is 1 MB. What is
left without guards is data only: pictures, buffers of devices. Whatever holds a pointer keeps them at any size, and so does data
up to 1 MB.

| | before | now |
|---|---|---|
| pictures of the whole display that fit | 87 (1031 MB) | 161 (1909 MB) |
| pictures of all sizes, coming and going: the first refusal | at 788 MB in the worst case; the phone 805 to 897 | none up to 1400 MB |

The table is a model of the kernel's rule (`tests/test_kernel_room.py`), which reads its limit from the patch. **Not seen on the
phone yet:** the next boot has to go past 1024 MB of pictures without a `refused`, and Measure and Magnifier have to show what is
in front of the camera.

## The camera, which stayed dark

`b2l_camera.c` counted a start without memory as a failure of the camera's, and three failures as a camera not to be tried again in this
boot. Measure asked three times in a second; from there on Camera and Magnifier were dark too, although there was room again. The memory is
now taken before a start is counted, or marked on the disk; without it the reader is told to come back, for as long as it wants
(`tests/camera/phone_test.c`, `no-memory`).

Not touched: why iOS holds so many. backboardd kept 41 pictures of the whole display, 486 MB, with none in use, and 212 MB of all
were marked as "may be thrown away". Throwing those away when the room gets short is the next thing to do here.
