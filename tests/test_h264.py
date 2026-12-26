#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Our own H.264 (userspace/b2l_h264.h): ten bits a sample and 4:2:2, which neither the phone's video block nor iOS's decoder
in software takes. The streams are made here, out of random elements (tests/h264_random.h): every slice type, both direct modes,
both kinds of weights, lists changed and pictures kept for long, whole samples, both transforms, 4:2:0 and 4:2:2 at eight and
ten bits. What each must become was compared once, bit for bit, with another decoder (Chrome's); its sums are below. Then
the same streams are damaged: nothing may be read or written where it should not, and after the next IDR picture all is right.
Every other time two threads do the work (userspace/b2l_h264_two.h), and the same must come out."""
from pathlib import Path
import re, subprocess, sys, tempfile
ROOT = Path(__file__).resolve().parents[1]
SOURCE = (ROOT / 'userspace/b2l_h264.h').read_text(encoding='utf-8')
TABLES = (ROOT / 'userspace/b2l_h264_tables.h').read_text(encoding='utf-8')

# chroma, depth, across, down, references, order, direct8, weights, both weights, constrained, 8x8, order in the frame, crop, calm, temporal direct
KINDS = [
    (2, 10, 11, 9, 4, 0, 1, 1, 2, 0, 1, 0, 0, 4, 0), (2, 10, 8, 7, 3, 0, 1, 0, 0, 0, 1, 1, 2, 2, 1), (2, 10, 7, 8, 5, 0, 0, 1, 1, 0, 1, 0, 0, 2, 1),
    (2, 8, 9, 6, 2, 0, 1, 0, 2, 1, 0, 0, 1, 2, 0), (1, 10, 10, 8, 4, 0, 1, 1, 1, 0, 1, 0, 0, 4, 0), (1, 10, 6, 9, 16, 0, 0, 0, 2, 0, 0, 1, 0, 2, 0),
    (1, 8, 12, 6, 3, 0, 1, 1, 2, 1, 1, 0, 3, 3, 1), (1, 8, 7, 7, 1, 2, 1, 1, 0, 0, 1, 0, 0, 2, 0), (2, 10, 9, 9, 6, 2, 0, 1, 2, 0, 1, 0, 0, 8, 1)]
PICTURES, ROUNDS, CLEAN = 60, 8, 2             # (the first rounds are not damaged)
SUMS = {
    0: ('9330b2d3', 'a4085441'), 1: ('302dea90', '2543d49f'), 2: ('57d8086d', 'a799fb2d'), 3: ('dc8ee025', '83fa97c3'), 4: ('4c35839b', '968cc28b'),
    5: ('ef2b4a26', '7edb270d'), 6: ('57761cfa', 'f9e6e5fa'), 7: ('bb2917c0', '99ca8d6c'), 8: ('27be6acf', '488df0cd')}

def generator():
    s = SOURCE.replace('#pragma once', '')
    def drop(name, instead):
        nonlocal s
        m = re.search(r'\n(?:H264_INLINE|static) \w+\n' + name + r'\(.*?\n\}\n', s, re.S)
        assert m, name
        s = s[:m.start()] + '\n' + instead + '\n' + s[m.end():]
    def change(old, new):
        nonlocal s
        assert s.count(old) == 1, (s.count(old), old)
        s = s.replace(old, new)
    drop('h264_bin', 'static int h264_bin(struct h264_cabac *, unsigned);')
    drop('h264_bypass', 'static int h264_bypass(struct h264_cabac *);')
    drop('h264_terminate', 'static int h264_terminate(struct h264_cabac *);')
    drop('h264_cabac_start', 'static bool h264_cabac_start(struct h264_cabac *, const uint8_t *, const uint8_t *);')
    drop('h264_limit', 'static int32_t h264_limit(int64_t);\nstatic bool gen_large;')
    drop('h264_pcm', 'static bool gen_samples(struct h264_dec *);\nstatic void gen_keep(struct h264_dec *);\nstatic void gen_back(struct h264_dec *);')
    change('return h264_pcm(d);', 'return gen_samples(d);')
    change('\t\td->left = h264_there(', '\t\tgen_keep(d);\nagain:\n\t\td->left = h264_there(')
    change('if (!h264_skipped(d)) {\n\t\t\t\t\treturn false;', 'if (!h264_skipped(d)) {\n\t\t\t\t\tgen_back(d);\n\t\t\t\t\tgoto again;')
    change('if (!good) {\n\t\t\treturn false;', 'if (!good || gen_large) {\n\t\t\tgen_back(d);\n\t\t\tgoto again;')
    change('\tv.y = (int16_t)(v.y + dy);\n', '\tv.y = (int16_t)(v.y + dy);\n\tgen_large |= v.x > 8000 || v.x < -8000 || v.y > 2000 || v.y < -2000 ||\n\t    dx > 8000 || dx < -8000 || dy > 4000 || dy < -4000;\n')
    s = re.sub(r'\nenum \{ MB_NXN.*?\};', '', s)
    s = s.replace('#include "b2l_h264_tables.h"', TABLES.replace('#pragma once', ''))
    return s.replace('h264_', 'g264_')

MAIN = r"""
#include <stdio.h>
#include <pthread.h>
#include "b2l_h264.h"
#include "b2l_h264_two.h"
""" + generator() + (ROOT / 'tests/h264_random.h').read_text(encoding='utf-8') + r"""
static uint32_t table[256];
static uint32_t
sum(uint32_t c, const void *of, size_t n)
{
	const uint8_t *p = of;

	for (c = ~c; n > 0; n--) {
		c = table[(c ^ *p++) & 255] ^ c >> 8;
	}
	return ~c;
}
static uint32_t
picture_sum(const struct h264_dec *d)
{
	uint32_t c = 0;

	for (int k = 0; k < 3; k++) {
		const int row = d->mbw * (k ? 8 : 16), rows = d->mbh * (k && d->chroma == 1 ? 8 : 16);

		c = sum(c, d->cur->plane[k], (size_t)row * (size_t)rows * 2);
	}
	return c;
}
static struct h264_dec *
begin(void)
{
	struct h264_dec *d = h264_new();

	if (d == NULL || h264_sets(d, gen_sets[0], gen_set_bytes[0]) || h264_sets(d, gen_sets[1], gen_set_bytes[1]) || !h264_ready(d)) {
		printf("the parameter sets were not taken\n");
		exit(1);
	}
	return d;
}
#ifdef H264_KEEP
void keep(const char *, const void *, size_t);
#endif
static uint8_t nv12[1 << 20];

/* a picture on one thread, or on two; EACH: its sum before it is let go */
static int
decode(struct h264_dec *d, struct h264_two *two, const uint8_t *p, size_t bytes, uint32_t *each)
{
	int shown;

	if (two == NULL) {
		shown = h264_decode(d, p, bytes, 4);
		if (shown == 1) {
			*each = picture_sum(d);
			h264_to_nv12(d, nv12, 256, nv12 + (512 << 10), 256);
		}
		h264_release(d);
		return shown;
	}
	shown = h264_two_decode(two, p, bytes, 4, nv12, 256, nv12 + (512 << 10), 256);
	*each = 0;
	return shown;
}

int
main(void)
{
	static const struct gen_kind kinds[] = { KINDS };
	static uint32_t each[512], small[512];

	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i;

		for (int k = 0; k < 8; k++) {
			c = c & 1 ? 0xedb88320u ^ c >> 1 : c >> 1;
		}
		table[i] = c;
	}
	for (unsigned k = 0; k < sizeof(kinds) / sizeof(kinds[0]); k++) {
		uint32_t all = 0, eight = 0;
		unsigned shown = 0, wrong = 0, hurt = 0, tries;
		struct h264_dec *d;

		if (!gen_make(&kinds[k], k + 1, PICTURES)) {
			printf("kind %u: no stream\n", k);
			return 1;
		}
		tries = gen_tries;
#ifdef H264_KEEP
		{ char name[16]; snprintf(name, sizeof(name), "k%u", k); keep(name, NULL, 0); }
#endif
		d = begin();
		for (int n = 0; n < PICTURES; n++) {
			memset(nv12, 0, sizeof(nv12));
			if (decode(d, NULL, gen_stream + gen_picture[n].at, gen_picture[n].bytes, &each[n]) != 1) {
				printf("kind %u: picture %d is not read\n", k, n);
				return 1;
			}
			all = sum(all, &each[n], 4);
			small[n] = sum(0, nv12, sizeof(nv12));
			eight = sum(eight, nv12, sizeof(nv12));
			shown++;
		}
		h264_free(d);
		/* damaged: any byte of it, one stream after the other */
		for (int round = 0; round < ROUNDS; round++) {
			struct h264_two two;
			bool lost = false;

			d = begin();
			if ((round & 1) && !h264_two_begin(&two, d, NULL)) {
				return 1;
			}
			for (int n = 0; n < PICTURES; n++) {
				uint8_t *copy = malloc(gen_picture[n].bytes + 1);
				size_t bytes = gen_picture[n].bytes;
				const bool hit = round >= CLEAN && rnd(6) == 0;
				uint32_t now = 0;
				int r;

				if (copy == NULL) {
					return 1;
				}
				memcpy(copy, gen_stream + gen_picture[n].at, bytes);
				if (hit) {
					hurt++;
					switch (rnd(4)) {
					case 0:
						bytes = rnd((uint32_t)bytes);
						break;
					case 1:
						copy[rnd((uint32_t)(bytes < 24 ? bytes : 24))] ^= (uint8_t)(1u << rnd(8));
						break;
					default:
						for (uint32_t i = 1 + rnd(8); i > 0; i--) {
							copy[rnd((uint32_t)bytes)] = (uint8_t)rnd(256);
						}
					}
				}
				memset(nv12, 0, sizeof(nv12));
				r = decode(d, round & 1 ? &two : NULL, copy, bytes, &now);
				free(copy);
				if (gen_picture[n].idr && !hit) {
					lost = false;
				} else if (hit) {
					lost = true;
				}
				if (!lost && (r != 1 || (!(round & 1) && now != each[n]) || sum(0, nv12, sizeof(nv12)) != small[n])) {
					wrong++;
				}
			}
			if (round & 1) {
				h264_two_end(&two);
			}
			h264_free(d);
		}
		if (wrong != 0) {
			printf("kind %u: %u pictures are wrong after the damage was over\n", k, wrong);
			return 1;
		}
		printf("kind %u: %u pictures, %u bytes, %08x %08x (%u taken back, %u damaged)\n", k, shown, (unsigned)gen_bytes, all, eight, tries, hurt);
	}
	return 0;
}
"""

def program():
    kinds = ', '.join('{ ' + ', '.join(map(str, k)) + ' }' for k in KINDS)
    return MAIN.replace('{ KINDS }', '{ ' + kinds + ' }')

def main():
    with tempfile.TemporaryDirectory() as folder:
        source, binary = Path(folder) / 'h264.c', Path(folder) / 'h264'
        source.write_text(program(), encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-g', '-Wall', '-Wextra', '-Wno-unused-function', '-fsanitize=address,undefined',
                        '-fno-sanitize-recover=all', f'-DPICTURES={PICTURES}', f'-DROUNDS={ROUNDS}', f'-DCLEAN={CLEAN}', '-I', str(ROOT / 'userspace'), str(source), '-o', str(binary)], check=True)
        out = subprocess.run([str(binary)], capture_output=True, text=True)
        print(out.stdout, end='')
        if out.returncode:
            sys.exit(out.stderr or f'exit {out.returncode}')
        got = {int(a): (b, c) for a, b, c in re.findall(r'kind (\d+): .* bytes, (\w{8}) (\w{8})', out.stdout)}
        assert got == SUMS, got
    print('H.264 in software: PASS')

if __name__ == '__main__':
    main()
