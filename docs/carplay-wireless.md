# Wireless CarPlay on the S10: what it takes

Status: started in round 128 (20 December 2026). Nothing of it has run on the
phone or met a car yet. This is the map: every step of a wireless CarPlay
session, what iOS uses for it, and what this port has, has not, or does not
know yet.

Wired CarPlay is not part of this. The phone's USB is the port's own serial
console; iOS's USB device stack has no controller here.

## How a session comes to be

From Apple's own session for car makers (WWDC 2017, 717, "Developing
Wireless CarPlay Systems"), with the names of the messages from published
research on the protocol, and from the strings of iOS 27.2.1's own programs:

1. **Bluetooth pairing.** The car is discoverable and says in its inquiry
   response that it has CarPlay. Secure Simple Pairing.
2. **iAP2 over Bluetooth.** The accessory protocol: link, then the phone
   checks the car's certificate (the car is authenticated, the phone is
   not), then the car says what it is. iOS asks the user whether to use
   CarPlay with this car.
3. **Wi-Fi credentials.** The phone asks over iAP2
   (`RequestAccessoryWiFiConfigurationInformation`); the car answers with
   its access point's name, passphrase, security and channel.
4. **The phone joins the car's access point.** 5 GHz is what Apple asks car
   makers for; 2.4 GHz is allowed, with Bluetooth then off for the session.
5. **Bonjour.** The phone advertises its CarPlay control service on that
   network ("CarPlay Control advertising for Wi-Fi UUID" in CarKit); the car
   finds it and asks for a session.
6. **The session.** AirPlay, with the phone as the sender: the phone
   connects to the car's receiver and checks its certificate again. iAP2
   moves onto this link, and the phone tells the car to drop Bluetooth.
7. **Streams**, all over Wi-Fi: the screen (H.264, HEVC with newer cars),
   audio both ways (the car's microphone is the one Siri and calls use), and
   the car's touches, knobs and buttons as HID reports.

## What does it on the phone

All of it is on the phone's disk or in its shared cache (looked at on
20 December): `carkitd`, `caraccessoryd`, `accessoryd`, `iapd`, `iapauthd`,
`airplayd`, `videocodecd`, `CarPlay.app`, `CarPlaySettings.app`,
`CarPlaySetup.app`, `CarPlayTemplateUIHost.app`, and the frameworks CarKit,
CarPlayServices, CoreAccessories, AccessoryiAP2Shim, AirPlaySender,
MediaToolbox. In boot 128 `carkitd`, `accessoryd` and `airplayd` ran until
the shutdown.

iOS's own kernel has little that is CarPlay's: its hardware video encoder
has a usage mode for AirPlay, its USB stack knows a CarPlay device (wired),
and `com.apple.private.set-carplay-mode` is an entitlement of
`kern_resource.c`, which is XNU's and ours too. A wireless session is the
work of the programs above.

## Step by step: what this port has

| Step | iOS needs | Here |
| --- | --- | --- |
| iOS offers CarPlay at all | MobileGestalt `car-integration`, `iap2-protocol-supported`, `assistant` (Siri: CarPlay does not start without it) | Missing until round 128: each is the presence of a property in the device tree's `/product`, and the log of boots 127 and 128 has them among the lookups that found nothing. **Boot 129: CarKit's own log says the device is CarPlay capable** (boot 128's said it was not), and `airplayd` no longer says CarPlay is not supported |
| The row in Settings | **General > CarPlay** (not the first page). CarKit's preferences show it when the device is capable (the answer above: `car-integration` in `/product`, or a debug switch), the vehicle interface is allowed (a restriction, off by default) and the phone is not in lost mode | Boot 129: capable; no line about a restriction or lost mode; Settings logged nothing from CarKit in that boot, so the General page was most likely not opened. Not seen yet |
| Bluetooth pairing | classic Bluetooth, Secure Simple Pairing | Works (boot 128: the owner paired a phone) |
| Low energy roles | `bluetooth-le` | Given in round 128. Boot 129: Bluetooth is no longer struck out in Control Centre |
| iAP2 over Bluetooth | RFCOMM data through bluetoothd, `accessoryd` | Not known: no data connection has been tried. The Bluetooth worker counts data packets from round 128 on. Boot 130: `accessoryd` starts, opens its Bluetooth matching service, and says it finds no platform plugin; `carkitd`'s errors in that boot are the ones of bluetoothd dying again and again after Bluetooth was switched off (round 130 has the fix) |
| The car's certificate | `iapauthd` and Apple's roots, all software | Not known. Boot 130: `accessoryd` asks at start for the phone's *own* accessory identity certificates and gets none (no activation, no key from a secure element). Whether a car asks the phone to prove itself that way is not known; the classic check is the phone checking the car |
| Joining the car's network | `carkitd` asks `wifid`; a WPA2 passphrase, the channel given | A join asked by iOS with a passphrase works (mode 26). `wifid` had 174 requests refused by this driver in boot 128. Round 130 has their names from iOS 27's own table (below): states told to the driver and statistics asked of it, none of them a step of a join. `ACCESSORY_STATE` is among them, twice; what a real driver does with it is not known |
| Low latency Wi-Fi | `wlan.lowlatency` in the device tree's wlan node | Not claimed: the driver has no such mode |
| Bonjour, the control service | mDNSResponder, `airplayd` | The network stack works; not tried |
| The session, its keys | AirPlaySender, corecrypto | Software; not tried |
| The car's display | Core Animation's virtual display (`FigInstallVirtualDisplay`), drawn by the window server | Not known. It is drawn through this port's Metal like every other display; mirroring to an AirPlay receiver takes the same path and can be tried at home, hence `display-mirroring` in round 128 |
| The screen's encoder | VideoToolbox H.264; on an iPhone the AVE hardware | **No hardware encoder here, and none is asked for.** iOS's software H.264 encoder registers itself, and the processor that encodes a screen for mirroring and CarPlay does not require hardware (round 130, below). Screen Recording on the phone confirms it or not. HEVC has no software encoder registered in iOS 27; round 130 registers Apple's own in `videocodecd` |
| Scaling, colour conversion | the scaler driver, or software | No scaler driver (`AppleM2ScalerCSCDriver` is looked for and not found); VideoToolbox has software for it |
| Audio | CarPlay routes in `audiomxd`, AAC or Opus in software | Not known; `audiomxd` asks for `car-integration` at start |
| The car's touches | AirPlaySender makes a **virtual HID device** from the car's descriptor ("Created virtual HID device") | Missing until round 130. Now `IOHIDResource` is in the kernel (`hid/B2LHIDResource.h`): a device made by user space is an event service, and its reports become touches, keys, scroll and knob events (`hid/b2l_hid_report.h`, tried on a computer with descriptors written from the HID specification). In the car (boot 152) the touch screen and the buttons were made; the property AirPlaySender then sets on them was refused, and that ended the session: corrected in round 145, to be tried |
| The car's location | iAP2 location messages to `locationd` | Not needed for a first session |

## Order of work

1. **Round 128.** The four properties in `/product`. After the boot: is
   there General > CarPlay in Settings, is there Screen Mirroring in Control
   Centre, and what does the log say the programs above look for and do not
   find (`B2L MISS` names the program).
2. **The encoder and the display without a car.** Screen Recording from
   Control Centre asks VideoToolbox for an encoder with no network at all:
   it says whether the software H.264 is taken. Mirroring to an Apple TV, a
   Mac or a television with AirPlay adds the virtual display, but may stop
   before it: AirPlay to such receivers has a FairPlay step CarPlay does
   not have (a car is checked by its own certificate), and FairPlay's
   kernel driver is one of the things looked for here and not found
   (`com_apple_driver_FairPlayIOKit`, by `lskdd` again and again).
3. **A car.** Pairing from Settings > General > CarPlay; how far it gets is
   in the Bluetooth sums and in `B2L MISS`.
4. **The encoder**: read in round 130 (below). Nothing to add for H.264
   unless step 2 says otherwise.
5. **The virtual HID device** in the kernel: written in round 130 (below).
   A car, or any program that makes a virtual HID device, says whether it
   holds.
6. What the car's side shows that nothing here could foresee.

## Seeing what iOS's own programs say

The kernel's log has what this tree's code says and what the kernel refuses
(`B2L MISS`). What `carkitd`, `accessoryd`, `airplayd`, `bluetoothd`,
`videocodecd` and `wifid` say themselves goes to iOS's own log, on the
phone's disk (`/private/var/db/diagnostics` and `/private/var/db/uuidtext`).
Round 121 read it once: both folders copied from TWRP, put together as a
log archive and read with `log show` on the Mac. From boot 129 it is read
on the PC, without the Mac: the files of the boot are copied from TWRP
(read only) and decoded by a reader written here for the purpose, which
stays outside this repository with the copies (they are Apple's programs'
words and the owner's data). It takes the `tracev3` files, their LZBITMAP
chunks, the `uuidtext` files for the message texts and the shared cache for
the names; lines are picked by process, by library and by text. A CarPlay
attempt is read that way.

## Where the facts are from

- The device tree of the iPhone17,2 in the firmware file already on the
  owner's disk (`DeviceTree.d94ap.im4p`, decoded with `tools/dt/lzfse.py`
  and `dtparse.py`, both written here; the decoded tree is Apple's and stays
  outside this repository). Its `/product` has 100 properties.
- The strings of `carkitd`, CarKit, AirPlaySender, MediaToolbox, QuartzCore
  and VideoToolbox of 24B156, and of iOS's kernel. Logic only is written
  down here.
- <https://developer.apple.com/videos/play/wwdc2017/717/> for the sequence
  and the car's side.
- <https://www.oligo.security/blog/pwn-my-ride-exploring-the-carplay-attack-surface>
  for the iAP2 message that carries the credentials and for which side is
  authenticated.

## Boot 130: the row is there

With build 122 the owner sees CarPlay in Settings. The capabilities declared in
round 128 are therefore taken on screen too, not only in CarKit's log. Next,
in this order: the video encoder (Screen Recording says whether the software
H.264 is picked), the virtual HID device in the kernel, a car.

## Round 130: the encoder, the virtual HID device, what boot 130's log says

### The encoder

Boot 130 had 135 failures of encoder selection in `videocodecd` (-12908, and
-12782 for the tile session). They are not H.264 and not CarPlay: every one
is a request for 'hvc1' from the widget process, which saves its pictures as
HEIC. What the binaries of 24B156 do:

- `H264SW.videocodec`'s registration function does register a software
  encoder for 'avc1' (once, with a creation function and a dictionary).
- `VCPHEVC.videocodec`'s registration function for the encoder is empty in
  this iOS, although the function that makes an HEVC encoder is still there
  and exported. So no software HEVC encoder exists unless someone registers it.
- MediaToolbox's screen processor (the one mirroring and CarPlay use) builds
  its encoder specification without requiring hardware: it says which session
  the encoder belongs to and that the client process must not encode, then
  sets usage, latency and colour. A software H.264 encoder satisfies it.
- AirPlaySender has a switch for HEVC as CarPlay's stream type; H.264 is the
  stream a car is guaranteed to take.

So for CarPlay's video nothing is missing by what can be read; Screen
Recording on the phone is the test. For the widgets, `userspace/b2l-vtenc.c`
is put into `videocodecd` (and only there) and registers VCPHEVC's own
encoder for 'hvc1' with VideoToolbox, saying it is software. `b2l_vtenc=0`
leaves it out; a `videocodecd` that dies four times in quick succession loses
it for the boot.

### The virtual HID device

`hid/B2LHIDResource.h` has the interface IOKit speaks, read in Apple's
published IOHIDFamily and checked against iOS 27's IOKit: the service
`IOHIDResource`, opened with type 0 by an entitled process; method 0 makes
the device from serialized properties (with its report descriptor), 1 ends
it, 2 is a report (also asynchronous), 4 announces it; a shared queue the
client must be able to map. What an iPhone builds as three objects (device,
interface, event driver) is one object here: the device is the event service.
The kernel never asks such a device for a report, so the queue stays empty.

`hid/b2l_hid_report.h` is the event driver's part: the descriptor is read
into a table of fields, and each report becomes

- touches: one contact for each digitizer collection that has X and Y
  (finger collections, or the touch screen's own collection), touching by tip
  switch, touch or button 1, named by contact identifier, limited by contact
  count, at most ten at once, each keeping its place while it is down;
- keys: bits and arrays of the keyboard, consumer, telephony and camera
  pages and the generic desktop's system keys, told once per change;
- scroll: wheel and dial, Z, AC pan;
- for a multi-axis controller (the knob): six axes from -1 to 1 and a button
  mask.

A device that ends lets go of every finger and key first. The log says, in
lines beginning `B2L HID RES`, who made a device, the names of its properties
(never their values), the descriptor itself in hex, what the table holds, and
counts of reports and events. `b2l_hid_resource=0` leaves the service out.

`tests/test_hid_report.py` runs the reader on a computer: six descriptors of
the kinds a car sends, the limits of every table, and random descriptors and
reports under the sanitizers. Writing it found three real faults (a sum of
scrolls that could overflow, a shift of a negative number, and more than ten
contacts in one report written past the table), all fixed and each with its
test.

Not known: which properties CarPlay puts on its device to say which display
the touches belong to. They are passed through untouched, so the first
session's `B2L HID RES` line with the property names says what there is.

### What boot 130's own log says of CarPlay's programs

- `airplayd` makes its three CarPlay helper sessions at start (session over
  Wi-Fi or USB, Bonjour over USB, Bonjour over Wi-Fi), with one property it
  asks of the car manager not found.
- `accessoryd` starts, listens for Bluetooth and cable accessories, finds no
  platform plugin, and cannot get the phone's own accessory identity
  certificates (see the table).
- Many daemons, `carkitd` and `bluetoothd` among them, are told by `tccd` that
  it cannot make an identity for them for the Bluetooth permission, because
  they are plain programs and not bundles. The same programs sit at the same
  paths on an iPhone, and Bluetooth works here for the ones that use it, so
  this is probably the same there; not proven.
- `B2L MISS` names two services these programs look for and do not find:
  `IOAccessoryManager` (the port's accessory manager, for cables) and
  FairPlay's kernel driver.

### The Wi-Fi requests, named

iOS 27's IO80211.framework has a table of the names of all 591 request types
in the order of their numbers (`tools/dt/iocnames.py` outside this repository
reads it). With it the requests this driver refused in boot 130 have names.
Told to the driver: `EXTERNAL_POWER_STATE` (33 times in the first 800
requests), `HEARTBEAT` (21), `APP_STATE` (19), `DISPLAY_STATE` (8),
`IPV6_PARAMS` (6), `INTERFACE_SETTING` (5), `MIMO_CONFIG` (4),
`ACCESSORY_STATE` (2), `DHCP_RENEWAL_DATA` (2), and once each
`REAL_TIME_3PARTY_APP`, `DEVICE_ORIENTATION`, `ROAM_PARAMS`,
`INFRA_ENUMERATED`, `IPV4_PARAMS`, `FASTLANE_PROFILE_STATE`, `POWER_PROFILE`,
`MOVING_NETWORK`, `HOST_AP_MODE`. Asked of it: `POWER_DEBUG_INFO` (21),
`PHY_MODE` (12), `COUNTRY_CODE` (9), `MCS`, `NOISE`, `RATE`, `POWERSAVE` (4
each), and once each `LQM_SUMMARY`, `BEACON_INFO`, `VIRTUAL_IF_ROLE`,
`VIRTUAL_IF_PARENT`, `DEVICE_TYPE_IN_DHCP_ALLOW`. The kernel's log now prints
these names. None is answered yet, and none is a step of joining a network:
the join itself (scan, associate, the result, the current network) is
answered.

### Two tests in a car (boots 131 and 132)

Both stopped at the same step, and it is a Wi-Fi step, not a CarPlay one.
Pairing works. iAP2 over Bluetooth authenticates. The car hands over its
Wi-Fi network's credentials, `wifid` adds the network, and `carkitd` starts
its connection over the wireless transport. Then iOS's auto-join scans for
the car's channel, this driver answers each scan with the network it heard,
and CoreWiFi throws every answer away ("all scan results are filtered out"),
so no join is ever asked of the driver. After 30 seconds `carkitd` gives up
and the car drops the Bluetooth link.

Round 131 gave iOS the primary channel of a 40 or 80 MHz network instead of
the centre of its whole width (`b2l_wifi_chanspec.h`). That was wrong before
and is right now, but it was not what the filter looked at first. The filter
looks at a result's age. An auto-join scan asks for nothing heard before the
scan began; a cached lookup asks for nothing older than some milliseconds.
The moment a network was heard comes from the driver's scan result: 64 bits,
nanoseconds of the clock that also counts sleep, in the part of the record
that iOS 26 added after the information elements. This driver left it zero,
which reads "heard when the phone was switched on". The list in Settings
asks for no age at all, which is why it was always full, and the home
network is joined from the kernel's own record, so iOS's own auto-join had
never found anything on this port without anyone noticing.

Round 132 stamps each network when the radio reports it and gives that
moment and the age with the result (`b2l_scan_result_time.h`,
`tests/test_wifi_result_time.py`). What comes after is unseen so far: the
join asked by iOS with the password from the keychain, DHCP on the car's
network, Bonjour, and the AirPlay session.

Still open on the same path: iOS's list of channels does not reach the
firmware, so each of these scans is a whole one (about 2.6 s instead of some
tens of milliseconds); `COUNTRY_CODE` and `PHY_MODE` are not answered.

### The third test (boot 133): joined, and nothing said

Round 132 did what it was for. iOS's auto-join kept the car's network,
found it, and asked the driver for the join with the key from the keychain.
The radio joined: the handshake's check passed, the keys were set, the link
came up, DHCP gave an address, and `airplayd` found the car's own AirPlay
service on the new network. Then nothing for half a minute, and `carkitd`
gave up as before. Two separate things were wrong.

**iOS was told the join had failed.** The framework ends a join it asked
for with the data of the "join is over" event: ten records about the tries,
then the result. iOS 27 made a record 52 bytes long where iOS 26 has 44, so
the result moved from offset 452 to 532 and the event grew from 464 bytes
to 544. This driver sent iOS 26's form; iOS 27 read its result past the end
of it, found none of the numbers it knows, and wrote the join down as an
unknown error (and counted it as a CarPlay join failure) while the link was
in fact up. Round 133 sends the form of the system that asks, known from the
sizes of its own requests (`b2l_assoc_done.h`,
`tests/test_wifi_assoc_done.py`).

**The phone's Bonjour never left the phone.** The car has to learn of the
phone's control service by multicast DNS before it connects back. During
the two minutes on the car's network ten frames went out in all. The
resolver's sends were refused with "no route to host", and the refusal came
from the kernel's network rules (NECP), not from routing: a program built
for iOS 14 or later may send multicast or broadcast only if it has the
multicast entitlement or is a platform binary, and NECP takes a program for
a platform binary only if its signature is also marked valid. No signature
is checked on this port, so nothing is ever marked valid, and the system's
own resolver was held to the rule for apps: 219 packets dropped in that
boot, at home as much as in the car. Nobody had noticed because unicast
(DNS, the web) is not touched. The same test also refused every daemon that
asked for a session to install network policies (33 times in that boot:
the configuration daemon's agents, the network-extension helpers, the
telephony daemon, sharing, and the watch-link daemon, which stops on that
at every start). Patch 0082 makes NECP's test follow the port's own
development policy: where that stands in for the signature check, a program
it classifies as a platform binary is one for NECP too
(`tests/test_necp_platform.py`). Programs outside the root volume stay
under the rules for apps.

What comes after is again unseen: the car's connection to the phone's
control port, the AirPlay session, the stream and its encoder, audio.

Also seen in that test and not changed: the scan that found the car's
network took 22 seconds (whole scans, queued one behind the other; iOS's
channel list still does not reach the firmware, and a scan cannot be
aborted); iOS chose a private address for the car's network and the request
that carries its identifier (487) is refused, as are the DHCP-related
`DEVICE_TYPE_IN_DHCP_ALLOW` and `CONNECTION_ID`.

### The fourth test (boot 134): everything in place, and the rules say no

Round 133 on the phone (build 126). The join was accepted by iOS this time,
the lease came within a second, the car's service was seen, the daemon that
used to stop at every start stayed up. The car still never connected to
the phone's control service, and CarPlay gave up at its 30 seconds. Two
causes, both in iOS's own log and this kernel's; round 134 answers both.

**iOS 27's Local Network rules, read by a kernel of iOS 26's generation.**
The phone's resolver was still refused, with the same "no route to host",
now by another rule: every multicast send of Bonjour, the router
solicitations of IPv6, the first unicast queries to the router's own DNS,
at home as in the car, from about 70 seconds after boot, which is when the
network-extension daemon installs the rules of Local Network privacy. The
system's alert service was even told that the local network was denied to
the configuration daemon, the asset daemon and the resolver.

The rules, as that daemon builds them in iOS 27 (its own program, read on
the phone; orders are its numbers): at 18070 one rule for each program that
has an answer, sending it to "allowed" (18120) or to one of two bands of
rules that deny; at 18072 every platform binary goes to "allowed"; at 18074
the user's own programs go to the deny band; at 18075 the rest goes to
"allowed". The deny bands let a few things through (three entitlements,
listeners and inbound flows, a list of addresses that looks like the DNS
servers) and drop the rest when it is for a local network.

New in iOS 27: the rules at 18070 carry the program's *signing identifier*
as a condition, and the default for programs with no answer is a rule whose
only condition, besides "any interface", is a signing identifier, a
placeholder that is no program's. iOS 26's daemon (read from the other
slot) has neither. XNU 12377, the newest kernel source there is and the one
this port builds, looks at a rule's signing identifier only inside its test
of the application the rule names. A rule that names no application never
has its identifier compared: the placeholder's rule matched every program
on the phone and sent it to the deny band, ahead of the rule for platform
binaries. So the system's own daemons were held to the rule for apps that
have been told no. Unicast to the internet is untouched, which is why the
phone looked fine.

Patch 0083 (`b2l_necp_rules.h`, `tests/test_necp_signing.py`): a rule that
tests a signing identifier and names no application has it compared with
the program's, by the comparison XNU already makes; and two rules that name
different identifiers are no longer taken for one when the kernel throws
out rules an earlier one makes useless. The kernel iOS 27 is written for
must do the first (on an iPhone the same rules do not stop Bonjour); its
source is not published, so this is the behaviour the rules need, not a
copy. The log now names, as numbers only, the first rules this kernel
refuses to take and the first packets a rule drops (process, the rule's
order and conditions, the drop's flags), so the next such thing is read off
the log.

**CarPlay's scan waited 23 seconds for its turn.** Not because scans are
slow (one of every channel takes 2.4 s). The phone had just left the
network of home; the station side of this driver asks for that network
again by itself, five times, and each ask was a join of about 5 s (two
scans of every channel, the network not there) that asked for the next one
as it failed. In the thread that asks the radio a join goes before a scan,
so iOS's scans stood behind all five. Round 134:

- an ask of ours that ends with the network not heard is not followed by
  the next at once: that one is owed, and made when the radio has had
  nothing to do for 5 s; any other join, a leave or power off forgets it;
- the radio knows which joins are such asks, and between such a join's two
  scans it asks whether somebody waits; if so the join ends there;
- such an ask lets a scan that waits go first, twice in a row at most (for
  the case where the network is heard and the join fails, and the next ask
  is made at once); and it no longer leaves a "network to go back to" that
  was the same network, asked for a second time by the thread itself;
- the scan is the one iOS asked for: its channels (32 at most, each one the
  radio's; otherwise every channel as before) and its time on each (no
  less than 80 ms, no more than 200) go to the firmware as the list its
  scan request ends with. Until a scan with a list has heard a network in
  that boot, one that hears nothing is done once more on every channel,
  and a list the firmware refuses likewise (after two refusals no more
  lists): the worst case is what the port did before.

`b2l_wifi_scan_plan.h`, `tests/test_wifi_scan_plan.py` (the decisions, and
the thread's order with boot 134's sequence of events),
`tests/test_wifi_sta.py`, `tests/test_wifi_gen1.py` (the request as the
chip reads it, a list refused, a list not believed, a join that gives way).

Not seen on a phone yet: what the firmware makes of a list of channels.
What comes after the car's connection is still unseen.

### The fifth test (boot 137): the rules are right, and the phone is late

Round 134 on the phone (build 127). Both of its answers hold: not one
packet dropped by a rule in two boots, Bonjour registered and announced on
the car's network, and iOS's scan of the one channel the car names took
0.1 s. The car still did not connect. The times, in seconds after the
kernel started:

| | |
| --- | --- |
| 36 to 105 | this driver's Wi-Fi bring-up; the radio is iOS's at 105 |
| 102 | the car's Bluetooth |
| 105 to 131 | the driver's own join of the home network, which from the car is heard and too weak to answer: three tries, 26 s of the radio |
| 112, 124 | the car's credentials, twice (it starts its accessory session again every 6 to 12 s until the phone shows up) |
| 131 | iOS's scan (0.1 s) and its join of the car's network, which began with 2.3 s of every channel |
| 135 | on the car's network, address, control service registered and announced |
| 154 | CarPlay gives up: nothing came for its control port in 18.6 s |

A real iPhone is on the car's network two or three seconds after the
credentials. This one was there 11 and 23 s after them, and by then the car
no longer came. Whether it tried at all the log could not say: en0 counted
no incoming connections.

Round 135, all of it about being there in time and being able to tell:

- **The kernel joins nothing by itself.** The private record's network was
  asked for when the radio was given to iOS and again after every loss;
  that is gone unless the boot argument `b2l_wifi_home=1` asks for it. iOS
  joins what its owner picks in Settings (its join path is the one that
  joined the car's network), and the station side has no network of its
  own to go back to.
- **The radio is iOS's about a minute earlier.** Of the 69 s of bring-up,
  52 were the 2 s every command's answer was watched for, 8 two pauses, and
  9 three more scans of every channel. In mode 26 a command is waited for
  until its answer, as every command after the bring-up already was, the
  pauses are gone and one scan is left. A first scan the firmware refuses
  no longer costs the boot its Wi-Fi. `b2l_wifi_slow=1` is the old way.
- **A join looks first where the network was just heard**: one pass of
  that channel, by name, 100 ms; the pass of every channel only when it is
  not there.
- **en0 says what came for the phone**: for each link, each way: frames
  for this station, for everyone, for groups; UDP and how much of it mDNS;
  TCP connections opened, accepted and refused; the ports meant
  (`b2l_net_kinds.h`). A link's first report comes after 15 s. The car
  asking for the control port, and what iOS answered, is now two numbers.
- The lines that matter carry their time (ms since the kernel started):
  the run's start, the firmware's, the radio given to iOS, each scan
  answered, each join asked and ended.

Tests: `tests/test_wifi_gen1.py` (the bring-up both ways against the model
of the chip: 8.6 s against 64 s in the model's time; with and without the
record's network; a first scan refused; a join that finds its network on
the channel it was heard on, and one that does not), `tests/test_wifi_sta.py`
(no network of its own: nothing asked for, after a loss or a failure
either), `tests/test_net_kinds.py`.

Known and not done: a scan asked for while a network is joined is still
answered from the last one, so CarPlay from a phone that sits on the home
network finds nothing new (boot 135's own try, in the garage).

### The sixth test (boot 138): on time, and the car still does not come

Build 127 again (round 135 was not built yet), the car removed from the
phone and the phone from the car, paired anew. Seconds since the kernel
started:

| when | what |
| --- | --- |
| 303.8 | pairing done (the first try, at 272.9, failed at once: see below) |
| 308.1 | the car's iAP2 session, its certificate accepted |
| 311.0 | "use CarPlay" accepted on the phone |
| 316.50 | the car gives its network and password; carkitd starts the control service and the wireless try |
| 316.6 | wifid's own scan of the one channel: the network is there |
| 319.88 | joined: 3.4 s after the password (the 4-way handshake took 180 ms) |
| 320.04 | airplayd's control server listens, `_carplay-ctrl._tcp` registered |
| 320.93 | DHCP bound: 4.4 s after the password |
| 320.99 to 327.09 | six mDNS answers sent to the group over IPv4 (the announcements) |
| 325.16 | airplayd sees the car's AirPlay service ("CarPlayControlSupported: Y") |
| 346.72 | carkitd gives the wireless try up, 30.2 s after it began |
| about 375 | the link ends; at 382.7 the car drops Bluetooth |

So the fifth test's explanation, "the phone is late", was not it, or not
all of it: 3.4 s is what an iPhone takes, and the result is the same.
airplayd's listener never accepted a connection.

What boot 138 rules out: the Bluetooth address (the chip's, the one iAP2
tells the car and the one in `/chosen` are the same six bytes), the join
being refused by iOS, frames lost on the way out (3, all after the link was
down), the group filter (the chip is asked to pass every group at each
link, and at home 1055 IPv6 frames came in).

What it cannot say, with the counts build 127 had: what the 20 frames that
came in over that link were (4 ARP, 16 IPv4 of which 2 DHCP, no IPv6 at
all) and so whether the car ever asked for the control service or tried
the port. mDNSResponder does not log what it receives.

Round 135 therefore also writes down **the first frames of every link**
(`xnu-overlay/bsd/net/b2l_net_trace.h`, used by `b2l_net.c`), each as a few
words, a handful to a line:

    B2L NET: link 2 frames: 0.412< one 4 UDP 67>68 DHCP offer 342b; 0.431> all ARP ask (about itself) 42b

The number is the seconds since the link came up, `<` came in, `>` went
out; then whom the frame is for (`one` station, `all`, a `grp`), what it
is (ARP; IPv4 or IPv6 with UDP or TCP, both ports, the TCP flags as
letters, the bytes of data; DHCP's message; ICMP's kind and neighbour
discovery's), and its length. An mDNS message says whether it asks or
answers, how many records each of its four sections has, and of the first
six their type and the service they are about, such as
`PTR _carplay-ctrl._tcp QU` or `SRV _carplay-ctrl._tcp port 49153`: the
last two labels of the name that begin with `_`. Never an address, an
instance's or a host's name, a text record's words or a byte of data. The
first 160 frames of each direction of each link, then only connections
asked for, accepted or refused and "cannot be reached" (64 more), 1600 in a
boot; `b2l_net_trace=0` turns it off. The car's link of boot 138 was 70
frames in all.

With it the seventh test reads one of four ways: the car never asks about
`_carplay-ctrl._tcp` (it waits for something over iAP2 or Bluetooth); it
asks and the phone's answer does not satisfy it (it asks again and again,
and never opens a connection: then the answer's records are the thing to
compare with an iPhone's); it opens a connection and nothing answers (`S`
coming in with no `SA` going out: the phone's side); or it is refused
(`R` going out).

Found on the way: a line written with `printf` ends at 255 characters.
en0's report of its counts had always lost its last words there, and round
135's counts by kind, with their lists of ports, would have lost the TCP
ones. The three long lines of `b2l_net.c` now go straight to the port's
log, which takes 640.

The pairing that failed at 272.9 s, and Bluetooth struck out in Control
Centre for the whole boot, have one cause, which round 135 also corrects:
see docs/bluetooth-bringup.md, "Round 135".

Tests: `tests/test_net_trace.py` (51 frames built by Python and worded by
the header; then the part of `b2l_net.c` that keeps the lines, compiled
with the kernel's calls replaced).

### The seventh test (boot 139, build 128): the car asks, has the answer, and does not come

Build 128 (round 135), 21 December 2026. Two links to the car's network in
one boot, 51 s and 34 s long; the frame log of round 135 was there for
both. Times are seconds since each link came up.

| Link 1 | What |
| --- | --- |
| 0.03–0.04 | ARP, DHCP request and ack: an address 40 ms after the link |
| 0.35 | the phone claims `_carplay-ctrl._tcp` (port 49153) and asks the car, one to one, for `_airplay._tcp` |
| 0.46 | the car answers one to one: its `_airplay._tcp`, port 7000, a 156-byte text record |
| 0.98 | **the car asks everyone for `PTR _carplay-ctrl._tcp`** |
| 1.11 | the phone announces: the service's PTR, SRV (port 49153), a 39-byte text record, its addresses |
| 3.8, 5.8 | the car says goodbye for its `_airplay._tcp` |
| 5.47 | the car asks the phone's ARP one to one, the phone answers |
| 7.4–14.4 | the car announces `_airplay._tcp` again (four times) |
| 7.5–52.4 | the car asks `PTR _carplay-ctrl._tcp` eight more times, **each time carrying the phone's PTR as an answer it already knows** |
| 32.6–36.6 | the car says goodbye again; 39.2: announces again |
| 51 | iOS leaves the network |

Not one TCP frame in either direction on either link (`TCP 0 (opened 0;
accepted 0, refused 0)` both ways), and nothing over IPv6 from the car at
all. The second link is the same story in 34 s, ended by the car's side.

So, of the four readings set out after the sixth test, it is the second:
the car looks for the control service, hears the phone's announcement (it
repeats the phone's PTR back as known), never asks for the SRV, the text
record or the address by themselves (they came with the announcement), and
never opens the control connection. The phone, which is to wait for that
connection, sees the car's AirPlay service and does not connect either.
The car's goodbye-and-again of its own service every half minute is its
attempt starting over. The ARP question at 5.47 s is not an attempt: it
comes 5.0 s after the one frame the car sent to the phone alone, which is
how a Linux neighbour table checks an entry it has used.

Nothing on the radio or the IP side is left to blame: the join takes
100 ms of scan on the channel the network was heard on, the address comes
in 40 ms, multicast and one-to-one frames pass both ways, the service is
announced 0.13 s after the car first asks.

What is left is what the announcement says and what the car expects. The
car has to decide that this control service is the phone it holds over
Bluetooth; the natural key is the `id` in the 39-byte text record against
the Bluetooth address it knows (and iAP2's transport identifier). The sixth
test checked that the chip's address, the one iAP2 tells and the one in
`/chosen` agree; it did not read what the text record carries. Two things
to read in iOS's own log of this boot, from the recovery: the records
airplayd registers for the control service, and what accessoryd and carkitd
say between the password and the giving up. One thing of this round to
rule out there: the registry entry "bluetooth" now exists from the start
with an address of six zeros until the chip is up (88 s in this boot); if
anything reads the phone's Bluetooth address from that entry early and
keeps it, the text record's `id` would be zeros.

Also seen in this boot, on the home network (link 3, 620 MB received):
23 086 of 43 839 frames going out were dropped while the download ran
(none on the car's links): the send queue is too short for the
acknowledgements of a fast download.

#### What iOS's own log of boot 139 says (read from the recovery)

**The text record is right.** The control service's record has two keys
and no more: `id` and `srcvers`. `id` is the phone's Bluetooth address as
MobileGestalt gives it: six bytes written in lower-case hex with colons, 17
characters; MobileGestalt reads `/chosen`'s `mac-address-bluetooth0` first
and the registry entry "bluetooth" only when that is missing, so the six
zeros of the early registry entry cannot get in. `srcvers` is the AirPlay
source version in its short form (three numbers). 17 + 9 + 13 bytes of
keys, signs and lengths make the 39 bytes on the air. The address the chip
was given (written and read back), the one bluetoothd reports for the
controller, and the one CarKit hands to iAP2 as the Bluetooth transport
identifier come from the same six bytes; compared in a script, verdicts
only: equal. MobileGestalt's cache file on the data partition holds no
Bluetooth address (the answer is made fresh each time). So the reading
"wrong `id`" is out.

**iOS waits, as it should.** When the car's `_airplay._tcp` is found,
airplayd adds it as an endpoint whose control channel is supported, finds
no connection waiting to be made, and sits. 30 s later it tells CarKit the
attempt failed. Public notes on real head units and adapters agree on the
direction: the car browses `_carplay-ctrl._tcp`, takes the service whose
`id` equals the Bluetooth address of the phone it holds, and sends
`GET /ctrl-int/1/connect` to it; only then does the phone open the AirPlay
session to the car's port 7000.

**The Bluetooth and iAP2 side**, seconds since the kernel started:

| When | What |
| --- | --- |
| 692.0 | the car connects (a phone it knows); 692.4 wireless iAP |
| 692.5 | carkitd joins the car's network at once with the saved password (up at 693.6) |
| 693.0–693.6 | identification and authentication pass: "identified for CarPlay" |
| 693.69 | iOS sends its transport identifiers; 693.78 asks the car for its Wi-Fi settings: **no answer** |
| 711.5 | the car ends Bluetooth, 19 s after it began |
| 721.3 | the car connects again; 722.86 identifiers; 722.89 Wi-Fi settings asked; **723.12 answered** (5 GHz, WPA2, "supports wireless CarPlay") |
| 749–750 | the car is removed from the phone by hand; Bluetooth ended by the phone |
| 762–773 | paired afresh from the phone |
| 776.4–778.2 | the car opens wireless iAP: identified for CarPlay |
| 780.28 | the "use CarPlay?" question on the phone is answered yes; identifiers sent, Wi-Fi settings asked: **no answer** |
| 781.6 | **the car closes the iAP2 channel and opens it again 0.4 s later** |
| 784.4–784.6 | identified again; identifiers; Wi-Fi settings asked and **answered in 75 ms** |
| 784.8–785.6 | joined (link 2 of the table above), control service registered |
| 786.5 | the car's AirPlay found, endpoint added, iOS waits |
| 784.5–794.2 | the car opens the phone-book profile four times; each closes after 0.6 s |
| 794.8 | the last thing heard from the car over Bluetooth |
| 811.95 | **the Bluetooth link is lost by timeout** (not ended by either side) |
| 815.6 | airplayd gives up (30 s); 819.3 the car's network drops the phone |

So the car answers the Wi-Fi question only in the second iAP2 session of
each try, restarts its AirPlay service about four seconds after every
"identifiers" message, browses, hears the phone, and stops there.

**How iOS decides what it tells the car.** accessoryd's "device
notifications" feature sends two things of interest: *wireless CarPlay
update* (message 0x4E0D, one value: available or not) and the *device
transport identifiers* (0x4E0E: the Bluetooth address and the device id).
At the start of the feature it looks at which messages the accessory
declared it takes, and notes "takes 0x4E0D" and "takes 0x4E0E". The
availability comes from CarKit by way of a small XPC service: not
restricted, and the vehicle known by its certificate's serial number with
its pairing state. 0x4E0D goes out only if the accessory takes it, when the
value changes or the first one has not gone yet; the identifiers go out
only if the accessory takes them **and** wireless CarPlay is available
**and** the vehicle is paired for CarPlay. So every "sending device
transport identifiers" line in the log proves "available" and "paired"
were both true at that moment. What the log does not prove is that 0x4E0D
itself went out and with which value: those lines are below the level iOS
keeps, and whether this car declares it takes 0x4E0D is in the
identification message, which is not logged either.

A real iPhone, by the public captures, sends in this order: Wi-Fi settings
asked (0x5702), answered (0x5703), then language, time, *wireless CarPlay
update: available*, *transport identifiers*; then it joins. Ours sends the
identifiers before asking for the Wi-Fi settings, at least in the lines iOS
keeps. Whether that order matters to this car is not known.

**What is left.** The radio, the address, the announcement, its `id`, the
credentials exchange and iOS's waiting are all as they should be, as far
as the phone can tell. Unknown, and not readable from iOS's log: what goes
over iAP2 in each session and in which order (above all 0x4E0D and what
the car declares it takes), why the car does not answer the first Wi-Fi
question and restarts the session, and why the Bluetooth link dies of
silence 9 s after the join (the car's radio, or ours while Wi-Fi is on
5 GHz). Next round: the Bluetooth transport logs every iAP2 message's
number, direction and time (never its contents: 0x5703 carries the
password), the one value of 0x4E0D, the list of message numbers in the
car's identification, and the reason of every Bluetooth disconnection. A
real iPhone in the same car, if one can be had for a minute, would tell at
once whether the car does wireless CarPlay with phones it has not seen.

**Round 135's Bluetooth entry, checked.** No "attach failed" from
MobileBluetooth anywhere in this boot (boot 138 had them from SpringBoard
before Settings was opened). SpringBoard asks at 34 s and 37 s, is
attached at 98.4 s when bluetoothd is up, and goes from "unavailable" to
"off" to "on" without Settings being opened.

### Round 136: what the kernel writes down for the eighth test

Nothing of the car's or of the network's is in these lines: no address, no
name, no value of a parameter except the one number of 0x4E0D.

**`B2L BLUETOOTH IAP2:`** (`b2l_iap2_trace.h`; boot argument
`b2l_bt_iap2=0` turns it off). The bytes of the H4 stream are followed, in
both directions, down to iAP2's control session: ACL fragments are put
together, L2CAP's signalling channel says which service a channel is opened
for and how the request was answered, RFCOMM frames say which channel opens,
agrees, refuses or closes, and inside RFCOMM's data the iAP2 link packets are
found by their start bytes. Said for each message: its direction, its number,
its length and its parameters as number and length. For 0x4E0D the one value;
for the car's identification (0x1D01) the two lists of message numbers, what
it sends and what it takes; for 0x5703 nothing but that it went, because its
parameters are the network's name and password. A link packet with the
sequence number of the one before is "sent again" and its messages are not
said twice. Each number is said three times for a session, the ones that
matter (0x4E0D, 0x4E0E, 0x5702, 0x5703, the identification, the
authentication) always; 900 lines a boot at most, and a line of sums every
half minute while anything moved.

**`B2L BLUETOOTH LINK:`** (`b2l_bt_links.h`). The life of each link from the
controller's own events: made or failed with its status, encryption, role,
sniff or active with the interval, the supervision timeout whenever it
changes, and at the end the reason of the disconnection with how long the
link lasted, how long before the end data was last heard and last said, and
whether it was in sniff mode. Commands of iOS that touch a link are said too
(disconnect, sniff, the link policy, the supervision timeout).

What the eighth test has to answer, in this order:

1. Does iOS send 0x5703 in the *first* session, and does the car ask (0x5702)
   before it? In boot 139 the car only acted on the second session.
2. What 0x4E0D says each time, and whether a 0x4E0E follows.
3. Whether the car's identification lists the wireless CarPlay messages in
   what it takes.
4. What ends the Bluetooth link 9 s after the join: the reason code, which
   side was silent, and whether the link was in sniff mode with a
   supervision timeout shorter than the silence.

### Round 136: which of iOS's two ways this car takes

iOS 27's carkitd has two ways to tell a paired vehicle that CarPlay is there
(read in its own code, in my words). It first asks whether the vehicle
supports the "CarPlay connection request". If it does, carkitd sends a
message called CarPlayAvailability (wired, wireless, theme assets) and the
car asks for the connection. If it does not, carkitd sends the phone's
transport identifiers and, for a Bluetooth vehicle that supports wireless
CarPlay, asks the accessory for the Wi-Fi credentials: the older way.

Boot 139 has exactly the second: "sending device transport identifiers",
then "requesting WiFi credentials". So the missing "sending
CarPlayAvailability" line, which a success on another car shows about four
seconds after [connect CarPlay] (Apple Developer Forums, thread 839066), is
not a defect of this port: this car does not take that way. What is wrong
comes after: the pairing steps go [connect CarPlay], [paired and connected],
[Onboarding CarPlay] with carkitd's own complaint that onboarding was reached
"without waiting on the session first", the accessory goes away about 1.3 s
after the credentials were asked for, and the next attempt skips the fast
reconnection because no credentials were ever kept. The pairing event itself
(the one whose absence marks the failures in that thread) is recorded here,
twice.

So the eighth test's first question stays the one above, and gains a
precise form: in the 1.3 s between the request for the credentials and the
accessory's going away, does the car answer on iAP2 at all (0x5703 or
anything else), and which side ends the link.

**The apple80211 request log.** Its 800 lines were used up long before the
drive: 615 of them were one question of wifid's (the current network, asked
while there is none, error 6). A request that ends the same way as the last
time is now said three times and then every 200th, with the count; a
different ending starts again. The requests iOS makes while the car's
network is joined are in the log again.

### Round 144: the phone calls the car

Eight tries in a car, and by boot 150 everything iOS does can be followed: it pairs, gives the car's network its credentials,
joins, announces `_carplay-ctrl._tcp` (the car keeps that record: it lists it as known when it asks again) and waits. The car
never opens a connection. In every try it withdraws its own `_airplay._tcp` some seconds after the join, announces it again,
asks again, and in the end closes Bluetooth.

**Why iOS waits.** AirPlaySender opens the connection by itself to a car whose AirPlay features lack bit 37, CarPlayControl.
This car has the bit, which says that the car will invite the phone (`GET /ctrl-int/1/connect` at the control service), so iOS
waits for that, as a real iPhone does.

**Why it does not have to.** Two public reports about head units of the same maker (Marelli, "CARLINE"): in fw867/hypercar
issue 182 the car invites within 23 ms in some runs and never in others, and in a run without an invitation the phone called
port 7000 itself and the session went as far as video; in 0312birdzhang/harbour-sailplay pull request 3 the phone always
calls. The port refuses for about 10 s after the credentials were given.

**What was tried** (until round 150, which took it out: see there): bit 37 was taken out of what iOS read of the car's
`_airplay._tcp` record, so that iOS called; refusals from port 7000 were held back. In four boots there was never a refusal.

**The half of 0x4E0E that was missing.** This message tells the car two names of the phone, so that it knows it again on the
other road: its Bluetooth address and its serial number on USB. accessoryd reads the second from a service of class
IOUSBDeviceController (`DeviceDescription`, `serialNumber`), which this kernel did not have: the message went out with the
address alone, 28 bytes. The platform expert now publishes such a service 100 s after the start, with 24 made-up hexadecimal
digits that never change (`b2l_usb_name=0`: none).

This is the best explanation there is for a car that never invites. In the hypercar logs the head unit lists the same iAP2
messages as this one. In the six sessions in which it heard a 0x4E0E of 28 bytes like ours (and a 0x4300, which our iOS never
sends) it withdrew its AirPlay service 2 to 4 s later and did not invite; in the six without either, minutes apart, it did.
Here too each withdrawal followed a 0x4E0E. A real iPhone sends both names, and what this family does with a whole message is
not in any public log.

With the whole message (57 bytes) this car invites: boots 153, 155 and 158. A second experiment, the message taken away from the
third time on, went out in round 150 too. The phone should have been on for two minutes before (the name on USB comes 100 s
after the start).

## Round 146: the first picture in the car (boot 153)

CarPlay opened in the car, with three defects in the picture. The session, the invitation and the touch were right: the
events of the car's screen reach iOS.

**The colours lay 512 pixels to the side.** Ours, in the graphics library: `docs/metal-on-panfrost.md`, round 146.

**The picture only changed when CarPlay was opened again.** AirPlay's virtual display asks VideoToolbox for an encoder of kind
'ftvc', and the one iOS gives it is FaceTime's, which is made to sit on Apple's encoder chip. Here it finds the software H.264
encoder underneath, and gives back every frame after the first as dropped, thirty a second. The car keeps the first picture
until a new session brings another. So airplayd gets the software encoder itself: `userspace/b2l-vtenc.c` registers in it an
encoder of kind 'ftvc' with a rating above FaceTime's, whose making function makes iOS's own plain 'avc1' encoder and sets an
average rate of 5 Mbit/s. If anything is missing on the way, or the encoder is not made, VideoToolbox goes on to FaceTime's as
before (`tests/test_vtenc.py`, `tests/test_exec_devices.py`).

**The bottom quarter had no detail**, exactly the last quarter, in each picture. Its blocks are there and carry no residual.
Why is not proven; it is expected to go with the wrapper around the encoder. What is there instead of a proof is a test on the
phone: 20 s after videocodecd starts, `userspace/b2l-h264-check.c` encodes a drawn picture of the car's size with the settings
the car gets, decodes it, and compares it band by band, then does the same with other settings (rate, slices, cores). The lines
are "b2l-vtenc: CarPlay's picture, <settings>: GOOD" or "NOT GOOD: ...", in iOS's log and without a car
(`tests/test_h264_check.py`). In the longer run the right encoder is the Exynos chip's own.

`b2l_vtenc=0` in the loader's arguments leaves both programs as iOS has them.

## Round 147: no picture at all (boot 155, build 140)

The car showed CarPlay's button and, pressed, its own background; not even black. Everything up to the picture was right: the
screen was given to iOS, the stream was connected to the car's port, the encoder was made. No picture was ever drawn for it.
**Round 146 had taken away more than FaceTime's encoder.**

The pictures come from a pool that VideoToolbox makes for the session, with what the encoder asks for and what the client asks
for put together. AirPlay's virtual display gives those pictures to backboardd, another program, which draws CarPlay in them:
each has to be an IOSurface. The virtual display's own list says only the pixel format. It was FaceTime's encoder that asked for
IOSurfaces; iOS's plain one, made for programs that bring their own pictures, does not. So every request for a picture was
refused: 1241 times "fvfbsrc_handleAcquireSurface: 3009: false condition" in boot 155, none in boot 153, and "submitted 0
frames" at each session's end.

The self-test said GOOD before the car was tried, and could not have said anything else: it asked for IOSurfaces itself.

- **`userspace/b2l-vtenc-car.c`: an object of ours in front of the plain encoder.** It passes on every call as it was made. Only
  after the plain one's own start, which gives VideoToolbox its list (formats 420v, 420f, yuv2; the size; the border up to a
  multiple of 16), it gives the same list again with IOSurfaceProperties in it. The last list counts, and the pool is made again.
  An encoder function that the plain one lacks is not offered either.
- **The self-test does what the car does** (`userspace/b2l-h264-check.c`): it asks for the pixel format alone, through the same
  code, as an encoder of kind 'b2lc' in videocodecd, and a picture that cannot be shared between programs is NOT GOOD. A second
  case, the plain encoder by itself, shows boot 155's defect if it is there.
- The same check runs on GitHub's Macs, which have the same software encoder, before an image is made (`tests/test_h264_check.py`:
  a picture that is not an IOSurface stops the build). `tests/test_vtenc_car.py` has a VideoToolbox of its own and goes through
  every call and every failure.

What to look for: "the car's picture: made 0, average rate set 0" and "as IOSurfaces: 0" in airplayd, then no
"handleAcquireSurface" line. Not tried in the car yet.

**With the phone locked**, CarPlay was going to be drawn and encoded at 442 to 520 MHz, the clocks of a phone with its display off:
`docs/power.md`.

## Round 148: the encoder of build 141 ends the program at the first picture (boot 156)

`videocodecd` ended three times in boot 156, about 20 s after each start: where it tries the car's picture. The address is in our
own library, in the function that hands a picture on to iOS's encoder, reading 24 bytes at address 0.

**The function had an argument too many.** VideoToolbox calls it with (encoder, frame, picture, time, duration, options, flags) and
the plain encoder reads exactly those (`_vtCompressionSessionCompressionWork`, and the second function of H264SW.videocodec's
table, iOS 27.2.1). It had been written here with the session as the second one, which only the function that starts has. The first
three went through unnoticed, one place off; the options, none for most pictures, were read as the duration. In airplayd the same
code would end CarPlay at its first picture: **build 141 cannot show CarPlay.**

The test on a computer had the same argument too many, written by the same hand, so it agreed. The check on GitHub's Mac, which
goes through the real VideoToolbox, had not come to its end there and was let go: that was the warning. Now:

- the arguments are those iOS uses, and the test's encoder has them as read in iOS's code; build 141's file fails it as the phone did;
- on the Mac a program that falls stops the build;
- the try is made once in a boot (`/private/var/tmp/b2l-h264-check.boot`): whatever becomes of it, video and pictures go on.

The other calls were read again in the same way (start, the end of a session, the preparation, the properties): they were right.

## Round 149: two pictures in, none out (boot 158, build 142)

The self-test said GOOD, the session came up, the encoder started at 1920 x 640 and the first picture reached it, all in half a
second. Then, thirty times a second until the end: "number of encoder pending frames (2) is at the limit (2), dropping frame".
Both sessions of the drive encoded two pictures and sent none.

**The plain encoder looks ahead.** It puts each picture in a queue and gives the first one back when it has seen some of the next
ones (read in H264SW.videocodec, iOS 27.2.1). The virtual display allows two inside the encoder. Each waited for the other. A
hardware encoder answers one picture with one frame, so an iPhone never comes to this. RealTime changes the encoder's threads'
priority and nothing else; it has no MaxFrameDelayCount.

- **After every picture the car's encoder asks for it back** (`userspace/b2l-vtenc-car.c`), with the plain encoder's own function
  that ends a stream. That one hands out what is in the queue and leaves the encoder ready for the next picture; VideoToolbox lets
  a program call it in the middle of a stream too.
- **The self-test counts what is inside before each new picture.** It gave fifteen in a row and then asked for all of them, which
  the car never does. As many as the display allows is NOT GOOD now. On GitHub's Intel Mac the car's encoder does not start
  (-12902), so only the plain one is measured there: 2 kept back, 1 whole picture of 15, which is what the car met. Whether the
  car's encoder cures it with Apple's own code is for the phone to say ("as the car gets it").
  It also says how many frames are whole ones: if all of them were, the picture would come but cost more than it should.

What to look for in airplayd: no "at the limit (2)"; "Encodes" that grows with "Submits". In the self-test: "at most 0 kept back" or 1.

### The car connects by itself, and CarPlay had to be started by hand

The same log, 60 s before the session that came up:

| time | what happened |
|---|---|
| 200.8 | the car calls the phone over Bluetooth, no one touching it; iAP2 up at 202.0, authenticated at 202.6 |
| 203.0 | the car gives its Wi-Fi's credentials; joined by itself at 204.7 |
| 205.00 | the car's AirPlay found, over IPv6 |
| 205.13 | called on its IPv4 address: ENETUNREACH, the phone has no IPv4 address yet |
| 205.71 | the phone's address. The car had answered DHCP in 20 ms; on a network without a lease iOS collects offers for a second |
| 228.4 | the car calls the phone back ("connect"): not listened to, a session is being started |
| 235.1 | AirPlay gives the call of 205.13 up: 30 s |
| 264.4 | the car calls again, after the person had gone through its menus: CarPlay starts in 0.05 s |

AirPlay leaves a call that fails at once to its timer. So **airplayd's `connect()` waits for the address** (patch 0096,
`xnu-overlay/bsd/net/b2l_connect_wait.h`): ENETUNREACH or EADDRNOTAVAIL, IPv4, a stream, that program only; every 50 ms, 5 s at the
most. The log says "B2L NET: CarPlay called the car before the phone had an address".

## Round 150: a session the car had not asked for (boot 159, build 143)

For the first time the car connected by itself: Bluetooth at 1079.4 s, its network at 1080.6, AirPlay up at 1082.2, 2.6 s in
all. The encoder's self-test said GOOD, 107 pictures went to the car in 20 s and none was kept back. Nothing came on the
screen, and CarPlay could not be opened by hand either.

**Who opened the session.** Every time CarPlay really opened, the car had invited the phone first ("HandleControlServerEvent
command 'connect'" in airplayd):

| boot | invited at | session up at | the car's first messages |
|---|---|---|---|
| 153 | 768.64 | 769.27 | 770.94 |
| 155 | 218.50 | 218.99 | 220.56 |
| 155 | 260.64 | 261.08 | 262.78 |
| 158 | 264.42 | 264.90 | 266.45 |
| 159 | never | 1082.20 | none |

About 1.6 s after a session it asked for, the car sends some eighteen messages (iAP2 inside CarPlay), and then its screen is
ours. In boot 159 the phone called 0.1 s after it had seen the car. The car's AirPlay took the call, its CarPlay application did
not know of it: no message, no tile, Bluetooth closed after 20 s. And since iOS held a session for good, it opened no other when
the person tried by hand.

It had always called too early, since round 144; but until round 149 that call was made without an IPv4 address and failed, and
the car's invitation came during it or after it. Round 149 made the call succeed.

**So iOS waits for the invitation, as on an iPhone.** `b2l_net_car.h` is gone, and the car's record reaches iOS as it is, with
CarPlayControl. Then AirPlaySender does not connect to a car by itself; on the invitation it turns "AutoconnectEnabled" on for
that endpoint and the routing manager calls. This is the way that worked at 218.50 and at 264.42, where the first call had failed
already and iOS was at rest. An invitation that comes before the car's record is kept, and used when the record is there.
That this car invites is what the whole 0x4E0E gave (round 144): it did in every boot since. The wait for an address (round 149)
stays: the invitation may come first.

Not proven until the next drive: that the invitation also comes at the first connection of a drive (in boot 158 it came at the
second), and that the car shows our pictures. In airplayd: "CarPlayControlSupported: Y", then "HandleControlServerEvent command
'connect'", then "Activated endpoint", then messages from the car.

**Also out: the encoder's self-test** (`b2l-h264-check.c`, rounds 146 to 149). It was there to say without a car whether the car's
encoder gives whole pictures at once, and in boot 159 it said so: "as the car gets it: GOOD: 15 given, 15 out, at most 0 kept back".
In airplayd the same is read from "Encodes" and "Submits".

## Round 151: the picture encoded by the phone's video block

CarPlay runs since boot 160 (the car invites, the phone calls, each picture is given back at once). It cost two and a half to three
of the processor's cores. The object in front of iOS's encoder now gives the pictures to the video codec block
(docs/video-decoder.md, "the block encodes too"), and to iOS's encoder as before if the block refuses. Nothing else of the way
changed: 'ftvc', the average rate of 5 Mbit/s under the car's limit of 6, one picture in, one out. `b2l_mfc_enc=0` is round 150's way.

## Light and dark (boots 159 to 162)

The car says nothing about day and night: its `/info` has no `nightMode` (`Initial nightMode: disabled`, error -12782 for whoever
asks), and among some 930 commands of a drive there is no `setNightMode`. iOS then goes by the sun ("night-fallback"): dark after
sunset at the place where the telephone is. It learns the place anew with each session, and without a receiver of satellites only
from Wi-Fi networks, of which one at a time is heard beside the car's: 58 and 55 seconds. Until then the theme is the light one. The
choice in CarPlay's own settings is obeyed at once (always dark: every scene within 0.1 s, boot 162). Nothing to put right in the
kernel; satellites would make the minute shorter.
