# Round 115: what the other ports have

The user asked for everything the watched projects have that this port lacks.
This round takes what could be taken and checked without the phone; the rest
is listed with the reason.

## Taken

| What | From | Where | Off with |
|---|---|---|---|
| Wi-Fi passwords kept by the keychain | ios-b1lte B1L-0206, 0208 (written anew) | `b2l_aks_core.c`, selectors 10 and 11 | `b2l_aks_wrap=0` |
| geod started again at the first IPv4 address (Maps, Weather) | ios-b1lte B1L-0210 | `b2l_net.c` | `b2l_geod_restart=0` |
| IOSurfaceLock waits for the GPU (pictures in pieces) | ios-b1lte B1L-0476 (written anew) | `B2LSurface.cpp`, `B2LMali.cpp` | `b2l_surface_wait=0` |
| The brightness slider | ios-b1lte B1L-0361 to 0373 | [brightness-bringup.md](brightness-bringup.md) | `b2l_backlight=0` |
| USB serial port: live log and a small console | Jesvi-iOS through ios-b1lte B1L-0376 | [usb-bringup.md](usb-bringup.md) | `b2l_usb=0` |

Boot 114 (build 108) was read before this round was built. Its Wi-Fi stopped
sending after 67 frames; the cause and the fixes, also part of this round, are
in [wifi-bringup.md](wifi-bringup.md), "Boot 114 (build 108) and round 115".

The keychain's stand-in is reversible and protects nothing: whoever can read
the phone's storage can read the passwords saved on it.

## Left out

- **The device identity** (ios-b1lte B1L-0283, 0284: an invented chip
  identifier and fairplayd for WeatherKit): it presents a made-up device to
  Apple's authentication servers.
- **Audio, Bluetooth**: need plug-ins built with the kernel and the vendor's
  firmware files on the phone's storage. Next rounds.
- **The flashlight's button**: needs camera nodes in the device tree and a
  plug-in that drives the LED. The LED itself works (round 100).
- **Haptics**: iOS never calls the actuator under this identity.
- **Pictures, touches and files over USB**: after the serial port works here.
- **GPU performance work** of ios-b1lte: for their Metal driver, not Mesa.
- UniXNU, StachowiakDawid and walizka's ios-a5xelte: no licence to copy from.

## Build

ccache kept nothing at round 114: XNU passes `-MJ`, which ccache refuses (1169
of 1267 files). The wrapper in `build-kernel.sh` now drops the option and
leaves the empty file XNU joins into `compile_commands.json`. The first build
fills the cache; only the ones after it are faster.

## To look at in the log

`B2L USB:`, `B2L BACKLIGHT:`, `B2L SURF WAIT:`, `B2L AKS: selector=` (the ones
refused), `B2L NET: en0 has its first IPv4 address`.
