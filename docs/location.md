# Where the phone is

Two ways: from the Wi-Fi networks around (iOS's own, with Apple's servers) and
from satellites (the BCM47752, the chip that is also the
[sensor hub](sensors-bringup.md)). Written on 23 December 2026 from the logs of
boot 150 and from iOS 27.2.1's own code (24B156); **none of it has run on the
phone yet**.

## From Wi-Fi

### What stopped it

`locationd` ran for the whole of boot 150 with one pid and Location Services
were on. Two things stood in the way, and its log shows both.

**No provider.** Eight times:

    @ClxWifi, supported, 0
    @ClxCell, supported, 0

It has a table of what each product can do (satellites, Wi-Fi, cell towers),
by the number MobileGestalt makes of `/product product-id` in the device tree.
Without that number the product is unknown, the table's answer is "nothing",
and every provider switches itself off. This port keeps the number out of the
registry on purpose, because backboardd ends when MobileGestalt knows the model
([audio](audio-bringup.md)); only audiomxd was told.

- `locationd` is told too now (`iokit/Kernel/arm/b2l_product_id.h`). With the
  iPhone17,2's number its table says satellites, Wi-Fi and cell.
- If it starts five times, each within 90 s of the one before, it is told no
  more until the next boot, and is as it was. (Scion sees it end up to three
  times at the start of a boot on its phones, then run for hours.)

**A scan asked too early.** It did ask for one scan in that boot, for another
of its clients (the guess of which place this is), 42.6 s after the kernel's
start, and got an error in the same millisecond:

    WifiScan, enqueue, placeinference, Normal, lowpri, 0, passive, 0, pending, 1
    WifiScan, execute, placeinference, Normal, flags, nda, n, 1, error, -3902

wifid's log of that millisecond says whose error it is: it took the request,
asked the kernel which channels the radio has (`APPLE80211_IOC_HW_SUPPORTED_CHANNELS`),
was told error 6, and gave up ("Device failed to return supported channels").
en0 is there from before launchd, but the radio behind it is brought up late on
purpose: until then the driver has no channels to name. In boot 150 it was given
to iOS at 61.1 s (between 51.7 and 62.2 s in the boots 142 to 150); at that
moment wifid notes "Updated supported channels", its own scans went through from
then on, and at 730 s locationd took two networks out of one of them with no
error and none too old.

- Nothing is changed for this. The error is true, and naming the channels
  earlier would only move the refusal to the scan itself.
- It passes: by its code locationd keeps no pause after a refusal of this kind
  (it does, 10 s, only after a scan that began and ended in error 6), so the
  next ask of any client goes straight to wifid.
- So **the same line before the radio is iOS's is expected** in the next boots
  too, more than once now that the provider runs. After it, it is a third
  obstacle, and the place to look is the scan's way, not the product's number.
  A scan of locationd's own with the radio up has not been seen yet.

The list a scan gives iOS has what a position needs: address, channel, signal
and age of every network. The question to Apple's servers needs no account.

### Scans while a network is joined

A scan asked with a network joined was answered with the list of the last scan
before the join, hours old. locationd would have found the phone where it was
then. It is a real scan now, made by the thread that owns the radio between two
frames (`bsd/net/b2l_wifi_air.h` has the rules):

- not in the first seconds of a link, not while frames pass, not two close to
  one another; a network not heard any more leaves the list by its age;
- a link lost within 10 s of such a scan, twice, ends them until the next boot;
- a leave, another network or power off goes first: a scan under way is called
  off, one not begun is taken back;
- asked for while the link is ending (iOS sees en0's link go down up to two
  seconds before the firmware has left the network), it waits for that end and
  is then a scan like any other. In that time a join of the same network is a
  real one too: before, it was answered "joined";
- CarPlay gains by it as well: it looks for the car's network while the phone
  is still on the one of home.

## The service in the place of gpsd

Told that it has a satellite receiver, locationd asks `com.apple.gpsd`. Apple's
own `gpsd` looks for a receiver of Apple's, ends after a minute without it and
is started again, for as long as the phone is on (seen by Scion on its S9).

`userspace/gnss27` is a library the kernel gives to `/usr/libexec/gpsd`
(`b2l_exec_devices.h`). It takes the program's place before its `main` and
answers locationd:

- **no receiver** (the case of every build as it is): "not initialized", START
  "not done", nothing else; it sleeps. locationd uses Wi-Fi;
- **a receiver**: it runs from START to STOP, and rests a minute later. A
  position is sent when the receiver has a valid one. A void sentence, one that
  calls itself estimated, typed in or simulated, and 0,0 are not positions.

There is no made-up position in it, not as a test either: Scion saw locationd
take a false one, move the access points around it to that place in its own
notes, and find nothing any more until its cache was deleted.

locationd has two clients for this service and chooses by its setting
`UseLegacyLibXpc`. The words of the older one are known, so
`userspace/b2l-gpu.c` sets it. It is read when locationd starts, so the first
boot of a new build may still use the other client, and the second boot counts.
The switch of Location Services is the owner's and is not touched.

## The fourth minute (round 173)

(Since round 177 locationd is no more ended there, from the second start of a kernel on: "From its first start" in [sensors](sensors-bringup.md).
The satellites are opened once.)

Boot 185, a morning with 45 minutes of CarPlay: "the position works in fits". The receiver was asked for between 93 and 149 s after the start
and never again. The same in every boot that has a log: some four minutes after the start this kernel ends locationd once, so that it starts again with the motion
sensors ([sensors](sensors-bringup.md)), and the library it then has writes its list of position providers. That list said Wi-Fi alone: right in
round 144, before there was a receiver, and never looked at again. From then on `@ClxGps` was not there, gpsd heard nothing, and the only positions
were those of the networks around, which in a car without the internet are few.

The bits of the list, by who reads them in locationd of 24B156: 0 the cells, 1 Wi-Fi, 3 the satellites, 4 an accessory's position, 8 places to be told
about, 10 the joined networks' own places, 13 and 15 what every iPhone has. It is `0xa51a` now, an iPhone's without the cells.

**The car's own position** hangs on the same list. The owner's car says in CarPlay that it can give one, 26 times that morning (ExternalAccessory: `support 1`);
iOS asks for it together with the satellites, so nobody did (`areLocationAccessoriesEnabled` went to 1 only before the fourth minute). To be seen in the
next drive: `startLocationInformation` without `skip`, and `AccessoryObserver`.

The car's position works since build 162 (boot 187): one a second for the whole trip, 10 m of accuracy by the car's word.

**The phone's own receiver did not come back** (round 174). The list was right, and the restarted locationd then wrote
`Constructing CLGnssUnknownDevice`: which kind of receiver there is hangs on the hardware type, and 0x20, the type the motion library writes for
the sensors, is of a device without one. The first locationd works its type out from the model and has gpsd, so for four minutes all was well.
Round 174 told locationd 0x23 ([sensors](sensors-bringup.md)): the same sensors as HID services, with a satellite receiver beside the modem.

**And with 0x23 it ended itself every four minutes** (boot 189, 15 times in an hour, "Heartbeat underflow; going to crash now"). The thread that makes the
satellites' provider stood still from its start: its last words are `Constructing CLIceController`, and then libARI's "Creating XPC client" and "Registering
AriHost actors". Which controller of a modem is made hangs on the type too; that one waits in its constructor for the radio's own service of CommCenter,
which never answers on this phone. The model's own type makes another ("Eureka"), which does not wait: so again all was well for the first four minutes.

0x9c since round 175: the receiver, and no modem at all. This time not only the 66 places that read the type were run for every type, but whatever hangs
on their answers was followed through its callers. Against 0x20, under which locationd lived for hours: six questions change to what the model's own type answers,
the assistance position is not fed, two flags to gpsd and one more notice of the telephone's. It does not know by itself whether there is a compass and
looks for a service of that name, so that answer is written down as well. The apps keep 0x20.

What is still not known is whether the receiver finds a position in the open: no log has one yet.

## The first position after a start (round 177)

The Weather widget said "Not available" after a start, for hours. In boots 190 and 191 it asked for the position from the 81st to the 110th second,
three times, was told that there is none, and asked again two hours later. The first position came at 152 and 127 s.

- locationd keeps no position from one start to the next, and nothing here makes one up. What it keeps is where the networks are: the first position came
  30 ms after the first scan that heard a neighbour, without a question to Apple. The phone's own network is not one that Apple knows.
- Its scans hear the neighbours seldom: three channels, one beacon's time on each, with the radio going back to its network in between. Seven scans of
  that kind in boot 190 up to the 136th second: the own network and no other.
- So in the first five minutes a scan that only listens, of at most four channels, goes through them three times (`b2l_air_passes`), when no more passes
  on the link than a scan of nine channels is allowed. `b2l_air_again=0`: once, as before.
- Before the 90th second there is no scan with a network joined, nor in the first 20 s of a link: that rule is for CarPlay and stands. So the widget's first
  question still fails, and it is the later two that this is for. If they fail too, it asks when iOS next reloads it.

To look at: `mode 26: scan N with the network joined: done after 1200 ms (..., 9 channels asked ...)` with more than one network in it, and in iOS's log the
time of the first `@ClxWifi, Fix, 1`.

## From satellites

### What the chip can be asked for

| Way | What is known | Verdict |
| --- | --- | --- |
| Positions from the engine in the chip, as NMEA sentences in the hub's log | Scion has it running on the S9: started, searching, a GGA and an RMC every second. No satellite was ever measured in full and no position came, under the open sky either | can be asked for; a position is unproven |
| Raw measurements for a solver of our own | the chip's messages with measurements are not understood by anybody in public, and a solver also needs each satellite's orbit, from the same unread messages | no solver was written: there is nothing to feed it |
| The vendor's own program on the host | on Android the ordinary navigation is made there: the S10's `gpsd` holds the position engine and the reading of the satellites' orbits, and uses the chip's own engine beside it, for when the phone rests. Scion's S20 has real positions, with Samsung's unmodified `gpsd` in a virtual machine | works, closed; not for this port |

So the first way is here, on since round 151 (`b2l_gnss=0` turns it off). What it gives today is
the log of how far the receiver comes: searching, satellites found, measured,
used.

### What is missing in the phone's own file

The receiver's baseband runs software that is loaded at every start (26 KB).
The hub's program has a place for it, and on this phone that place holds a stub
of 432 bytes: checked in the owner's own `bcm47752_shub.patch`. The real one is
inside the vendor's `/vendor/bin/hw/gpsd`. `scripts/attach-gnss-esw.py` finds it
there and writes it into a slot of the private image
(`bsd/dev/ssp/b2l_gnss_slot.h`), like the hub's program and the Wi-Fi's:

    python3 scripts/attach-gnss-esw.py --gpsd /private/gpsd --check
    python3 scripts/attach-gnss-esw.py --boot boot-private.img --gpsd /private/gpsd --output boot-private-gnss.img

Run with `--check` on this phone's own `gpsd` it finds the three pieces, 528,
25844 and 12 bytes: the shape Scion found in the S9's. The program calls itself
Samsung's build for the S10 family and its chip a "47752 B0".

### The kernel's part

`/dev/hakios-gnss` (`bsd/dev/ssp/b2l_shub_gnss.h`, after Scion's
`hakios.ssp_gnss.c`) does not exist with `b2l_gnss=0`. The hub it goes through
gives the phone its rotation, compass and barometer, so:

- one program may open it, `gpsd`, once at a time;
- nothing is sent before the hub has run for 180 s, and one call at a time;
- only the calls the receiver's start needs pass: the pin of the antenna's
  amplifier, four kinds of the hub's log, the receiver's stream and messages,
  four words of its debug interface. Anything else is refused before the hub
  sees it (Scion found that some calls hang it, and that too many kinds of log
  at once end it);
- a hub that falls while the receiver is in use is started again without it,
  and the receiver is over until the next boot;
- when the program goes away the hub's thread ends the search itself;
- the hub's text can hold positions: with the receiver in use it goes to the
  program and no more to the kernel's log, and the program logs counts.

### The receiver's start

`userspace/gnss27/gnss_receiver.c`, in Scion's order: the amplifier's pin, the
hub's log, the stream; the engine to PASSTHROUGH and the software written into
the baseband through its boot ROM, in 28 blocks, each checked by a sum and a
CRC; the engine to IDLE and ON; the search. About 20 s. Three starts that fail
one after the other are the last ones. The radio table the S9 needs cut short is
left as it is: this phone's program has another one, at another place.

Without the software in the image the engine is only
asked for its state, once, when locationd looks for a receiver and the hub has
run long enough; the answer is a line in the log.

## Boot arguments

| Argument | |
| --- | --- |
| `b2l_product_id` | who is told the product's number: 3 audiomxd and locationd (default), 1 audiomxd, 2 locationd, 0 nobody |
| `b2l_wifi_air` | 0: a scan with a network joined is answered from the old list, as before |
| `b2l_air_again` | 0: a scan that only listens goes through its channels once in the first five minutes too |
| `b2l_gnss_ios` | 0: Apple's gpsd is left as it is, and locationd's setting is taken away |
| `b2l_gnss` | 0: the satellite receiver is left alone; default 1 since round 151 |

## What to look at

In the kernel's log:

- `B2L LOCATION: locationd reads /product product-id`, once or a few times;
  `it is told no model any more` means it kept ending;
- `B2L LOCATION SEED:` with `error=0`, and
  `B2L DEVICES: library selected for /usr/libexec/gpsd`;
- `B2L WIFI STA: a scan asked while a network is joined:` and
  `mode 26: scan N with the network joined: done after X ms`; a link lost
  after them is said too;
- the lines of `B2L SHUB: the satellites:`.

In iOS's log:

- `@ClxWifi, supported, 1` where it was 0; a `#gpsd,status` line with
  `device_init,0`;
- `WifiScan, execute, ... error, 0`, then `WifiScan, addAps, ... returned, N`
  and answers of the location servers. **`error, -3902`** is expected before the
  kernel's line `the radio takes iOS's requests now` (about a minute after the
  start) and not after it: then look at wifid's lines of the same millisecond;
- `b2l-gnss`: `in the place of gpsd: ...`, `locationd is connected`, each
  START and STOP with its answer; with a receiver, a line of counts a minute;
- the pid of locationd, the same from the first minutes on.

On the phone: Maps with the arrow's button shows a blue circle some tens of
metres wide indoors; Weather offers the place where one is.

## Tests

`tests/test_product_id.py`, `test_wifi_air.py`, `test_gnss_pipe.py` (the device
on the driver of the hub, against the made-up hub of `tests/ssp`, with twelve
broken variants), `test_gnss_slot.py`, `test_gnss_service.py` (the service's
words read back, its answers, and the receiver's start against a made-up
baseband); `test_exec_devices.py` and `test-lwcr.py` for the library's way in.
The scans with a network joined, and the ones asked for as its link ends:
`test_wifi_sta.py` (the station side), `test_wifi_gen1.py` (the radio's).

## Not here

- A position from satellites. See the table above.
- Help for the receiver (time, orbits, a rough place): locationd offers it, and
  what this engine takes is not known. It is answered "not done".
- Cell towers: there is no modem.
