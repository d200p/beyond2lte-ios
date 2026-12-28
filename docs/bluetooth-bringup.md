# Bluetooth (BCM4375B1) on the S10

Round 126. The driver, the firmware's road and the iOS side are those of
malthiscode/ios-b1lte (`docs/third-party.md`), which has Bluetooth on and
pairing on this phone with iOS 27.2. Nothing of it has run here yet.

## Kernel: `B2LBluetooth.cpp`

The chip's Bluetooth half is on a UART (PERIC1's `UART_BT`), with `bt_en`
(gpm8), `bt_wake` (gpg2-0) and the host wake line (gpa2-3). The driver is a
polled UART with H4 framing. Steps, `b2l_bt=N` (default 4):

| N | What runs |
| --- | --- |
| 0 | nothing |
| 1 | the pins, the clock and the UART are read and logged |
| 2 | the chip is switched on and asked who it is (HCI Reset, Read Local Version) |
| 3 | the patch RAM is downloaded and the chip started on it |
| 4 | the chip gets a made-up address (its own is never read into a log), stays on, and a kernel control `com.b2l.bluetooth` carries H4 to and from iOS's bluetoothd |

It starts when the Wi-Fi half has its firmware (`b2l_wifi_dma_live`) and 30 s
have passed, or after 10 minutes without Wi-Fi.

## The patch RAM: a slot in the kernel image

`bcm4375B1_semco.hcd` is the phone vendor's file. It is never in this
repository, in CI or in a log. The kernel carries an empty slot
(`b2l_bt_slot.h`: a magic, a length, a SHA-256 and 192 KiB, in
`__DATA,__b2l_bthcd`). `scripts/attach-bt-firmware.py` fills it in the private
BOOT image, on the PC, after the Wi-Fi attachment; the image keeps its size.
The driver takes the file from the slot only when the length, the hash and the
record structure (HCI vendor commands ending with Launch_RAM) all agree.
An empty slot is "no firmware": steps 1 and 2 still run. Tests:
`tests/test_bt_slot.py`.

## iOS: bluetoothd and BlueTool

bluetoothd ended at every start in boot 126 (27 starts): MobileGestalt has no
product type on this phone and bluetoothd has no chip platform without one.
`userspace/b2l-bluetool.c` is a library the kernel gives to bluetoothd and to
BlueTool (`b2l_exec_devices.h`, `b2l_amfi_constraint.h`):

- in bluetoothd it answers `MGIsDeviceOneOfType` at the call that chooses the
  platform, so that the BCM4375's is taken. ios-b1lte knows that call by its
  address in iOS 27.2 (24B119). For another build the library reads the
  code after each call (`userspace/b2l_bt_site.h`, `tests/test_bt_site.py`)
  and logs the first sites it sees. 27.2.1 (24B156) has another bluetoothd
  (UUID 5BC9E651-...), with the same table 12 bytes further on. Read on the
  phone's own file (19 December): 91 of its 92 calls of
  `MGIsDeviceOneOfType` have the shape the library looks for, 32 of them
  for platform 0x16, the first at +0x517f8c, where 24B119 has +0x517f80.
  BlueTool's option string and the XPC names the stand-in answers to are
  in 24B156's files too;
- bluetoothd also gets `BT_HCI_TRANSPORT=H4:POSIX:com.b2l.bluetooth,115200`;
- in BlueTool it answers bluetoothd's requests in the place of Apple's
  bring-up scripts: the kernel has brought the chip up.

Boot arguments: `b2l_bt_ios=0` publishes no library (bluetoothd as before),
`b2l_bt_platform=N` another platform number (default 0x16).

## Known limits

`bt_wake` is in the same pin bank as the flashlight's torch pin (gpg2): the
two drivers do not share a lock. Bluetooth writes it once, when it starts.

## Round 127 (boot 127): no Bluetooth in Settings

The chip answered and bluetoothd talked to it, but Settings had no Bluetooth
row and Control Centre's button was crossed out. Both ask MobileGestalt for
`bluetooth`, and 24B156's answer is yes only when it finds a Bluetooth
address of six bytes that are not all zero. It looks first at
`/chosen mac-address-bluetooth0` in the device tree, which this port never
gave. `XnuLoader/DeviceTree.c` now gives it, with the made-up address
`B2LBluetooth.cpp` writes into the radio. MobileGestalt's cache is set aside
once (`b2l_persona_seed.c`), so that the old answer is not kept.

## Round 128: the commands the chip refuses

Boot 128: bluetoothd ran from second 137 to the shutdown, and the chip
refused 76 commands. Looked at before the round was built:

- 0xfce9, 73 times (62 "unknown command", 11 "unsupported parameter"), is
  the LE Meta command of the Broadcom firmware Apple ships: one opcode for
  about forty commands (identity keys in the controller, scan filters,
  proximity zones, matching rules for advertisements, sensors that are
  followed). Samsung's firmware for this chip has a command of that number,
  with other subcodes: it gives the subcode back after the status and knows
  few of Apple's. All but two of the 73 came in the three seconds after
  bluetoothd connected: iOS tries each once and takes the answer for "this
  controller does not have it". It is not asked again and again.
- 0xfd23, three times, reads what the controller keeps for fast LE
  connections; refused, iOS makes the values up itself.

ios-b1lte leaves both refused on purpose (answering 0xfd23 made bluetoothd
stop on a length check), and so does this tree. What the log could not say is
whether Bluetooth then works: only the first 80 commands were logged and no
event. The worker now counts what passes (`b2l_bt_traffic.h`,
`tests/test_bt_traffic.py`) and says every half minute in which something
passed: commands and vendor commands, LE scans asked and whether one is on,
devices heard, inquiries and their results, connections asked, made, failed
and ended, advertising. A refusal's line has the subcode the chip gives back
and iOS's first parameter, so that the next log names which LE Meta commands
are missing.

## Round 128: crossed out in Control Centre

Boot 128, from the phone's owner: Bluetooth is in Settings and finds another
phone (which iOS offers only as a hotspot over Bluetooth, as it does on an
iPhone), but Control Centre shows it crossed out, always.

Control Centre's button is `CCUIBluetoothModuleViewController`, which goes
through CoreBluetooth; Settings goes through BluetoothManager. bluetoothd asks
MobileGestalt for `bluetooth-le` and without it does not take the low energy
roles (its own words: "LE not supported"), so CoreBluetooth has nothing to
offer. MobileGestalt's answer is whether `/product` in the device tree has a
`bluetooth-le` property at all, and this tree's had none (the log has the
lookup among the missing ones, by routined). `XnuLoader/DeviceTree.c` gives it
now, and MobileGestalt's cache is set aside once more. `bluetooth-lea2` (LE
Audio) stays absent: the BCM4375 is a Bluetooth 5.0 chip.

Still as it was: bluetoothd is started eleven times, ten seconds apart, before
the chip is up at second 126 (it waits ten seconds for BlueTool and gives
up). The chip is late because the bring-up waits for Wi-Fi's firmware, which
this tree puts off for a minute, and 30 s more, so that the chip's Bluetooth
side is not switched on while its Wi-Fi side comes up (ios-b1lte's order).
Bringing Bluetooth up first, while Wi-Fi is still off, would have it ready
at about second 20; that changes the order the chip is powered in and has
not been tried.

## Round 130 (boot 130): switched off in Settings, the phone went slow and hot

bluetoothd fell at address 0 fourteen times in a row, each time bringing the
chip up again. When its stack goes down it calls a function of the
transport's record without looking whether there is one; the record of the
transport `BT_HCI_TRANSPORT` picks (H4, number 1) has none, the other
transports' only set a flag. Launchd starts bluetoothd again, it finds
Bluetooth off, and falls the same way. The library in bluetoothd now gives
H4's record a function that returns 0, found by the record's shape and not
by an address (`userspace/b2l_bt_h4.h`, `tests/test_bt_h4.py`); nothing is
written if no record or more than one has that shape. Boot 129's one fall
at shutdown was the same call.

Control Centre: iOS's own log has the module "connected, operative" from
its first opening (2.7 s after it was first asked) until Bluetooth was
switched off, and flipping every ten seconds after that, with the falls.

## Round 135 (boot 138): struck out in Control Centre again, and why

Boot 138: Bluetooth worked (a car paired with it, iAP2 ran over it) and
Control Centre showed it struck out from the first look to the last, as in
boot 134; in boots 129 to 131 the button was right. iOS's own log has the
reason.

- A program that wants Bluetooth asks BluetoothManager for its shared
  object. Making it attaches a session to bluetoothd. MobileBluetooth's
  attach first looks in the registry for a service named `marconi-bt` or
  `bluetooth` and, finding neither, refuses at once with error 9 ("no
  server found"); the object is then not made, and nobody tries again:
  whoever asked keeps nothing.
- This port published `bluetooth` when the chip was up, about 105 s into
  the boot (it waits for the Wi-Fi firmware, then 30 s). SpringBoard asked
  at 42.7, 72.19 and 72.34 s: three times "failed to attach with error 9".
  Control Centre's Bluetooth button took its reference at 72 s, got
  nothing, and for the rest of the boot answered every change with
  "unavailable, inoperative": at 304.5 s SpringBoard did get a session (the
  pairing made it ask again) and sent "connected", and the button, still
  holding nothing, said "unavailable" 5 ms later.
- carkitd had asked at 30.1 s, with the same error. When the car asked to
  pair at 272.9 s it had no session, the attach it then began was not done
  when the pairing call was made, and the phone showed "Bluetooth failed";
  the second try, 21 s later, worked. routined, contextstored, ndoagent,
  sharingd and Settings were refused the same way.
- In the boots where the button was right, Control Centre was first opened
  after the chip was up.

On an iPhone the device tree's node is there from the start, so the attach
is always taken: when bluetoothd is not answering yet, MobileBluetooth
tries again by itself, with a pause that grows to 10 s at most, and
BluetoothManager, on any ending of its session, attaches again.

So `B2LBluetooth::start` now publishes the entry at once
(`publishEntry`), before the chip's thread exists, with everything it had
but the address, which is six zeros until the chip is up; the same entry
is then given the address, never a second one. Six zeros because that is
what bluetoothd already had: it looks for its address in the environment,
then in the entry, finds "all 00s" and ends, and launchd starts it again
every 10 s until the chip is there, as in every boot so far. Nothing about
when the chip is powered, or its order with Wi-Fi, changes.
`b2l_bt_early=0` publishes the entry only when the chip is up, as before.

What to look for in the next boot: no "failed to attach with error 9" in
iOS's log; SpringBoard's "Got a session" within about 10 s of "THE RADIO IS
UP"; the button right without opening Settings; a car's first pairing
taken.

Not tried, and a step further: giving the entry its real address from the
start. bluetoothd would then stay up from second 27 and wait inside
BlueTool's "boot" for the chip (the stand-in already waits for the
kernel's control), as it does on an iPhone; it depends on how long
bluetoothd waits there.

Tests: `tests/test_bt_traffic.py` (the driver's text: the entry before the
thread, zeros first, one entry only).

## Round 144: bytes that bluetoothd could not take

Read in the code, not seen in a log (the counts of dropped bytes were 0 in
every boot so far). H4 has no mark where a packet begins: a reader that
loses bytes in the middle stays lost.

- The worker gave each pass's bytes to bluetoothd's socket and, when that
  refused them (64 KiB waiting, or no mbuf), threw them away. They are kept
  and given again each pass; the UART is not read meanwhile, and RTS holds
  the chip once its FIFO is full. The log says "no room for N bytes" (20
  times at most).
- A bluetoothd that came back while a data packet was arriving got its tail
  as its first bytes. The rest of such a packet goes to nobody now. An event
  is held back whole, as before.

Tests: `tests/test_bt_serve.py` compiles the worker itself between a
pretended UART and a pretended bluetoothd.

Known limit until round 149: the UART stayed at 115200 baud (about 11 KB/s),
which carries HCI, HID and CarPlay's iAP2 but not music (A2DP needs 30 to 40
KB/s).

## Round 149: no Low Energy scan had ever been made

Boot 157's log of iOS says 317 times that a scan started and 316 times that
it ended with 0 devices; the worker's own sums say "LE scan asked 0 times,
devices heard 0", as in every boot since 129. Both are right. An iPhone's
chip has several receivers, and bluetoothd starts a scan with two commands of
the maker's, 0xfe37 (one receiver's parameters) and 0xfe29 (which receivers).
This chip does not know them, and round 128 had the worker answer unknown
vendor commands with "done", because an empty answer ends bluetoothd. So
watches, sensors, tags and headphones that show up by themselves could not be
found; the car uses classic Bluetooth and was not affected.

`b2l_bt_lescan.h` says the two in the standard's words, one for one, so the
chip's command credits stay right:

| iOS | chip |
| --- | --- |
| 0xfe37: address type, policy, PHYs, own flags, receiver, type, interval, window, one more | 0x2041 LE Set Extended Scan Parameters |
| 0xfe29: on, PHYs, duplicates, own flag, receivers, two more | 0x2042 LE Set Extended Scan Enable |

The answer is the chip's own, under the name iOS asked with: a refusal stays a
refusal. The S10 has one receiver: of the parameters given since the last scan
the ones that listen for the greatest part of the time are kept.

The LE event mask (0x2001) gets one more bit. Apple's leaves out the extended
advertising report, because an iPhone's chip gives it in a form of its own
(0xfd23 asks for it, this chip refuses); without the bit the chip would hear
and say nothing. bluetoothd reads the standard report field by field as the
specification has it.

The filters of the 0xfce9 family stay refused, as before: bluetoothd filters
the reports itself. Boot-arg `b2l_bt_lescan=0` goes back to the old answers.

To read at the next boot: "LE scan asked N times (now on), devices heard N",
and "B2L BLUETOOTH LE" only if the chip refused a scan.
Tests: `tests/test_bt_lescan.py`, and `tests/test_bt_serve.py` for the ring.

### The line at 921600 baud

Once the chip runs its firmware and has its address, the driver asks it for
921600 baud (Broadcom's 0xfc18), moves the UART (26 MHz / 28 = 928571, 0.8 %
off) and wants three good answers at the new rate. If the chip refuses, or
stays where it was, the line goes on at 115200. If it answers at neither, it
is switched off and begun again without this step. RTS now stops the chip at
three quarters of the FIFO instead of when it is full: at this rate a pass of
8 ms finds it there, and a byte or two still come after RTS. bluetoothd's own
request for a rate is held to the one in force. `b2l_bt_speed=115200` leaves
the line as it was.

To read: "the line at 921600 baud ...: THE CHIP FOLLOWS". To try: music on
Bluetooth headphones, never heard until now. Test: `tests/test_bt_speed.py`.

## Round 150: the faster line, and bluetoothd started once

- Boot 159: at 921600 baud the chip was silent, and it was begun again at 115200. From 26 MHz that rate has a divider of 0, and this
  UART then leaves the fraction out: the line was at 1625000. It is 750000 now (divider 1, fraction 3, 0.95 % off), 73 KB a second.
- The firmware goes over the faster line too, as on Android: about 3 s instead of 17. A chip lost on the way is begun again at 115200.
- bluetoothd was started nine to eleven times a boot: it found no address, ended after 60 ms and came back 10 s later until the chip
  was up. It waits for the chip in its first start now (`userspace/b2l-bluetool.c`; `b2l_bt_hold=0` as before).
- Low Energy scans reach the chip since round 149: 437 answers heard in the first four minutes of boot 159, never one before.

AirDrop, with an iPhone or a Galaxy, needs Apple's own direct Wi-Fi link (AWDL): iOS says "AWDL is not supported", because this driver
offers no such interface, and the S10's Wi-Fi firmware (18.41.117) has no command of that name. A piece of work of its own, uncertain.

To read: `the line at 750000 baud ...: THE CHIP FOLLOWS` twice, `waited N ms for the chip, once`, no `RESPAWN: /usr/sbin/bluetoothd`.

### Round 171: the chip says when it has something

At rest the kernel asked the serial line 33 times a second whether something had come. BT_HOST_WAKE (GPA2-3) rises when it has:
the thread sleeps until then (`iokit/Kernel/arm/B2LWakePins.h`, `b2l_wake_pins=0`: as before). With a link up nothing changes.
