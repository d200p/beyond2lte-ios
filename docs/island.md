# The Dynamic Island around the camera's hole, and the Action button (round 177)

## The island

The model this phone is to iOS has a slot in the middle of the status bar, 126 x 36.7 points, 14 points from the top; the S10 has a
hole at the right, its middle at about point 354, 24 of 393 x 852 and 32.5 points wide (from Samsung's own cutout, 203 x 149 pixels at the
right corner of 1440 x 3040: not measured with a ruler). `/product/island-notch-location` in the device tree is what MobileGestalt's
`DeviceSupportsDynamicIsland` looks for; with it SpringBoard shows what an iPhone shows there. Everything of the island is iOS's own;
`userspace/b2l-island.h`, in SpringBoard only, changes seven answers on their way:

| what | iOS | here |
|---|---|---|
| the width without glass, `-[SBUISystemApertureLayoutMetrics sensorRegionSize]` | 126 | 44 |
| the places of the black shapes, as `SBSystemApertureViewController` takes them from its preferences | centred; a second one at the right | the pill ends around the hole and grows to the left, the second one at its left; an open one lies below the hole |
| the content at the pill's right end, `-[SAUIElementView _layoutProvidedView:...]` | beside the edge | 31 points further in, so that the hole is free |
| the status bar's room, `-[STUIStatusBar setAvoidanceFrame:animationSettings:options:]` | clock and icons make room | laid out as at rest; Wi-Fi and battery slide left of the pill with the pill's own spring, and back |
| the black patch over the slot, `_SBSystemApertureMagiciansCurtainView` | drawn while something is shown | never drawn (round 182) |
| an app's own room in the status bar, `-[SBSwitcherController statusBarAvoidanceFrameForLayoutRole:layoutState:]` | 76 x 54 points in the middle, for an iPad's window handle | none (round 182) |
| a touch on a black shape, `-[SBSystemApertureContainerView pointInside:withEvent:]` | taken, empty or not: it stretches under the finger | an empty one takes none; a small one that shows something takes none in its last 44 points, around the hole (round 183) |

iOS's preferences and descriptions are never written to: the views get copies (`copyWithBlock:`), so the reckoning behind them (which goes on
from the last state) does not see the difference. Between a small and an open island the place is a mixture by height, without a step. The
icons can be moved because their region is made "offsetable" at its birth, which is what iOS does with the iPad's status bar. If there is no
room between clock and pill the icons are left out for as long as it lasts. On its side the display has no status bar beside the hole and nothing
is moved. A class or a method that is not as it was read: nothing at all is changed, and the log says which.

Round 182, from the user's pictures of boot 200 on a white page. iOS covers an iPhone's slot with a black patch as long as the island shows
something; here it lay over the Wi-Fi and battery icons. And over every app iOS leaves room for the handle an iPad's windows have: with an
iPhone's slot in the middle it makes no difference, with ours the two together were 54 points high and 76 wide at least. So an island at rest
looked like a small one (the icons stood 33 points to the left in every app, always) and a small one like one that opens (they moved by three
quarters of the way, and the battery was half under the pill). In build 169
the patch was there for ever instead: a rendering configuration of zeroes is the plain black shape, and nothing at all is style 1 without its
flag (round 183; read in `-[_SBSystemApertureGainMapView setRenderingConfiguration:]`, and seen where iOS puts a view away). The sensor's width must not be changed on the running phone: iOS keeps what it
was told, and a black shape stays behind until it is put back.

The end around the hole is told by the place of the touch, not by asking which shape has the hole. The shapes stand in a view of the display's size
(`_containerParent`), and there a small one around the hole ends at the same point however wide it is, and the second one ends before that part begins; so
"a small shape, and from 328 points on" is the whole rule. It matters that it is the place: what iOS takes for a small shape is larger than the shape
(`systemApertureContainerView:hitRectForBounds:debugColor:`, more above it and at its sides), and would have gone on to the corner the pull for Control
Centre starts from. The rest of the pill is touched, held and pulled as iOS says, and an open island everywhere. `pointInside:withEvent:` is asked by the two
gestures (`_containerViewForTouch:ofGestureRecognizer:initialLocation:`) and for what is under the finger, so nothing else has to change. Not tried on the
phone yet.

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
