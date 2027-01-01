# The brightness slider (round 115)

iOS's slider did nothing: no service took its value, and the panel stayed at
the level the boot loader left.

## What iOS wants

malthiscode/ios-b1lte found it on the same iOS build (23G90) and the same
iPhone17,2 identity (BSD-2-Clause, B1L-0361 to 0373):

- an `AppleARMBacklight` service under the display with `backlight-control`;
- on it `IODisplayParameters`, `backlight-marketing-table` (the slider's
  curve) and `backlight-calibration-parameters`. With one of them missing
  CoreBrightness crashes inside backboardd, and launchd restarts the phone at
  backboardd's second crash;
- `backlight-control` on AppleCLCD itself makes iOS crawl: it is not there.

`iokit/Kernel/arm/B2LBacklight.h` publishes the service. The slider's curve is
this port's own (1 + 8x + 2166x^4 nits); no table of Apple's is used.

## What the panel gets

Three packets: the level-2 key, the AOR (command 0xB1) and the latch, with the
frames held and never while the panel sleeps. The AOR stays between 0x14 and
0xBC9, the panel's normal range (`b2l_backlight_model.h`, the nits table from
ios-b1lte). Each fade's last value is read back; one that does not match stops
all writing until the next boot. After a wake the level is sent again.

If backboardd ends in its first two minutes the service is withdrawn for that
boot, so that a crash cannot become a loop of restarts. Later it stays (round
121): without it iOS 27 cannot switch the display off, and SpringBoard ends at
every sleep (boot 120).

`b2l_backlight=0` nothing, `1` the service without commands, `2` all (default).

## An OLED (round 148)

iOS took this panel for an LCD: it asks MobileGestalt for `OLEDDisplay`, which
is whether `/product` in the device tree has `oled-display`, and it did not.
Read in 24B156, who asks and what the answer changes:

| Who | What |
| --- | --- |
| QuartzCore | the kind of panel given to HDR, one bit of the display's limits. Its frame rates ask first whether this is a phone: unchanged |
| CoreBrightness | the name of its power report |
| libEDR | a general HDR model, only for a board it does not know. This is also where iOS itself guards an OLED: a still HDR picture is dimmed step by step (`MitigateBurnIn`, its "SBIM") |
| SpringBoard | the edge of the screen that swells beside a button being pressed, if iOS's own switch for it (Meatballs) is on |
| Photos, Safari's reader, the icons, the battery's account | their darkest shades, the kind of panel written down |

backboardd itself does not ask. `supports-burnin-mitigation` is said too, since
an iPhone17,2 says it (MobileGestalt's `SupportsBurninMitigation`). None of iOS's
libraries asks for it. It is a statement and guards nothing.

### Who looks after the panel

On an iPhone, two programs, not libraries (read in 24B156):

| Program | What it does | Here |
| --- | --- | --- |
| `/usr/libexec/IOMFB_bics_daemon` | BICS, the burn-in compensation: keeps each pixel's history of use in `/var/hardware`, works out how much each has faded and gives the display a map that evens it out; every two days, on the charger | never started: launchd starts it only where the device tree has `hilo`, `display-hilo` or `twodbl` |
| `/usr/bin/IOMFB_FDR_Loader` | gives the display the factory's calibration of that very panel | starts, finds neither `IOMFBLaunchFDR` nor `NormalModeEnable`, ends at once with status 1; harmless |

The counting and the correcting themselves are done by Apple's display
processor (DCP), which the first one only serves. An S10 has none, so naming
those nodes would start a program that finds nothing to talk to: they stay out
of the device tree. Half of its place is taken since round 148: the whole
picture stands up to two of the panel's points beside its place, one further
every three minutes, so that the clock, the battery and the bar at the bottom do
not always wear the same ones (`b2l_pixel_shift.h`; the GPU's last copy to the
panel reads so many points beside, nothing more is drawn; `b2l_pixel_shift=0`
leaves it in place). The other half, a counter of this port's own (a coarse sum
of what each spot has shown) and a picture evened out by it, is not written.

The S10's panel has guards of its own, in its driver chip (facts from Samsung's
driver for it):

- the automatic current limit (ACL): up to 15 % off when more than half of all
  the light is asked for. Samsung keeps it on. **On here since round 148**
  (`B2L BACKLIGHT: the panel's current limit`; `b2l_panel_acl=0` leaves it out);
- voltage by the panel's temperature, which the phone has to tell it: not told
  here. The panel starts with 25 degrees, and Samsung tells it another value only
  in the cold (0 and -15 are the ones its driver is tried with);
- the clock of the always-on display moved about by the chip itself: this port
  has no always-on display.

Nothing in that driver counts the wear of single pixels: what evens it out is
not in the chip.

An iPhone also says where its buttons are (`side-button-location`,
`volume-up-button-location`, `volume-down-button-location`: five u32, the
picture's width and height, the button's distance from the top of the picture,
its length, and how many of these units a millimetre has). Without them
SpringBoard takes 3/10 of the height for power and volume up and 4/10 for
volume down. Since round 152 the S10's own are there
(`uefi/XnuLoader/DeviceTree.c`), measured with a ruler on two photographs and
against a picture on the panel: volume 19 to 38 mm from the phone's top edge,
power 27.5 to 37.5, right to about 2 mm; volume down then put 2 mm lower, as
its owner saw it.

### Round 171: the panel's limit, its first light, its colours

- The panel's current limit (15 % less for a page that is all white, as the S10 does it) was written one byte too early and did nothing.
  `b2l_panel_acl=0` leaves it off.
- The light comes on after the first picture has reached the panel, which is ready 10 ms after "sleep out" (`b2l_panel_wait=120`: as
  before). The panel is told its temperature and its supply chip's meter is read: `B2L POWER: the panel's own`.
- The controller's clock was 640 MHz always. 333 MHz carry this panel's pictures, 200 a still one (`b2l_disp_khz=0` leaves it alone);
  should the link once complain, 640 for the rest of the boot: `THE LINK TO THE PANEL COMPLAINED`.

**Colours.** At every start iOS hands the display a matrix of nine numbers (IOMobileFramebuffer's method 55; with a picture, for the
Accessibility filters, method 69), and at each of 172 starts it was refused: Night Shift, the colour filters, Reduce White Point and
True Tone did nothing. Behind our channel in the display controller stands a block that does it for nothing, once the gamma is undone and
before it is put back (`b2l_colours.h`, `B2LColours.h`): out = M in, linear light, 16 bits of fraction. The block is not touched before iOS asks
for a matrix that changes something. `b2l_colours=0`: refused as before. In the log `B2L COLOURS:` with the nine numbers. Tests:
`tests/test_colours.py` (every value from 0 to 255 comes back as itself), `tests/test_framebuffer_queries.py`.

**Reduce White Point** (round 179) still did nothing after round 171. Its matrix is the one that changes nothing; how far to go is a number
beside it, method 68's third setting in 65536ths of the light, never under 0.05, and that was refused. The whole display has the same
number in method 50 (the brightness limit times the light's own scale; always 1 in our logs), refused as well. Both are now a factor on
the matrix in the same block, in linear light. Under 0.05 or over 1 is refused: a screen nobody can read cannot be put right by hand.
`b2l_colours=2`: the matrices only, as in round 171. In the log `B2L COLOURS: reduce white point: N thousandths of the light: done`.
**Classic Invert** is not done: it is method 51 and a number in the picture's record, and the block would need its second curve the other
way round, which nobody has tried on this controller. No log has a request for it yet.
