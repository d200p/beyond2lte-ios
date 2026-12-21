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
| The car's touches | AirPlaySender makes a **virtual HID device** from the car's descriptor ("Created virtual HID device") | Missing until round 130. Now `IOHIDResource` is in the kernel (`hid/B2LHIDResource.h`): a device made by user space is an event service, and its reports become touches, keys, scroll and knob events (`hid/b2l_hid_report.h`, tried on a computer with descriptors written from the HID specification). **Never tried with a car or any real virtual device** |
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
