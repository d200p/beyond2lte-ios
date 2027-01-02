# The errors in iOS's own log

Round 174, boot 187: six and a half hours of iOS 27.2.1 with a car, the cameras and an evening on the table, 122,994 lines marked error or
fault. They were grouped by who writes them and what they say, and each large group was followed to its cause.

## Ours, and changed

| Lines | Who | Why | Now |
|---|---|---|---|
| 23,446 | airplayd, all through CarPlay | our encoder library handed on a setting that iOS's own encoder has not, ten times a second, and then read them all again | refused here from the second time, nothing read again (`b2l-vtenc-car.c`) |
| 5,076 | the kernel (`virtual-memory`), about cameracaptured and others | iOS 27.2.1 asks `host_statistics64` with a longer structure than the published source has. The answer was right, and an error was written each time | written for apps that are not Apple's only (`patches/0113`) |
| 4,941 | thermalmonitord | `AppleSMC` opened for powerd alone | it takes the groups of temperatures, and keeps them (`b2l_smc.h`) |
| 216 | wifid | which bands more the country allows (423) was refused | answered: none, the radio has no 6 GHz |
| 180 | PerfPowerServices | four counts of the memory compressor's thread, not in the published source | counted (`vm.compressor.swapper.wakeups`) |
| at each start | deleted, mobileassetd, milod, locationd and others | no `disk0` in the registry, and spaceattributiond never started | both there since round 177 ([iPhone Storage](apfs-data-volume.md)) |
| - | the kernel's log | the end of a scan's list was counted as a refusal, four lines each time | not counted |
| - | locationd | `CLGnssUnknownDevice`: the phone's receiver never opened | [location](location.md) |

## Of parts that this phone has not

Each asks again and gets the same truthful answer; nothing waits for them.

(In the kernel's own log, at every start: `low swap: failed to create swapfile`. The first try comes a moment before the data volume is there. It
is made again when it is needed.)

- An Apple account, a push token, iCloud's keychain: findmylocated, identityservicesd, cloudd, akd, wifid's nearby sync, networkserviceproxy.
- The Secure Enclave: ctkd, coreauthd, akd's keys, "volume does not support data protection" from SQLite.
- An NFC chip with a secure element: nfcd, passd. A telephone line: CommCenter. The Neural Engine: mediaanalysisd, MarketplaceKit in cameracaptured.
- Two of the iPhone's thermal sensors, `Tarc` and the storage's: thermalmonitord, 9,876 lines. A made-up value could have iOS slow the phone down.
  Round 177: half of them. iOS's list of sensors (`/System/Library/ThermalMonitor`) says of `Tarc` what to take when it has no reading, and takes
  it silently from a service that is there and gives none: such a service is there now (`B2LHIDHeat.h`; `b2l_hid_tarc=0`). For the storage's it
  has no such word, and this flash tells no temperature: that line stayed until round 181, one every five seconds. Since then the storage's sensor
  is the board's thermistor beside the processor, where the storage is (ADC channel 0, the stock tree's table; 26.0 C in the recovery): measured, of
  the board there and not of the inside of the flash. iOS's list marks it `infoOnly`: no limit of iOS's follows from it. `b2l_hid_nand=0`.
- The motion coprocessor. locationd's "Failed to configure motion coprocessor" (593 lines of 990,000 in boot 190) is one line each time a client comes or
  goes, not a timer; a service that takes the settings and never answers would be a lie, and iOS would wait for it. "Unsupported HW type" (465) is
  CoreMotion and CoreLocation in the programs that do not have our library: they work the type out from the product's name, which is kept from them
  because backboardd ends when it knows it. For them it means no motion sensors. The library in some fifty services would silence it, for the memory
  of fifty libraries: not done.
- Apple's own graphics driver (`setGPURole`), the filters Apple's Bluetooth chips have in their firmware.
- Samples of the lens's place with each picture: cameracaptured, `FigMotionProcessingUtilities.c`. The list is given empty, which is the truth.
- Round 179, sound and pictures. audiomxd, once a start: no `ApplePPM` (the budget of power between loudspeakers, motor and processor), no always-on
  processor for "Hey Siri" (`setup AOP`), no `stereo-sound-recording` in the device tree (films ask for it through `film_sound.h` instead). videocodecd,
  cameracaptured: no `AppleAVD`, `AppleProResHW`, `AppleAVE2Driver`, `AppleJPEGDriver`, `AppleM2ScalerCSCDriver`; iOS decodes by itself or with this port's decoder.
- audiomxd, `HALS_IOStreamDSP ... failed to run DSP`, 47 a second while the loudspeaker plays: the iPhone's loudspeaker graph wants twelve channels that
  its amplifiers send back, and is given two, silent. The sound goes past it. Feeding silence to a graph that guards a loudspeaker by what comes
  back was not tried.

## Written or worked at each start, and not ours (round 177)

- audiomxd, some 116 MB: libAudioDSP compiles every one of its neural networks (22 here, `compiling "..."`) into its temporary folder each time audiomxd
  starts, at the lowest priority, 30 s of one processor. It does not look whether they are there. The same on an iPhone.
- mobileassetd, 63 to 78 MB in the first two minutes of boots 190 to 192: beside it Apple's catalogues are asked for again. Not by the way of clones: all the copies made
  in their place by then were 10 MB, so `clones on` does not save these. Which files they are was not found out.
- The heavy half hour. Boot 192, display off: with the cable the processors worked 178 s of 363 (of one processor's time), from the moment it was pulled out 215 s
  of 1270, and of photoanalysisd, cloudd, logd, signpost_reporter, amsengagementd and ecosystemanalyticsd none was among the first eight of any of those half minutes. iOS
  keeps that work for the cable by itself, and what it is told of the cable is true. Left on the battery: dasd (18 ms a second), wifid (18), akd in
  bursts for want of an activation (9), PerfPowerServices (8). Nothing was changed.
- `com.apple.intelligenceflow.toolbox.update` starts every five or six minutes for as long as the phone is on (49 times in boot 190, 67 in the 7 hours of boot 202) and
  is given back unfinished, about a second each time. Followed to the end in round 183. intelligenceflowd makes two lists in which to look by meaning, of tools and of their
  values. For the first the network is missing (`com.apple.if.planner.tool_retrieval.base`, which has not come to this phone); for the second it asks mediaanalysisd,
  which cannot open its own (`md8-text-encoder`, made for Apple's Neural Engine only). Whatever the reason, a job that failed is given back with "again in 300 s", a number in the code
  (`setTaskExpiredWithRetryAfter:error:`): no answer of "not available" ends it. That the phone is not eligible is said already ("Device ineligible. Not updating toolboxes"), and
  the job does not ask for it. It asks for one thing only, the feature flag `IntelligenceFlow/Linwood`, Apple's own switch for developers, and with that off
  the service takes nobody's questions at all. So: numbers made up, or the whole service off, or this. Left.
- The voices (`SiriAUSP`, `MauiAUSP`, `KonaSynthesizer`, `MacinTalkAUSP`), ended by launchd (namespace 7, code 3) 25 times in the first 76 s of boot 197: too slow, not
  refused. launchd gives an extension 5 s to open its door (`ExtensionWatchdog` in its own settings), and all 25 were ended 5.03 to 7.34 s after they were
  launched, none sooner. axassetsd asks for the four of them while everything starts: "Hello, I'm launching" came after 1.9 to 4.9 s there, and after 0.14 to
  0.24 s on a quiet phone (boot 175, 1381 s). It asks again until they stand; from 77 s on they stayed, 26 hours. No line of the kernel (`B2L MISS`, the
  sandbox) names them. The list of voices is whole at some 108 s: 112 of `KonaSynthesizer`'s, which need no download, and 73 of Siri's; `MauiAUSP`,
  `MacinTalkAUSP` and `SiriAUSP` bring none. Nobody has heard one of them on this phone yet. Left: launchd knows a longer time for
  one service (`_LaunchWatchdogTimeOut`), which would have to be written in the system volume.

- MobileSafari, `ExcUserFault` with WEBKIT, code 0 (2 January 2027, build 168): not a crash. WebKit counts for Apple which of Apple's own programs still touch the old
  `WebView`: `+[WebView initialize]` asks `shouldOSFaultLogForAppleApplicationUsingWebKit1()`, writes "WebView initialized" and a report, and goes on. Safari comes by there when
  it asks whether an address can be opened (`+[_SFNavigationResult resultOfLoadingRequest:...]`, `_canHandleRequest:`), at most once for each start of it. The same on an iPhone.

## Not followed to the end

- symptomsd's "Wi-Fi LQM Asystole": found in round 175 (`wifi-bringup.md`): the messages came, and stopped with the display off. To be seen on build 164.

## Round 179: what goes round in the dark

Boot 197 (build 166), 1 h 35 min of the night with every line kept, each line with its numbers taken out and counted. What comes more than 300 times
an hour, and why:

| An hour | Who | Why | Now |
|---|---|---|---|
| 1,800 rounds of eight requests | airplayd, answered by wifid | AirPlay's browser waits for the interface with the part "awdl" | `awdl0` is found ([power](power.md)) |
| 713 | wifid, answered by securityd | is iCloud's keychain on? Nobody is signed in, which iOS takes for "not known" and asks again in five seconds | the truth, left |
| 720 | wifid | its own look at the data used, every five seconds | iOS's own |
| 347 | launchd | spaceattributiond started every ten seconds | round 178: the volume can tell a clone, and the program stays |
| 704 | thermalmonitord | the storage's temperature, which this flash does not tell | the board's thermistor beside it, since round 181 |
| 20,000 lines, in five minutes of each half hour | networkserviceproxy, akd, adid, ctkd | tokens of Apple's relay, asked of Apple for a device that can prove itself and an account | neither is here; iOS's own half hour |
| 2,500 lines | modelcatalogd | the language models' catalogue, read twice in that time | the models are not on the phone |
| 61 | analyticsagent, answered by locationd | a place asked for once, given up after ten seconds, asked again: no place comes in that time | open: why it does not |

And of the radios, each followed to its cause:

- symptomsd, "Failed to post LIM kernel metric" and "Wi-Fi loaded LQM event": iOS's own analytics do not want that event. Nothing is lost.
- bluetoothd, "Failed to add rule", "addScanFilterByUUID failed": filters that Apple's chips have in their firmware. The scan begins right after, and bluetoothd filters by itself.
- bluetoothd, "Invalid size 68 for serviceData": a device nearby whose advertisement is longer than iOS takes.

## Round 179: everything the kernel refuses

All the calls of IOKit, `sysctl`, `fcntl`, `fsctl`, `ioctl` and their kin in iOS's libraries and in 593 of its programs were listed (24B156), and put beside what the
kernel counts as asked in vain (boots 171 to 197) and the errors iOS itself writes. What was ours is changed: the volume's answers
([APFS](apfs-data-volume.md)), several pieces read ahead in one call (`patches/0119`), `awdl0`, an open network's name, Reduce White Point
([display](brightness-bringup.md)), the NFC reader's device ([NFC](nfc.md)), the headphone jack. What stays refused, and is the truth:

| Asked | By | What iOS does then |
|---|---|---|
| The key store's calls 0x2b, 0x39, 0x5d, 0x6b, 0x87, 0x8b, 0x8e | ctkd, keybagd, bluetoothd, securityd | keys inside Apple's security chip, a watch's session, statistics: each goes on without |
| System calls 432 and 483 | symptomsd, and those asking for macOS's integrity settings | an iPhone's own kernel is built without the first (`config_audit`) |
| The preboot and xART volumes, keys of single files, the kernel's own authentication of the system, snapshots' sizes, defragmentation | dyld, launchd, apfs_iosd | go on without |
| `hw.perflevel2`, `vm.ecc`, `kern.exclaves`, `security.mac.image4` | several | there is no third kind of core here, no such memory, no such world beside iOS |
| Short samples of every stack | UserEventAgent, 54 times in seven boots | statistics for Apple |
| Room set aside before a file is written (`F_PREALLOCATE`) | the unpacker of downloaded assets, 257 times in a day | writes all the same. Ours to write one day: blocks that were given and never written must not be read |
| A sandbox extension given back that was never had (22) | PosterBoard | nothing: it has no token, and says so in the line before |
| "Failed to issue generic sandbox extension" | tccd | nothing: where one of its two kinds is wanted it writes this for the other, by its own code. (With `B2L EXT ISSUE: ... error=28` in the kernel's log beside it, until round 180, it was true: [the table was full](sandbox-policy.md#extensions-round-180)) |
| The list of priorities of a program that has just ended | PerfPowerServices | the next one |
