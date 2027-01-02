# Internet over Bluetooth (round 176)

While a car has the phone's Wi-Fi for CarPlay the phone has no way out: the car's network does not lead anywhere, and there is no modem here.
Another phone can give one over Bluetooth ("Bluetooth tethering" on Android, PAN: its NAP, our PANU). bluetoothd knows all of it. It lacked
one thing: the network interface to put it behind, which on an iPhone comes from a kernel extension that is not in this kernel.

## What IOKit asks (24B156, `IOEthernetControllerCreate` and those after it)

1. A service of the class `IOUserEthernetResource`; `IOServiceOpen` of type 0; a port with `IOConnectSetNotificationPort`.
2. Method 0: a dictionary, serialized in binary (`HardwareAddress`, `IOUserEthernetInterfaceMergeProperties`). The answer is the registry's
   number for the new `IONetworkInterface`. bluetoothd then looks for its `BSD Name` every 100 ms.
3. Method 1: the link is up or down. Method 2: is the interface up? Method 4: save power (not here, and it is told so).
4. The frames: a socket of the kernel control `com.apple.userspace_ethernet`, tied to the interface by option 12 (the same number). One frame
   is one message, either way.
5. An empty message to the port when the interface has its name, and when it goes up or down.

## Here

- `bsd/net/b2l_user_ethernet.h`: whose an interface is. Only the program that made it can tie a socket to it, and one socket each.
- `bsd/net/b2l_user_ethernet_if.h`: the interface, en2 (and en3 for a second program): made as en0 is, DHCP through BPF. It is made the first
  time it is asked for and stays, down, when its program goes; the next one gets it with its own address.
- `iokit/Kernel/arm/B2LUserEthernet.h`: the service. Who may: `com.apple.networking.ethernet.user-access`, which bluetoothd has.
- `b2l_bt_net=0`: none of it, as before.

Nothing of the car's links is touched: the Wi-Fi stays the car's, Bluetooth's links to it are bluetoothd's as they were. What the two share is
the chip's one radio for 2.4 GHz; CarPlay is on 5 GHz.

## Round 177: it was given up as soon as it was made

First tried on the phone on 31 December (build 165), with a Galaxy S25 that shares its network: five times `en2 is there for a program`, five times `its
program left it: 0 frames in, 0 out`, before the link to the other phone was even encrypted. Between the two lines, the reason: `B2L MISS: service
IONetworkInterface ... by bluetoothd`. As soon as method 0 has answered, IOKit's library looks the interface up by the number it was given, and that
search finds only what has been through its matching (`kIOServiceMatchedState`). `registerService()` leaves the matching to a thread of its own; the
library was there first and let go of everything. Now both entries are matched on the thread of the call (`kIOServiceSynchronous`), before the
answer. The line says so if it should ever not be: `BUT NOT YET TO BE FOUND`.

## Round 179: its socket was refused

Second try (boot 197, build 166): a pairing that went well, and half a second later bluetoothd's own `Could not get interface`, `PanConsumerProfile connection
failed: 3471`. The interface was found this time; the step after it failed. IOKit opens the socket for the frames and says with option 12 which interface it
is for, by the registry's number, and that number was written down here too early: an entry of the registry has none until it is attached to its parent
(`IORegistryEntry::attachToParent`), so what was kept was 0 and no socket ever matched. It is written down after the entry is published now. The test
had asked for the wrong order. A socket that is refused has a line of its own from here on: `a socket of pid N is for no interface of its own`.

What comes after that step was read in bluetoothd and in configd's published source, and is there: the `BSD Name`, the role (`InterfaceRole`, which makes it
"Bluetooth PAN" for SystemConfiguration), a network service of its own with DHCP, `SIOCGIFMEDIA`.

**Seen working in boot 200** (build 168, 2 January 2027): the S25's network, the Wi-Fi off for 44 seconds of it, pages loading; 2094 frames in,
1633 out, none lost; the link made and ended once, in order. Still to be seen: in the car, beside CarPlay.

The same interface serves the other way round too (the other phone uses this one's network, iOS's own Personal Hotspot), which this phone, without a modem, has nothing to give
for. Which of the two it is, is up to who calls: **the phone that wants the network has to be the one that connects**, so: tethering on over there, then tap
the other phone in this one's Bluetooth settings.

Tests: `tests/test_user_ethernet.py` (on a made-up kernel). To read on the phone: `B2L BT NET: a program may ask`, then with
the other phone linked `en2 is there for a program`, `en2: the link is up`; at the end how many frames went each way.
