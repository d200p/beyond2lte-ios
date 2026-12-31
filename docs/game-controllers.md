# Game controllers over Bluetooth

Round 177. Pads of Sony, Microsoft, Nintendo and Amazon, pads made for iPhone (MFi), and those that iOS's data base
knows. Code: `xnu-overlay/iokit/Kernel/arm/hid/B2LHIDDevice.h` (the kernel's objects), `b2l_hid_elements.h` (what a
descriptor says), `B2LHIDResource.h` (the way to the process that made the device). Test: `tests/test_hid_gamepad.py`.

## The way of a pad

1. `bluetoothd` (or `BTLEServer` for pads of Bluetooth Low Energy, as the newer Xbox ones) pairs the pad and makes a
   HID device through `IOHIDResource`.
2. An iPhone's kernel shows it as an `IOHIDDevice` with an event service below it, of the class
   `AppleGCHIDUserEventDriver`, with `GameControllerCategory`: `ps5`, `ps4`, `psaccess`, `xbox`, `switch` or `luna`.
3. `backboardd` picks a plug-in in `/System/Library/HIDPlugins/ServicePlugins` by that word. The plug-in opens the
   `IOHIDDevice` (IOKit's IOHIDLib, connection type 0x484944), reads the pad's reports as they are, sends it reports
   (motors, lights) and asks it for some (calibration). It makes the events; `GameController.framework` gives them to
   games, and shows the pad in Settings > General > Game Controller.
4. A pad without a plug-in: launchd starts `gamecontrollerd` when an `IOHIDDevice` of a pad or a joystick appears. It
   opens `IOGCDynamicDeviceProbe` (a child of the device), looks in its data base, accepts or refuses, and on yes asks
   for the event service anew; that one has the word `dynamic`, which the plug-in for generic pads takes.
5. An MFi pad (the cross as four values, buttons 1 to 8, two sticks, the menu button): the kernel itself makes the
   events, the word is `mfi`.

Until this round the kernel made of any HID device one event service that knew screens, knobs, keys, mice. A pad paired
and no game saw it. None of the classes above was there.

## What is new

- For a pad, and only for a pad, those classes. A pad is a device with a top collection of usage 1:4 or 1:5. If it also
  has a keyboard, a mouse, a knob or a screen it is a pad only when it is one of the makes with a word of its own.
- Devices of `airplayd` (a car's screen, knob and buttons in CarPlay) are never pads: they are made as before.
- Get and set report, waiting or not. The kernel puts the question on the queue it shares with `bluetoothd`, which
  answers by method 3 of its connection. An answer is waited for 1 second, or what the program names (50 ms to 20
  minutes); then the program gets a time-out. 16 questions can be open. If `bluetoothd` goes, all are ended.
- Refused, because no plug-in of iOS was seen to need them: to set a single value of an element, to read a feature
  value by its element, to have a device for one program alone.

## The log

- `B2L PAD: bluetoothd made pad 0x…, maker 0x054c model 0x0ce6, usage 1:5, descriptor of N bytes: … iOS has a plug-in for it: ps5`
  (or `no plug-in of its own for it`): the device is there.
- `B2L PAD: pad 0x… has the event service 0x…, "ps5"`: what backboardd looks for is there.
- `B2L PAD: backboardd opens pad 0x…`: the plug-in took it.
- `B2L PAD: pad 0x… report N of N bytes: good, N programs read it` (the first three, and the first four that are not good).
- `B2L PAD: pad 0x…: set report N of N bytes: 0x0` / `get report …` (the first six, and the first six failures).
  `0xe00002d6` is a time-out, `0xe00002eb` ended, `0xe00002d7` nobody listens.
- `B2L PAD: iOS's data base of pads has pad 0x…` / `does not have pad 0x…`: gamecontrollerd's answer.
- `B2L PAD: … asks for the pad's event service anew`: after a yes.
- `B2L PAD: … closes pad 0x…, N values did not fit its queues`; `B2L PAD: pad 0x… goes after N reports, …`: the totals.

No name, address, serial number or content of a report is written.

## Off

Boot argument `b2l_gamepad=0`: a pad is then the event service without events that it was.

## Not known until a pad is there

All this was read in Apple's published source and in the programs of iOS 27.2.1, and tested on a computer as far as a
computer can. No pad has been tried. Pads by cable would need a USB HID driver, which this port has not.
