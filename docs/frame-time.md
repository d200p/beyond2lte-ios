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
