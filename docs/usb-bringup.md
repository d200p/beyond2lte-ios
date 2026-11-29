# USB in iOS

In iOS the PC sees no device on the cable, so adb works only in TWRP. XNU
has no USB device-controller driver for this phone yet.

## The hardware

The S10's own device tree (`device/s10-live.dtb`) gives these addresses. The
power domain and the clocks come from Samsung's exynos9820 kernel
(cmucal-sfr.c, exynos9820-pm-domains.dtsi; GPL-2.0, read for facts only).

| Part | S10 | S9 (Scion) |
|---|---|---|
| Controller | DWC3 at 0x10C00000, interrupt 241 | DWC3 at 0x10C00000, interrupt 244 |
| PHY control ("USBCON") | 0x10B00000; combo PHY at 0x10AE0000 and 0x10AF0000 | 0x11100000; 0x110A0000 and 0x110B0000 |
| PHY isolation | PMU 0x15860000 + 0x72C, bit 0 (DP: + 0x704) | PMU 0x14060000 + 0x72C |
| Power domain | pd-fsys0a, PMU + 0x2200 (status at + 0x2204) | |
| Clocks | CMU_FSYS0A 0x10A00000: USB31DRD gates + 0x2014 to + 0x2030, Q-channels + 0x3020, 0x3028, 0x302C, 0x3030, user mux + 0x120 | CMU_FSYS0 0x11000000 |
| PHY settings | `is_not_vbus_pad` 1, `common_block_disable` 1, `use_io_for_ovc` 0 | the same |

Scion runs the S9's port as a USB serial console. Its code
(Scion-Project/scion-kernel `drivers/usb`, APSL 2.0) has two parts:

- `hakios.exynos_usb.c`: the PHY sequence. The PMU isolation bit, the
  Q-channel workaround, the link and PHY resets, the 2.0 PHY powered, VBUS
  forced valid, and the SuperSpeed lanes held idle.
- `hakios.dwc3.c`: a device-neutral DWC3 gadget presenting a CDC-ACM serial
  port.

## Steps

1. **Look.** `b2l_usb=1`, round 101. Writes nothing. It reads, in order:
   - the power domain;
   - the clocks, only when the domain is on;
   - USBCON and the DWC3 (GSNPSID, GCTL, GSTS, the PHY configuration, DCFG,
     DCTL, DSTS), only when their clocks are on.

   A block that is off is never touched.
2. **The PHY:** out of isolation, the S10's sequence, high speed only.
3. **The controller as a device:** a serial console (Windows shows a COM
   port) for the log and a few commands.
4. **Later:** an adb interface on the same controller.

## Boot 101: the block is off

pd-fsys0a read `config 0x1 status 0x1`: the power domain is off at boot,
and the PHY is isolated (0x72C bit 0 clear). Step 1 rightly read nothing
else. Step 2 has to switch the domain on first, as Linux's exynos-pd does,
before any clock or PHY register.
