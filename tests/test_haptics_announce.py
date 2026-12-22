#!/usr/bin/env python3
"""Round 136: iOS told of a vibration motor (xnu-overlay/iokit/Kernel/arm/B2LSound.cpp). Text checks: said unless
b2l_haptics=0 or iOS has no sound from us; the device-tree node has the iPhone's three facts and no calibration; the
service the haptic server waits for is on IOResources; both can be taken back; nothing here drives the motor
(bsd/dev/b2l_haptic.c does, tests/test_haptic.py)."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sound = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LSound.cpp').read_text(encoding='utf-8')
loader = (ROOT / 'uefi/XnuLoader/XnuLoader.c').read_text(encoding='utf-8')
body = sound[sound.index('\nB2LSound::haptics(void)\n{'):sound.index('\nb2l_haptics_retract(void)\n{')]
back = sound[sound.index('\nb2l_haptics_retract(void)\n{'):sound.index('\nB2LSound::soundThread(')]

# one answer for every part (b2l_haptic_mode), and the loader says nothing: the motor is there by default
assert 'const int mode = b2l_haptic_mode();' in body and 'if (mode == 0 || ios != 1) {' in body
assert body.index('if (mode == 0 || ios != 1) {') < body.index('return;') < body.index('IORegistryEntry::fromPath("/product", gIODTPlane)')
assert 'b2l_haptics' not in loader
# the node: three facts, four bytes each, under /product in the device-tree plane; no calibration name
assert '{ "closed-loop", 1 }, { "supports-3rd-party-haptics", 1 }, { "power-control-features", 2 }' in body
assert 'OSData::withBytes(&facts[i].value, sizeof(facts[i].value))' in body and 'uint32_t value;' in body
assert 'node->attachToParent(product, gIODTPlane)' in body and 'controller-coeff-cal' not in body and 'syscfg/' not in body
# the service: a class of that name, attached to IOResources, registered after the node exists
assert 'class AHSFirmwareReadyNotifier : public IOService {' in sound
assert 'OSDefineMetaClassAndStructors(AHSFirmwareReadyNotifier, IOService);' in sound
assert body.index('attachToParent(product, gIODTPlane)') < body.index('ready->attach(resources)') < \
    body.index('ready->registerService();')
assert 'IOService *resources = IOService::getResourceService();' in body
# no hardware: no register, no bus, no pin in this step
for word in ('ml_io_map', 'mapPage', 'i2c', 'pwm', 'gpio', 'volatile'):
    assert word not in body.lower() or word == 'volatile' and 'volatile' not in body, word
# taken back: what was made and nothing found, once, the service first
assert 'if (made) {\n\t\tgB2LHapticNode = node;' in body and 'if (published) {\n\t\tgB2LHapticReady = ready;' in body
assert back.index('gB2LHapticReady = nullptr;') < back.index('ready->terminate();') < back.index('node->detachAll(gIODTPlane);')
# called with the sound's own start, before audiomxd can ask
start = sound[sound.index('\nB2LSound::start(IOService *provider)'):]
assert start.index('acousticId();') < start.index('haptics();') < start.index('kernel_thread_start(')
print('Haptics for iOS: the three facts, the service on IOResources, both taken back when asked, no hardware PASS')
