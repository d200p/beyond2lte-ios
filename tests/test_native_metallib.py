#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 142: a .metallib compiled for Apple's own GPU is opened by the shaders it carries inside.

iOS's astronomy wallpapers come as such a file (a 64-bit Mach-O whose section "__metallib" holds the readable shaders);
taken for a plain metallib it was refused and they drew nothing. The reader is the one of scripts/mesa/b2l-target/
b2l_mtl.c, fed with files made here, whole, fat, cut short and with every length wrong.
"""
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
text = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
start = text.index('/* b2l_native_metallib (tests')
end = text.index('static struct b2l_mtl_library *\nlibrary_parse(')
READER = text[start:end]
PROGRAM = r'''
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MTL_AIR64_CPU 0x01000017u
READER
CASES
/* Each file's bytes in memory of just that size, whole and cut at every length, so a read past the end is seen. */
int
main(void)
{
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		const size_t size = cases[i].size;
		for (size_t cut = 0; cut <= size; cut++) {
			uint8_t *data = malloc(cut ? cut : 1);
			size_t inside = 0;
			memcpy(data, cases[i].bytes, cut);
			const uint8_t *at = thin_slice(data, cut, &inside);
			if (at != NULL && (at < data || at + inside > data + cut)) {
				printf("case %u cut at %u: outside\n", i, (unsigned)cut);
				return 2;
			}
			if (cut == size && (at != NULL ? (long)(at - data) : -1L) != cases[i].at) {
				printf("case %u: at %ld\n", i, at != NULL ? (long)(at - data) : -1L);
				return 3;
			}
			if (cut == size && at != NULL && inside != cases[i].inside) {
				printf("case %u: %u bytes\n", i, (unsigned)inside);
				return 4;
			}
			free(data);
		}
	}
	return 0;
}
'''.replace('READER', READER)


def native(inside, sections=((b'__reflection', b'r' * 40), (b'__vertex', b'v' * 100)), where=None, size=None, count=None):
    """A program for Apple's GPU as the wallpapers' file is made: two segments, a note between them."""
    parts = list(sections) + [(b'__metallib', inside)]
    head = 32 + 72 + 40 + 72 + 80 * len(parts)
    body, table, at = b'', b'', head
    for name, data in parts:
        last = name == b'__metallib'
        table += struct.pack('<16s16sQQIIIIIIII', name, b'__TEXT', at, len(data) if size is None or not last else size,
                             at if where is None or not last else where, 0, 0, 0, 0, 0, 0, 0)
        body += data
        at += len(data)
    commands = struct.pack('<II16sQQQQiiII', 0x19, 72, b'__AIR_DATA', 0, 0, 0, 0, 0, 0, 0, 0)
    commands += struct.pack('<II16sQQ', 0x31, 40, b'AIR_METALLIB', 0, 0)
    commands += struct.pack('<II16sQQQQiiII', 0x19, 72 + len(table), b'__TEXT', head, len(body), head, len(body), 0, 0,
                            len(parts) if count is None else count, 0) + table
    return struct.pack('<8I', 0xfeedfacf, 0x1000013, 0x143, 13, 3, len(commands), 0, 0) + commands + body


def fat(*slices):
    at, table, body = 8 + 20 * len(slices), b'', b''
    for cpu, data in slices:
        table += struct.pack('>5I', cpu, 0, at, len(data), 0)
        body += data
        at += len(data)
    return struct.pack('>II', 0xcafebabe, len(slices)) + table + body


def metallib(functions, length=96, total=None, listed=24 + 8):
    """Only what tells one metallib from the next: how long it is and where the number of its functions is."""
    data = bytearray(length)
    data[:4] = b'MTLB'
    struct.pack_into('<QQ', data, 16, length if total is None else total, listed)
    struct.pack_into('<I', data, 32, functions)
    return bytes(data)


LIBRARY = b'MTLB' + bytes(range(200))
alone = native(LIBRARY)
place = alone.index(LIBRARY)
cases = [
    (LIBRARY, 0, len(LIBRARY)),                                             # as before
    (alone, place, len(LIBRARY)),
    (fat((0x1000013, alone)), 28 + place, len(LIBRARY)),
    (fat((0x1000013, alone), (0x1000017, LIBRARY)), 48 + len(alone), len(LIBRARY)),   # the readable slice goes first
    (fat((0x1000013, b'junk' * 9)), -1, 0),
    (native(b'none' + LIBRARY), -1, 0),
    (native(LIBRARY, where=1 << 31), -1, 0),
    (native(LIBRARY, where=0xffffffff, size=1 << 63), -1, 0),
    (native(LIBRARY, size=len(LIBRARY) + 1), -1, 0),
    (native(LIBRARY, count=0xffffffff), place, len(LIBRARY)),
    (native(LIBRARY, count=2), -1, 0),
    # round 179: several in the section, of which the one with the most functions is wanted
    (native(metallib(1) + metallib(1, 90) + bytes(6) + metallib(52, 200)), place + 192, 200),
    (native(metallib(52, 200) + bytes(8) + metallib(1)), place, 304),
    (native(metallib(3) + metallib(3)), place, 192),
    (native(metallib(1) + metallib(9, 96, 97)), place, 192),                # a second one longer than what is left
    (native(metallib(1) + metallib(9, 96, 8)), place, 192),
    (native(metallib(1) + metallib(9, 96, (1 << 64) - 1)), place, 192),
    (native(metallib(1) + metallib(9, 96, None, 93)), place, 192),          # its list past its end
    (native(metallib(1) + metallib(9, 96, None, (1 << 64) - 2)), place, 192),
    (alone[:36] + struct.pack('<I', 0) + alone[40:], -1, 0),                # a command of no length
    (alone[:36] + struct.pack('<I', 0xfffffff0) + alone[40:], -1, 0),
]
arrays = ''.join('static const uint8_t file%u[] = {%s};\n' % (i, ','.join(map(str, data))) for i, (data, _, _) in enumerate(cases))
arrays += 'static const struct { const uint8_t *bytes; size_t size; long at; size_t inside; } cases[] = {\n%s};\n' % ''.join(
    '\t{ file%u, sizeof(file%u), %d, %d },\n' % (i, i, at, size) for i, (_, at, size) in enumerate(cases))
with tempfile.TemporaryDirectory() as folder:
    source, binary = Path(folder, 'native.c'), Path(folder, 'native')

    def passes(program):
        source.write_text(program.replace('CASES\n', arrays))
        subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=gnu11', '-g', '-Wall', '-Wextra', '-Werror',
                       '-fsanitize=address,undefined', str(source), '-o', str(binary)], check=True)
        return subprocess.run([str(binary)], capture_output=True).returncode == 0

    assert passes(PROGRAM)
    for good, bad in (('if (count > most)', 'if (count >= most)'),                          # the last of equals
                      ('if (at != 0)', 'if (at == 64)'),                                    # the first, always
                      ('+ 15) & ~(uint64_t)15', '+ 0) & ~(uint64_t)0'),                     # the next one where the last ends
                      ('extent[0] > size - at', 'extent[0] > size'),
                      ('extent[1] <= extent[0] - sizeof(count)', 'extent[1] <= extent[0]')):
        assert PROGRAM.count(good) == 1, good
        assert not passes(PROGRAM.replace(good, bad)), f'not noticed: {bad}'
print('native_metallib: the shaders inside a program for the GPU, alone and in a fat file, and nothing from a broken one: passed')
