# B2L HID source provenance

The IOHID event, event-service queue, user-client sources and supporting headers
originate from Apple's published IOHIDFamily 1915.140.3 sources. Their original
copyright and license notices remain in each file.

The minimal IOHIDSystem/EventService/Resource scaffolding and consumer buttons /
digitizer bridge come from this workspace's A5 implementation, patches 0046 and
0058, at A5 commit 506775feb4e06cfb0c2b1278324560fc2236dd94. B2L uses a dedicated
owned workloop, removes automatic synthetic button injection and normalizes
single-contact sec_ts coordinates to 0..4095. Hardware access lives separately
in B2LInput.cpp. This does not supply Apple's complete HID stack.

Physical pin and HSI2C/parser references are the user's UEFI_beyond2lte keypad,
GPIO and B2LTouchDxe sources. The Bixby key is the
Action button since round 177 (docs/island.md).

The iOS26 wire adapter serializes current-format160-byte digitizer data with
a separate28-byte queue header for every child event, plus native depth and
subtree counts. See docs/build-0089.md and tests/test-hid-collection.py. This
format differs from the original IOHIDFamily flat legacy collection.

Round 130 adds two files written for this port (BSD-2-Clause, no Apple code):
`b2l_hid_report.h`, a reader of HID report descriptors and reports in plain C
(what an event driver takes from them: touches, keys, scroll, a knob's axes),
and `B2LHIDResource.h`, the `IOHIDResource` service and its user client, by
which a program makes a HID device of its own (CarPlay does, for the car's
touch screen and buttons). The interface is the one Apple's published
IOHIDFamily describes; the device made here is the event service itself, not
an IOHIDDevice with an interface and a driver on top. It is included at the
end of `B2LHID.cpp` and published under the touch service's provider, so it
needs no new file in the kernel's file list and no personality.
`tests/test_hid_report.py` runs the reader on a computer.
