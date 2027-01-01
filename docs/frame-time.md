# The time of a picture (round 144)

The aim is a steady 60 pictures a second. Boot 150 (build 137) gave 50.9 on
average while something moved, 89 % of them on time. Still screens and plain
scrolling are at 59.8 to 60; what falls short are the heavy pictures (Home's
edit mode, the widgets page, an app that opens): 15 to 64 render passes, each a
tiler chain and a fragment chain, all of it one after the other on one thread.

Nothing here has run on the phone yet. What each part should show in the next
log is said with it.

## The next chain starts in the interrupt

`b2l_mali_chain.h`, `b2l_mali_runner.h`, `tests/test_mali_chain.py`.

A chain's end reached the queue's thread 50 to 64 us after the interrupt
(boot 150, `B2L GPU IRQ`), and only then was the next one started: with 500
chains in 54 to 58 ms while an app opens, near half of the GPU's time went in
waking up. The thread now hands the chains that already wait, seven at most, to
the interrupt's handler, which starts the next one as soon as one ends clean.
The thread's own work for the chain that ended goes on meanwhile.

- One chain at a time and in order, as before. Panfrost's chains share a tiler
  heap, so a tiler chain beside the fragment chain of another pass is not tried
  (round 170, below: with a heap in parts it is).
- A failed chain, a page fault or a timeout starts nothing: the chains not begun
  are taken back and the thread does what it always did.
- Whoever wants the GPU's lock (a buffer made or freed, a clock, the present)
  takes them back too and waits for the running chain only, as before.
- Not while iOS starts: from the 10 000th chain on (some 1400 pictures), and
  behind the mark of a try (`bsd/dev/b2l_try.c`,
  `/usr/local/lib/.b2l-gpu-chain`): a kernel that began twice and never came to
  5000 chains leaves it alone. `b2l_gpu_chain=0` turns it off.

On the made-up GPU of the test, sixty chains of 58 us take 3.6 ms and took 7.8.
On the phone: `B2L GPU CHAINS` every 500 chains, with how many were started by
the interrupt and how long the GPU stood still with a chain waiting. The same
line is there before the trial begins, so one boot has both figures. `last 500
ran` no longer has the thread's wake-up in it once chains are handed over, and
is not to be compared with older logs.

## A target taken up again

`scripts/mesa/b2l-target/b2l_mtl.c` (`pass_keeps`, `pass_surface`),
`tests/test_pass_again.py`.

Core Animation draws into the panel's texture, leaves it for a layer of its own
(a group with an opacity, a mask, a shadow) and comes back to it with a load.
Boot 150's tables of passes are full of these: of 129 passes in six command
buffers thirty were of the whole panel, nearly all of them loads, about 1 ms of
GPU each. Every one was a new pass for the GPU too, with two more chains, and
all that was drawn so far read back into the tiles and written out again.

Panfrost goes on with a batch that is still open when the same framebuffer is
set again; OpenGL programs that go back and forth between targets live on it.
It knows a framebuffer by its surfaces, and the Metal layer made new ones for
each pass. Now a pass that loads all it draws on gets the ones of the last pass
on those targets, in the same command buffer.

- Whether the batch is still open is Panfrost's to say: who reads what it draws
  or writes what it reads submits it first, and the pass is a new one as before.
- A pass that clears is always a new one: after draws, a clear is a draw.
- Panfrost knows textures by their resources, so a command buffer that has an
  IOSurface as two of them, or a pipeline that finds textures in an argument
  buffer, is left as it was.
- So is a command buffer with a pass that reads the texture it draws into. By
  itself such a pass finds there what the passes before it drew, because
  Panfrost submits theirs first. As a part of their batch it would find what was
  there before them: Panfrost does not submit a batch for its own reads. Metal
  leaves the result undefined; here it stays what it was.
- The first 1200 command buffers of a process are as before: nothing new runs
  while iOS starts (boot 150 had a finger on the screen before the 600th of
  backboardd), and the first two of the lines below have the figures without
  this.
- `b2l_gpu_again=0` turns it off.

How many passes this takes away on the phone is not known: a pool texture that
is used for one layer after another ends the batch that read it. The line `mtl
M4: ... N passes, N of them a target taken up again; N job chains`, every 600
command buffers, says it: with every pass by itself the chains are about
twice the passes.

It was hardly ever taken where it was for, the Control Center, and two of the
rules above are narrower now: round 179, at the end.

## The picture goes onto the panel after SwapEnd has returned

`b2l_behind.h`, `B2LFramebuffer.cpp` (`behindRun`, `waitSwap`),
`tests/test_behind.py`.

backboardd encodes a picture, waits for the GPU and calls SwapEnd, which had the
GPU scale it onto the panel's buffer before it returned: 1.6 ms of every picture
(boot 150: `copies=22551`, `B2L FB: GPU present`) in which the next one could
not be begun. In a heavy picture encoding, GPU and present came to 16.8 ms, and
a refresh is 16.7. A thread draws it now; the next picture's encoding goes on
beside it.

- One picture at a time, in order: the next SwapEnd waits for it, as does the
  display when it is switched off.
- Core Animation has three pages and, before it draws into one, asks with
  SwapWait for the swap of the page after it (read from QuartzCore of 24B156,
  `can_update_`). That was answered when nothing was being drawn, which would
  have waited for the picture in hand and given the time back. The call names
  the swap: one older than the one in hand is done and is answered at once, the
  one in hand is waited for. Nothing is said to be shown earlier than before.
- Only pictures the GPU draws whole. When it fails the thread lets the processor
  draw that one, and SwapEnd draws by itself until the GPU has worked again.
- After the 3000th picture, behind the mark of a try
  (`/usr/local/lib/.b2l-behind`); `b2l_fb_behind=0` turns it off.

Round 0109 had a thread here and the screen stayed dark; the comment that blamed
it was wrong: the kernel stalled on unaligned writes of the dirty copy into the
panel's memory (docs/build-0113.md). Nothing of that copy runs in this path.

On the phone: `B2L FB BEHIND` every 1000 pictures: how long the drawing took and
how often, and for how long, iOS had to wait for one. If the waits are near 1000
and the time near the drawing's own, the change gives nothing.

## What a late picture was late for

`b2l_pace.h`, `B2LFramebuffer.cpp` (`b2l_fb_pace_*`), `tests/test_pace.py`.

`B2L FRAMES: while something moved` counts every gap under 250 ms as movement.
A clock's hand that moves twenty times a second, a finger that rests a moment or
an app that is slow to say what comes next lower the figure, and no work on the
drawing can mend them. That line stays as it was, to be compared with older
logs. Two more follow it:

- `of the late ones N were begun late (ms), N waited for the GPU (ms) and N for
  the processor (ms); without those begun late N pictures a second`. The time
  from where backboardd begins a picture to its SwapEnd is the drawing; when it
  fits in a refresh the picture counts as begun late.
- `a picture took N us from asking for its page to SwapEnd, the GPU at work for N
  of them, N chains; the worst of the late: ...`: the figure that the sections
  above should bring down.

A picture begins when backboardd asks for its page (SwapWait), before it encodes
anything. Counted from the first job chain, as this was at first, a picture that
takes 3 ms to encode and 15 to draw is late every time and was "begun late"
every time; and with the passes taken up again the first chain comes later, so
the figure would have risen by that alone. When no page was asked for in the
refresh before the first chain, the chain is still the beginning.

The figure without those begun late is an upper bound, not the one to hold
against 60. What backboardd does before it asks (taking in the apps' changes,
the layers' animation) the kernel does not see, nor whether a picture that fits
in a refresh was begun a moment after the panel's tick because of the one before
it. The first line, `while something moved`, has all of that in it and is the
one to hold against 60; these two say where to look.

## The next picture is encoded while the GPU draws this one

`b2l_ahead.h`, `B2LMali.cpp`, `B2LFramebuffer.cpp`, `scripts/mesa/b2l-drm`,
`b2l_mtl.c` (`cmdbuf_submit`, `work_wait`), `userspace/b2l-metal.c`
(`cmdbuf_leave`); `tests/test_ahead.py`, `test_behind.py`, `test_metal_left.py`,
`test_metal_wait.py`, `test_mali_chain.py`, `test_pace.py`,
`test_drm_mapping.py`.

Boot 155, while something moved: 51.2 pictures a second; of 266 late ones 222
waited for the GPU. A picture took 13.4 ms, 9.5 of them on the GPU at its highest
clock. `-[MTLCommandBuffer commit]` came back with the GPU's work done, so the
processor and the GPU took turns: a picture had to fit into one refresh with both
of them. On an iPhone it does not. Core Animation calls `commit` and SwapEnd
without waiting (QuartzCore of 24B156: only `finish()` waits for the end), the
display waits for the drawing, and the next picture is encoded meanwhile.

Now, in the process that shows the pictures:

1. `commit` queues its chains and comes back. The number of the last one is what
   the rest waits for, on a thread of its own (`b2l-mtl-left`): the status, the
   events, the completed handlers, always in the order of the commits. No
   Gallium fence: to make one, Panfrost waits for the chains. A command buffer
   whose result the processor must look at (it writes a buffer, or a texture on
   one; it is timed; it had an error) is waited for as before.
2. SwapEnd asks for the process's last chain. The thread that puts pictures onto
   the panel (above) waits for it first, then draws the picture there. One
   picture at a time, as before: SwapEnd of the next one waits for this.
3. The picture's way onto the panel is no chain of the queue, and by then the next
   picture's chains are in it. They wait until it is there, 30 ms at the most.
4. An object closed while chains are queued goes when the last chain queued
   before that is done, not when none is queued: that moment no longer comes.

A shared buffer's copy is brought in step without waiting, although the GPU may
be reading it: what differs is what the program has written since, and Metal does
not let it write what the GPU still needs.

Only backboardd gets this, by the kernel's answer to each wait
(`B2L_MALI_AHEAD`); the applications' own command buffers go on as they did. It
begins after the 3000 pictures of the thread above have gone well, behind a mark
of its own (`/usr/local/lib/.b2l-gpu-ahead`): two starts that never got through
leave it off until another build. When backboardd ends during the try the kernel
stops it at once. `b2l_gpu_ahead=0` leaves it off.

In `tests/test_ahead.py`, the kernel's queue on a made-up clock, pictures of 4 ms
before their first chain and 13 ms of GPU come 30 times a second in turns and 60
ahead. The phone is not that model: a picture of more than a refresh of GPU is
late as before, and a finger's answer comes no sooner.

On the phone: `B2L FB AHEAD` every 1000 pictures (how much longer the GPU needed
after SwapEnd), `mtl M4: ... left to the GPU` every 600 command buffers with the
reasons of those waited for, and `B2L FRAMES: while something moved` to hold
against 51.2.

## The GPU's interrupt was turned off half way (boot 156)

`b2l_mali_runner.h` (`b2l_chain_look`, `b2l_irq_again`), `b2l_gic_spi.h`
(`b2l_spi_again`); `tests/test_mali_chain.py`, `test_mali_irq.py`,
`test_gic_spi.py`.

| Boot 156, while something moved | up to chain 86 000 | after, to 352 000 |
| --- | --- | --- |
| chains started by the interrupt of the one before | 81 % | 0 |
| the end of a chain is found | 20 us after the interrupt | after a sleep of 100 us on average |
| pictures a second | 58.1 | 51.3; 31.7 in the worst half minute, of 76 chains a picture |

(What was on the screen was not the same before and after.)

The end of a chain leaves its bit in the raw status until the next one starts.
When the queue's thread saw the last end before the interrupt did, it left the
masks for its next step. In between, the handler took the word that says who
waits, found nothing running and touched nothing, since the GPU may be off then;
the level was still up and came again at once. If the thread sat on the boot
processor, which takes these interrupts, it could not go on to take the masks
down. After a thousand unasked interrupts the line was turned off at the GIC.
The driver tried again eight times, the GIC's side never, and the ends of all
later chains were looked for.

- The masks now go in the same step that sees the last end, under the lock, and
  before the word that says who waits. The test holds the line to being down
  whenever the handler returns; the old code fails it.
- A chain that the thread's look starts has its interrupt from that step. It is
  often on the other slot, and until now its end was seen when the thread next
  went to sleep.
- When the interrupt is tried again, a line turned off is turned on again. The
  log says `the jobs' line was turned off and is on again`.

On the phone: `B2L GPU CHAINS` should stay near 80 % for the whole boot, and
`NOT in use now` never show.

## Codes looked for in the viewfinder (boot 156)

`userspace/camera27/camera_transfer.c`, `w_codes`. With the camera open one
compute job of 35 to 41 ms ran 3 to 5 times a second, and everything on the
screen waited three refreshes for it: iOS cutting out the picture it looks for
QR codes and text in. The processor cuts it now.

## Core Animation's triple buffering: not for this kernel (24 December 2026)

UniXNU's NativeMetal turns on `CA_FORCE_TRIPLE_BUFFERED_LATENCY` for
compositors, and iOS turns the same on by itself on newer displays (24B156,
`can_update_` and `finish_update` of IOMFBDisplay). Read there: it adds one
refresh to the time at which iOS asks for a picture to be shown and to the
deadline of its threads, so that a picture may take two refreshes. The pages
are three with or without it, and how many are free is counted the same way.
This kernel does not look at the time asked for: a picture goes to the panel
when it is ready. Nothing to gain until it does.

## Round 151: the first minute, and what a picture still cost

Boots 157 to 161 on the phone; what is new here has only run on the computer.

| Seen | Now |
| --- | --- |
| The first minutes went at 33 to 42 pictures a second, the rest at 57 to 60: the three ways of drawing faster begin late, each behind its mark | a build that got through all three trials starts with them on, from its second start (`b2l_early.h`; `b2l_early=0`: late as before; `tests/test_behind.py`, `test_mali_chain.py`) |
| Every label on a buffer's memory was compared byte by byte before each command buffer: 0.4 ms a picture, up to 2.2 | a number of 128 bits stands for the pixels seen last (`scripts/mesa/b2l-target/b2l_same.h`; `tests/test_linear_fill.py`) |
| The viewfinder's picture turned and scaled one pixel at a time: 17 to 27 ms on four processors, thirty times a second | the same bytes in about a seventh of it (`userspace/camera27/m2m_quick.h`; `tests/test_camera_transfer.py`) |
| Two lines in five of the kernel's log were the graphics library's, one call into the kernel each | what went well is said only with `b2l_mtl_trace=1` |

A late picture is not always one that is seen late: with three pages the one before may still be queued. `B2L FRAMES: on the
panel` now says what the panel itself showed while something moved: new pictures, refreshes that showed one again, and what that
makes a second. The old line stays, to hold against the boots before.

## Round 159: the display's chains go before the others' that wait

`b2l_first.h`, `B2LMali.cpp` (`jobQueue`, `firstPlace`, `presentTakesBack`, `queueMain`, `chainStage`), `tests/test_first.py`. On the
computer only so far.

One queue, first come first served, whoever a chain was from; and the GPU leaves none half way. Measured in boot 175: a pass of the
animated wallpaper 9.6 ms, 17 at the most; a widget's up to 14; Weather's particles up to 10. Any of these that came a moment before
backboardd's picture made it a refresh late or two. On an iPhone the display's work has the highest priority.

- A chain of the process that shows the pictures is put into the ring before the others' that have not begun. What the interrupt's side
  had been handed already is taken back first (`b2l_mali_chain_withdraw`, which was there for whoever wants the GPU's lock).
- A process's own chains keep their order: a pass's fragment chain needs its tiler chain.
- One that has waited 33 ms is passed by no more, so a picture that asks for more than there is stops nobody.
- What a picture reads of another process was drawn before: a program's commit comes back with the GPU's work done, and only then does it
  hand its surface on. Only backboardd's does not wait, and that is the one that goes first.
- "Done up to n" is no longer the last chain that ran: it goes on when every chain up to n is over. backboardd asks for its own
  (`b2l_first_done`), whoever frees memory for everybody's.
- Found by the new test, older than this round: a chain handed to the interrupt before SwapEnd named the picture could start between the
  picture's last chain and its way onto the panel. Taken back too.

In the test, with the lock screen's wallpaper and a widget beside a picture of 30 chains: 25 of 290 pictures late in the order they came,
none of 301 with the display first; the others' passes took 45 ms at the worst instead of 38.

It begins with the chains the interrupt starts (`B2L GPU CHAINS`, behind their mark); `b2l_gpu_first=0` leaves it off. On the phone:
`B2L GPU QUEUE: ... N of the display's went before M of others`, and in `B2L FRAMES: a picture took ...` how much of the GPU's time was
`for others`.

A picture of 19 ms that came 215 ms after the last one counted as late for the processor, 5 to 14 times in every half minute of boot 175.
Nobody had asked for it until then: it counts as begun late now (`b2l_pace_cause`).

## Round 166: what a gesture costs, one at a time

Measured on boot 178 (build 156) over the cable, each gesture for half a minute, and then looked for on the computer.

| Gesture | Pictures a second | On the panel | What held it back |
| --- | --- | --- | --- |
| Home pages, pauses included | 54.3 | 54.5 | - |
| Opening and closing Settings | 59.6 | 59.3 | - |
| Scrolling in Settings | 56.4 | 56.8 | 86 of 1621 a refresh late, ALL begun late; the GPU needs 4.7 ms a picture |
| Control Center | 39.7 | - | 358 late for the GPU: 10 ms and 102 chains a picture, 316 at most |

### Scrolling: iOS did not know when the panel refreshes

An iPhone's display tells iOS after every picture when it came to the panel. Core Animation takes the refresh's time from that, keeps it in
a page every app sees, and sets its own timer and every app's display link to it. This kernel answered the question "what can be told of a
picture?" with an empty list. iOS then asks for nothing, and every timer runs at 60 Hz from wherever it was started: the app that scrolls
draws at one moment, the server that collects its picture looks at another, and the panel (59.90) drifts through both.

`b2l_told.h` has the format and the reasons, `B2LFramebuffer.cpp` (`told...`) the interrupt that says a refresh has begun. It is on only
while a picture is awaited. An interrupt that comes late does not make the beat jump. `tests/test_told.py` runs the driver's own functions
on a made-up controller: 123 000 pictures, every one that was on the panel told once, with its own number and its own refresh.

Found on the way: the ports for iOS's messages were one for all kinds, the last one given; there is one for each kind now.

- a try the first time a build does it (`/usr/local/lib/.b2l-fb-told`): a display server that ends before 1000 pictures is told nothing
  from then on, as until now; `b2l_fb_told=0` the same.
- on the phone: `B2L FB TOLD: ... pictures so far: N at the refresh iOS had asked for, N one after it, N later`.
- "a picture took ... from asking for its page" may read less than before: iOS asks the kernel to wait for a page only when it has not
  heard yet that the picture before is on the panel.

### Control Center: compression tried, measured, and taken out (round 169)

Panfrost compresses (AFBC) red-first eight bits a channel on a Mali-G76, and not blue-first, which is what Core Animation asks for. Build 157
kept such layers red first and compressed. Its bench drew the same picture into private textures of the size of the panel, on boot 179:

| How the texture lies in memory | One layer | Four layers |
| --- | --- | --- |
| tiles, not compressed (as before) | 1.6 ms | 3.6 ms |
| compressed | 3.8 ms | 9.7 ms |
| rows | 9.0 ms | 9.8 ms |

The interface said the same: the GPU needed 6.1 ms for a picture of a scrolling list where it had needed 4.7, and 5.4 to 7.3 for an
application that opens. So the layers are in tiles again and the code is gone. Two more parts of that round met nothing to do in
`backboardd`, not one texture and not one copy in half an hour, and went with it: compute's textures in tiles, and copies made by drawing.

What stays: a target iOS says it will not keep is not written to memory (`exec_discard()`, `tests/test_targets_dropped.py`,
`b2l_gpu_drop=0`); an application's depth is one, 11 574 of them in the first minutes.

The other question the bench had: can the GPU's caches be left alone between two jobs? 60 passes of 128 x 128, each reading the last, took 9.4 ms
where they take 15.0, and every pixel of the last picture was wrong. They cannot, and that experiment is gone from the kernel too.

### Boot 179 (build 157), the same gestures

| Gesture | Boot 178 | Boot 179 | The GPU, a picture |
| --- | --- | --- | --- |
| Home pages | 54.3 | 57.0 | 3.9 -> 2.2 ms |
| Opening and closing Settings | 59.6 | 53.7, 50.4 | 2.2 -> 5.4, 7.3 ms (compressed layers) |
| Scrolling in Settings | 56.4 | 54.3, 53.6 | 4.7 -> 6.5, 6.1 ms (compressed layers) |
| Control Center | 39.7 | 40.8 | 10.1 -> 9.7 ms |

`B2L FB TOLD`: of the first 100 pictures 93 came to the panel at the refresh iOS had asked for, 5 one later. Of the late pictures of the
scrolling list 37 to 41 were begun late, where 86 were.

### Boot 181 (build 158), the same gestures

| Gesture | Boot 178 | Boot 179 | Boot 181 | The GPU, a picture |
| --- | --- | --- | --- | --- |
| Home pages | 54.3 | 57.0 | 58.1 | 2.3 ms |
| Opening and closing Settings | 46.5 (see below) | 53.7, 50.4 | 51.8, 53.4 | 6.2, 5.4 ms |
| Scrolling in Settings | 56.4 | 54.3, 53.6 | 56.7 | 4.8 ms |
| Control Center | 39.7 | 40.8 | 42.1 | 8.9 ms |

The 59.6 written for boot 178 in the table above was not that gesture: Settings is not among the programs that worked in that half minute, and
the GPU needed 2.2 ms and six jobs a picture, as for a Home Screen. Another run of the same boot in which Settings did open says 46.5.

The Home pages gave 43.0 the first time on boot 181, with Maps, Safari and a page of video open behind: 443 pictures a refresh late, all of them
begun late by iOS. With those closed, 58.1. In the Control Center 300 late pictures of 339 waited for the GPU, 78 jobs each.

*Read again in round 177: those 43.0 are a film, not a fault.* In the same half minute the video block gave out 519 pictures and the page's sound ran for 19.45 s: the page's
video was playing, and nearly nothing but it changed on the display for half of the time. 443 pictures 33 ms apart are 14.8 s and 754 at 17 ms are 12.6: together the 28 s in
which something moved. With the apps closed the same gestures moved the display for 19 s. The GPU needed 3.2 ms a picture, three were later than two refreshes, and
none of it was other programs' work on the GPU (7 us a picture). Three of the four low half minutes of boot 182 (37.1, 41.7, 44.9) have a camera's viewfinder in them, 30 a second too; the fourth (41.2)
has Maps at work and says no more. What cannot be known from these logs: whether a gesture itself was slower while the video played, because a picture is counted and not
who asked for it. To measure the Home, stop the video first; to measure the video, look at `B2L MFC` and not at pictures a second.

`B2L FB TOLD` starts well and does not stay so: 93 of the first 100 pictures at the refresh iOS had asked for, 51 % of 14 400 (39 % one after it,
10 % later). Pictures drawn while nothing hurries are in that count; which of the two it is has not been looked at.

## Round 170: a pass's geometry beside the pixels of the pass before it

`b2l_mali_chain.h`, `b2l_mali_runner.h`, `B2LMali.cpp` (`besideTrial`), `scripts/mesa/b2l-drm/patch_pan_beside.py`, `b2l_drm.c`
(`b2l_drm_heap_part`); `tests/test_mali_chain.py`, `tests/test_pan_beside.py`.

The Control Center is the worst of the four gestures: 42.1 pictures a second, 300 of 339 late ones for the GPU, 8.9 ms and 78 chains a picture. The
clocks are at their highest and the GPU stands still a microsecond a chain, so what is left is the chains themselves. The kernel said
until round 164 how their time divides (`B2L GPU PASSES`, 500 at a time); the lines of boots 157 to 164 in which the interface was drawn:

| | share of the GPU's time | each |
| --- | --- | --- |
| geometry (vertex and tiler jobs) | 21 to 28 % | 48 to 56 us |
| pixels of a target under half a megapixel | the rest, | 55 to 86 us |
| pixels of the whole panel | with these | 0.7 to 0.9 ms |

A pass is one of each, and the GPU has a slot for each: it does both at once, and ARM's own driver has it do so. Here one chain ran at a
time, because Panfrost has one tiler heap for all of a process's passes: the geometry fills it from its start, the pixels read it.

- `backboardd`'s passes take four parts of the heap in turn, 8 MiB each of the 32 there is memory for. Every other program keeps the whole.
- Each chain says what it reads and writes: geometry with a texture or an image in a vertex shader, or with a compute job in the batch, waits as
  before; so does any behind pixels that write buffers.
- The kernel starts the next chain in order beside the running one when it is such geometry, behind such pixels, in another part of the heap. Two at
  most, and to everybody else chains end in order: the second counts as ended when the first has. The queue, the display's precedence and the
  picture's way onto the panel are as they were.
- The time they share is counted once, so the GPU's figures in `B2L FRAMES` stay comparable: they should fall.
- A chain that goes wrong with another beside it is the last to have one until the next start. A fault of the address space does not say whose it
  is: the one that is not at fault is let end first.
- It begins when the interrupt's chains have gone well, behind the mark of a try (`/usr/local/lib/.b2l-gpu-beside`); `b2l_gpu_beside=0` leaves it off.

On the made-up GPU of the test thirty passes of 50 us and 60 us take 2.0 ms where they took 3.5. On the phone the pixels will go a little slower
with geometry beside them; the most there is to gain is that quarter: 8.9 to some 7 ms in the Control Center, 4.8 to 3.7 in a list. To see:
`B2L GPU BESIDE: of 5000 chains ...`, and the four gestures.

### On the phone (build 159, boot 183)

The trial ended well after 5182 pairs, and in the first quarter of an hour, a million chains, no chain went wrong; the pictures of the screen show nothing
missing. Of 5000 chains 2150 to 2340 are geometry beside pixels, 65 to 104 ms of the GPU's time saved; a chain of the Control Center costs 95 us where it cost
114. Whole windows of 30 s, each gesture repeated for more than a minute (a shorter run mixes two gestures in a window):

| | build 158 | build 159 |
| --- | --- | --- |
| Home, page to page | 58.1 | 59.3 |
| a list in Settings | 56.7 | 58.1, 58.3 |
| an app opened and closed | 51.8, 53.4 | 52.0, 49.8 |
| the Control Center | 42.1 | 38.5, 41.9, 38.8 |

The Control Center has not moved. Its windows now hold 81 to 107 chains a picture (78 then), and the pictures that come late have 230 to 310, over 20 ms of the GPU:
no saving of a sixth brings those into 16.7. And the work is in a row: 3.2 ms of encoding, then some 5.3 of the GPU (`left to the GPU, which needed ... more`), then
1.55 of the way onto the panel. What is left to try: fewer passes in those pictures, and the GPU begun while the rest is encoded.

### Begun late, or nothing to draw?

Scrolling in Settings has some 30 late pictures in 30 s, every one begun late. The idea that they are the moments in which a finger catches the list was put to the
phone in build 159 and is wrong: 1 to 4 of 30. The line that said so is gone again. Not known yet; perhaps the end of a list's run, when it moves by less than a
point a refresh and there is nothing new to draw.

## Round 171: what a job costs beside its work

The late pictures of the Control Center have 230 to 310 job chains of some 95 us, most of them for targets of a few thousand pixels. What is it that takes 95 us?

**The bench of round 166 did not answer.** Its passes were timed from `commit`, the processor's share included; the first of its two sizes ran while the clocks still
rose, and the second showed no difference at all. And its "kept" caches threw away what was not written back: the job manager's value 2 is
"invalidate" without "clean" on this GPU. Of course every pixel was wrong. That they cannot be kept is not shown.

**What a flush costs** (`B2L GPU FLUSH`, builds 160 to 165; gone again in round 177, it had answered). By the GPU's own clock at 702 MHz, with nothing else
running, in thousands of cycles: 64 x 64 pixels cleared 5.7 with the flush at both ends, 4.2 at the end only, 4.2 written back at the end, 2.9 with none; the
self-test's geometry 32.0, 30.5, 30.4, 29.3. The pictures were right in every way. So a flush of caches that hold little is 2 us, and geometry of three
rectangles takes 42 us with none at all.

**Geometry that leaves the caches to its own pixels** never ran on the phone: it was to begin where it saves 1500 cycles, and at every start it was 981 to 1498. It is gone too.

**What the chains cost by the size of what they draw** (`B2L GPU COST`, build 165, boot 192; gone again). Of 5000 chains while the Control Center is opened and closed,
320 to 600 ms: 350 to 520 are passes over the whole panel, 340 to 630 us of pixels and 50 to 107 of geometry each, more than half of the time. Passes over 32 to
16000 pixels take 20 to 32 us whatever their size, and as much again for their geometry. A late picture has 25 to 30 of the big ones.

**What an iPhone does there.** Core Animation blurs and captures what lies behind the glass with compute, one encoder for a whole blur, when the GPU is of
the family Apple4: that answer is asked in three places of QuartzCore only (`capture_backdrop`, `create_blur_surface`, the buffer of a path). Its
kernels use an explicit imageblock for one thing: each thread puts its pixel there and the first thread writes the block to the texture. That
can be translated exactly (each thread writes its own pixel, no barrier; a group of 32 x 32 is more than the 384 threads the Mali takes, so the groups have to be
cut). Whether it is quicker here is open: a Mali stores to a texture more slowly than it draws. To be decided with the numbers above.

## Round 172: torn pictures in build 160

Build 160 has the display controller do iOS's colours (Night Shift, True Tone; `B2LColours.h`). They are asked for through the same
request register as a picture. While True Tone faded in at boot 184's start, a request a refresh, the register read "not taken yet"
whenever the driver looked, and the time it goes by was that of a picture long before. Eight pictures in a row, a tenth of a second:
"the controller does not take the pictures asked for", one buffer for the rest of that start, drawn into while the panel reads it.
The owner saw it at once, "as with vsync off in a game". A request that is no picture now goes through `ringBeside()`: the picture
taken before it is counted first, and the next one is timed from its own request. `tests/test_flip.py` fades for 3000 refreshes, with
the request after the refresh, in the middle, just before the next and anywhere; without the change it falls at once.

## Round 177: the next chain in the GPU's own registers, and the address caches kept

`b2l_mali_chain.h`, `b2l_mali_runner.h`, `B2LMali.cpp` (`proveNext`, `aheadTrial`); `tests/test_mali_chain.py`.

**Further ahead.** A slot of the job manager has two sets of registers, and a chain written into the second begins when the one before it on that slot has ended, with
nobody awake. Only the first was used: each start waited for the interrupt, and, what costs more, the geometry of a pass could begin only when
the pixels of the pass before had. A small pass of the Control Center has 30 to 35 us of geometry and 20 to 32 of pixels, so the pixels waited for it again and
again, while behind the big passes the geometry slot stood empty. Now the pixels of the next pass wait in the registers, and with them on their
way the geometry of the pass after that may begin as well. Played through with the passes of boot 192 (their numbers by size, `B2L GPU COST`), a picture of 130
passes takes 24.3 ms where it took 29.7; 22.6 are its pixels alone. That is the most there is to gain: on the phone the two share the memory.

- Only for the process that shows the pictures: what is in the registers cannot be passed by any more, and another program's chain may take 10 ms.
- What the hardware does was read in ARM's and Linux's drivers (facts only): the second begins by itself only behind one that ended clean, behind one that failed it
  waits until that one's bit is cleared; it can be taken back until it begins; one bit stands for one end or for two, and the state register, taken when the
  bit is cleared, says which. `proveNext()` looks at each of these once a start, with two clears of a whole target, and the picture they leave
  (`B2L GPU NEXT: a chain in the slot's second registers begins by itself and can be taken back`); a GPU that does anything else stays as before.
- When a chain goes wrong, what waits in the registers is taken back and drawn after the reset, by the thread's own hand. The others end first.
- 15 chains are handed over at once and not 7: with small ones the interrupt had started them all before the thread had handed over more.

`b2l_gpu_next=0` turns it off; the first chain that goes wrong with others on the GPU does until the next start. It begins behind a mark of its own
(`/usr/local/lib/.b2l-gpu-next`), after `B2L GPU BESIDE`.

**The address caches.** Every start emptied them (bit 10 of the job's configuration), also under the chain that ran beside, and each chain walked the page tables
from the memory again. The tables change only with the GPU's lock held and no chain on it, and each change is followed by an order of its own; ARM's driver never sets
that bit. Now only the first start after the lock was taken does. What it gains was not measured: round 171's bench emptied them before each turn anyway.
`b2l_gpu_tables=0`; off by itself with the first chain that ends on a fault of its memory; mark `/usr/local/lib/.b2l-gpu-tables`.

To read: `B2L GPU NEXT: of 5000 chains 2100 waited in the GPU's own registers behind the one before; 4900 began with the address caches as they were`, and beside it the
milliseconds of `B2L GPU BO: ... last 5000 ran`.

**Not done: caches that keep what they hold at a chain's end** ("clean" without "invalidate"). ARM's list of what each GPU can has a mark for exactly this, and the
Mali-G76 does not have it.

## Round 179: the panel stays one pass in the Control Center too

`b2l_mtl.c` (`surfaces_once`, `pass_reads_itself`, `pass_fresh`), `scripts/mesa/b2l-drm/patch_pan_fresh.py`; `tests/test_pass_again.py`.

A late picture of the Control Center has 25 to 30 passes over the whole panel (round 171), more than half of its time on the GPU. The tables of passes of boots 178 to
183 say what they are: in a command buffer some ten, and all of them load what is there. Beside them are some 26 small ones, and most of those are layers of Core
Animation's own that are cleared and do not read the panel; only a few captures of what lies behind the glass do. So most times the panel is left and taken up
again for nothing. That is what round 144 was to save ("A target taken up again"), and its own line says it did not: with the Control Center moving, 319 of 23 276 passes.
At another time of the same boot it was 3 000 of 12 000, with 20 405 chains where every pass by itself has 24 000.

**Why not.** Read in the code here and in QuartzCore of 24B156, not measured:

1. One thing in a command buffer was enough to leave all of it alone: more than 48 IOSurfaces (each icon and each label is one), one surface as two textures though
   it is only read (the two planes of a widget's picture), or one pass that reads the texture it draws into.
2. Core Animation keeps the textures of its layers in a list. One that is given back goes to its head, and the next layer takes the one that fits closest, the last given back
   first. So the next layer is drawn into the texture the panel's open pass has just read, and Panfrost has to draw the panel before: all its touched tiles out to memory, and in again a moment
   later.

**Now.**

- The surfaces of a command buffer are counted in a table that grows. Two textures over one surface matter only when the command buffer draws into that surface. A pass
  that reads its target is a pass by itself, the others are not for its sake. Textures in argument buffers still leave the command buffer as it was.
- A texture of which a pass clears all that counts, while an open pass reads it and none draws into it, gets new memory (`b2l_panfrost_fresh`). OpenGL drivers do the same. The old memory goes
  into Panfrost's cache when the passes that read it have been handed over, and is the new memory of a later one. Never for an IOSurface, a texture on a buffer, or one of more than 4 MB; no more
  than 24 MB in a command buffer, and after that the order is Panfrost's as before.
- "All that counts": Core Animation's textures are larger than its layers (they come in steps of 64 pixels), and its passes are over the layer's part of them, one pixel more than it asked for. What is beside that part was left by
  other layers, and no pass of this one reaches it. Where it enlarges that part, for the margin of a blur, it does so before the first pass (read for the backdrop's capture, the blur that goes back
  and forth between two textures and the variable blur; not for its own shadows, rings and distance fields). This is so in `backboardd`, and it is taken for granted only there, where the kernel lets the GPU work ahead. In every other program a pass over a
  part of a texture leaves the texture where it is.

The pictures are the same: every draw is there, in its order, over the same pixels. `tests/test_pass_again.py` runs the layer's code and the patch's against a small Panfrost and compares what every
texture holds with the passes played in order, 6 000 command buffers made by chance; eight versions with one look left out are told from it.

**What it may gain** is an estimate, not a measurement. If four or five of the ten passes of a command buffer go, each with some 0.4 ms of loading, storing and starting, that is 1.6 to 2 ms a command
buffer, and 5 to 6 in a late picture with more than 20. How many go depends on how often the glass reads the panel in between, and that is not in any log. 60 a second in the Control Center do not follow from this.

**To read**, every 600 command buffers, beside the line with the chains:
`mtl M4: ... 9000 passes load their targets, 4000 of them went on in the open batch; apart: 12 that read it, 0 buffers with a surface as two, 0 with arguments; 2500 textures in new memory (900 MB)` (the numbers are made up). The second number is the one that counts, and the job chains must fall with it, by two each. "In new memory" is what was handed out, mostly the same few pieces over and
over; what the process holds is in the memory lines. The first pass of a command buffer on a target has nothing to go on with, so the second number stays below the first by one or more a command buffer. If the second stays small while the others are 0, the glass does read the panel each time, and the next thing to try is the first of those below.

**What it may cost.** New memory comes from the kernel until Panfrost's cache has enough of it, and the cache lets go of what nobody took for two seconds. So the first pictures of a gesture ask for some: a third of
a millisecond of the processor each, on average, when it was last measured (boot 150). Where an open pass reads many layers, more of them are alive at once.

**Switches**: `b2l_gpu_fresh=0` leaves the memory of textures alone; `b2l_gpu_again=1` is round 144 as it was, without either part; `b2l_gpu_again=0` is every pass by itself.

**What was looked at and left:**

- A capture of a corner of the panel ends the panel's pass even when that pass has drawn nothing in the corner. To know, one needs the bounds of each draw; Core Animation's scissor is mostly the whole panel. Its vertex
  functions are a matrix times a position, so the bounds could be had from the vertices. Wrong bounds are wrong pixels.
- Smaller bounds for a pass would not do much by themselves. Timed one by one, the wait for the GPU included, 35 passes over the whole panel took 0.31 ms each, and those under half a megapixel take 0.28 on
  average: tiles nobody draws into are cheap, what costs is what is drawn.
- Core Animation's way with compute for blurs and captures (round 171): still open, and nothing here says that it is quicker.
