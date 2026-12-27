# Two taps: the display on, the display off

Round 167, asked for by the phone's owner on 27 December 2026. Written and tested on the computer; what the phone says of it goes below.

## On: the dark glass (kernel)

iOS has a tap to wake of its own, one tap, for iPhones whose glass scans on in the dark; here the touch chip had no power in the dark at all
(round 164). The chip has a program for this: told which gestures to look for (0x91, place 0, 0x20: two taps) and put into its low power
mode (0xe4 = 1), it scans now and then by itself, wakes nobody for a single touch, and pulls its line for two taps with one event of kind 2,
type 1. The kernel looks at the line every 30 ms in the dark, as before, and asks the chip nothing while it is quiet. Two taps are the power
key, down and up: everything after that is iOS's.

- `b2l_touch_tap.h`: the way there and back, one step a look; `B2LInput::touchTap()` says it to the chip. A second after the display goes
  off it is sent there; asked 50 ms later whether it went, up to five times. The display on: back, and set up again (60 ms).
- A chip that does not go, or that is not heard while it listens, is set up the slow way and not sent there again in that dark; after three
  darks in a row, not until the phone starts. Then the rest without power of round 164 takes over: two taps need the chip's supplies.
- Cost: the chip in its low power mode keeps 1.8 V and 3 V. To be measured in the dark against 477 mW with a cable (boot 178).
- `b2l_tap_wake=0` in the boot arguments: as in build 156, no power in the dark and no two taps.

## Off: an empty place (SpringBoard)

`userspace/b2l-two-taps.h`, in the library SpringBoard loads: one recognizer on the Home Screen's view and one on the lock screen's. It takes
no touch from anybody. Not on an icon, a widget, a notification, a button or in a folder, and not while icons are being arranged. In an app
two taps belong to the app. SpringBoard asks the kernel to press the side button (`kern.b2l_side_key`, for SpringBoard alone), so locking,
sounds and the way back are the button's. `b2l_tap_sleep=0` leaves it out.

Boot 181 (build 158), over the cable: two taps on the empty place beside Settings' icon and on the lit lock screen turned the display off, the time
stayed on it; two on Safari's icon opened Safari, two on a widget opened Maps. The dark glass is still to be tapped by a finger: the
cable's touches do not go through the chip.

Boot 182: two taps woke it once and never again, and it looked as if the always-on display had to be on for it. It had not: in no boot had the
chip come back from its low power mode when told to. It was asked after 20 ms and then every 20, each question cut off after 3 ms, while the chip
holds the bus's clock as it changes over; Samsung leaves it alone for 50 ms and waits 100 for that clock. It was then set up the slow
way, which went well, and by the rule above never sent to listen again. Round 170: left alone for 50 ms, waited for, told three times at most; and the
slow way counts as a way back. A touch that worked once is tried again for as long as it takes. To be confirmed by a finger, several darks in a row.

## To read

`B2L TOUCH: in the dark it listens for two taps`, `B2L TOUCH: two taps in the dark (N so far; M other events)`, `B2L TOUCH: back from the dark (N): M ms after the
order ...` (the first four darks), `B2L SB TAPS: ...`.
Tests: `tests/test_touch_tap.py`, `tests/test_two_taps.py`.
