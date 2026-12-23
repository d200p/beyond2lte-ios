# The kernel's own checks

The kernel is XNU's DEVELOPMENT configuration: the drivers and the diagnostics of
this port need it. That configuration also checks itself as it goes, which a
phone's kernel does not. Boot 145 (build 134) is where it started to matter: after
a swipe to the page of the widgets the main thread of SpringBoard computes for 350
to 500 ms without a pause, on a core at the highest rate Samsung allows with every
core on, and about a third of the samples were at a system call.

XNU has a switch for exactly this, the boot argument `validation_disables`
(`osfmk/kern/debug.h`), a mask; `serverperfmode=1` sets most of it on a Mac that
serves. From round 141 the loader passes `0x31d64`:

| bit | without it |
| --- | --- |
| `0x4` | at every page unmapped, the page's whole list of mappings is walked for a second entry |
| `0x20` | the memory compressor sums and checks what it packs and unpacks |
| `0x40` | the time spent with interrupts masked (its mode was off since round 30; now its branches are gone too) |
| `0x100` | each access to a device goes in a log |
| `0x400` | the cycle counters are read around stretches with preemption off |
| `0x800` | every `assert()`, and the list of the read-write locks each thread holds |
| `0x1000` | every other page a program frees with `madvise` is filled with zeroes at once |
| `0x10000` | the time spent with preemption off (as `0x40`) |
| `0x20000` | a backtrace is taken for every hold of a process, and thrown away at the end of the system call |

What stays: the console, the stackshots of a panic (`0x10`, `0x200`), the limit on a
device that does not answer (`0x8000`), the zone allocator's checks (no switch), and
every `panic()` that is not an assertion.

**The assertions.** They found a mistake of ours in boot 144 before it could write
to the wrong place. A build that brings up a driver, or that behaves strangely,
should have them: `0x31564`, one line in `uefi/XnuLoader/XnuLoader.c`.
`tests/test_kernel_checks.py` holds our own to conditions without side effects,
since their conditions are no longer run.

**Patch 0089.** `0x800`, `0x400`, `0x40` and `0x10000` are not tests of a variable:
`static_if()` is a branch that becomes a nop, or back, before anything runs. Apple's
code writes the instruction and drops its line from the instruction cache; the
processors of the Exynos fill that cache from beyond the data cache, so the line
must be cleaned out of there first. Until now no boot argument of ours changed
such a branch.

How much this gives is not known yet: `B2L ANSWER` in the log
(`metal-on-panfrost.md`, round 141) says what the main thread did, in the app and in
the kernel, in every hole of a tenth of a second or more after a touch.
