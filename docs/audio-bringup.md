# Galaxy S10 (beyond1lte) audio bring-up plan

Status: research (2026-11-13), then round 126 (2026-12-19): the speaker path
of malthiscode/ios-b1lte is in the tree, see the last section. Nothing of it
has run here yet.

## Hardware (live device tree, read-only)

| Block | Where | Notes |
| --- | --- | --- |
| ABOX audio subsystem | `abox@18c50000`, GIC `18cf0000` | Two DSP cores (`abox-core@18c55000/080`) with SRAM/DRAM firmware, 12 RDMA and 8 WDMA channels, 4 UAIF (I2S) and one DSIF |
| Codec | Cirrus Logic CS47L93 on `spi@10470000` | Headset, microphones, receiver paths |
| Smart amplifiers | 2x Cirrus Logic CS35L40, I2C 0x40 and 0x41 | Speaker ("bot") and receiver ("rcv"), each with a speaker-protection DSP |

Android's mixer configuration on this phone states that **UAIF0 goes to the
codec and UAIF1 to the speaker amplifiers**: UAIF1 runs at 48 kHz, 32-bit, 4
channels, and "media-speaker" routes RDMA7 -> SIFS1 -> UAIF1. Plain speaker
playback therefore needs ABOX and the two CS35L40, not the codec.

Firmware on the phone's own vendor partition (never copied into this
repository or CI): ABOX `calliope_sram.bin` / `calliope_dram.bin` (+ `_2`
variants), CS35L40 `*-dsp1-spk-prot.wmfw` with tuning and calibration `.bin`
files for both amplifiers, CS47L93 `cs47l93-dsp1-trace.wmfw`.

## iOS side

iOS 26's audio server (audiomxd) loads HAL plug-ins from
`/System/Library/Audio/Plug-Ins/HAL` (BuiltinAudioPlugin, BTAudioHALPlugin,
usbaudiodxpc, AirPlayHalogen, ...). Instead of imitating Apple's built-in
audio drivers, the port can add its own `AudioServerPlugIn` bundle that
exposes one output device and hands PCM to a kernel ring.

## Steps

1. Kernel test tone: ABOX power/clocks, RDMA7 -> SIFS1 -> UAIF1 (I2S master,
   48 kHz, 32-bit) from a kernel buffer, CS35L40 init over I2C in PCM bypass
   at low volume. Find out whether RDMA/UAIF routing works without the ABOX
   DSP firmware.
2. Kernel `B2LAudio` user client: shared PCM ring, start/stop, volume.
3. `B2LAudio.driver` HAL plug-in in the root; audiomxd picks it as the
   default output.
4. Later: receiver amp, codec (headset, microphones), speaker protection.

Register facts come from public GPL sources (Samsung's exynos9820 kernel,
upstream Linux cs35l41 driver) and are cited where used; no code is copied.

## Round 126: the speaker for iOS

The steps above were done on this phone by malthiscode/ios-b1lte, and its
code is used (`docs/third-party.md`):

- `B2LAudio.h` (kernel): the audit of what S-Boot leaves, the two CS35L40
  over a bit-banged I2C on gph0-6/7, the ABOX playing a ring on UAIF1, and
  `b2l_audio_sink()` for iOS's samples. Steps `b2l_audio=0..7`, default 7 (the
  path for iOS, silent until iOS plays; 6 is an audible beep at boot).
  `B2LSound.cpp` runs it on its own thread 4 s after the drivers start.
- The amplifiers run without their protection firmware. The driver keeps the
  speaker's ceiling 6 dB under full scale (`b2l_audio_max`, eighths of a dB,
  never less than 3 dB under) and mutes on an error bit. Keep the volume low.
- `/dev/hakios-audio` (`bsd/kern/b2l_hakios_dev.h`): s16 stereo 48 kHz in, the
  volume iOS sets, the plug-in's log lines. `tests/test_hakios_dev.py`.
- `userspace/hakios-audio`: HakiOS's AudioServerPlugIn. The kernel publishes
  it as `/System/Library/Audio/Plug-Ins/HAL/HakiosAudio-<hash>.driver`. This
  tree never replaces a published file, so each build has its own bundle,
  with its own identifier and factory UUID; a bundle of an older build asks
  the kernel which one is current and steps aside.
- What iOS must know of the phone: `/product/audio acoustic-id` 8017 (the
  iPhone17,2's; `b2l_audio_adt=0` leaves it out) and `/product product-id`.
  The second one is not put in the registry: only audiomxd's reads by name
  are answered with it (`b2l_product_id_for`, patch 0080), and locationd's
  ([location](location.md)); `b2l_product_id` is 1 for the first, 2 for the
  second, 3 for both (the default) and 0 for nobody. ios-b1lte found that backboardd ends when MobileGestalt knows
  the model.
- The scheduler's smallest realtime computation is 40 us instead of 50
  (patch 0080): the phone's counter runs at 26 MHz and iOS's audio thread asks
  for 1200 ticks.

`b2l_audio_ios=0`: no device and no plug-in. The microphones came with round
144 (see below). Not here yet: the earpiece as a route of its own, Bluetooth audio (it stutters
in ios-b1lte).

## Round 136: the vibration motor

Never felt on a phone yet, neither here nor on Scion's S9, whose driver this is
(`bsd/dev/b2l_haptic.c`, the rules in `bsd/dev/haptic/`).

The motor is driven by the haptic block of the MAX77705, its strength by a
PWM of the SoC (channel 1, on gpp3-1), its boost by gpg1-7. The MAX77705 is
also the charger and the fuel gauge: the driver may change two registers of
it and nothing else, and its transfers run on the battery driver's own work
loop.

iOS plays haptics on the plug-in's "Actuator" device, once it is told the
phone has a motor: the device tree gets `/product/haptics` with the iPhone's
three facts, and a service `AHSFirmwareReadyNotifier` appears on IOResources.
The haptic server lives inside audiomxd. If audiomxd starts again and again
the announcement is taken back for the rest of the boot, so the sound does
not go with it.

A write that is not silence keeps the motor going for 30 ms; a run is cut at
500 ms and rests as long. `b2l_haptics=0` no motor, `=2` a dry run ("would
buzz"); `b2l_haptics_max=` the strength's cap (default 6000 of 10000);
`b2l_haptics_ms=` the cut. Tests: `tests/test_haptic.py`,
`test_haptics_announce.py`.

**Boot 140 (build 129): nothing moved, and nothing asked.** iOS said
"Haptics: unsupported" from the first minute. The three facts were in the
device tree, but MobileGestalt answers from a file it keeps on the disk, and
the kernel sets that file aside only when its backup's name is new. The name
had not been changed with the facts. It is now
(`com.apple.MobileGestalt.b2l-before-haptics-v5.plist`), and
`tests/test_mg_refresh.py` fails when a fact is added without a new name.

**Boot 142 (build 131): asked for, and the server had no settings.** iOS now
knows of the motor, and the haptic server ended each time it was started,
because it looks for the motor's settings in a folder named after the model
the device tree's root is `compatible` with. Ours said `samsung,beyond2lte`;
iOS has a folder for the iPhone we say we are. Every request made SpringBoard
wait 1 to 6 seconds for a server that was gone, so it was also a source of
lost frames. Since round 139 the root is compatible with the iPhone's two names
first and with the phone's own after them (`b2l_model_name` in
`B2LPlatformExpert.cpp`; `b2l_hw_model=0` leaves it alone). That this is what
the server wants was found by ios-b1lte (B1L-0274). Not on the phone yet.

## Round 137: the start of a sound, and the work intervals

**A gap of 24 ms just after a sound began.** With cycles of 4096 frames iOS
writes the second one 30 ms after the first, since it starts by filling two.
Put 2048 frames ahead of the reader, the two did not fit in the ring and 1170
frames were lost, once a sound. A long write is a reserve by itself, so the
distance now gives way until two of them fit (`b2l_aud_lead`). `lost=` in the
lines `B2L AUDIO: ios-stop` should stay 0.

**The audio thread's work interval** ("Failed to start the workgroup",
2272 lines in half an hour). iOS marks each cycle with three operations of
`work_interval_ctl` that Apple leaves out of its published source: 6 begins a
turn, 7 changes it, 8 ends it. The kernel did not know them. `patches/0088`
answers what the published callback says the kernel owes, the turn's number,
and checks the caller as for the operation beside them; the rest is for a
performance controller this phone does not have. Test:
`tests/test_work_interval_turns.py`.

## Round 144: the microphones

It records on this phone since boot 156 (build 141): the bottom microphone alone,
RMS 78.8 and peak 2610 while the user spoke, no gap, the first samples 80 to
100 ms after the opening (1.26 s once, the round for nobody of a new build).
Round 148, both microphones at once and the contrary filter below, is written
and tested on the computer; **not run on this phone yet**.

| Part | Where |
| --- | --- |
| The codec, the capture, their life | `xnu-overlay/iokit/Kernel/arm/B2LMic.h`, part of `B2LSound.cpp` |
| What the samples say of the microphone | `b2l_mic_level.h` beside it |
| `/dev/hakios-mic2` (two samples a frame) and the mark on the disk | `xnu-overlay/bsd/kern/b2l_mic_dev.h` |
| Which microphone each of iOS's four channels gets, and the contrary filter | `userspace/hakios-audio/b2l_mic_eq.h` |
| The codec's supply (LDO18M) | `b2l_pmic_rw` in `B2LMali.cpp`, which owns the PMIC's channel |
| Tests | `tests/test_mic.py` (the driver on a made-up phone), `tests/test_mic_dev.py` (the device, the plug-in, the camera), `tests/test_mic_eq.py` (the filter) |

### What the phone has

Two microphones of its own, both digital, both on the Cirrus CS47L93:

| | Place | Data | Supply switch | Used by |
| --- | --- | --- | --- | --- |
| DMIC1 | bottom, the main one | IN3L | MICBIAS1A | the left slot |
| DMIC2 | top | IN4L | MICBIAS1B | the right slot |
| a headset's | the 3.5 mm jack | IN1BL, analog | MICBIAS2A | nobody: there is no jack detection here |

The codec is on `spi@10470000` (gpp0-4 to 7, spoken to by hand, as ios-b1lte
does), its reset on gpg1-0, its core on LDO18M of the PMIC (1.2 V, the only
value the driver can write), its I/O on LDO17M, always on. It takes the 26 MHz
of the SoC's CLKOUT0 and makes 49.152 MHz with its own FLL1. It is an I2S slave:
ABOX is the master.

    bottom -> CS47L93 IN3L -> AIF1 left  \
    top    -> CS47L93 IN4L -> AIF1 right  -> gpb0-1..4 -> UAIF0
      -> NSRC0 -> SIFM0 -> WDMA1 -> a ring in memory -> /dev/hakios-mic2
      -> the audio plug-in's device "Codec" (four channels) -> iOS

48 kHz, 16 bits. The ring holds 16 periods of 20 ms.

### Two microphones for four channels, and the contrary filter

iOS's record chain for this model takes four channels and calls them imic
(bottom), smic (back), fmic (front) and lmic (bottom, the second). Its first
step, `built_in_mic_hardware`, puts a short filter on each: 15 taps at 48 kHz,
the four of `/Library/Audio/Tunings/AID8017/AU/aufx-firf-appl.plist`, made for
the holes and the case of the iPhone. Then it picks two channels for its beam
former, or one.

On the S10 that filter has nothing to correct and takes the voice's edge away:
on the bottom channel -3.6 dB at 4 kHz, -8.6 at 6, -15.4 at 8, -18 at 10.
Recordings sounded muffled. The plug-in cannot switch the filter off, but it can
undo it beforehand: when iOS first opens the microphone it reads iOS's own file
on the phone, makes for each channel the filter that does the contrary (32
taps, Levinson's recursion on the filter's autocorrelation, so never unstable),
and passes the samples through it. The two one after the other are flat within
0.3 dB over the band. Nothing of Apple's file is in this repository, and without
the file the samples go on as they are. The voice-recognition chain has no such
filter; it hears the treble raised by the same amount.

| iOS's channel | gets |
| --- | --- |
| imic, lmic | the bottom microphone |
| smic, fmic | the top one |

The codec's own high-pass at 20 Hz takes out rumble and DC, and its volume ramp
(4 ms for 6 dB) the click at the start. If only one of the two inputs goes on,
it is sent on both sides and the log names it; a side that stands still for 50 ms
gets the other's samples until it moves again.

### When it runs

Only while iOS has the device open. At boot nothing is touched but the boot
arguments. `open()` and `close()` only say what is wanted; a thread does the
work, so iOS's sound thread never waits. The first samples come about a tenth
of a second after the opening, by the test's clock (silence until then). Half a
second after the last close it is all off: the capture stopped, the codec in
reset, its clock and all the pins as they were found, its supply off.

The supply goes off however it was found. Nothing but the codec hangs from
LDO18M, and S-Boot leaves it off; found on, it was a recording's that a panic
cut short, and put back "as found" it would stay on for good. When the phone is
off and waits on its charger, `b2l_mic_quiesce` looks once more that nothing
was left on.

Before the first register the driver looks at the power domain, the clock
gates of both blocks and the PLL, and starts only while the loudspeaker's path
is up (it always is, from a few seconds after the boot). The two share two
registers of ABOX: one is only read, in the other only UAIF0's bit is changed.
Whatever the route of the playback is (speaker, Bluetooth, USB), none of it
passes through UAIF0.

The codec's reset shares its pin bank (gpg1) with the vibration motor's boost.
The motor's driver changed that bank without a lock, which was right while it
was alone; both now go through `b2l_pins_rmw`. What a bank's data register reads of an
input is the wire, not the level the pin will have as an output, and whoever
changes one pin writes back all eight as they read: so both drivers write the
level before the pin is turned round and once more after.

**When something is missing** (the loudspeaker's path not up yet, no memory for
the ring, a gate shut, a disk that does not take the mark), nothing is touched
and nothing is counted. It asks again after a second, three times, then every
five, as long as iOS listens, and at once when iOS opens the device anew.

**When something does not answer**, it is all put back and tried again a second
later; the third time in a row the microphones stay off until the next boot.

**The mark on the disk** (`/usr/local/lib/.b2l-mic-start`) keeps a build whose
microphones hang the phone from doing it at every recording:

| Letter | Means | The next start |
| --- | --- | --- |
| none, or another build's | never tried | writes `S` |
| `S` | one try that never ended | writes `T` |
| `T` | two | none: this build leaves the microphones alone |
| `F` | it came to nothing and did no harm | writes `S` |
| `D` | all of it has been on and off again | writes nothing |

It is written last, just before the first register. If it cannot be written
there is no start, and the log says so. A start that fails puts back what was
there before it: "done" is only for a whole round, because what comes after the
place it stopped at has not run yet.

**The first time of a build** is a round made for nobody: on, a turn of the
ring, off, and on again for iOS. So the switching-off, which could stop the bus
as well as the switching-on, runs for the first time under the mark, and not
after a long recording that has already said "done". The first recording of a
build therefore starts with about six tenths of a second of silence, once.

Only `audiomxd` may open the device (and root). iOS asks the owner before an
app may use the microphone, and it asks inside audiomxd: a device that any
program could open would go round the question.

### What was seen, and where

- **On this phone's model**, by ios-b1lte (boots 0496 and 0515): the supply goes
  on, the codec answers (ID 6371), FLL1 locks, the main microphone's supply and
  input go on.
- **On a Galaxy S9**, by Scion: the same codec, the same steps, and sound
  recorded with iOS 27 through this plug-in. Its ABOX is the version before.
- **On this phone** (boot 156): sound of DMIC1 through WDMA1, in Voice Memos.
- **Tried by nobody**: DMIC2. That it is the one at the top is what Android's
  mixer calls it.

### Why iOS stopped recording

- **Here it did not.** In boot 148 Siri went the whole way: the permission was
  given, the route was the built-in microphone, the voice chain ran at 48 kHz
  with four channels, and the plug-in was asked for 0.36 s of sound. It found no
  `/dev/hakios-mic` and gave silence; Siri then stopped because its server was
  out of reach. The missing piece on that road was the device.
- **ios-b1lte's Voice Memos** never opened the microphone. One cause was its
  sandbox, which refused the extension class tccd hands out with the
  permission; here that has been given since round 122
  (`b2l_sandbox_extensions.h`). It said a second one remained and did not find
  it. Voice Memos has never been opened on our phone, so this stays open.
- `HALS_IOStreamDSP ... failed to run DSP` belongs to the loudspeaker's chain
  (the speaker's protection, which wants the amplifiers' feedback), never to
  the microphone's. The sound plays all the same. Left alone.
- `security.mac.sandbox.audio_active failed: 2` is a notice to Apple's sandbox,
  which is not in this kernel. Nothing waits for an answer. Not made up.
- A program that asks the plug-in for 44100 Hz, or for another format, is
  refused as before, and the log now names what it asked for.
- **The camera.** Its sound comes from this same input. On Scion's S9 the
  capture's audio source failed with -10868 (a format it does not get) at every
  start, and iOS ended the camera's session and began it again every second and
  a half. Not in our phone's logs so far. `camera27.c` passes the error on twice, for
  iOS's own new try is the real cure when the sound's route was only not ready,
  and takes the third in a row as started, as it always did with 'nope' (no
  sound device at all). The price of taking it, read in iOS's code: the file
  writer begins a video when every input has given something, and this source
  then gives nothing, not even silence. Photographs work, a video does not
  begin. The log says each case.

### Not done

- The headset's microphone and the jack.
- Four microphones: the S10 has two, so iOS's channels are alike in pairs. Its beam
  former is told the iPhone's distances between them, not the S10's.
- The input's delay (about 21 ms in the ring) is not told to iOS: the plug-in
  says 0, as on the two phones that record.
- iOS's sound programs convert host time with a 24 MHz clock built in, and
  this phone's counter runs at 26. Pitch and speed come from the sample clock
  and are right; times worked out from the host clock are 8 % off. Scion
  changes 12 files of iOS's cache for it; here that is not done.
- Calls over the net need the network and the other side; nothing of theirs
  was tried.

### What the log says

Lines start with `B2L MIC:`. The first start of a boot lists every register it
changes; later ones take one line.

    B2L MIC: listening after 80 ms: left the bottom microphone, right the top one, at +8.0 dB
    B2L MIC: iOS stops listening: 5.90 s given of 6.00 s recorded, 0 gaps, ...
    B2L MIC: bottom: RMS 78.8, peak 2610 of 32768, zeroes 5 of 1000 (...): sound
    B2L MIC: top: RMS 41.0, peak 1300 of 32768, zeroes 9 of 1000 (...): sound
    B2L MIC: the two apart: RMS 60.2
    hakios: audio: the microphones' filters: 4 of 4 of iOS's taken back

Other lines worth knowing:

| Line | Means |
| --- | --- |
| `the first time of this kernel: on, a turn of the ring, and off again without harm` | the round for nobody went well; once per build |
| `not started, nothing touched: ...; asking again while iOS listens` | something is missing, said once |
| `the mark ... could not be written: error N` | the disk; there is no start without the mark |
| `failed 3 times: no microphone until the next boot` | the line before it says where |
| `TWO TRIES NEVER ENDED` | this build hung twice here and leaves the microphones alone |
| `off after N ms: ...` | why: nobody listens, WDMA1 stands still, the phone goes off |
| `the bottom microphone does not go on ...: the top one twice` (or the other way) | one input failed; iOS gets the good one on every channel |
| `it STANDS STILL: iOS gets the other one` | the input is on and gives always the same number |
| `the two apart: ...: one signal twice, NOT two microphones` | both sides are equal to the bit: one microphone is not really heard |
| `the codec's supply did not go off` | the PMIC refused; it stays on until the next use |
| `the session's audio source did not start (error N): ...` | the camera's sound (`SCIONCAM:`), first ten |

Of the level, the last word is the verdict: `sound` or `floor` are a microphone that works,
`ZEROES` a path that gives nothing, `FAINT` a stuck or shifted bit, `CLIPS` too
much gain. `NOT MOVING` after `wdma1` means the codec's clocks did not reach
the capture, or a field of WDMA1's is elsewhere. No sample is ever logged.

Boot arguments: `b2l_mic=0` none (no device: the plug-in records silence, as
before), `1` the bottom one on both sides, `2` the top one, `3` both (the default); `b2l_mic_vol=` the digital volume,
0x80 is 0 dB, half a dB a step, 0x90 by itself, 0x9a at most.

## Round 151: protection, headphones, stereo, the clock

All of it has only run on the computer when this was written.

### The speakers' protection

Each amplifier has a processor of its own, and on Android the sound goes through it: the program there measures the coil's voltage and
current, knows from them how far the membrane moves and how warm the coil is, and turns the sound down in time. It is Samsung's and
Cirrus's, so it is in no public build. `scripts/attach-amp-firmware.py` puts the owner's own copy in a slot of the BOOT image, already
cut into the pieces the bus takes (`b2l_amp_plan.h`); the kernel gives them to the amplifiers a little at a time while nothing plays,
starts the program and speaks to it as Samsung's driver does (`b2l_amp_guard.h`).

- No answer, or a wrong one: the sound comes from the bus again, as in every build before, until the next boot. `b2l_audio_dsp=0`: never.
- With the program in the way, iOS's volume is in the samples, as on Android: the program must see the sound as it will be played.
- The coil's resistance as measured at the factory is not on this phone (`/efs/cirrus` does not exist). Samsung's driver then takes
  8580 and 23 degrees; so does this one. The program is then right for an average speaker.

`B2L AUDIO: guard:` says how far it came. Tests: `tests/test_amp_plan.py`, `tests/test_audio_two_speakers.py`.

### The headphone jack

`B2LJack.h`, `bsd/kern/b2l_jack_dev.h`, `userspace/hakios-audio/b2l_jack.h`. The codec watches the two pins of the jack while it sleeps and
pulls a line low when something changes; the line is on the pins the volume keys are read from. The plug-in then gives iOS one device
more, headphones or a headset, of the kind iOS takes for an iPhone's own port: the route changes by itself, music stops when they are
pulled out, the volume is their own. The headset's microphone and its three buttons work through the same codec.

- The sound has a way of its own (ABOX's second reader, UAIF0, the codec's output 2); the loudspeakers' is not touched.
- The level is Samsung's for 14 to 25 ohm. How many ohm there are is not measured, nor whether the jack is wet: start low.
- The first time of a kernel is behind marks on the disk, the watch and the sound each its own. `b2l_jack=0`: no jack; `=2`: asked every two
  seconds instead of waiting for the line.

Tests: `tests/test_jack.py` (a made-up codec), `tests/test_jack_plugin.py`.

### Two channels in films

iOS makes a film's left and right of the iPhone's four microphones; here each of the two stands for the pair at its end. Stereo is offered
from the start of `cameracaptured` after the first film whose sound worked, and taken back for good if it does not start
(`userspace/camera27/film_sound.h`; `cam_mic=0` none, `2` at once, `3` never; `tests/test_film_sound.py`).

### A clock of 24 MHz written in the libraries

CoreAudio, AudioToolbox, AudioToolboxCore, AVFAudio, caulk and VirtualAudio have an iPhone's 24 000 000 ticks a second as a constant,
and one over it; this phone's clock has 26 000 000. `userspace/hakios-audio/b2l_clock26.h` puts the two numbers right in the memory of `audiomxd`
and `cameracaptured`, in those six libraries, and nowhere else. MediaExperience has none. In the apps' own processes the constants stay as they
are, but for AVFAudio's and CoreHaptics', corrected on the disk: `ios27-port.md`, "Swift's 24 MHz".

Since round 170 the phone's clock counts 24 000 000 a second (`clock.md`): the constants are right as they are, and this does nothing.

## Round 156: silence after a minute, and a third of a processor

Boot 166 was silent from its first minute on; its logs and those of boots 162
to 165 told two faults of this port's own.

**The amplifiers' bus.** Their two wires are pins 6 and 7 of `gph0`; pins 4
and 5 are the bus of the wide camera's iris (round 152), whose test runs a
minute after the boot. A bank has one data register for its eight pins. Of a
pin that is an input it reads the wire, and what is written there is the level
the pin takes as an output. The iris's driver changed its own two bits and
wrote the rest back as read: "high" for two wires that were let go. The
amplifiers' driver had told its pins "low" once, at the start, and pulled a
wire down by turning the pin round; from then on that drove the wire up. The
protection program of the top speaker, being loaded just then, failed in the
middle; every start of the amplifiers after it failed at its first register;
after three the speakers were left alone until the next boot. Now a wire is
pulled down by `b2l_pins_low()`: its level and its direction in one hold of
the banks' lock, every time. And a fault of the wires alone, with no amplifier
saying anything of itself, is tried again every thirty seconds without end;
what an amplifier says of itself still counts to three.

**The jack.** The codec's line does not get here on this phone, so the jack is
asked every two seconds while the display is on. But the line, or the clamp's
state read just after the codec's core has come on, said something at every
look because of the look, and that asked for the next one 60 ms later: some
fifteen looks a second from the first minute on, in the dark too, 9 to 17
seconds of processor out of every 30, at a kernel thread's priority, above
whatever draws. Now the state is read until it says the same twice, the line
is not listened to during a look, eight looks in vain are enough for a minute,
and the thread runs below the apps' own.

Tests: both were made to happen first (`tests/test_audio_two_speakers.py`, a
stranger on the bank; `tests/test_jack.py`, a line that lies, 1434 looks a
minute), as was the iris's side (`tests/camera/phone_test.c`).

## Round 127 (boot 127): it plays, and it sounds bad

The log of 90 minutes: no amplifier error, music at peaks of 0.95 of full
scale, 17067 frames lost of 50 million, most of them at the
start of a sound.

The likely cause is the analog gain. Nobody ever set or read `AMP_GAIN_CTRL`
(0x06c04) of the CS35L40: it stayed at what the chip starts with. Android
runs this speaker at 17.5 dB with the boost converter on and the protection
firmware watching. Here the boost is off, so the amplifier cannot go past the
battery's 3.8 V, and with 6 dB off in the digital domain full scale still
asked for more: the tops were cut flat. That the chip starts this high is an
inference (cs35l41's own start-up patch writes 0 there); the log now says it
("B2L AUDIO: amp-gain").

- Kernel (`b2l_audio_amp_gain`): the gain is turned down to 13.5 dB, never
  up. `b2l_audio_gain=0..20` for another limit, 99 to leave the register
  alone. The digital ceiling of -6 dB stays as it was.
- Plug-in (`userspace/hakios-audio/b2l_speaker.h`): left and right mixed, the
  lows under 180 Hz taken away, 3 dB more for the quiet parts, and a limiter
  that turns peaks down instead of cutting them.

`tests/test_speaker_sound.py`. Not heard on the phone yet. Still to do: the
earpiece as a second speaker (how loud it may go without protection firmware
is the owner's choice), the 20 to 25 ms lost when a sound starts.

## Round 130 (boot 130): "many frequencies are missing"

Three things found, the first corrected here.

- **The two channels are not left and right.** iOS's graph for the route
  (the tunings of the acoustic id the device tree names, `speaker_general`)
  ends in one channel for the bottom speaker and one for the top one, each
  through its own filters, after a stage that makes the two cancel each
  other's sound at the far ear. The plug-in played their half sum, so what
  was made to cancel in the air cancelled in the sum. The bottom speaker now
  gets its own channel (`b2l_speaker.h`), and the top's goes to the earpiece
  (below).
  When the speaker stops, the plug-in says how strong each channel, their
  half sum and their half difference were: if the two turn out to be plain
  left and right after all, that line shows it.
- **iOS's own stage for the amplifiers never runs.** 3024 lines of iOS's log
  in one boot: "failed to run DSP". That graph (`speaker_hal`) takes the
  sound and twelve channels of what the amplifiers measure; our device gives
  two silent ones. With twelve it would run, and what its speaker protection
  does on silence instead of measurements is not known: not tried yet.
- **The audio thread's work interval is refused** on every cycle (2764
  lines: "Failed to start the workgroup ... Operation not supported"). The
  thread still has its real-time priority. (Found in round 137: three
  operations, see above.)

### Both speakers, at Samsung's levels

The owner's two decisions of this round: "can both speakers of the phone
really be used?" and "for the amplifiers use Samsung's limits".

Android plays media on this phone through both amplifiers ("dual speaker" in
its mixer paths): the earpiece is the second speaker, with the same settings
as the bottom one. So does the port now (`B2LAudio.h`, A6):

| | before | now, as Android's dual-speaker path |
| --- | --- | --- |
| speakers | bottom (bot@40, slot 1), the half sum of the two channels | bottom gets the first channel, top (rcv@41, slot 0) the second |
| PCM gain | 13.5 dB | 17.5 dB ("AMP PCM Gain" 17) |
| volume's ceiling | -6 dB | 0 dB ("Digital PCM Volume" 817) |
| boost converter | off: the battery's voltage | on ("Boost Enable"), peak 4100 mA as the device tree says |
| class H, noise gate | the chip's own | the device tree's (`b2l_audio_amp_board`) |
| battery limiter (VPBR) | off | on, Android's values (2.687 V, 2 steps of 1 dB) |

The plug-in no longer adds its 3 dB (they stood in for the missing gain),
filters each speaker's channel on its own (lows away below 180 Hz for the
bottom one, below 300 Hz for the smaller top one: the port's figures, not
Samsung's) and keeps a limiter for each.

**What Android has and the port has not.** On Android the sound passes
through a protection firmware in each amplifier's DSP ("DSP1 Firmware:
Protection", with a tuning and a calibration file for each speaker). It knows
the coil's temperature and the membrane's travel and turns the sound down by
them; Samsung's levels are levels under that guard. Here the amplifiers play
what they are given. What is left to stand guard: the amplifiers' error bits,
read ten times a second (an error of the top one puts the top one out until
the next boot; an error of a boost converter leaves the converters off, and
the sound goes on from the battery's voltage; three errors of the bottom one
silence it until the next boot; a wire of their bus held low is not one of
those since round 156, and they are muted as soon as it is let go), and the plug-in's filters. Loud for long is
the case nothing here covers. Loading that firmware (the files are on the
phone's vendor partition, private like the Wi-Fi's) is the next step of the
audio, and the only one that makes these levels as safe as on Android. (Written in
round 151, above.)

The way back, without a new build of the drivers: `b2l_audio_top=0` (one
speaker), `b2l_audio_boost=0`, `b2l_audio_max=48`, `b2l_audio_gain=13`.

Test: `tests/test_audio_two_speakers.py` runs the service on two made-up
amplifiers, the bus followed wire by wire.

## Round 171: what Samsung's own kernel does for the sound, and this one did not

Read whole for this round: the sound part of the phone's stock kernel (102 files). Written here, tried on made-up devices only:

- **Nothing plays, nothing runs.** RDMA0 read a silent ring out of the memory and UAIF1 clocked it out to two amplifiers in standby, day and
  night. After five looks a second apart that find nothing to do, RDMA0 is stopped, and once it has stopped UAIF1's bit clock too. The first
  write starts both by itself and loses nothing, however late RDMA0 says that it goes. If it does not stop, or not start again, it is left
  on for that boot. `b2l_audio_nap=0`: never. The power domain and the PLL stay on (the microphones and the jack stand on them).
- **The wake word's block (`vts`)** is the tenth block switched off at the start: only that word uses it.
- **A warm speaker plays on.** Bit 15 of the amplifiers' errors is a warning; it was treated as a fault, so a warm speaker was silent for
  30 s, and the third time until the next boot.
- **An error of the boost converter** puts the converter out for 30 s, twice, and only then until the next boot; so for the top speaker. A
  short is final at once, as before.
- **While music plays** the service looks every 40 ms, not every 10, and at the amplifiers twice a second, not ten times.
- **The vibration follows the waveform** (`haptic/b2l_haptic_shape.h`): windows of 2 ms, not 30 ms from every write, and at the end the motor is
  held back with the push reversed, as stock does. A run is cut at 2 s, not 0.5.
- **The jack's line does get here.** 127 tries of 127 had found it low before anybody spoke: the chip lets through a good many events of its own
  until it is told not to, and any of them holds the line. All are shut and taken back now, the clamp's alone is open. So the jack is no longer
  asked every two seconds.
- **Headphones get their own level** (`b2l_phones_load.h`): the codec measures their ohms at each plug and the level and the output stage follow Samsung's
  tables. A short is not played on, and is measured again every 5 s while iOS plays.

Not done: water in the jack; the sound's domain and PLL off (stage two of the nap).

## Round 179: the headphone jack had been dead since round 171

At every start from boot 185 to boot 197: `B2L MIC: codec register 1846 did not take: 0f0f, ffcf wanted in ffff`, then `B2L JACK: the codec did
not take its watch: no jack until the next boot`. Round 171 asked for the sixteen bits of that mask, and the codec has ten (it begins with
`0f3f`, as boots 162 to 183 had read it): what was read back could never be what was asked for. All the events are shut just before, so only
the clamp's two bits are asked for now. The phone had taken the rest of that table in boots 162 to 183. The two tables no phone has run yet (the
headset's supply, output 2) were held against the public list of the chip's fields: they ask for no bit that is not in it (it names no fields
of the mixers, `0690` to `0699`).

The made-up codec of `tests/made_up_codec.py` took every bit, and so the test passed on the fault. It has the chip's own bits in `1840` and `1846`
now, and `tests/test_jack.py` checks that the table of round 171 fails on it.

To be seen on the phone: `B2L JACK: the codec's line, tried: 1 at rest, 0 when it speaks, 1 after (events ....): it gets here`, then `B2L JACK:
watched, the codec's core off: nothing in it now; it says so when that changes`. If the line does not get there, the jack is asked every two seconds
with the display on, as in boots 162 to 183. Headphones have never been plugged into this phone under iOS: ohms, level, microphone and
buttons are tried on the made-up codec alone. `b2l_jack=0`: no jack, as it was.
