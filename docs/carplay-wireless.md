# Wireless CarPlay on the S10: what it takes

Status: started in round 128 (20 December 2026). Nothing of it has run on the
phone or met a car yet. This is the map: every step of a wireless CarPlay
session, what iOS uses for it, and what this port has, has not, or does not
know yet.

Wired CarPlay is not part of this. The phone's USB is the port's own serial
console; iOS's USB device stack has no controller here.

## How a session comes to be

From Apple's own session for car makers (WWDC 2017, 717, "Developing
Wireless CarPlay Systems"), with the names of the messages from published
research on the protocol, and from the strings of iOS 27.2.1's own programs:

1. **Bluetooth pairing.** The car is discoverable and says in its inquiry
   response that it has CarPlay. Secure Simple Pairing.
2. **iAP2 over Bluetooth.** The accessory protocol: link, then the phone
   checks the car's certificate (the car is authenticated, the phone is
   not), then the car says what it is. iOS asks the user whether to use
   CarPlay with this car.
3. **Wi-Fi credentials.** The phone asks over iAP2
   (`RequestAccessoryWiFiConfigurationInformation`); the car answers with
   its access point's name, passphrase, security and channel.
4. **The phone joins the car's access point.** 5 GHz is what Apple asks car
   makers for; 2.4 GHz is allowed, with Bluetooth then off for the session.
5. **Bonjour.** The phone advertises its CarPlay control service on that
   network ("CarPlay Control advertising for Wi-Fi UUID" in CarKit); the car
   finds it and asks for a session.
6. **The session.** AirPlay, with the phone as the sender: the phone
   connects to the car's receiver and checks its certificate again. iAP2
   moves onto this link, and the phone tells the car to drop Bluetooth.
7. **Streams**, all over Wi-Fi: the screen (H.264, HEVC with newer cars),
   audio both ways (the car's microphone is the one Siri and calls use), and
   the car's touches, knobs and buttons as HID reports.

## What does it on the phone

All of it is on the phone's disk or in its shared cache (looked at on
20 December): `carkitd`, `caraccessoryd`, `accessoryd`, `iapd`, `iapauthd`,
`airplayd`, `videocodecd`, `CarPlay.app`, `CarPlaySettings.app`,
`CarPlaySetup.app`, `CarPlayTemplateUIHost.app`, and the frameworks CarKit,
CarPlayServices, CoreAccessories, AccessoryiAP2Shim, AirPlaySender,
MediaToolbox. In boot 128 `carkitd`, `accessoryd` and `airplayd` ran until
the shutdown.

iOS's own kernel has little that is CarPlay's: its hardware video encoder
has a usage mode for AirPlay, its USB stack knows a CarPlay device (wired),
and `com.apple.private.set-carplay-mode` is an entitlement of
`kern_resource.c`, which is XNU's and ours too. A wireless session is the
work of the programs above.

## Step by step: what this port has

| Step | iOS needs | Here |
| --- | --- | --- |
| iOS offers CarPlay at all | MobileGestalt `car-integration`, `iap2-protocol-supported`, `assistant` (Siri: CarPlay does not start without it) | Missing until round 128: each is the presence of a property in the device tree's `/product`, and the log of boots 127 and 128 has them among the lookups that found nothing. **Boot 129: CarKit's own log says the device is CarPlay capable** (boot 128's said it was not), and `airplayd` no longer says CarPlay is not supported |
| The row in Settings | **General > CarPlay** (not the first page). CarKit's preferences show it when the device is capable (the answer above: `car-integration` in `/product`, or a debug switch), the vehicle interface is allowed (a restriction, off by default) and the phone is not in lost mode | Boot 129: capable; no line about a restriction or lost mode; Settings logged nothing from CarKit in that boot, so the General page was most likely not opened. Not seen yet |
| Bluetooth pairing | classic Bluetooth, Secure Simple Pairing | Works (boot 128: the owner paired a phone) |
| Low energy roles | `bluetooth-le` | Given in round 128. Boot 129: Bluetooth is no longer struck out in Control Centre |
| iAP2 over Bluetooth | RFCOMM data through bluetoothd, `accessoryd` | Not known: no data connection has been tried. The Bluetooth worker counts data packets from round 128 on |
| The car's certificate | `iapauthd` and Apple's roots, all software | Not known |
| Joining the car's network | `carkitd` asks `wifid`; a WPA2 passphrase, the channel given | A join asked by iOS with a passphrase works (mode 26). `wifid` had 174 requests refused by this driver in boot 128 (the PHY mode, the country code, the rate, and numbers above 255 this tree has no names for); which of them CarPlay needs is not known |
| Low latency Wi-Fi | `wlan.lowlatency` in the device tree's wlan node | Not claimed: the driver has no such mode |
| Bonjour, the control service | mDNSResponder, `airplayd` | The network stack works; not tried |
| The session, its keys | AirPlaySender, corecrypto | Software; not tried |
| The car's display | Core Animation's virtual display (`FigInstallVirtualDisplay`), drawn by the window server | Not known. It is drawn through this port's Metal like every other display; mirroring to an AirPlay receiver takes the same path and can be tried at home, hence `display-mirroring` in round 128 |
| The screen's encoder | VideoToolbox H.264; on an iPhone the AVE hardware | **No hardware encoder here.** iOS has a software H.264 encoder (`H264SW.videocodec`, in the shared cache); whether MediaToolbox's processor takes it is not known. HEVC in software had to be registered by hand for the camera (Scion's library does), so H.264 may need the same |
| Scaling, colour conversion | the scaler driver, or software | No scaler driver (`AppleM2ScalerCSCDriver` is looked for and not found); VideoToolbox has software for it |
| Audio | CarPlay routes in `audiomxd`, AAC or Opus in software | Not known; `audiomxd` asks for `car-integration` at start |
| The car's touches | AirPlaySender makes a **virtual HID device** from the car's descriptor ("Created virtual HID device") | **Missing.** This kernel has the HID event service and its user client, and nothing that takes a device and its reports from user space (IOHIDFamily's IOHIDResource and IOHIDUserDevice). Without it CarPlay would show and not answer to touch |
| The car's location | iAP2 location messages to `locationd` | Not needed for a first session |

## Order of work

1. **Round 128.** The four properties in `/product`. After the boot: is
   there General > CarPlay in Settings, is there Screen Mirroring in Control
   Centre, and what does the log say the programs above look for and do not
   find (`B2L MISS` names the program).
2. **The encoder and the display without a car.** Screen Recording from
   Control Centre asks VideoToolbox for an encoder with no network at all:
   it says whether the software H.264 is taken. Mirroring to an Apple TV, a
   Mac or a television with AirPlay adds the virtual display, but may stop
   before it: AirPlay to such receivers has a FairPlay step CarPlay does
   not have (a car is checked by its own certificate), and FairPlay's
   kernel driver is one of the things looked for here and not found
   (`com_apple_driver_FairPlayIOKit`, by `lskdd` again and again).
3. **A car.** Pairing from Settings > General > CarPlay; how far it gets is
   in the Bluetooth sums and in `B2L MISS`.
4. **The encoder**, if step 2 shows it is not taken by itself.
5. **The virtual HID device** in the kernel: a touch screen's reports into
   digitizer events of the car's display.
6. What the car's side shows that nothing here could foresee.

## Seeing what iOS's own programs say

The kernel's log has what this tree's code says and what the kernel refuses
(`B2L MISS`). What `carkitd`, `accessoryd`, `airplayd`, `bluetoothd`,
`videocodecd` and `wifid` say themselves goes to iOS's own log, on the
phone's disk (`/private/var/db/diagnostics` and `/private/var/db/uuidtext`).
Round 121 read it once: both folders copied from TWRP, put together as a
log archive and read with `log show` on the Mac. From boot 129 it is read
on the PC, without the Mac: the files of the boot are copied from TWRP
(read only) and decoded by a reader written here for the purpose, which
stays outside this repository with the copies (they are Apple's programs'
words and the owner's data). It takes the `tracev3` files, their LZBITMAP
chunks, the `uuidtext` files for the message texts and the shared cache for
the names; lines are picked by process, by library and by text. A CarPlay
attempt is read that way.

## Where the facts are from

- The device tree of the iPhone17,2 in the firmware file already on the
  owner's disk (`DeviceTree.d94ap.im4p`, decoded with `tools/dt/lzfse.py`
  and `dtparse.py`, both written here; the decoded tree is Apple's and stays
  outside this repository). Its `/product` has 100 properties.
- The strings of `carkitd`, CarKit, AirPlaySender, MediaToolbox, QuartzCore
  and VideoToolbox of 24B156, and of iOS's kernel. Logic only is written
  down here.
- <https://developer.apple.com/videos/play/wwdc2017/717/> for the sequence
  and the car's side.
- <https://www.oligo.security/blog/pwn-my-ride-exploring-the-carplay-attack-surface>
  for the iAP2 message that carries the credentials and for which side is
  authenticated.
