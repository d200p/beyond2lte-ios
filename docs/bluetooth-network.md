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

Tests: `tests/test_user_ethernet.py` (on a made-up kernel). Not tried on the phone yet. To read there: `B2L BT NET: a program may ask`, then with
the other phone linked `en2 is there for a program`, `en2: the link is up`; at the end how many frames went each way.
