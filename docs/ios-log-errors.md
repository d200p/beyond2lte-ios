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
  has no such word, and this flash tells no temperature: that line stays, one every five seconds.
- Apple's own graphics driver (`setGPURole`), the motion coprocessor, the filters Apple's Bluetooth chips have in their firmware.
- Samples of the lens's place with each picture: cameracaptured, `FigMotionProcessingUtilities.c`. The list is given empty, which is the truth.

## Not followed to the end

- symptomsd's "Wi-Fi LQM Asystole": found in round 175 (`wifi-bringup.md`): the messages came, and stopped with the display off. To be seen on build 164.
