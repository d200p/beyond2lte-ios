# Rear flashlight (S2MPB02)

The S10's rear LED is driven by the flash block of the S2MPB02, the camera
PMIC. The Galaxy S9 uses the same chip, on the same bus and address. Scion
lights it on the S9 (Scion-Project/scion-kernel,
`drivers/camera/exynos/hakios.s2mpb02_torch.c`, APSL 2.0). B2LTorch follows
its facts and its staged, read-back approach; the code is ours.

## Where it is on the S10

The facts come from the S10's own device tree (`device/s10-live.dtb`) and
the S10's Samsung kernel (exynos9820). That kernel is GPL-2.0, read for facts
only.

| Part | S10 | S9 |
|---|---|---|
| Chip | S2MPB02 at 0x59 on `hsi2c@10920000` (USI10 of PERIC1) | same |
| Bus pins | gpp6-0/1, function 2, no pull | same |
| USI10 mode word | 0x10821038 (`usi_10`), 4 = I2C | the 9810's |
| Torch pin | gpg2-4 of PERIC0's GPIO (0x104300C0) | same |
| Flash pin | gpg3-**6** of PERIC1's GPIO (0x108300C0) | gpg3-5 |
| `FLED_CTRL2` | `[3:0]` = 4 (no iris LED in beyond1lte's defconfig) | 0x38 (iris IR LED) |
| USI10 clocks (CMU_PERIC1, 0x10800000) | PCLK +0x20EC, IPCLK +0x20E8, RSTNSYNC +0x2078, Q-channel +0x3060, divider +0x1828, mux +0x260 | other offsets |

The LED is lit the way Android lights it (leds-s2mpb02, its GPIO way):

1. **Set up once.** `FLED_CTRL1` low-voltage mode off and `[7:6]` = 0, so the
   pins turn the LED on and off. The torch's current goes in `FLED_CUR1[3:0]`
   (20 mA a step), its timer in `FLED_TIME1[3:0]` (0xF), and `FLED_CTRL2[3:0]`
   is set to 4.
2. **On:** flash pin low, torch pin high.
3. **Off:** both pins low.

Android's flashlight is 60 mA (code 3). The S10's torch table tops out at
code 12, and Samsung's five user steps at code 10 (200 mA).

## Safety

- The S2MPB02 also makes the cameras' supplies. So only `FLED_CTRL1`,
  `FLED_CTRL2`, `FLED_CUR1` and `FLED_TIME1` (0x12 to 0x15) are ever written
  for the light. Since round 144 the [cameras](camera-bringup.md) write their
  supplies through the same bus, under one lock, and only those
  (`b2l_s2mpb02_model.h`).
- Each write is read back. A write that does not read back ends all writing
  for the run.
- The pins are the SoC's, so a restart turns the LED off.
- The light stays off while the battery is above 45 °C. One that is lit goes
  out then: the driver looks every 20 seconds.

## Steps (`b2l_torch=N`)

| N | What it does |
|---|---|
| 0 or none | Nothing. |
| 1 | Look only. Reads the bus's clocks, pins and mode, brings the bus up, and reads the chip's ID and the flash block's registers. Nothing is written to the chip. |
| 2 | Everything in step 1, then Android's setup, then the light on for `b2l_torch_secs` (default 2, at most 10) at `b2l_torch_code` (default 3), then off. It starts `b2l_torch_delay_s` (default 15) after the driver starts. |

Round 100 boots with `b2l_torch=2`.

Each step writes these log lines:

- `B2L TORCH CMU:` the clocks as found.
- `B2L TORCH BUS:` the mode word, the pins, and the input clock (OSCCLK
  26 MHz through the divider).
- `B2L TORCH: S2MPB02 ID …` the chip's ID and the flash block's registers.
- `B2L TORCH: 2: …` the setup, then the light on and off.

## Not done yet

Control Center's flashlight button. It reaches mediaserverd's
FigFlashlight, which asks the capture stack for a back camera's
`TorchLevel`. On the S9, Scion gives FigFlashlight a stand-in device inside
mediaserverd whose torch level goes to the kernel (`userland/src/inject_media.c`,
MIT). Its addresses are those of iOS 16.5, so they would have to be found
again for 23G90. `b2l_torch_set()` (0 to 1000) is the kernel call it would
make.

## Boot 100: lit

The user saw the rear LED light for 2 s. The log, step by step:

- USI10's mux had CMU_TOP's branch (0x10) and was moved to OSCCLK. The
  mode word was 0 and became I2C (4). The bus pins were outputs (0x11) and
  became function 2 (0x22).
- The chip answered. Register 0 reads 0 on the S10. The flash block was
  `FLED_CTRL1` 0x33, `CTRL2` 0x34, `CUR1` 0xCC and `TIME1` 0x7F. Android's
  setup changed only `CUR1`, to 0xC3, and read it back.
- The light was on for 2 s at 60 mA, then off.

From round 101 the loader passes `b2l_torch=1`: the bus and the chip are
read, and the LED stays off.

## Round 126: Control Center's button

`b2l_torch=3` (the loader's value from this round): Android's setup is
written as in step 2 and the light stays off, ready for `b2l_torch_set()`.
The iOS side is Scion's camera library in cameracaptured
(`userspace/camera27`, `docs/third-party.md`): it gives the capture stack a
camera device whose `TorchLevel` is written, in thousandths, to
`/dev/hakios-torch` (`bsd/kern/b2l_hakios_dev.h`), which calls
`b2l_torch_set()`. The most iOS can ask for is `b2l_torch_code` (default 3,
60 mA), and the light stays off above 45 C as before. Not tried on the phone
yet.

## Round 127 (boot 127): no button to press

The light was ready, but Control Centre did not offer Flashlight.
MobileGestalt's `camera-flash` is whether `/product/camera` has a `flash`
property, and there was no such node. `XnuLoader/DeviceTree.c` now makes it
(as ios-b1lte and Scion do), and an `/arm-io/isp` node with `camera-front`
and `camera-rear`, from which iOS 27 takes `still-camera`: the Camera app's
icon is on the Home Screen only with that. Both cameras still show the test
pattern. The button itself has not been tried yet.
