#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""scripts/plain_calls.py: the same answers as the kernel's table (b2l_nc_native),
and only inside the sections of instructions of a library."""
import os, pathlib, random, shutil, struct, subprocess, sys, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'scripts'))
import plain_calls  # noqa: E402

# One of each kind, then random words of the same families and of any other.
words = [0xD71F0A11, 0xD71F0A10, 0xD73F0A11, 0xD61F0A1F, 0xD63F0E1F, 0xD65F0BFF, 0xD65F0FFF, 0xD61F0200, 0xD65F03C0,
         0xDAC10230, 0xDAC123F0, 0xDAC133F0, 0xDAC143F0, 0xDAC147F0, 0xB8BFC020, 0xF8BFC020, 0x38BFC020, 0x78BFC020,
         0xD71F0BF1, 0xD71F0BFF, 0xD61F0BFF, 0xD503237F, 0xD503201F, 0x14000000, 0]
rnd = random.Random(124)
for base in (0xD71F0800, 0xD73F0800, 0xD61F081F, 0xD63F081F, 0xDAC10000, 0xDAC123E0, 0xDAC143E0, 0xDAC147E0, 0x38BFC000):
    words += [base ^ rnd.getrandbits(32) & m for m in (0x3FF, 0x7FF, 0x1FFF, 0xFFFF, 0xC0000FFF) for _ in range(200)]
words += [rnd.getrandbits(32) for _ in range(20000)]
hint = lambda w: w & 0xFFFFF01F == 0xD503201F                       # the kernel's table makes these NOPs: they are already
other = lambda w: w & 0xFF200400 == 0xF8200400 or w & 0xFFE0FC00 == 0x9AC03000      # LDRAA, PACGA: left to the kernel

rows = []
for w in words:
    mine = plain_calls.native(w)
    if hint(w) or other(w):
        assert mine is None, hex(w)
    else:
        rows.append('{0x%xu,0x%xu,%d}' % (w, mine or 0, mine is not None))
changed = sum(r.endswith('1}') for r in rows)
assert changed > 1500, changed
core = (root / 'common/cache/b2l_cache_core.c').read_text()
start = core.index('int b2l_nc_native(')
body = '''#include <stdint.h>
#include <stdio.h>
static const int b2l_nc_pacga_mask = 1;
%s
static const uint32_t rows[][3] = {
%s
};
int main(void)
{
    for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
        uint32_t out = 0;
        const int yes = b2l_nc_native(rows[i][0], &out);
        if (yes != (int)rows[i][2] || (yes && out != rows[i][1])) {
            printf("%%x: the kernel %%d %%x, the script %%u %%x\\n", rows[i][0], yes, out, rows[i][2], rows[i][1]);
            return 1;
        }
    }
    return 0;
}
''' % (core[start:core.index('uint64_t b2l_nc_header_bytes(')], ',\n'.join(rows))
with tempfile.TemporaryDirectory(prefix='b2l-plain-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body)
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    subprocess.run([*cc.split(), '-std=gnu11', '-O1', str(p / 't.c'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)


def library(sections, protection=5):
    """A thin arm64e Mach-O with one segment; a section is (words, flags)."""
    head = 32 + 72 + 80 * len(sections)
    body, table = b'', b''
    for code, flags in sections:
        data = struct.pack('<%dI' % len(code), *code)
        table += struct.pack('<16s16sQQIIIIIIII', b'__x', b'__TEXT', head + len(body), len(data), head + len(body), 2,
                             0, 0, flags, 0, 0, 0)
        body += data
    segment = struct.pack('<II16sQQQQIIII', 0x19, 72 + 80 * len(sections), b'__TEXT', 0, head + len(body), 0,
                          head + len(body), protection, protection, len(sections), 0)
    return struct.pack('<8I', 0xFEEDFACF, 0x0100000C, 0x80000002, 6, 1, len(segment) + len(table), 0, 0) + segment + table + body


stub = [0xB0000011, 0x91000231, 0xF9400230, 0xD71F0A11]
code, constants = (stub, 0x80000408), (stub, 0)
before = library([code, constants])
after, count = plain_calls.convert(before)
assert count == 1 and len(after) == len(before)
assert after == before[:-32] + struct.pack('<4I', *stub[:3], 0xD61F0200) + before[-16:]
assert plain_calls.convert(after) == (after, 0)
assert plain_calls.convert(library([code], protection=3))[1] == 0      # no segment of code
for bad in (struct.pack('<I', 0xCAFEBABE) + before[4:], before[:200]):
    try:
        plain_calls.convert(bad)
    except (SystemExit, struct.error):
        continue
    raise AssertionError('accepted')
print(f'plain calls: {len(rows)} words as the kernel\'s table, {changed} changed; only code sections PASS')
