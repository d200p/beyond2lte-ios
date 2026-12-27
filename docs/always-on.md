# The time on a display that is off (round 167)

An iPhone with this identity shows the time, dimmed, while its display is off. iOS has the switch in Settings, Display &
Brightness, Always On Display.

**Why not iOS's own.** SpringBoard turns it on when the device tree says `always-on-time` for `disp0`. From then on it draws a
stack of pictures ahead of time and hands them to Apple's display processor, which shows them by itself while everything else
sleeps; each step has a watchdog, and SpringBoard is ended when one does not come to its end. There is no such processor here
and nothing that could answer in its place. So the device tree stays silent and the feature is made of what the phone has.

**The panel** (facts from Samsung's published table for the S6E3HA9) has a low power mode of its own: 30 refreshes a second out
of its own memory, 98.4 % of each dark, one of four levels, 2, 10, 30 or 60 nits. `B2LAlwaysOn.h` wakes it into that mode with
the picture already in its memory, lets the frames go for 110 ms, and holds them again. After that nothing runs for a minute:
no transfer, no GPU, the memory back at its slowest. For iOS and for every measure of the dark the display is off all the while.
The level follows the brightness the display had before iOS dimmed it on the way off.

**When.** Half a second after the display went off, and 15 ms into each new minute. `kern.b2l_always_on` is read by a thread of
our library in SpringBoard, which sleeps in it until a picture is wanted, and written with the answer: 460 rows of grey, or
none, which means dark. The picture stands somewhere else each minute, on a grid of 143 places within 24 pixels to each side
and 20 up and down, so that no pixel is lit for long.

**What.** The date and the time in the system's font, in the words of the phone's language (`userspace/b2l-always-on.h`). Not
the wallpaper and not the notifications, so of the page in Settings only the switch is shown. Dark stays dark while the phone is
not locked (a face at the sensor during a call), in Low Power Mode, and with the switch off.

**Waking** is quicker than from sleep: the panel is awake, so its low power mode ends and iOS's level comes back, without the
120 ms of the panel's sleep out. Until iOS's first frame the time stays where it was.

**If the panel does not take a command** it is turned off again; twice, and the feature is off until the next start.
`b2l_always_on=0` in the boot arguments: no row in Settings, no picture.

`screen` on the USB console shows the picture as the panel has it. Tests: `tests/test_always_on.py` (a made-up panel that
knows its own rules), `tests/test_kbd_library.py` (the drawing itself, on a Mac).
