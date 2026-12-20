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
  are answered with it (`b2l_product_id_for`, patch 0080; `b2l_product_id=0`
  for nobody). ios-b1lte found that backboardd ends when MobileGestalt knows
  the model.
- The scheduler's smallest realtime computation is 40 us instead of 50
  (patch 0080): the phone's counter runs at 26 MHz and iOS's audio thread asks
  for 1200 ticks.

`b2l_audio_ios=0`: no device and no plug-in. Not here yet: the microphones
(ios-b1lte's `B2LMic.h` needs its PMIC code), the earpiece as a route of its
own, Bluetooth audio (it stutters there), haptics.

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
