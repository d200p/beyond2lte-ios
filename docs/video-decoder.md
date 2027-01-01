# Video: the Exynos 9820's codec block

Round 136 (decoding; it runs on the phone since boot 139), round 151
(encoding H.264, below) and round 177 (ten bits, 4K, HEVC encoding, at the
end; not on the phone yet). Before, H.264 and HEVC were decoded
by iOS's software decoders alone. The driver and the decoder library are Scion's for
the Galaxy S9 ([third-party](third-party.md)); on that phone H.264 has run
under iOS 27, HEVC has not.

| Piece | File |
| --- | --- |
| The block switched on, its address tables, its firmware started | `xnu-overlay/bsd/dev/b2l_mfc.c`, `mfc/b2l_sysmmu.h` |
| Decoding, `/dev/hakios-mfc`, the self-test | `xnu-overlay/bsd/dev/b2l_mfc_dec.c`, `mfc/hakios.mfc_*.h` |
| Frames in IOSurfaces | `xnu-overlay/iokit/Kernel/arm/B2LSurface.cpp` |
| The decoder VideoToolbox sees, in videocodecd | `userspace/mfc27/mfc27.c`, linked into `b2l-vtenc` |
| The firmware's place and the script that fills it | `mfc/b2l_mfc_slot.h`, `scripts/attach-mfc-firmware.py` |
| Films the block cannot read (round 162) | `userspace/b2l_h264.h`, `b2l_h264_two.h`, `b2l_h264_tables.h`, called by `mfc27.c` |
| Tests | `tests/test_mfc_session.py`, `test_mfc_driver.py`, `test_mfc_slot.py`, `test_h264.py` |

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

Taken: 8-bit 4:2:0 H.264, HEVC of eight and ten bits, up to 4K, one stream
at a time. Everything else goes on to iOS's software decoders.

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

## Round 162: H.264 with more than eight bits, or 4:2:2

The block reads H.264 with eight bits and 4:2:0 only, and iOS's decoder in
software no more than that. Films with ten bits or 4:2:2 (Tips has one) were
empty squares. `userspace/b2l_h264.h` reads them on the processors: High,
High 10 and High 4:2:2 as such films are made: whole frames, CABAC, both
transforms, I, P and B slices with their weights. What it does not take
(fields, CAVLC, scaling matrices) is told before the first picture and goes to
iOS's decoder as before. A second thread
(`b2l_h264_two.h`) smooths the edges and writes the picture out in the eight
bits and 4:2:0 that the rest of the chain takes. `mfc27.c` uses it for an
`avc1` stream of more than eight bits or other color than 4:2:0, and for
nothing else.

Judged by Chrome: the 300 pictures of Tips' film are the same bit for bit.
`tests/test_h264.py` writes its own streams of nine kinds, reads them with one
and with two threads, compares their sums with those Chrome gave, and reads
damaged ones. On a PC a picture of 2880 by 720 takes 2.9 ms; on the phone 13.4
on average (boot 177: 300 of 300, none dropped). Log lines: `an H.264 session of ... read here, on two
threads`, `the first 120 pictures read here: ...`.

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

## Round 151: the block encodes too

CarPlay's picture and the camera's films were encoded by the processor: iOS's
software encoder, two and a half to three cores for 1920x640, and 14 pictures
a second of a film's 30.

| Piece | File |
| --- | --- |
| One encoding session with the firmware, as plain C | `xnu-overlay/bsd/dev/mfc/b2l_mfc_enc.h` |
| `/dev/b2l-mfc-enc0` and `1`, the self-test | `xnu-overlay/bsd/dev/b2l_mfc_enc.c`, `mfc/b2l_mfc_enc_dev.h` |
| Pictures from VideoToolbox to the device and back | `userspace/b2l-vtenc-hw.c`, `b2l_vtenc_hw.h` |
| The object in front of iOS's encoder | `userspace/b2l-vtenc-car.c` |
| Tests | `tests/test_mfc_driver.py` (`tests/mfc/encoder_*.h`), `test_vtenc_hw.py`, `test_vtenc_car.py` |

Nobody's port for iOS encodes with this block (December 2026: Scion's has a
software HEVC encoder). The registers, the order of the commands and the sizes
of the buffers are facts from Samsung's kernel for the phone (GPL, nothing
copied), the first values of the settings from its own device tree.

**H.264** (HEVC since round 177, below), for three clients: airplayd ('ftvc', CarPlay's picture),
cameracaptured ('avc1', films) and videocodecd ('avc1', apps). In each the same
object stands in front of iOS's encoder with a higher rating. At the first
picture it reads what the client set from that encoder (rate, limits, profile,
colours, how often a key picture), opens the device, and gives each picture
back in the call it came in. iOS's encoder is made and started all the same:
at the first refusal it takes the pictures over, with a key one first.

**The block proves itself first.** Before the first session of a boot it
encodes eight small pictures drawn by the driver, its own decoder decodes them,
and each has to be the one that was drawn within 30 dB, with the two key
pictures where they were asked for. Else the device refuses until the next
boot and everything is as before. `/usr/local/lib/.b2l-mfc-enc` marks the try.

**Its memory.** Two places of 64 MB in the block's address space, one for each
session, with memory in them only while the session lives. A picture is read
where it is when its rows suit the block; it reads whole blocks of 16 rows, so
a 1080-row surface with nothing after its rows is copied first, its last row
going on. The page after a picture is there while it is read: a read ahead
finds something.

Key pictures are the client's business: the firmware's own interval is as long
as it goes (2^30 pictures). One slice a picture, no B pictures, CABAC and 8x8
transforms in high profile, the rate kept by the time that really passes.

`b2l_mfc_enc=0`: no encoder. Log lines: `B2L MFC: encoder`; in the programs
`b2l-vtenc: in airplayd: the car's picture, 1920 x 640, goes to the phone's
video block: ...` or `stays with iOS's encoder: <why>`.

Left: photographs (HEIC), which stay with iOS's software encoder.

### Round 171: power only while it is used

The boot chain leaves the block's domain on, and once opened it stayed on until the next start; it was on for whoever never played a film
too. Twenty to forty seconds after the last client, its processor is stopped, its SysMMUs shut, what the domain forgets is kept (the list
is the stock kernel's), the monitor is told and the power goes. The next client starts the firmware again; the tests of the first start are
not repeated. The first time in a boot is tried under a mark of its own (`/usr/local/lib/.b2l-video-off`), the first return under
the block's old one. `b2l_mfc_rest=0`: as before. To read: `B2L BLOCKS: mfc, the video's, has no power until somebody wants it`,
`B2L MFC: power: it runs again after a rest without power, in N us`.

## Round 177: ten bits, 4K, and films recorded in HEVC

### Decoding

- **HEVC of ten bits (Main 10).** The block writes P010, which is CoreVideo's 'x420' ('xf20' for the full range): ten bits at the top of
  sixteen, rows of twice the length. The first film of ten bits in a boot has a test of its own (a stream of six pictures, each compared bit
  for bit); if it is wrong, ten bits stay in software and eight bits are not touched. `b2l_mfc_10bit=0`.
- **Colors and light.** VideoToolbox puts the format's own colors, HDR10 values and light on every picture by itself. What only the stream says
  (three messages before a picture) is read in `userspace/b2l_video_facts.h` and put where the format says nothing.
- **Who maps HDR to this display:** QuartzCore's own shaders, in backboardd, on the GPU. Our Metal layer gives them 'x420' through a copy of
  eight bits a channel (`scripts/mesa/b2l-target/b2l_ycc.h`), so the last two bits are lost there: slow gradients can show steps. The device tree
  announces an sRGB display, so AVPlayer takes the SDR version of a film on the network where there is one.
- **4K.** The limit was 128 MB of frames; it is 448 MB (256 with 6 GB of memory), as pages anywhere, only while such a film plays: 4K of
  eight bits takes about 12 MB a frame, of ten 24. `b2l_mfc_4k=0`: the old limit.
- **The clock follows the film** (`mfc/b2l_mfc_rate.h`): 267 MHz up to 1080p60 and for 4K24, 400 for 4K30, 666 for 4K60, asked of the
  firmware with its voltage and given back at the end; from 400 on the memory's clock does not rest. `b2l_mfc_khz=N` holds it still.
- **Shown frames kept:** as many as fit in 64 MB, from 6 to 20 (4 or 5 of 4K). With six, the pool of a small film gave a frame out again before
  the player had shown it (found by Scion, scion-kernel's PR 1128). `b2l_mfc_recent=N`.

### Encoding in HEVC

The Camera app records in 'hvc1', so its films went to iOS's software encoder whatever the block could do. The block encodes HEVC Main of eight
bits through the same device; the object of round 151 stands in front of the software HEVC encoder in cameracaptured and in videocodecd (the
apps' exports). What stays with the software: stills, a photograph's tiles, a quality asked for without a rate, two passes, a third
film at a time, and whatever the block refuses.

HEVC has its own test (eight pictures encoded, decoded by the block and compared) and its own mark, `/usr/local/lib/.b2l-mfc-enc-hevc`, before
its first film. A wrong one leaves H.264 as it is. While a car's picture is encoded it is not tested: that film is the software's.
`b2l_mfc_enc_hevc=0`: no HEVC, and nothing in front of iOS's encoder.

**CarPlay's encoder is the same.** Three tests hold, as one number each taken from round 176's files, every register its session writes in
its order (`test_mfc_enc_same.py`), every byte given to the device and to the client (`test_vtenc_hw.py`), and every call, log line and object
of its front (`test_vtenc_car.py`). It asks for no clock of its own.

**Ten bits (round 179).** Films in HDR are HEVC Main 10: pictures 'x420' or 'xf20', taken as they are (P010), up to 2048x1152; the film's colours go into the
header. A test and a mark of their own (`/usr/local/lib/.b2l-mfc-enc-ten`), so a wrong one leaves eight bits as they are. `b2l_mfc_enc_ten=0`: ten bits stay with
iOS's software encoder, and the Camera app offers no HDR. The clock follows a film that is encoded too, which costs the block about twice a decoded one:
267 MHz up to 1080p60, 534 for 4K30. Not seen on a phone.

### "Is it decoded by hardware?"

`VTIsHardwareDecodeSupported()` looks among the decoders of the process that asks; ours were known in videocodecd alone. Now apps and
mediaplaybackd are told yes for H.264 and HEVC (`userspace/b2l_video_answer.h`), so that HEVC versions of a film on the network are not put
behind. VP9 and AV1 stay no. `b2l_video_answer=0`.

### To read

    B2L MFC: self-test: HEVC 10-bit is right, ...
    B2L MFC: device: a session: HEVC 3840x2160, profile 2, level 153, N slots, rows of ..., N shown ones kept
    B2L MFC: the block's clock: 666 MHz
    B2L MFC: device: the session ends: ... (pictures, time for each, pictures a second)
    B2L MFC: encoder: HEVC: RIGHT: films go to the block
    B2L MFC: encoder: HEVC of ten bits: RIGHT: films go to the block
    B2L MFC: encoder 0: cameracaptured: HEVC, 1920x1080 in rows of ..., N kbit/s (an average), 30 a second, ...
    b2l-vtenc: in cameracaptured: a film (HEVC), 1920 x 1080, goes to the phone's video block: ...   (or: stays with iOS's encoder: <why>)
    B2LMFC[N]: in mediaplaybackd: H.264 and HEVC said to be decoded by hardware, in videocodecd: 2 of 2

### Not done: VP9

The block decodes it, but it is not a small step: its frames refer to eight others by a list of its own, a packet can hold several pictures and one
that is only shown again, sizes change inside a stream, and VideoToolbox lets a program have 'vp09' only when the program asks for it by name.
Sites offered "no" send H.264 or HEVC, which the block takes.

Tests: `test_mfc_driver.py` (`tests/mfc/large_scenes.h`, `encoder_scenes.h`), `test_mfc_session.py`, `test_mfc_rate.py`, `test_mfc_enc_same.py`,
`test_video_facts.py`, `test_vtenc_hw.py`, `test_vtenc_car.py`, `test_video_answer.py`.
