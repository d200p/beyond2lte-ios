# The clock: 24 000 000 a second

Round 170 (build 159), asked for by the phone's owner. Written and tested on the computer; what the phone says of it goes at the end.

Every iPhone's clock counts 24 000 000 a second: `mach_timebase_info()` says 125/3. This chip's counter runs from a 26 MHz crystal, which cannot
be changed, and until build 158 the clock was the counter: 500/13. Whoever asks for the rate was right. Much of iOS does not ask, and each place was found by
what it broke: Swift's sleeps ended at once, Voice Memos kept 0 seconds, vibrations went on for a quarter of an hour, sounds began at the wrong
moment, the audio thread was refused its real-time turns. Three libraries were corrected on the disk (`scripts/fix-swift-clock.py`), others in the memory of two
processes (`b2l_clock26.h`); the ones inside other programs and every app were left.

## How

- **The kernel** reads the counter in one place (`speculative_timebase()`) and turns it there: 12 / 13 of it, rounded down, one multiplication
  (`osfmk/arm64/b2l_clock24.h`, patch 0109). `mach_absolute_time()`, the common page, `hw.tbfrequency`, every driver and every interval follow from it. A timer is set
  the other way round, 13 / 12, rounded up, or its interrupt would come one count early and again.
- **iOS's function** `mach_absolute_time()` reads the counter by itself, in one of three ways the kernel names in the common page. This processor has the
  first alone; the kernel now names the second, whose words `scripts/fix-clock24.py` makes into the first way and the same sum, in libsystem_kernel and in dyld's copy: 13 instructions
  in the room of 14. It has to be the same sum, or a time from the kernel could be later than the next one read by a program.
- **A copy that is as Apple made it** runs into an instruction this processor does not know, and the kernel answers in its place
  (`b2l_clock24_trap()`). So the phone starts and works with the disk as it is, only slower, and the order in which disk and kernel are changed does not matter.
- What works with the counter itself stays with it: a processor's wait without power (`b2l_idle_down.h`: its timers are the counter's), the event stream,
  the peripherals' own 26 MHz.

## With it, and without

The corrections to 26 MHz have to be taken back: the one on the disk with `fix-swift-clock.py --undo`; the one in memory sees the rate and does nothing.

| Kernel | Swift, AVFAudio, CoreHaptics on the disk | iOS's function on the disk |
|---|---|---|
| build 159 and later | as Apple made them (24) | changed; if not, slower |
| build 158 and before, or `b2l_clock24=0` | corrected (26) | either |

A program that reads the counter's register itself still gets the counter, 26 000 000 a second, and the frequency register says so. Of thirty libraries
looked at (sound, screen, waits, network, Swift) two do: libsystem_platform, for a trace nobody reads here, and JavaScriptCore, which takes the rate from
the frequency register and its beginning from `mach_absolute_time()`, and so is right with either clock. Who else does, and how often
`mach_absolute_time()` is asked: `sysctl kern.b2l_clock` over the cable, which takes a second (a diagnosis: to be removed when it has said what there is).

## To read

`B2L CLOCK: 24000000 a second, out of a counter of 26000000`; `sysctl kern.b2l_clock`: `reads made here` should stay near zero once the function on the disk is
changed. Tests: `tests/test_clock24.py`.
