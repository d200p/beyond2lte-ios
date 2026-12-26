#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The owner's key of the phone from the PC (round 158): the script's slot is the kernel's, one key in one image, nothing
else of it changed, and no line anywhere which would say the key. What opens to it is tests/test_usb_gadget.py's."""
import pathlib
import re
import subprocess
import sys
import tempfile
import importlib.util

ROOT = pathlib.Path(__file__).resolve().parents[1]
SCRIPT = ROOT / 'scripts/attach-remote-key.py'
spec = importlib.util.spec_from_file_location('attach_remote_key', SCRIPT)
remote = importlib.util.module_from_spec(spec)
spec.loader.exec_module(remote)


def refused(*arguments):
    try:
        remote.attach(*arguments)
    except ValueError:
        return True
    return False


header = (ROOT / 'xnu-overlay/bsd/dev/b2l_usb_remote.h').read_text(encoding='utf-8')
magic = ''.join(re.findall(r"'(.)'", re.search(r'B2L_REMOTE_MAGIC_INIT +\{(.*?)\}', header)[1]))
assert magic.encode() == remote.MAGIC and len(remote.MAGIC) == 16
assert int(re.search(r'B2L_REMOTE_KEY_BYTES +(\d+)u', header)[1]) == remote.BYTES
gadget = (ROOT / 'xnu-overlay/bsd/dev/b2l_usb_gadget.c').read_text(encoding='utf-8')
assert 'volatile struct b2l_remote_slot b2l_remote_slot_image = { B2L_REMOTE_MAGIC_INIT, { 0 } };' in gadget, 'empty in every public build'
key = bytes(range(1, 33))
image = b'\x11' * 1000 + remote.MAGIC + bytes(32) + b'\x22' * 500
out, at = remote.attach(image, key)
assert at == 1000 and len(out) == len(image) and out[:1016] == image[:1016] and out[1016:1048] == key and out[1048:] == image[1048:]
assert refused(out, key) and refused(b'\x11' * 2000, key) and refused(image + remote.MAGIC + bytes(32), key)
assert refused(image, bytes(32)) and refused(image, key[:31]) and refused(image[:1030], key)
for text in ('', '00' * 32, '01' * 32, key.hex()[:-1], key.hex() + '0', key.hex().upper().replace('0', 'A'), 'x' * 64):
    try:
        remote.read_key(text)
    except ValueError:
        continue
    raise AssertionError(text)
with tempfile.TemporaryDirectory() as work:
    work = pathlib.Path(work)
    (work / 'boot.img').write_bytes(image)
    run = lambda *a: subprocess.run([sys.executable, str(SCRIPT), *map(str, a)], capture_output=True, text=True)
    first = run('--new', '--key', work / 'key.txt', '--boot', work / 'boot.img', '--output', work / 'out.img')
    assert first.returncode == 0, first.stderr
    made = remote.read_key((work / 'key.txt').read_text())
    assert (work / 'out.img').read_bytes() == remote.attach(image, made)[0]
    again = run('--new', '--key', work / 'key.txt')                 # never a second one over the first
    assert again.returncode != 0 and remote.read_key((work / 'key.txt').read_text()) == made
    assert run('--key', work / 'key.txt', '--boot', work / 'boot.img', '--output', work / 'out.img').returncode != 0
    assert run('--key', work / 'key.txt', '--boot', work / 'out.img', '--output', work / 'two.img').returncode != 0
    assert not (work / 'two.img').exists() and made.hex() not in first.stdout + first.stderr + again.stdout + again.stderr
pc = (ROOT / 'scripts/usb-remote.ps1').read_text(encoding='utf-8')
assert [l.strip() for l in pc.splitlines() if '$secret' in l] == [
    '$secret = (Get-Content -LiteralPath $Key -Raw).Trim()', "if ($secret -cnotmatch '^[0-9a-f]{64}$') { throw 'the key file does not hold 64 digits' }",
    '$serial.Write("open $secret`r")'], 'the key goes to the phone and nowhere else'
print("the owner's key of the phone from the PC: PASS")
