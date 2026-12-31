#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Build the backboardd translation library and its kernel payload header.

The kernel publishes the library into the root at boot, so a BOOT image carries
it and the previous BOOT image removes it. Its file name includes its hash:
publication refuses to change an existing file, so each build is a new file.
The header is generated into the XNU tree only; like the other payloads it is
not repository content.
"""
import argparse
import hashlib
import pathlib
import plistlib
import subprocess

import plain_calls

ROOT = pathlib.Path(__file__).resolve().parents[1]
LIMIT = 4 * 1024 * 1024


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--xnu', type=pathlib.Path, default=ROOT / 'xnu')
    ap.add_argument('--output', type=pathlib.Path, default=ROOT / 'out/b2l-gpu.dylib')
    a = ap.parse_args()
    sdk = subprocess.check_output(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
    a.output.parent.mkdir(parents=True, exist_ok=True)
    # Pointer authentication would trap into the kernel emulator on every call; the
    # linker's stubs still have it, and plain_calls.py takes it out of them.
    # S10 port: the Mesa library's path (scripts/build-mesa-payload.py runs first).
    defines = []
    mesa = a.xnu / 'bsd/kern/b2l_mesa_payload.h'
    if mesa.is_file():
        for line in mesa.read_text().splitlines()[:8]:
            if line.startswith('#define B2L_MESA_LIBRARY '):
                defines.append('-DB2L_MESA_LIBRARY=' + line.split(' ', 2)[2])
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    *defines,
                    '-O2', '-Wall', '-Wextra', '-Werror', '-dynamiclib', '-fno-ptrauth-returns',
                    '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics', '-fblocks',
                    '-I', str(ROOT / 'xnu-overlay/iokit/Kernel/arm'),
                    '-framework', 'CoreFoundation', '-framework', 'IOKit',
                    # S10 port: Metal M2a's test (userspace/b2l-mtltest.c) is a Metal client
                    '-framework', 'IOSurface', '-lobjc',
                    '-install_name', '/usr/local/lib/b2l-gpu.dylib',
                    str(ROOT / 'userspace/b2l-gpu.c'), str(ROOT / 'userspace/b2l-mtltest.c'),
                    # S10 port, round 136: the phone's orientation, from the sensor hub
                    str(ROOT / 'userspace/b2l-orientation.c'),
                    # S10 port, round 154: "not slowed down because of the battery's age", for Settings' battery health
                    str(ROOT / 'userspace/b2l-aging.c'),
                    '-o', str(a.output)], check=True)
    plain_calls.convert_and_sign(a.output)
    data = a.output.read_bytes()
    if len(data) > LIMIT:
        raise SystemExit('library exceeds the publication limit')
    tag = hashlib.sha256(data).hexdigest()[:12]
    rows = [','.join('0x%02x' % b for b in data[i:i + 20]) for i in range(0, len(data), 20)]
    # S10 port, round 153: the installer of .ipa files for SpringBoard and installd (userspace/ipa27). SpringBoard's is
    # loaded by the library of the apps, below, which is told its name.
    ipa_out = a.output.parent / 'b2l-ipa.dylib'
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Wextra', '-Werror', '-dynamiclib', '-fno-ptrauth-returns',
                    '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics', '-fblocks', '-fobjc-arc',
                    '-I', str(ROOT / 'userspace/ipa27'), '-framework', 'Foundation', '-lobjc', '-lz',
                    '-install_name', '/usr/local/lib/b2l-ipa.dylib',
                    str(ROOT / 'userspace/ipa27/ipa_install.m'), '-o', str(ipa_out)], check=True)
    plain_calls.convert_and_sign(ipa_out)
    ipa = ipa_out.read_bytes()
    if len(ipa) > LIMIT:
        raise SystemExit('installer library exceeds the publication limit')
    ipa_tag = hashlib.sha256(ipa).hexdigest()[:12]
    ipa_rows = [','.join('0x%02x' % b for b in ipa[i:i + 20]) for i in range(0, len(ipa), 20)]
    # S10 port: the keyboard relief library for every app (userspace/b2l-kbd.c),
    # in /usr/lib, which app sandboxes may read and map.
    kbd_out = a.output.parent / 'b2l-kbd.dylib'
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Wextra', '-Werror', '-dynamiclib', '-fno-ptrauth-returns',
                    '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics', '-fblocks',
                    '-framework', 'CoreFoundation', '-lobjc',
                    f'-DB2L_IPA_LIBRARY="/usr/local/lib/b2l-ipa-{ipa_tag}.dylib"',
                    '-install_name', '/usr/lib/b2l-kbd.dylib',
                    str(ROOT / 'userspace/b2l-kbd.c'), '-o', str(kbd_out)], check=True)
    plain_calls.convert_and_sign(kbd_out)
    kbd = kbd_out.read_bytes()
    if len(kbd) > LIMIT:
        raise SystemExit('keyboard library exceeds the publication limit')
    kbd_tag = hashlib.sha256(kbd).hexdigest()[:12]
    kbd_rows = [','.join('0x%02x' % b for b in kbd[i:i + 20]) for i in range(0, len(kbd), 20)]
    # S10 port: Metal M1 (docs/metal-on-panfrost.md), the plug-in Metal loads when
    # B2LMali's IOAcceleratorES names it (userspace/b2l-metal.c): the executable and
    # Info.plist of /System/Library/Extensions/B2LMetal-<hash>.bundle, the hash over both.
    # M2: it opens libb2l-mesa (B2L_MESA_LIBRARY) and takes its b2l_mtl_* table
    # (scripts/mesa/b2l-target/b2l_mtl.h); blocks for the completion handlers.
    metal_out = a.output.parent / 'B2LMetal'
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    *defines,
                    '-O2', '-Wall', '-Wextra', '-Werror', '-dynamiclib', '-fno-ptrauth-returns',
                    '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics', '-fblocks',
                    '-I', str(ROOT / 'xnu-overlay/iokit/Kernel/arm'),
                    '-I', str(ROOT / 'scripts/mesa/b2l-target'),
                    '-framework', 'CoreFoundation', '-framework', 'IOKit', '-framework', 'IOSurface', '-lobjc',
                    '-install_name', '@rpath/B2LMetal',
                    str(ROOT / 'userspace/b2l-metal.c'), '-o', str(metal_out)], check=True)
    plain_calls.convert_and_sign(metal_out)
    metal = metal_out.read_bytes()
    if len(metal) > LIMIT:
        raise SystemExit('Metal plug-in exceeds the publication limit')
    metal_plist = plistlib.dumps({
        'CFBundleExecutable': 'B2LMetal',
        'CFBundleIdentifier': 'dev.b2l.metal',
        'CFBundleInfoDictionaryVersion': '6.0',
        'CFBundleName': 'B2LMetal',
        'CFBundlePackageType': 'BNDL',
        'CFBundleSupportedPlatforms': ['iPhoneOS'],
        'CFBundleVersion': '1',
        'NSPrincipalClass': 'B2LMetalDevice',
    }, fmt=plistlib.FMT_XML)
    metal_tag = hashlib.sha256(metal + metal_plist).hexdigest()[:12]
    metal_rows = [','.join('0x%02x' % b for b in metal[i:i + 20]) for i in range(0, len(metal), 20)]
    plist_rows = [','.join('0x%02x' % b for b in metal_plist[i:i + 20]) for i in range(0, len(metal_plist), 20)]
    # S10 port, round 126: Bluetooth's library for bluetoothd and BlueTool (userspace/b2l-bluetool.c, from
    # malthiscode/ios-b1lte): given to them by bsd/kern/b2l_exec_devices.h. MobileGestalt is the library whose
    # device question it answers in bluetoothd. The sources that come from other projects (this one, the audio
    # plug-in and the camera library below) are built with their own warnings and without -Werror: a warning of a
    # newer compiler in code that is not this tree's must not stop the kernel's build.
    bt_out = a.output.parent / 'b2l-bluetool.dylib'
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Werror=unused-function', '-Wextra', '-dynamiclib', '-fno-ptrauth-returns',
                    '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics', '-fblocks',
                    '-lMobileGestalt',
                    '-install_name', '/usr/local/lib/b2l-bluetool.dylib',
                    str(ROOT / 'userspace/b2l-bluetool.c'), '-o', str(bt_out)], check=True)
    plain_calls.convert_and_sign(bt_out)
    bt = bt_out.read_bytes()
    if len(bt) > LIMIT:
        raise SystemExit('Bluetooth library exceeds the publication limit')
    bt_tag = hashlib.sha256(bt).hexdigest()[:12]
    bt_rows = [','.join('0x%02x' % b for b in bt[i:i + 20]) for i in range(0, len(bt), 20)]
    # S10 port, round 126: the loudspeaker's plug-in for iOS's audio server (userspace/hakios-audio: HakiOS's
    # AudioServerPlugIn, APSL 2.0, with ios-b1lte's changes for this phone). The kernel publishes it as
    # /System/Library/Audio/Plug-Ins/HAL/HakiosAudio-<hash>.driver (bsd/kern/b2l_hakios_dev.h). The HAL loads
    # every bundle of that folder and CFPlugIn knows a factory by its UUID, so each build's bundle has its own
    # identifier and factory UUID, made from the executable's hash: an older bundle left on the disk cannot
    # stand in for this one.
    haud_dir = ROOT / 'userspace/hakios-audio'
    haud_out = a.output.parent / 'HakiosAudio'
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O1', '-Wall', '-Werror=unused-function', '-bundle', '-fno-ptrauth-returns', '-fno-ptrauth-calls',
                    '-fno-ptrauth-intrinsics', '-fblocks', '-DHAKIOS_IOS27', '-I', str(haud_dir),
                    '-framework', 'CoreFoundation',
                    str(haud_dir / 'audio_plugin.c'), '-o', str(haud_out)], check=True)
    plain_calls.convert_and_sign(haud_out)
    haud = haud_out.read_bytes()
    if len(haud) > LIMIT:
        raise SystemExit('audio plug-in exceeds the publication limit')
    haud_digest = hashlib.sha256(haud).hexdigest()
    haud_tag = haud_digest[:12]
    haud_uuid = '-'.join((haud_digest[0:8], haud_digest[8:12], '4' + haud_digest[13:16],
                          '8' + haud_digest[17:20], haud_digest[20:32])).upper()
    haud_info = plistlib.loads((haud_dir / 'Info.plist').read_bytes())
    (factory, function), = haud_info['CFPlugInFactories'].items()
    (plugin_type, factories), = haud_info['CFPlugInTypes'].items()
    if factories != [factory]:
        raise SystemExit('audio plug-in: Info.plist is not one type with one factory')
    haud_info['CFPlugInFactories'] = {haud_uuid: function}
    haud_info['CFPlugInTypes'] = {plugin_type: [haud_uuid]}
    haud_info['CFBundleIdentifier'] += '.' + haud_tag
    haud_plist = plistlib.dumps(haud_info, fmt=plistlib.FMT_XML)
    haud_rows = [','.join('0x%02x' % b for b in haud[i:i + 20]) for i in range(0, len(haud), 20)]
    haud_plist_rows = [','.join('0x%02x' % b for b in haud_plist[i:i + 20]) for i in range(0, len(haud_plist), 20)]
    # S10 port, round 126: the camera library for cameracaptured (userspace/camera27: Scion's cam.dylib, MIT,
    # as malthiscode/ios-b1lte builds it for this phone). It gives iOS's capture stack a camera device made of
    # /dev/hakios-camera and takes Control Center's flashlight to /dev/hakios-torch. Their warnings' settings,
    # this tree's architecture (arm64e without pointer authentication) and signature.
    cam_dir = ROOT / 'userspace/camera27'
    cam_out = a.output.parent / 'b2l-cam.dylib'
    cam_sources = sorted(str(p) for p in cam_dir.glob('*.c'))
    if len(cam_sources) != 28:
        raise SystemExit(f'camera library: {len(cam_sources)} sources, 28 expected')
    # Round 151: films by the phone's video codec block, as CarPlay's picture below.
    block_sources = [str(ROOT / 'userspace/b2l-vtenc-car.c'), str(ROOT / 'userspace/b2l-vtenc-hw.c')]
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Werror=unused-function', '-Wextra', '-Wno-unused-parameter', '-Wno-deprecated-declarations',
                    '-dynamiclib', '-fno-ptrauth-returns', '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics',
                    '-fblocks', '-DHAKIOS_CAMERA_N104', '-DHAKIOS_CAMERA_CONSOLE',
                    '-DHAKIOS_CAMERA_FW="/private/var/hakios/camera"', '-I', str(cam_dir),
                    '-I', str(ROOT / 'userspace'), '-I', str(ROOT / 'xnu-overlay/bsd/dev/mfc'),
                    '-framework', 'CoreFoundation', '-framework', 'CoreMedia', '-framework', 'CoreVideo',
                    '-framework', 'CoreGraphics', '-framework', 'IOSurface', '-lobjc',
                    '-Wl,-U,_FigCapturePreloadShaders',
                    '-install_name', '/usr/local/lib/b2l-cam.dylib',
                    *cam_sources, *block_sources, '-o', str(cam_out)], check=True)
    plain_calls.convert_and_sign(cam_out)
    cam = cam_out.read_bytes()
    if len(cam) > LIMIT:
        raise SystemExit('camera library exceeds the publication limit')
    cam_tag = hashlib.sha256(cam).hexdigest()[:12]
    cam_rows = [','.join('0x%02x' % b for b in cam[i:i + 20]) for i in range(0, len(cam), 20)]
    # S10 port, round 130: the library that registers iOS's software HEVC encoder in videocodecd
    # (userspace/b2l-vtenc.c). What it registers with is looked up when it starts.
    # Round 136: and Scion's hardware decoder for this phone's video codec block, in the same library: it registers
    # nothing when the kernel has no /dev/hakios-mfc (userspace/mfc27/mfc27.c). Its warnings do not stop the build.
    # Rounds 146, 147: and in airplayd the encoder of CarPlay's picture (b2l-vtenc-car.c).
    vtenc_out = a.output.parent / 'b2l-vtenc.dylib'
    mfc_object = a.output.parent / 'mfc27.o'
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Werror=unused-function', '-Wextra', '-fno-ptrauth-returns', '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics',
                    '-I', str(ROOT / 'xnu-overlay/bsd/dev/mfc'), '-I', str(ROOT / 'userspace'),
                    '-c', str(ROOT / 'userspace/mfc27/mfc27.c'), '-o', str(mfc_object)], check=True)
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Wextra', '-Werror', '-dynamiclib', '-fno-ptrauth-returns',
                    '-fno-ptrauth-calls', '-fno-ptrauth-intrinsics', '-fblocks',
                    '-I', str(ROOT / 'userspace'), '-I', str(ROOT / 'xnu-overlay/bsd/dev/mfc'),
                    '-framework', 'CoreFoundation',
                    '-framework', 'CoreMedia', '-framework', 'CoreVideo', '-framework', 'IOSurface',
                    '-framework', 'VideoToolbox',
                    '-install_name', '/usr/local/lib/b2l-vtenc.dylib',
                    str(ROOT / 'userspace/b2l-vtenc.c'), *block_sources,
                    str(mfc_object),
                    '-o', str(vtenc_out)], check=True)
    plain_calls.convert_and_sign(vtenc_out)
    vtenc = vtenc_out.read_bytes()
    if len(vtenc) > LIMIT:
        raise SystemExit('encoder library exceeds the publication limit')
    vtenc_tag = hashlib.sha256(vtenc).hexdigest()[:12]
    vtenc_rows = [','.join('0x%02x' % b for b in vtenc[i:i + 20]) for i in range(0, len(vtenc), 20)]
    # S10 port, round 144: the stand-in for gpsd, which locationd asks for satellite positions (userspace/gnss27: its
    # protocol, the receiver's bring-up and the sentences are Scion's, MIT-0 and MIT). Plain C on libSystem alone.
    gnss_dir = ROOT / 'userspace/gnss27'
    gnss_out = a.output.parent / 'b2l-gnss.dylib'
    gnss_sources = [str(gnss_dir / n) for n in ('b2l-gnss.c', 'gnss_receiver.c', 'gnss_chip.c', 'gpsd_wire.c', 'nmea_fix.c')]
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Werror=unused-function', '-Wextra', '-dynamiclib', '-fno-ptrauth-returns', '-fno-ptrauth-calls',
                    '-fno-ptrauth-intrinsics', '-fblocks', '-I', str(gnss_dir),
                    '-install_name', '/usr/local/lib/b2l-gnss.dylib',
                    *gnss_sources, '-o', str(gnss_out)], check=True)
    plain_calls.convert_and_sign(gnss_out)
    gnss = gnss_out.read_bytes()
    if len(gnss) > LIMIT:
        raise SystemExit('satellite library exceeds the publication limit')
    gnss_tag = hashlib.sha256(gnss).hexdigest()[:12]
    gnss_rows = [','.join('0x%02x' % b for b in gnss[i:i + 20]) for i in range(0, len(gnss), 20)]
    # S10 port, round 177: nfcd's driver of the NFC chip (userspace/nfc27), in the place of libPN548_API's functions: C on
    # libSystem and the Objective-C runtime. The two libraries it stands before are in no SDK: their stubs hold only the names it uses.
    nfc_dir = ROOT / 'userspace/nfc27'
    nfc_out = a.output.parent / 'b2l-nfc.dylib'
    nfc_sources = [str(nfc_dir / n) for n in ('b2l-nfc.c', 'nfcd_driver.c', 'ndef.c', 'nci.c', 'libPN548_API.tbd', 'libnfshared.tbd')]
    subprocess.run(['xcrun', '--sdk', 'iphoneos', 'clang', '-target', 'arm64e-apple-ios26.0', '-isysroot', sdk,
                    '-O2', '-Wall', '-Werror=unused-function', '-Wextra', '-dynamiclib', '-fno-ptrauth-returns', '-fno-ptrauth-calls',
                    '-fno-ptrauth-intrinsics', '-fblocks', '-I', str(nfc_dir), '-lobjc',
                    '-install_name', '/usr/local/lib/b2l-nfc.dylib',
                    *nfc_sources, '-o', str(nfc_out)], check=True)
    plain_calls.convert_and_sign(nfc_out)
    nfc = nfc_out.read_bytes()
    if len(nfc) > LIMIT:
        raise SystemExit('tag library exceeds the publication limit')
    nfc_tag = hashlib.sha256(nfc).hexdigest()[:12]
    nfc_rows = [','.join('0x%02x' % b for b in nfc[i:i + 20]) for i in range(0, len(nfc), 20)]
    header = a.xnu / 'bsd/kern/b2l_gpu_payload.h'
    header.write_text(
        '/* Generated by scripts/build-gpu-library.py; not repository content. */\n'
        '#define B2L_HAS_GPU_UI_PAYLOAD 1\n'
        f'#define B2L_GPU_UI_LIBRARY "/usr/local/lib/b2l-gpu-{tag}.dylib"\n'
        f'#define B2L_GPU_UI_STAGING "/usr/local/lib/.b2l-gpu-{tag}"\n'
        'static const unsigned char b2l_gpu_library[] B2L_PAYLOAD = {\n' + ',\n'.join(rows) + '\n};\n'
        '#define B2L_HAS_KBD_PAYLOAD 1\n'
        f'#define B2L_KBD_LIBRARY "/usr/lib/b2l-kbd-{kbd_tag}.dylib"\n'
        f'#define B2L_KBD_STAGING "/usr/lib/.b2l-kbd-{kbd_tag}"\n'
        'static const unsigned char b2l_kbd_library[] B2L_PAYLOAD = {\n' + ',\n'.join(kbd_rows) + '\n};\n'
        '#define B2L_HAS_METAL_PAYLOAD 1\n'
        f'#define B2L_METAL_PLUGIN_NAME "B2LMetal-{metal_tag}"\n'
        f'#define B2L_METAL_BUNDLE_DIR "/System/Library/Extensions/B2LMetal-{metal_tag}.bundle"\n'
        'static const unsigned char b2l_metal_executable[] B2L_PAYLOAD = {\n' + ',\n'.join(metal_rows) + '\n};\n'
        'static const unsigned char b2l_metal_plist[] B2L_PAYLOAD = {\n' + ',\n'.join(plist_rows) + '\n};\n'
        '#define B2L_HAS_BT_PAYLOAD 1\n'
        f'#define B2L_BT_TOOL_LIBRARY "/usr/local/lib/b2l-bluetool-{bt_tag}.dylib"\n'
        f'#define B2L_BT_TOOL_STAGING "/usr/local/lib/.b2l-bluetool-{bt_tag}"\n'
        'static const unsigned char b2l_bt_tool_library[] B2L_PAYLOAD = {\n' + ',\n'.join(bt_rows) + '\n};\n'
        '#define B2L_HAS_HAUD_PAYLOAD 1\n'
        f'#define B2L_HAUD_BUNDLE_NAME "HakiosAudio-{haud_tag}.driver"\n'
        f'#define B2L_HAUD_BUNDLE_DIR "/System/Library/Audio/Plug-Ins/HAL/HakiosAudio-{haud_tag}.driver"\n'
        'static const unsigned char b2l_haud_executable[] B2L_PAYLOAD = {\n' + ',\n'.join(haud_rows) + '\n};\n'
        'static const unsigned char b2l_haud_plist[] B2L_PAYLOAD = {\n' + ',\n'.join(haud_plist_rows) + '\n};\n'
        '#define B2L_HAS_CAM_PAYLOAD 1\n'
        f'#define B2L_CAM_LIBRARY "/usr/local/lib/b2l-cam-{cam_tag}.dylib"\n'
        f'#define B2L_CAM_STAGING "/usr/local/lib/.b2l-cam-{cam_tag}"\n'
        'static const unsigned char b2l_cam_library[] B2L_PAYLOAD = {\n' + ',\n'.join(cam_rows) + '\n};\n'
        '#define B2L_HAS_VTENC_PAYLOAD 1\n'
        f'#define B2L_VTENC_LIBRARY "/usr/local/lib/b2l-vtenc-{vtenc_tag}.dylib"\n'
        f'#define B2L_VTENC_STAGING "/usr/local/lib/.b2l-vtenc-{vtenc_tag}"\n'
        'static const unsigned char b2l_vtenc_library[] B2L_PAYLOAD = {\n' + ',\n'.join(vtenc_rows) + '\n};\n'
        '#define B2L_HAS_IPA_PAYLOAD 1\n'
        f'#define B2L_IPA_LIBRARY "/usr/local/lib/b2l-ipa-{ipa_tag}.dylib"\n'
        f'#define B2L_IPA_STAGING "/usr/local/lib/.b2l-ipa-{ipa_tag}"\n'
        'static const unsigned char b2l_ipa_library[] B2L_PAYLOAD = {\n' + ',\n'.join(ipa_rows) + '\n};\n'
        '#define B2L_HAS_GNSS_PAYLOAD 1\n'
        f'#define B2L_GNSS_LIBRARY "/usr/local/lib/b2l-gnss-{gnss_tag}.dylib"\n'
        f'#define B2L_GNSS_STAGING "/usr/local/lib/.b2l-gnss-{gnss_tag}"\n'
        'static const unsigned char b2l_gnss_library[] B2L_PAYLOAD = {\n' + ',\n'.join(gnss_rows) + '\n};\n'
        '#define B2L_HAS_NFC_PAYLOAD 1\n'
        f'#define B2L_NFC_LIBRARY "/usr/local/lib/b2l-nfc-{nfc_tag}.dylib"\n'
        f'#define B2L_NFC_STAGING "/usr/local/lib/.b2l-nfc-{nfc_tag}"\n'
        'static const unsigned char b2l_nfc_library[] B2L_PAYLOAD = {\n' + ',\n'.join(nfc_rows) + '\n};\n')
    print(f'{len(data)} bytes, library {tag}, sha256 {hashlib.sha256(data).hexdigest()}')
    print(f'{len(kbd)} bytes, keyboard library {kbd_tag}, sha256 {hashlib.sha256(kbd).hexdigest()}')
    print(f'{len(metal)} bytes, Metal plug-in B2LMetal-{metal_tag}, sha256 {hashlib.sha256(metal).hexdigest()}')
    print(f'{len(bt)} bytes, Bluetooth library {bt_tag}, sha256 {hashlib.sha256(bt).hexdigest()}')
    print(f'{len(haud)} bytes, audio plug-in HakiosAudio-{haud_tag}.driver, factory {haud_uuid}, sha256 {haud_digest}')
    print(f'{len(cam)} bytes, camera library {cam_tag}, sha256 {hashlib.sha256(cam).hexdigest()}')
    print(f'{len(vtenc)} bytes, encoder library {vtenc_tag}, sha256 {hashlib.sha256(vtenc).hexdigest()}')
    print(f'{len(gnss)} bytes, satellite library {gnss_tag}, sha256 {hashlib.sha256(gnss).hexdigest()}')
    print(f'{len(nfc)} bytes, tag library {nfc_tag}, sha256 {hashlib.sha256(nfc).hexdigest()}')


if __name__ == '__main__':
    main()
