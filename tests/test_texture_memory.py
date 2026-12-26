#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Round 142: pictures that come already in the GPU's own order of blocks, as iOS keeps the wallpapers.

Compiles userspace/b2l-metal.c's texture memory (the order, the copies in and out) and its
newTextureWithBytesNoCopy as they are, over a device made here that keeps what it is given, and checks that a picture
saved by a program without a GPU, whose blocks are stored in plain rows, reaches the GPU block by block.

Boot 150: the way out for the processor (layout_to_linear) with a file that holds no picture. It is laid out as in the
process that ended: two pages of the file, then memory that is not the file's. Every byte the copy takes is held
against what the file has; the picture comes out as zeroes, and a whole one block by block as before.
"""
from pathlib import Path
import shlex
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
text = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')


def cut(start, end):
    at = text.index(start)
    return text[at:text.index(end, at)]


MEMORY = cut('/* b2l_texture_memory (tests', '/* b2l_texture_memory end */').replace('memcpy(', 'watched(')
KNOWN = cut('/* One plain 2D picture, whose format is told above', 'static id\ndevice_new_texture_layout(')
NOCOPY = cut('static id\ndevice_new_texture_nocopy(', '/* ---- samplers and depth-stencil states ---- */')
OUT = cut("/* This process's map, for b2l_texture_source.h. */", 'static id\ndevice_new_texture_nocopy(')
OUT = OUT[:OUT.index('\n}\n', OUT.index('\nlayout_to_linear(')) + 3]
NOCOPY = NOCOPY.replace('void (^deallocator)', 'void (*deallocator)').replace('Block_copy(deallocator)', 'deallocator')
mtl = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
# the 8x8 format the wallpapers use is one of the device's, and its rows are rows of blocks there too
assert 'case 194: return PIPE_FORMAT_ASTC_8x8_SRGB;' in mtl
assert 'case 230: return PIPE_FORMAT_ASTC_8x8;' in mtl and 'case 236: return PIPE_FORMAT_ASTC_12x12;' in mtl
assert '/* bytes_per_row is a row of blocks for a compressed format */' in mtl

PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "HEADER"
#define ONE(v) ((v) != 0 ? (v) : 1)
typedef void *id;
typedef int SEL;
#define nil NULL
struct b2l_mtl_texture_desc {
	uint32_t type, pixel_format, width, height, depth, mip_levels, array_length, sample_count;
};
struct b2l_mtl_region {
	uint32_t x, y, z, width, height, depth;
};
struct texture_state {
	void *mt;
	struct b2l_mtl_texture_desc desc;
	void (*deallocator)(void *, unsigned long);
	void *nocopy;
	unsigned long nocopy_length;
};
/* what the copies take, against the file when there is one: what is outside is counted, not read */
static const uint8_t *file_first, *file_last;
static uint64_t outside;
static void watched(void *to, const void *from, size_t n)
{
	const uint8_t *p = from;
	if (file_first != NULL && (p < file_first || p > file_last || n > (size_t)(file_last - p))) {
		outside += n;
		return;
	}
	memcpy(to, from, n);
}
MEMORY
KNOWN
/* the device: each level's blocks, as they came */
static struct texture_state made;
static uint8_t *given[16];
static uint32_t levels_given, said;
#define say(...) (said++)
static bool first_time(SEL s) { (void)s; return false; }
static id device_new_texture(id self, SEL s, id d)
{
	(void)self; (void)s;
	made.desc = *(struct b2l_mtl_texture_desc *)d;
	return &made;
}
static struct texture_state *state_of(id t) { return t; }
static void replace(void *mt, const struct b2l_mtl_region *r, uint32_t level, uint32_t slice, const void *bytes,
    uint64_t row, uint64_t image)
{
	(void)mt; (void)slice; (void)image;
	const struct format_block b = format_block(made.desc.pixel_format);
	assert(r->x == 0 && r->y == 0 && level == levels_given);
	const uint64_t w = (r->width + b.width - 1) / b.width * b.bytes, h = (r->height + b.height - 1) / b.height;
	assert(row >= w);
	given[level] = malloc((size_t)(w * h));
	for (uint64_t y = 0; y < h; y++) {
		memcpy(given[level] + y * w, (const uint8_t *)bytes + y * row, (size_t)w);
	}
	levels_given++;
}
static const struct { void (*texture_replace)(void *, const struct b2l_mtl_region *, uint32_t, uint32_t, const void *,
    uint64_t, uint64_t); } table = { replace }, *const mtl = &table;
NOCOPY
/* the process's map: Mach's call over a table of our own */
typedef struct { struct { uint64_t x, y, z; } origin; struct { uint64_t width, height, depth; } size; } mtl_region;
struct layout_state { struct texture_memory memory; uint64_t size; };
typedef uint64_t vm_address_t, vm_size_t;
typedef int kern_return_t;
typedef unsigned mach_port_t, mach_msg_type_number_t;
typedef struct { int protection; unsigned long long offset; } vm_region_basic_info_data_64_t, *vm_region_info_t;
enum { KERN_SUCCESS, KERN_INVALID_ADDRESS, KERN_INVALID_ARGUMENT = 4, VM_PROT_READ = 1, VM_REGION_BASIC_INFO_64 = 9,
	VM_REGION_BASIC_INFO_COUNT_64 = 9, MACH_PORT_NULL = 0 };
static struct { uint64_t start, size, offset; int protection; } table_of_map[4];
static uint32_t entries;
static bool no_answer;
static mach_port_t mach_task_self(void) { return 1; }
static kern_return_t vm_region_64(mach_port_t task, vm_address_t *address, vm_size_t *length, int flavor,
    vm_region_info_t info, mach_msg_type_number_t *count, mach_port_t *object)
{
	assert(task == 1 && flavor == VM_REGION_BASIC_INFO_64 && *count == VM_REGION_BASIC_INFO_COUNT_64 && object != NULL);
	for (uint32_t i = 0; !no_answer && i < entries; i++) {
		if (*address < table_of_map[i].start + table_of_map[i].size) {
			*address = table_of_map[i].start;
			*length = table_of_map[i].size;
			info->offset = table_of_map[i].offset;
			info->protection = table_of_map[i].protection;
			return KERN_SUCCESS;
		}
	}
	return no_answer ? KERN_INVALID_ARGUMENT : KERN_INVALID_ADDRESS;
}
static void add(const void *start, uint64_t length, uint64_t offset, int protection)
{
	table_of_map[entries].start = (uint64_t)(uintptr_t)start;
	table_of_map[entries].size = length;
	table_of_map[entries].offset = offset;
	table_of_map[entries++].protection = protection;
}
#define state_of(t) ((struct layout_state *)(void *)(t))
OUT
#undef state_of
static uint32_t seed = 7;
static uint8_t any(void) { seed = seed * 1103515245u + 12345u; return (uint8_t)(seed >> 16); }
static void forget(void)
{
	for (uint32_t i = 0; i < levels_given; i++) { free(given[i]); }
	levels_given = said = 0;
}
static void done(void *p, unsigned long n) { (void)p; (void)n; }

/* The picture taken out by the processor, as ImageIO asks for it: the whole screen in 4x4 blocks. */
static void
taken_out(void)
{
	const struct b2l_mtl_texture_desc d = { 2, 204, 1179, 2556, 1, 1, 1, 1 };
	const mtl_region all = { { 0, 0, 0 }, { 1179, 2556, 1 } };
	const uint32_t page = 0x4000;
	struct layout_state s;
	assert(texture_memory_of(&d, &s.memory, &s.size) && s.size == 3016080);
	uint8_t *file = calloc(1, 186 * page), *out = malloc((size_t)s.size + 1);
	for (uint32_t i = 0; i < 295 * 639; i++) {
		const uint32_t block[4] = { i, ~i, i * 7, 0x41535443 };
		memcpy(file + page + i * 16, block, 16);
	}
	out[s.size] = 0xa5;

	/* 16392 bytes: the blocks would begin with the second page, and after it comes another's memory, or none */
	file_first = file;
	file_last = file + 2 * page;
	for (uint32_t after = 0; after < 3; after++) {
		memset(out, 0xa5, (size_t)s.size);
		entries = said = 0;
		add(file, 2 * page, 0, VM_PROT_READ);
		if (after != 0) {
			add(file_last, 184 * page, after == 1 ? 0 : 2 * page, after == 1 ? VM_PROT_READ : 0);
		}
		layout_to_linear(&s, 0, file + page, 0, 0, all, out, 0, 4720, 0);
		assert(outside == 0 && said == 1);
		for (uint64_t i = 0; i < s.size; i++) { assert(out[i] == 0); }
		assert(out[s.size] == 0xa5);
	}

	/* whole, in one entry of the map and in two, and with a map that does not answer: every block at its place */
	file_last = file + 186 * page;
	for (uint32_t how = 0; how < 3; how++) {
		memset(out, 0xa5, (size_t)s.size);
		entries = said = 0;
		no_answer = how == 2;
		add(file, how == 1 ? 100 * page : 186 * page, 0, VM_PROT_READ);
		if (how == 1) {
			add(file + 100 * page, 86 * page, 100 * page, VM_PROT_READ);
		}
		layout_to_linear(&s, 0, file + page, 0, 0, all, out, 0, 4720, 0);
		assert(outside == 0 && said == 0);
		for (uint32_t y = 0; y < 639; y++) {
			for (uint32_t x = 0; x < 295; x++) {
				const uint32_t i = y * 295 + x, block[4] = { i, ~i, i * 7, 0x41535443 };
				assert(memcmp(out + y * 4720 + x * 16, block, 16) == 0);
			}
		}
	}
	/* a level and a slice that are not there */
	memset(out, 0xa5, 16);
	layout_to_linear(&s, 0, file + page, 0, 1, all, out, 0, 4720, 0);
	layout_to_linear(&s, 0, file + page, 1, 0, all, out, 0, 4720, 0);
	assert(out[0] == 0xa5 && said == 0);
	file_first = file_last = NULL;
	free(file);
	free(out);
}

int
main(void)
{
	taken_out();
	uint64_t row, rows, size;
	struct texture_memory m;
	/* the phone's wallpaper: 1179 x 2556, 8x8 blocks of 16 bytes, one level */
	struct b2l_mtl_texture_desc d = { 2, 194, 1179, 2556, 1, 1, 1, 1 };
	assert(texture_memory_of(&d, &m, &size) && size == 757760);
	assert(texture_memory_level(&m, 0, &row, &rows) == 0 && row == 2368 && rows == 320);

	/* saved by a program without a GPU: plain rows, in memory of whole pages */
	const unsigned long pages = (757760 + 16383) & ~16383ul;
	uint8_t *file = calloc(1, pages);
	for (uint64_t i = 0; i < size; i++) { file[i] = any(); }
	assert(device_new_texture_nocopy(NULL, 0, file, pages, &d, done) == &made);
	assert(levels_given == 1 && said == 0 && memcmp(given[0], file, (size_t)size) == 0);
	assert(made.deallocator == done && made.nocopy == file && made.nocopy_length == pages);
	forget();
	/* cut short: nothing is read past its end, and it is said */
	assert(device_new_texture_nocopy(NULL, 0, file, 757759, &d, NULL) != NULL && levels_given == 0 && said == 1);
	forget();
	assert(device_new_texture_nocopy(NULL, 0, NULL, 0, &d, NULL) != NULL && levels_given == 0 && said == 1);
	forget();
	free(file);

	/* every format told, at odd sizes and with all its levels: rows of the caller's go in and come out the same, the
	 * levels do not touch one another, and the GPU gets each one */
	uint32_t formats = 0;
	for (uint32_t format = 0; format < 700; format++) {
		if (format_block(format).bytes == 0) {
			continue;
		}
		formats++;
		for (uint32_t w = 1; w <= 61; w += 12) {
			const uint32_t h = 74 - w;
			struct b2l_mtl_texture_desc e = { 2, format, w, h, 1, 7, 1, 1 };
			assert(texture_memory_of(&e, &m, &size) && size > 0);
			uint8_t *memory = malloc((size_t)size), *in[7], *out;
			memset(memory, 0xa5, (size_t)size);
			for (uint32_t l = 0; l < 7; l++) {
				texture_memory_level(&m, l, &row, &rows);
				const uint64_t pitch = row + 13;
				in[l] = malloc((size_t)(pitch * rows));
				for (uint64_t i = 0; i < pitch * rows; i++) { in[l][i] = any(); }
				texture_memory_copy(&m, l, 0, 0, ONE(w >> l), ONE(h >> l), memory, in[l], pitch, true);
			}
			for (uint32_t l = 0; l < 7; l++) {
				texture_memory_level(&m, l, &row, &rows);
				const uint64_t pitch = row + 13;
				out = calloc(1, (size_t)(pitch * rows));
				texture_memory_copy(&m, l, 0, 0, ONE(w >> l), ONE(h >> l), memory, out, pitch, false);
				for (uint64_t y = 0; y < rows; y++) {
					assert(memcmp(out + y * pitch, in[l] + y * pitch, (size_t)row) == 0);
					assert(out[y * pitch + row] == 0);
				}
				free(out);
			}
			assert(device_new_texture_nocopy(NULL, 0, memory, (unsigned long)size, &e, NULL) != NULL);
			assert(levels_given == 7 && said == 0);
			for (uint32_t l = 0; l < 7; l++) {
				texture_memory_level(&m, l, &row, &rows);
				for (uint64_t y = 0; y < rows; y++) {
					assert(memcmp(given[l] + y * row, in[l] + y * (row + 13), (size_t)row) == 0);
				}
				free(in[l]);
			}
			forget();
			/* a part, one past the edge, and a level that is not there */
			uint8_t *line = calloc(1, 1 << 17);              /* (73 rows of 1000 bytes at the most) */
			texture_memory_copy(&m, 0, w / 2 / m.block.width * m.block.width, 0, 1000, 1000, memory, line, 1000, false);
			texture_memory_copy(&m, 0, 5000, 5000, 1, 1, memory, line, 16, true);
			texture_memory_copy(&m, 7, 0, 0, 1, 1, memory, line, 16, true);
			free(line);
			free(memory);
		}
	}
	assert(formats == 42 + 10 + 6 + 14 + 20 + 8 + 3);
	assert(format_block(221).bytes == 0 && format_block(191).bytes == 0 && format_block(203).bytes == 0);
	/* the HDR ones (round 159) */
	assert(format_block(222).bytes == 16 && format_block(222).width == 4 && format_block(230).width == 8 && format_block(236).height == 12);
	assert(format_block(227).bytes == 0 && format_block(237).bytes == 0);

	/* what is not one plain picture is not told */
	struct b2l_mtl_texture_desc cube = { 5, 194, 64, 64, 1, 1, 1, 1 }, list = { 3, 194, 64, 64, 1, 1, 6, 1 };
	struct b2l_mtl_texture_desc odd = { 2, 500, 64, 64, 1, 1, 1, 1 }, huge = { 2, 194, 70000, 64, 1, 1, 1, 1 };
	assert(!texture_memory_of(&cube, &m, &size) && !texture_memory_of(&list, &m, &size));
	assert(!texture_memory_of(&odd, &m, &size) && !texture_memory_of(&huge, &m, &size));
	puts("texture memory: ok");
	return 0;
}
'''.replace('MEMORY\n', MEMORY).replace('KNOWN\n', KNOWN).replace('NOCOPY\n', NOCOPY) \
    .replace('OUT\n', OUT).replace('HEADER', (ROOT / 'xnu-overlay/iokit/Kernel/arm/b2l_texture_source.h').as_posix())

with tempfile.TemporaryDirectory() as d:
    c, exe = Path(d) / 't.c', Path(d) / 't.exe'
    c.write_text(PROGRAM, encoding='utf-8')
    flags = ['-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-g', '-O1']
    if os.name != 'nt':
        flags += ['-fsanitize=address,undefined', '-fno-sanitize-recover=all']
    subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), *flags, str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
