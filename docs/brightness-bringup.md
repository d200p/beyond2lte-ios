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
