# The Dynamic Island around the camera's hole, and the Action button (round 177)

## The island

The model this phone is to iOS has a slot in the middle of the status bar, 126 x 36.7 points, 14 points from the top; the S10 has a
hole at the right, its middle at about point 354, 24 of 393 x 852 and 32.5 points wide (from Samsung's own cutout, 203 x 149 pixels at the
right corner of 1440 x 3040: not measured with a ruler). `/product/island-notch-location` in the device tree is what MobileGestalt's
`DeviceSupportsDynamicIsland` looks for; with it SpringBoard shows what an iPhone shows there. Everything of the island is iOS's own;
`userspace/b2l-island.h`, in SpringBoard only, changes four answers on their way:

| what | iOS | here |
|---|---|---|
| the width without glass, `-[SBUISystemApertureLayoutMetrics sensorRegionSize]` | 126 | 44 |
| the places of the black shapes, as `SBSystemApertureViewController` takes them from its preferences | centred; a second one at the right | the pill ends around the hole and grows to the left, the second one at its left; an open one lies below the hole |
| the content at the pill's right end, `-[SAUIElementView _layoutProvidedView:...]` | beside the edge | 31 points further in, so that the hole is free |
| the status bar's room, `-[STUIStatusBar setAvoidanceFrame:animationSettings:options:]` | clock and icons make room | laid out as at rest; Wi-Fi and battery slide left of the pill with the pill's own spring, and back |

iOS's preferences and descriptions are never written to: the views get copies (`copyWithBlock:`), so the reckoning behind them (which goes on
from the last state) does not see the difference. Between a small and an open island the place is a mixture by height, without a step. The
icons can be moved because their region is made "offsetable" at its birth, which is what iOS does with the iPad's status bar. If there is no
room between clock and pill the icons are left out for as long as it lasts. On its side the display has no status bar beside the hole and nothing
is moved. A class or a method that is not as it was read: nothing at all is changed, and the log says which.

The numbers come from the kernel (`kern.b2l_island`, `bsd/dev/b2l_home_screen.c`), so that the eye can judge on the running phone:
`island X Y [ACROSS [SENSOR [CLEAR [DOT]]]]` on the USB console, in tenths of a point; `island off` is iOS's own place. They hold until the next
start. `b2l_island=0` in the boot arguments leaves the library's part out (the island is then in the middle).

## The Action button

The key below volume (Bixby) was Home until round 176. MobileGestalt's `RingerButtonCapability` is whether `/buttons` has
`function-button_ringeren`; with it Settings has the page "Action Button", SpringBoard makes an `SBActionHardwareButton`, and Control Centre
offers silent mode, which this phone had no switch for. The button tells of itself as a keyboard event of the telephony page (0x0b), usage 0x2d,
the old ring switch's: `-[SBActionHardwareButton handleRingerButtonEvent:]` takes nothing else. `/product/ringer-button-location` is where the
screen's edge swells beside it (46 to 56 mm from the top). `b2l_action_key=0`: Home, as before. On the USB console `press action [MS]` and, as
before, `press home`.

Tests: `tests/test_island.py`, `tests/device_tree_test.c`, `tests/test_mg_refresh.py`, `tests/test_usb_gadget.py`.
