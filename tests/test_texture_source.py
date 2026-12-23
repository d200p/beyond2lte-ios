#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Boot 150: a wallpaper's file with no picture in it was read 3 MB past its end.

Compiles b2l_texture_source.h with the copy of userspace/b2l-metal.c's texture memory as it is. Two pictures are
laid out in one buffer as they were on the phone: the file of 16392 bytes that builds before round 142 wrote (header,
padding, a chunk of zero bytes, its end), in a map of two pages, and the whole one of 3032472. Every byte the copy
takes is held against the file's pages: from the empty one it goes on past them when nobody asks how much is there,
and the header says how much; the whole one comes out block by block, each from its own place.
"""
from pathlib import Path
import shlex
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
HEADER = ROOT / 'xnu-overlay/iokit/Kernel/arm/b2l_texture_source.h'
text = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')


def cut(start, end):
    at = text.index(start)
    return text[at:text.index(end, at)]


# the copy as it is, but every byte it takes goes through watched()
MEMORY = cut('/* b2l_texture_memory (tests', '/* b2l_texture_memory end */')
assert 'memcpy(into_memory' in MEMORY
MEMORY = MEMORY.replace('memcpy(', 'watched(')
KNOWN = cut('/* One plain 2D picture, whose format is told above', 'static id\ndevice_new_texture_layout(')

PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "HEADER"
#define ONE(v) ((v) != 0 ? (v) : 1)
struct b2l_mtl_texture_desc {
	uint32_t type, pixel_format, width, height, depth, mip_levels, array_length, sample_count;
};
/* what the copy takes, against the pages the picture is in: what is outside is counted, not read */
static const uint8_t *first, *last;
static uint64_t taken, outside;
static void watched(void *to, const void *from, size_t n)
{
	const uint8_t *p = from;
	if (p < first || p > last || n > (size_t)(last - p)) {
		outside += n;
		return;
	}
	taken += n;
	memcpy(to, from, n);
}
MEMORY
KNOWN

#define PAGE 0x4000u
/* the process's map, in order of address */
static struct b2l_map_entry map[8];
static uint32_t entries, asked;
static bool refused;
static int ask(uint64_t address, struct b2l_map_entry *entry)
{
	asked++;
	assert(asked < 100);
	if (refused) {
		return -1;
	}
	for (uint32_t i = 0; i < entries; i++) {
		if (address < map[i].start || address - map[i].start < map[i].size) {
			*entry = map[i];
			return 1;
		}
	}
	return 0;
}
static void add(uint64_t start, uint64_t size, uint64_t offset, bool readable)
{
	map[entries++] = (struct b2l_map_entry){ start, size, offset, readable };
}
static uint64_t there(uint64_t address, uint64_t want)
{
	asked = 0;
	return b2l_texture_source_bytes(address, want, ask);
}

static void the_map(void)
{
	const uint64_t at = 0x100000000ull, whole = 188 * PAGE;     /* a file that is all there, in one entry */
	add(at, whole, 0, true);
	assert(there(at + PAGE, 3016080) == 3016080 && asked == 1);
	assert(there(at + PAGE, 187 * PAGE) == 187 * PAGE && there(at + PAGE, 187 * PAGE + 1) == 187 * PAGE);
	assert(there(at + whole - 1, 5) == 1 && there(at + whole, 5) == 0 && there(at - 1, 5) == 0);
	assert(there(at, 0) == 0 && asked == 0);
	/* in two entries, one going on from the other */
	map[0].size = 10 * PAGE;
	add(at + 10 * PAGE, 178 * PAGE, 10 * PAGE, true);
	assert(there(at + PAGE, 3016080) == 3016080 && asked == 2);
	/* the same with a part that cannot be read */
	map[1].readable = false;
	assert(there(at + PAGE, 3016080) == 9 * PAGE);
	/* the empty file, and right after it memory that is another's: from its own beginning, from elsewhere, after a gap */
	entries = 0;
	add(at, 2 * PAGE, 0, true);
	add(at + 2 * PAGE, whole, 0, true);
	assert(there(at + PAGE, 3016080) == PAGE);
	map[1].offset = 3 * PAGE;
	assert(there(at + PAGE, 3016080) == PAGE);
	map[1] = (struct b2l_map_entry){ at + 3 * PAGE, whole, 2 * PAGE, true };
	assert(there(at + PAGE, 3016080) == PAGE);
	entries = 1;
	assert(there(at + PAGE, 3016080) == PAGE && asked == 2);
	/* a file begun in the middle: its offsets do not begin at zero */
	entries = 0;
	add(at, 2 * PAGE, 7 * PAGE, true);
	add(at + 2 * PAGE, PAGE, 9 * PAGE, true);
	assert(there(at + 5, 10 * PAGE) == 3 * PAGE - 5);
	/* nothing said of a length of zero, nothing past the last address, and a map that cannot be asked */
	entries = 0;
	add(at, 0, 0, true);
	map[0].start = at;
	assert(there(at, 5) == 0);
	entries = 0;
	add(0 - (uint64_t)PAGE, PAGE, 0, true);
	assert(there(0 - (uint64_t)16, 64) == 16);
	refused = true;
	assert(there(at, 3016080) == 3016080 && asked == 1);
	refused = false;
	entries = 0;
}

int
main(void)
{
	the_map();
	/* a screen of the phone, 4x4 blocks: 295 of 16 bytes in a row, 639 rows, as ImageIO asks for them */
	const struct b2l_mtl_texture_desc d = { 2, 204, 1179, 2556, 1, 1, 1, 1 };
	struct texture_memory m;
	uint64_t size;
	assert(texture_memory_of(&d, &m, &size) && size == 3016080 && size == 295u * 639 * 16);
	uint8_t *file = calloc(1, 186 * PAGE), *out = malloc((size_t)size);
	assert(file != NULL && out != NULL);
	first = file;

	/* without a picture: two pages, and the blocks begin with the second */
	last = file + 2 * PAGE;
	texture_memory_copy(&m, 0, 0, 0, 1179, 2556, file + PAGE, out, 4720, false);
	assert(taken == 3 * 4720 && outside == size - taken);      /* this is what ended PosterBoard */
	add((uint64_t)(uintptr_t)file, 2 * PAGE, 0, true);
	add((uint64_t)(uintptr_t)last, 184 * PAGE, 0, true);
	assert(there((uint64_t)(uintptr_t)file + PAGE, size) == PAGE);

	/* whole: every block has its number, and comes out at its place in the picture */
	taken = outside = 0;
	last = file + 186 * PAGE;
	entries = 0;
	add((uint64_t)(uintptr_t)file, 186 * PAGE, 0, true);
	for (uint32_t i = 0; i < 295 * 639; i++) {
		const uint32_t block[4] = { i, ~i, i * 7, 0x41535443 };
		memcpy(file + PAGE + i * 16, block, 16);
	}
	assert(there((uint64_t)(uintptr_t)file + PAGE, size) == size);
	memset(out, 0xa5, (size_t)size);
	texture_memory_copy(&m, 0, 0, 0, 1179, 2556, file + PAGE, out, 4720, false);
	assert(taken == size && outside == 0);
	for (uint32_t y = 0; y < 639; y++) {
		for (uint32_t x = 0; x < 295; x++) {
			const uint32_t i = y * 295 + x, block[4] = { i, ~i, i * 7, 0x41535443 };
			assert(memcmp(out + y * 4720 + x * 16, block, 16) == 0);
		}
	}
	free(file);
	free(out);
	puts("texture source: ok");
	return 0;
}
'''.replace('HEADER', HEADER.as_posix()).replace('MEMORY\n', MEMORY).replace('KNOWN\n', KNOWN)

with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / 't.c', Path(d) / 't.exe'
    c.write_text(PROGRAM, encoding='utf-8')
    flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g', '-O1']
    if os.name != 'nt':
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), *flags, str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
