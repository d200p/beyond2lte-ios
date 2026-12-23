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

`b2l_audio_ios=0`: no device and no plug-in. Not here yet: the microphones
(see below), the earpiece as a route of its own, Bluetooth audio (it stutters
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

## The microphones: what is missing

Looked at in round 136, not written. Scion's S9 records with iOS 27; its path
is a digital microphone on the CS47L93 codec, the codec's I2S into ABOX, and
ABOX writing a ring in memory. The plug-in here already has the input side
(`/dev/hakios-mic`). Two pieces are missing:

1. **The codec itself.** The speaker does not go through it, so nothing here
   has spoken to the CS47L93 yet (`spi@10470000`, reset gpg1-0, supplies LDO17
   and LDO18, both to be switched on). By the device tree the two microphones
   sit where the S9's do: DMIC1 on IN3L with MICBIAS1A, DMIC2 on IN4L with
   MICBIAS1B, both clocked from MICBIAS1's supply. Scion's steps for the
   inputs should fit; the bring-up before them is this phone's own.
2. **ABOX's capture side** for the 9820 (UAIF0, NSRC, WDMA). The speaker's
   path was brought up here register by register, and the 9810's register
   numbers do not carry over.

It is a round of its own: it shares ABOX with the speaker, which works.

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
silence it until the next boot; a wire of their bus held low is one of those
errors, and they are muted as soon as it is let go), and the plug-in's filters. Loud for long is
the case nothing here covers. Loading that firmware (the files are on the
phone's vendor partition, private like the Wi-Fi's) is the next step of the
audio, and the only one that makes these levels as safe as on Android.

The way back, without a new build of the drivers: `b2l_audio_top=0` (one
speaker), `b2l_audio_boost=0`, `b2l_audio_max=48`, `b2l_audio_gain=13`.

Test: `tests/test_audio_two_speakers.py` runs the service on two made-up
amplifiers, the bus followed wire by wire.
