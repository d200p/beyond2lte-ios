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
  heap, so a tiler chain beside the fragment chain of another pass is not tried.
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
