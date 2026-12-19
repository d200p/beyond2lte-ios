#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Patch, verify and undo scripts/patch-ca-software-surface.py on a synthetic cache.

The synthetic cache has the real layout (header, mapping table, image table,
one image whose executable segment covers part of a text mapping, and an
all-zero TEXT_STUBS mapping) with filler bytes; the script's byte hashes are
overridden to match the filler. The cave must be the all-zero page outside the
image, never a zero page inside it or in the stub mapping.
"""
import contextlib
import hashlib
import importlib.util
import io
import os
import pathlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('patch', ROOT / 'scripts/patch-ca-software-surface.py')
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)

STUBS_SIZE = 0x8000
LLVM_MC = shutil.which('llvm-mc') or '/opt/homebrew/opt/llvm/bin/llvm-mc'


class Place:
    """A text mapping around one build's two functions, and its stub mapping."""
    def __init__(self, uuid, text, size, stubs, flags, lists):
        self.uuid, self.b = uuid, m.BUILDS[uuid]
        self.text, self.size, self.stubs = text, size, stubs
        self.image = size - 0x10000     # executable segment of the one image
        self.inside, self.outside = text + 0x20000, text + size - 0x8000
        self.flags, self.lists = flags, lists       # as the disassembly must show them


PLACES = [Place('cc670b308fdb34daafab7aee1251384b', 0x1840D0000, 0x40000 + 0x10000, 0x186BC8000, 92, (88, 96)),
          Place('8febf8f6d18d340d8a42095a254c8e62', 0x1843E0000, 0x1F0000, 0x188130000, 100, (96, 104))]
assert {p.uuid for p in PLACES} == set(m.BUILDS)


def build(root, place, outside_zero=True):
    b = place.b
    path = root / m.CACHE
    path.parent.mkdir(parents=True, exist_ok=True)
    header = bytearray(0x1000)
    header[:15] = b'dyld_v1  arm64e'
    header[0x58:0x68] = bytes.fromhex(place.uuid)
    struct.pack_into('<II', header, 0x188, 0x200, 0)        # no subcaches
    struct.pack_into('<II', header, 0x138, 0x300, 2)
    struct.pack_into('<QQQQQQII', header, 0x300, place.text, place.size, 0x1000, 0, 0, 0, 5, 5)
    struct.pack_into('<QQQQQQII', header, 0x338, place.stubs, STUBS_SIZE, 0x1000 + place.size, 0, 0, m.TEXT_STUBS, 5, 5)
    struct.pack_into('<II', header, 0x1C0, 0x400, 1)
    struct.pack_into('<Q', header, 0x400, place.text)
    text = bytearray(os.urandom(place.size))
    struct.pack_into('<IiiIIII', text, 0, 0xFEEDFACF, 0x0100000C, 2, 6, 1, 72, 0)
    struct.pack_into('<II16sQQQQIIII', text, 32, 0x19, 72, b'__TEXT', place.text, place.image, 0, place.image, 5, 5, 0, 0)
    text[place.inside - place.text:place.inside - place.text + m.PAGE] = bytes(m.PAGE)       # zero, but inside the image
    if outside_zero:
        text[place.outside - place.text:place.outside - place.text + m.PAGE] = bytes(m.PAGE)
    w = b.wrapper - place.text
    struct.pack_into('<I', text, w, m.NOP)
    path.write_bytes(bytes(header) + bytes(text) + bytes(STUBS_SIZE))
    b.wrapper_sha = hashlib.sha256(text[w:w + b.wrapper_len]).hexdigest()
    i = b.insert - place.text
    b.insert_sha = hashlib.sha256(text[i:i + b.insert_len]).hexdigest()
    return path


def run(*args):
    out = io.StringIO()
    sys.argv = ['patch'] + [str(a) for a in args]
    code = 0
    with contextlib.redirect_stdout(out):
        try:
            m.main()
        except SystemExit as e:
            code = e.code if isinstance(e.code, int) else 1
            out.write(str(e.code))
    return code, out.getvalue()


def disassemble(code, base):
    hexes = ', '.join('0x%02x' % b for b in code)
    r = subprocess.run([LLVM_MC, '-triple=aarch64', '-disassemble'], input=hexes,
                       capture_output=True, text=True, check=True)
    lines = [l.strip() for l in r.stdout.splitlines() if l.strip() and not l.startswith('.text')]
    out = []
    for k, l in enumerate(lines):
        mt = re.match(r'(\S+)\s+(?:(x\d+), )?#(-?\d+)$', l)
        if mt and mt.group(1) in ('b', 'bl', 'cbz', 'b.eq'):
            l = f'{mt.group(1)} {mt.group(2) + " " if mt.group(2) else ""}{base + 4 * k + int(mt.group(3)):#x}'
        out.append(re.sub(r'\s+', ' ', l.split('//')[0].strip()))
    return out


def check(root, place):
    b = place.b
    path = build(root, place)
    original = path.read_bytes()

    assert run(root, '--verify')[0] != 0
    code, out = run(root, '--dry-run')
    assert code == 0 and 'dry run' in out and path.read_bytes() == original, out
    cave = int(re.search(r'b (0x[0-9a-f]+)', out).group(1), 16)
    assert cave == place.outside, hex(cave)

    code, out = run(root)
    assert code == 0 and 'patched' in out, out
    cache = m.Cache(str(path))
    assert struct.unpack('<I', cache.read(b.wrapper, 4))[0] == m.branch(b.wrapper, cave)
    routine = cache.read(cave, m.ROUTINE_SIZE)
    assert routine == m.routine(b, cave) and len(routine) == m.ROUTINE_SIZE
    assert run(root, '--verify') == (0, f'verified: software wrapper {b.wrapper:#x} -> routine {cave:#x} -> insert {b.insert:#x}\n')
    code, out = run(root)
    assert code == 0 and 'already patched' in out

    d = disassemble(routine, cave)
    at = lambda i: cave + 4 * i
    assert d == [
        'stp x29, x30, [sp, #-32]!', 'mov x29, sp', 'str x0, [sp, #16]',
        f'bl {b.wrapper + 4:#x}', f'cbz x0 {at(21):#x}',
        'str x0, [sp, #24]', 'mov x1, x0', 'ldr x0, [sp, #16]', f'ldr w9, [x1, #{place.flags}]',
        f'mov x10, #{place.lists[0]}', 'tst w9, #0x400', f'mov x11, #{place.lists[1]}', 'csel x10, x10, x11, eq', 'ldr x9, [x0, x10]',
        f'cbz x9 {at(19):#x}', 'cmp x9, x1', f'b.eq {at(20):#x}', 'ldr x9, [x9, #16]', f'b {at(14):#x}',
        f'bl {b.insert:#x}', 'ldr x0, [sp, #24]', 'ldp x29, x30, [sp], #32', 'ret',
    ], d

    # A changed QuartzCore function body is refused and nothing is written.
    data = bytearray(path.read_bytes())
    body = 0x1000 + b.wrapper - place.text + 8
    data[body] ^= 0xFF
    path.write_bytes(bytes(data))
    code, out = run(root, '--undo')
    assert code != 0 and 'differ' in out
    data[body] ^= 0xFF
    path.write_bytes(bytes(data))

    code, out = run(root, '--undo')
    assert code == 0 and 'restored' in out, out
    assert path.read_bytes() == original
    assert run(root, '--undo') == (0, 'not patched; nothing to undo\n')

    # Wrong cache build is refused.
    data = bytearray(original)
    data[0x58] ^= 1
    path.write_bytes(bytes(data))
    code, out = run(root, '--dry-run')
    assert code != 0 and 'UUID' in out

    # Zero pages only inside the image or in the stub mapping are not used.
    build(root, place, outside_zero=False)
    code, out = run(root, '--dry-run')
    assert code != 0 and 'no all-zero page' in out, out


for place in PLACES:
    with tempfile.TemporaryDirectory() as td:
        check(pathlib.Path(td), place)
print('CA software surface patch: synthetic cache patch/verify/idempotent/undo, byte and UUID refusal, routine disassembly PASS')
