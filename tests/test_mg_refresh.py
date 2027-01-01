#!/usr/bin/env python3
"""Round 137: what the kernel tells iOS in the device tree is read through MobileGestalt's cache, which iOS writes once.
bsd/kern/b2l_persona_seed.c moves that cache aside once for every NEW backup name. Round 136 announced a vibration motor
without a new name, and iOS went on without one. Here the facts told and the name in use are kept side by side: a fact
added, changed or taken away fails until both this table and the name are new."""
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[1]
seed = (ROOT / 'xnu-overlay/bsd/kern/b2l_persona_seed.c').read_text(encoding='utf-8')
sound = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LSound.cpp').read_text(encoding='utf-8')

NAME = 'island-v16'
# what the loader says of the product (uefi/XnuLoader/DeviceTree.c), node by node
LOADER = {
    'product': 'product-name model board-config product-description artwork-device-idiom artwork-device-subtype '
               'artwork-scale-factor artwork-display-gamut graphics-featureset-class graphics-featureset-fallbacks '
               'display-corner-radius front-cam-offset-from-center bluetooth-le car-integration iap2-protocol-supported assistant display-mirroring '
               'ui-pip ui-reachability location-reminders oled-display supports-burnin-mitigation supports-lotx gps-capable '
               'island-notch-location dictation offline-dictation '
               'volume-up-button-location volume-down-button-location side-button-location ringer-button-location',
    'camera': 'flash auto-focus',
    'maps': 'navigation 3d-maps 3d-imagery adaptive-ui',
    'device-supports-gf2': '',
}
FACTS = {'compatible': 'D94AP iPhone17,2', 'acoustic-id': 8017, 'closed-loop': 1, 'supports-3rd-party-haptics': 1, 'power-control-features': 2}

names = re.findall(r'com\.apple\.MobileGestalt\.b2l-before-([a-z0-9-]+)\.plist"', seed)
assert names == [NAME], names
assert seed.count('.b2l-before-' + NAME + ' for') == 1, 'the name is not explained where it is used'
body = sound[sound.index('\nB2LSound::haptics(void)\n{'):sound.index('\nb2l_haptics_retract(void)\n{')]
table = body[body.index('facts[] = {'):body.index('};', body.index('facts[] = {'))]
told = {k: int(v) for k, v in re.findall(r'\{ "([a-z0-9-]+)", (\d+) \}', table)}
expert = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LPlatformExpert.cpp').read_text(encoding='utf-8')
told['compatible'] = re.search(r'names\[\] = "([^"]+)"', expert)[1].replace('\\0', ' ')
told['acoustic-id'] = int(re.search(r'const uint32_t id = (\d+);', sound)[1])
assert told == FACTS, told
tree = (ROOT / 'uefi/XnuLoader/DeviceTree.c').read_text(encoding='utf-8')
tree = re.sub(r'/\*.*?\*/', '', tree[tree.index('product = begin(&w, &root, "product");'):tree.index('end(&w, &product);')], flags=re.S)
nodes = {'product': 'product'} | {v: n for v, n in re.findall(r'struct node (\w+) = begin\(&w, &product, "([^"]+)"\)', tree)}
said = {n: [] for n in nodes.values()}
for node, name in re.findall(r'\bprop\(\s*&w\s*,\s*&(\w+)\s*,\s*"([^"]+)"', tree.replace('text_prop(', ' prop(')):
    said[nodes[node]].append(name)
assert said == {n: v.split() for n, v in LOADER.items()}, said
# the root's own fact of the kind: the region, 32 bytes, code and country with a bar between them
whole = (ROOT / 'uefi/XnuLoader/DeviceTree.c').read_text(encoding='utf-8')
region = re.search(r'char region\[32\] = "([A-Z]{1,3}/[A-Z])";', whole)
assert region and region[1] == 'QL/A' and 'prop(&w, &root, "region-info", region, sizeof(region));' in whole
# round 177: the Action button, by the presence of the name in /buttons
assert re.findall(r'prop\(&w, &buttons, "([^"]+)"', whole) == ['home-button-type', 'function-button_ringeren']
# round 171: the two sensors it looks for by the name of a node anywhere below /arm-io
assert re.findall(r'begin\(&w, &arm_io, "(accel|gyro)"\);', whole) == ['accel', 'gyro']
# moved aside before launchd starts, by default in the image the workflow builds
loader = (ROOT / 'uefi/XnuLoader/XnuLoader.c').read_text(encoding='utf-8')
assert 'b2l_mg_refresh=1' in loader
print('MobileGestalt: a new backup name for the new facts, asked for by the loader PASS')
