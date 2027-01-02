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

malthiscode/ios-b1lte runs the same console on another Galaxy S10, from
Jesvi-iOS's copy of Scion's driver (`drivers/usb`, APSL 2.0). Round 115 takes
its parts from there.

## Steps

`b2l_usb=N` does the first N, each said in the log (`B2L USB:`); 0 nothing.

1. **Look.** Writes nothing. It reads, in order:
   - the power domain;
   - the clocks, only when the domain is on;
   - USBCON and the DWC3, only when their clocks are on.

   A block that is off is never touched.
2. **The PHY:** out of isolation, the S10's sequence, high speed only.
3. **The controller** reset and set up as a device, its pull-up off.
4. **The pull-up:** the PC sees a device (1209:0001) and asks.
5. **The serial port:** the log goes out, the console takes lines.
6. **Later:** an adb interface on the same controller.

## Boot 101 was read wrongly

pd-fsys0a read `config 0x1 status 0x1`, and round 101 took that for off: it
wanted all four low bits of the status. Only bit 0 says on (Samsung's
flexpmu_cal_local_exynos9820.h, read for facts; ios-b1lte made the same
mistake, B1L-0374, and found it, B1L-0375). The domain is on at boot and
nothing has to be switched.

## Round 115: the serial port (b2l_usb=5)

- `bsd/dev/b2l_usb_gadget.c`: the PHY, the DWC3, endpoint 0, the port.
- `bsd/dev/b2l_usb_acm.h`: the descriptors and the requests.
- `bsd/dev/b2l_usb_log.h`: the place in the console's ring. The first PC to
  open the port gets the log from the kernel's first line (the last 4 MB).
- `scripts/usb-console.ps1`: the reader for Windows, which needs no driver
  (usbser.sys).

Console: `help`, `stat`, `uptime`, `log`, `ps`, `stack NAME` (or its number from `ps`; the threads of a
program), `metal NAME,...` (who else sees the Metal device), `sysctl NAME` (read only),
`usb [restart | drop MS | watch on|off]`, `library on|off` (our library in the apps that
start from now on), `flip [one|newest|queue]` and `touch [raw|HZ]` (round 140's
two changes to how motion looks, to compare them by eye), `ease [on|off]` (round 176: the GPU's
clock lower with little to do), `launch on|off` (what
each app that starts does in its first three seconds, in the log) and `launch NAME`
(what a program that runs already does in the next three), `metal -NAME`
(one program is not shown the Metal device), `recovery` (syncs the log and
restarts into TWRP). It cannot write files or signal processes, and sets
nothing but these switches, which the next boot forgets.
Whoever plugs the phone into a PC can read its log, which by this port's rule
has no network name, address or key in it.

Nothing is written to the MAX77705, whose USB switch the boot leaves as it is.
In ios-b1lte the PC saw the phone only after the cable was plugged in again;
the link restarts by itself up to five times for that case.

`tests/test_usb_gadget.py` runs the whole driver against a pretended controller
and a pretended PC: the steps, a block that is off, Windows' requests, the log
sent whole and sent again, a replug, a stuck link.

## Boot 115 (build 109)

The phone's side came up whole: PHY, controller, pull-up on. Then "link no PC
talking": line J, no reset, no request, five restarts, and Windows showed no
new device. The PC never saw the pull-up. The USB-C switch in the MAX77705 is
most likely not set to the processor's USB at boot, as in ios-b1lte, where the
PC saw the phone only after the cable was plugged in again. The pull-up stays
on after the restarts, so the next test is to unplug and plug the cable again
once iOS runs. Nothing is written to the MAX77705.

## Boot 116 (build 110): it works

Windows showed "Dispositivo seriale USB (COM10)" (USB\VID_1209&PID_0001),
high speed, no driver asked for. The log came whole from the kernel's first
line, live after it, and `stat` answered. The PC saw the phone at 127 s, after
the link's five restarts had given up at about 58 s: most likely when the cable
was plugged in again, which points again at the MAX77705's switch.

    pwsh -NoProfile -File scripts/usb-console.ps1 -Out ..\logs\usb.txt

## Round 136: it keeps trying

Boot 139 ran 1915 s with the cable in and the PC never saw the phone: after
the five quick restarts (49 s) the gadget waited for a reset that never came.
VBUS is forced valid, so the driver cannot see a cable arrive. Now, after the
five, the pull-up is taken off for a second and the link restarted about
every 31 s for as long as no PC talks. The first three of these are written
to the log, then one in thirty; a restart that fails is always written.

## Round 151: the PC sees the phone without touching the cable

After each restart from TWRP the cable had to be pulled and put back. The logs of 25 boots say the same: the controller offers
itself from the first second, restarts the link every few seconds, and counts "0 resets"; no PC spoke before 45 s, that is, before a
person was there. In boot 160 the charger lost its voltage at 120 s, had it back at 121, and the first bus reset came then.

**The data wires were open.** D+ and D- go through the MAX77705, which has a switch on them (open, USB, UART). The stock kernel that
runs under TWRP opens it when it goes down, and then resets the chip's USB block. The chip closes it by itself for a cable that
comes; for one that is there already nobody did.

**What changes** (`iokit/Kernel/arm/b2l_socket_path.h`, from the battery driver's timer, which owns that bus). With a voltage in the
socket and no PC heard for 1.5 s the switch is read, and closed to USB if it is not. If it was closed and still nobody speaks, the
chip is asked to look at the cable again; the third time its USB block is reset, as the stock kernel does. Three times for a cable, none
once a PC was heard on it. When the cable goes the switch gets back what it had, the state from which the chip does it alone. A wall
charger's cable is left alone. `b2l_usb_path=0`: as before; `2`: only says how the switch is. `tests/test_socket_path.py` runs it against
a made-up chip, with the cable pulled at every moment.

Not tried on the phone yet. To read, some two seconds after the start: "B2L USB PATH: the switch was not on USB: closed now (0x3f, 0x09)",
"the data wires go to USB", and "bus reset 1" with no hand on the cable. If the first line says 0x09 already, the switch was not the cause.

## Round 158: the phone from the PC

On the phone since build 153 (boot 175): the lock screen seen, unlocked with a finger from here, the camera opened and two
photographs taken. While iOS runs, the serial port shows what is on the screen and moves a finger
and the keys, so that a change can be tried without anybody at the phone:

```
pwsh scripts/usb-remote.ps1 -Key KEYFILE -Out DIR 'press power' 'wait 800' 'swipe 589 2500 589 900' 'wait 1000' screen
```

`tap X Y [MS]`, `swipe X Y X Y [MS [HOLD]]`, `pinch X Y X Y FROM TO [MS [HOLD]]`, `press power|louder|quieter|home [MS]`, `wait MS`, `screen [N]`: 64 at most
waiting, done one after the other in the phone's own time. Places are in iOS's pixels (1179 x 2556).

**A key.** Who has the cable and this open sees and does what the phone's owner can. So a public build opens for nobody:
the kernel carries an empty slot, and `scripts/attach-remote-key.py` writes 32 random bytes into it, in an image on the
owner's computer. `open KEY` comes first; after a wrong one nothing is looked at for two seconds. It is shut again when
the port closes, the cable goes or the PC resets the link, and no finger and no key stays down then.

**A phone that is locked with an unlock code** (round 177, `passcode.md`) gives no picture and takes no finger and no file, whoever has the key: the code
first, on the phone or with `code CODE` (`-Code` asks for it, so that it stays out of the shell's history). The keys work, as they do in a hand.

**`vault`** (round 179, `vault.md`) asks how the files sealed under that code are, and switches it on and off. The number it shows once goes to the PC beside
the log, as a picture does (`<<B2L-PAPER LENGTH SUM>>`), and is in neither log.

**Nothing of it is kept.** The commands are not in the log (a finger on the keyboard types passwords), only how many were
done. A picture is copied from the surface the GPU last put on the panel (`b2l_fb_grab`), goes out between two pieces of
the log, with its sum, and its memory is given back. With the display off there is none, and no finger; the keys work.

**The finger** is the last of ten, told where it is every 4 ms on a straight way at an even pace, through the same door
as the panel's (`B2LHIDTouch::touch`): iOS cannot tell them apart. `B2L ANSWER` counts it like any other.

**On the PC the port is read by a thread of its own.** In boot 175 pictures that came with much of the log came damaged: the
phone had sent all of them, but the script was busy with the log and Windows had dropped six packets of 512 bytes (3072) without
a word. A picture that is damaged all the same is said so, and what the phone said after it is still found.

`tests/test_usb_gadget.py`: the driver whole, with the finger, the keys and pictures of every size, the cable out half
way through each. `tests/test_remote_key.py`: the slot and the script.

## Round 172: a file from the PC

Behind the same key. `send NAME-BYTES FILE-BYTES SUM` announces a file: how long its name is, how long it is, and the CRC-32 of both, one
after the other. The phone answers `send: go`, and from there on the port carries those bytes, the name first, and no lines. At their
end it says `send: there: N bytes in N ms`, or `send: NOT there:` and why. The name is in no line and in no log.

- **Speed.** A console line comes in transfers of one packet, one a tick: 256 KB/s. The file's come 64 KB at a time.
- **The disk does not hold up the port's driver.** It puts the bytes in 4 MB of memory, and a thread writes them
  (`b2l_usb_send.c`). With no room there no transfer is started, and the PC waits.
- **What is left of a broken one is never a command.** When the disk fills up or the PC goes away half way, the bytes still on their way
  would be read as lines, and a file may hold any. They are thrown away, to the last or until the port is opened anew.
- **Where it goes.** `file` and `ready` in a folder that the installer makes and watches ([the installer](ipa-installer.md#from-the-pc)); both
  are root's, and `ready`, which has the name, is written once the sum was right. No link is followed on the way there.

`tests/test_usb_gadget.py`: files of the lengths where a transfer ends, a disk slower than the PC, one that fills up, a damaged file, the port
closed, the cable out and a reset half way, all with commands among the bytes; eight drivers broken on purpose, all noticed.
