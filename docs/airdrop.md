# AirDrop with other phones: how far it is

Round 177, a study: nothing in this port sends or hears AirDrop, and no code for it was written. Read in the programs of iOS 27.2.1
(`sharingd`, `mDNSResponder`, `wifip2pd`), in the names inside the chip's firmware file, in Samsung's kernel (facts only) and in the phone's logs.

## How AirDrop goes

1. Bluetooth Low Energy: the sender calls, `sharingd` on the other phone hears and wakes the direct Wi-Fi link. This port has the Bluetooth
   for it; that such a call was sent or heard has not been seen.
2. The direct link. `sharingd` looks for `_airdrop._tcp` with Bonjour and asks that direct links be included. `mDNSResponder` passes such a
   question to **two** links at once, by its own words: AWDL (Apple's own) and NAN, which is Wi-Fi Aware, an open standard.
3. TLS and HTTP over that link, by IPv6 (`/Discover`, `/Ask`, `/Upload`). "Contacts only" needs an Apple account's certificate; "Everyone
   for 10 minutes" does not.

Point 2 is what is missing. Both links are the work of one program, `wifip2pd`, which asks a Wi-Fi driver for them with Apple80211
requests. It is turned off in this port (`scripts/disable-unsupported-daemons.py`), because without a driver it ended and started again all
the time.

## What there is today

- `awdl0` (`xnu-overlay/bsd/net/b2l_awdl.h`): an interface that says what it is and that it is down. It sends nothing. CarPlay's programs
  look at it, so it stays as it is.
- The driver knows one interface (`en0`) and one flow ring to the chip (ring 2). A direct link needs one more of each.
- `deviceaccessd` says in the log `WiFiAwareSupported: no`, which is true.

## What the chip's firmware can do (18.41.117)

- **Wi-Fi Aware: yes, by its own list.** The words the firmware puts together for `cap` hold `nanp2p` and `nanrange`. Samsung's driver drives it
  with one variable, `nan`, and 31 commands, in 8000 lines; the firmware does the timing, the clusters and the encrypted data link.
- **AWDL: very probably not.** The word is nowhere in the file. By itself that proves little: `escan`, `join` and `country` are not in the
  file either, and work, because their names are in the chip's ROM. But the words of `cap` are in the file, and none is `awdl`. (There is
  a `slot_bss`, the general mechanism below both links.) Certain is only the chip's answer: ask for the variable `awdl`; -23 is "I do not know it".
- The log never showed the end of `cap`: a line is cut at 255 characters. Since round 177 it goes on in lines `mode 21: cap goes on: ...`.
- Without the firmware, AWDL would need sending any frame, hearing every frame, and changing channel many times a second, in time
  with the others. A changed firmware can do the first two on this chip (Nexmon, GPL, for version 18.38.18). It would take the radio away
  from the joined network and from CarPlay. Not a way for this port.

## Who speaks what

- An iPhone or a Mac with an older system: AWDL (none was looked at here).
- An iPhone with iOS 27 and a chip that can: both links, by its programs. That it answers AirDrop over Wi-Fi Aware is not
  proven. `wifip2pd` has a setting "AWDL To WiFi-Aware Migration", on or off for source and destination; what it is by default was not found.
  Two iPhones, or an iPhone and another Android phone that can listen to Wi-Fi Aware, would show it without this port.
- Android's Quick Share with AirDrop speaks to iPhones as they are ("Everyone" mode, says Google); the link it uses was not found in a source to be trusted.

## Round 181: looked at again

- A study of 2026 ([arXiv 2606.26967](https://arxiv.org/abs/2606.26967)) with iOS 18.1 and 26.3: AirDrop's data goes over AWDL, its service is
  reachable over `awdl0` only, and Wi-Fi Aware is not named. So the last row of the table below is, by what is published, "never" up to 26.3.
  iOS 27 was not in it.
- Galaxy phones of 2025 and 2026 share with iPhones since One UI 8.5. Which link they use was not found in a source that shows how it knows.
- The driver asked the firmware for `awdl` at each start: -23, it does not know the word (boot 200). No longer asked.
- What needs none of this: files from an Android phone over the common Wi-Fi network, by Quick Share's own way for a network (mDNS and TCP). It
  would be a program of this port's, not AirDrop; not begun.

## What the kernel must provide for Wi-Fi Aware

1. The chip: `nan` on and off, publish, subscribe, messages, data link; its events (a longer mask of events than the 128 of today); a second
   interface in the firmware, with its own flow ring, and frames sorted by interface.
2. XNU: `nan0` and the data interface, with the roles iOS looks for in the registry (`WiFi-Aware Discovery`, `WiFi-Aware Discovery+Data`), IPv6
   on the second.
3. Apple80211: 30 requests and 20 messages that `wifip2pd` names for NAN. Their layouts are not published; each has to be read from the
   programs. (AWDL has 35 structures more.)
4. `wifip2pd` on again. It pairs devices itself (PASN) and gives the driver the keys. Samsung's header, for this firmware's time, has no word
   of pairing: whether the firmware takes such keys is open, and iOS may refuse an unpaired data link.
5. The radio shared with the joined network, and nothing of it while a car is connected: `wifip2pd` has a rule of its own, "Disable AWDL For
   CarPlay Connect", and the driver would have to refuse by itself too.

## Estimate, in rounds with a try on the phone each

| Step | Rounds | What it shows |
| --- | --- | --- |
| Ask the firmware: `awdl`, `nan`'s version, the whole `cap` | 1, small, with any other round | whether the rest makes sense |
| `nan` on, a service published, another Android phone sees it | 1 to 2 | the firmware's side works |
| The data link, a second interface, a ping | 1 to 2 | the driver's side works |
| Apple80211 for NAN, `wifip2pd` on | 2 to 3 | apps with Wi-Fi Aware |
| Living with the network, CarPlay, the battery | 1 to 2 | it can stay on |
| **Wi-Fi Aware in all** | **6 to 10** | |
| AirDrop over it with a new iPhone | 0, or never | depends on the iPhone's side |
| AirDrop over AWDL | none to be promised | needs a firmware that has it |

So: six rounds at the least, for something whose last step is not in our hands. Before the second row, see with an iPhone and a listener whether
AirDrop goes over Wi-Fi Aware at all. If it does not, the work is worth only the apps that use Wi-Fi Aware.

## Round 182: another way to be tried

**Wi-Fi Aware is out.** In iOS 27.2.1 `sharingd` binds AirDrop's listening, its search and its sending to `awdl0` alone. `wifip2pd` can carry
Bonjour's questions over to Wi-Fi Aware, and has that off. So nothing of the table above would bring AirDrop.

**The direct link without a firmware that knows it.** Its stations say when and where they are with action frames, and send data as frames
of no network at all; both carry one fixed address, 00:25:00:ff:94:73, in the network's place. An ad-hoc cell is the one old thing a plain
Wi-Fi chip has that sends and takes such frames. [Owly](https://github.com/t4t5/owly) (MIT) speaks with iPhones so on Linux, with cards whose
firmware is as closed as this one, and its users tell of iOS 27.2.1 too. Here:

- the chip makes its own cell, on that address, on **one** of the link's three channels (6, 44, 149): no hopping, so a station that is elsewhere
  three quarters of the time is met a quarter of the time;
- what we say goes out with `actframe`, the firmware's variable for action frames (its form, 52 bytes before the frame, was read in the
  firmware file); what others say comes as its event 75.

Not known before the trial: whether this firmware still makes a cell at all, whether it takes the address asked for, and whether it gives the
host vendor action frames that no one there asked for. The estimate is one in four or five.

**The trial** (`xnu-overlay/osfmk/arm64/b2l_wifi_cell.h`, `wifi_cell_trial` in the driver), on the USB console:

| Command | What it does |
| --- | --- |
| `airdrop ask` | eleven questions to the firmware, nothing changed |
| `airdrop cell [6\|44\|149 [seconds]]` | the cell, and nine times a second who we are, as a master of metric 1000 |
| `airdrop hear [...]` | the cell, and nothing said |
| `airdrop listen [...]` | no cell: each of our frames keeps the radio on the channel for a tenth of a second |

It answers in the kernel's log with counts: frames heard, stations (by number, no address), what they are (Mac, iPhone), in how many slots of
16 they are on our channel, and the line that matters, whether one **follows us**: then Apple's side has taken this phone for its master.
The joined network is left for as long as it takes (5 to 60 s) and iOS joins it again. It is refused with any Bluetooth link, and ends if one
comes: a car's CarPlay is never touched. At the end everything set is put back. Nothing starts it by itself.

What would come after, if stations are heard and follow: data frames over the cell (one flow ring more), IPv6 on `awdl0`, and then AirDrop's own
programs, which ask a driver for the link with 35 structures; or a program of ours in their place. Six to ten rounds, each of which may end it.

**If nothing is heard**, the other way stays: files to and from Android phones over the common network, with Quick Share's own way for one.

There is a key `BrowseAllInterfaces` in Apple's sharing programs (AirDrop over the common network). The other device would need it too, so it is
of no use with somebody's iPhone; it was not tried.

Boot 202 (build 169), `airdrop cell 44 20`: the firmware made the cell in 110 ms, its link up, with the address asked for. That was the
trial's greatest doubt: a cell of this chip can carry Apple's fixed address. In twenty seconds no Apple device was heard (none was known to be
near), and 132 frames of ours were taken and told of as not sent; a frame to everybody is acknowledged by nobody, which may be all there is
to it (the firmware's number is in the log from round 183 on). `aibss` and listening to everything are refused (-23), `nan` too (-24).
Still to be seen: whether an iPhone or a Mac nearby, or a phone whose sharing speaks to Apple's, is heard, and whether it follows us.
