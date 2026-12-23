#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 136: textures over a surface with a rotation (scripts/mesa/b2l-target/b2l_turn.h).

With the interface on its side Core Animation asks for a texture of the turned size over the display's surface and
leaves the turning to the GPU. Here, on the host: the part of the surface a picture covers; which of its pixels goes
to each pixel of the surface, for the phone's own size, a small one and a line of pixels: every pixel of the picture
once, none outside it, the corners where a quarter turn puts them, the same answer as sampling at the pixel's centre,
and one turn after another adding up. Broken variants of the header must fail. The Metal layer's side is checked as
text: Mesa is not built here.

Round 139: which way turn 3 goes is held against Core Animation's own projection for a turned destination, whose matrix
is below. Until then turns 1 and 3 were exchanged, as in Scion-Project's shaders, and landscape was upside down.
"""
import re
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'scripts/mesa/b2l-target/b2l_turn.h'
SRC = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_turn.h"
static int failed;
#define CHECK(c) do { if (!(c)) { if (failed++ < 4) printf("line %d: %s\n", __LINE__, #c); } } while (0)

static int32_t at(const int32_t m[3], int32_t x, int32_t y) { return m[0] * x + m[1] * y + m[2]; }

static void
shape(uint32_t w, uint32_t h)
{
	for (uint32_t turn = 1; turn <= 3; turn++) {
		uint32_t across = 0, down = 0;
		struct b2l_turn_map m;
		CHECK(b2l_turn_surface(turn, w, h, &across, &down));
		CHECK(across == (turn == 2 ? w : h) && down == (turn == 2 ? h : w));
		CHECK(b2l_turn_map(turn, across, down, &m));
		uint8_t *seen = calloc(w, h);
		if (seen == NULL) abort();
		int bad = 0;
		for (int32_t y = 0; y < (int32_t)down; y++) {
			for (int32_t x = 0; x < (int32_t)across; x++) {
				const int32_t px = at(m.x, x, y), py = at(m.y, x, y);
				if (px < 0 || py < 0 || px >= (int32_t)w || py >= (int32_t)h || seen[(uint32_t)py * w + (uint32_t)px]) {
					bad++;
					continue;
				}
				seen[(uint32_t)py * w + (uint32_t)px] = 1;
				/* the pixel under the sample at the centre, nearest */
				const double u = (x + 0.5) / across, v = (y + 0.5) / down;
				const double su = turn == 1 ? v : turn == 2 ? 1.0 - u : 1.0 - v;
				const double sv = turn == 1 ? 1.0 - u : turn == 2 ? 1.0 - v : u;
				bad += (int32_t)(su * w) != px || (int32_t)(sv * h) != py;
			}
		}
		CHECK(bad == 0);
		free(seen);
	}
}

int
main(void)
{
	shape(3040, 1440);
	shape(1792, 828);
	shape(7, 5);
	shape(1, 9);
	shape(1, 1);

	/* The only turn iOS asks for (3), for both landscapes. Core Animation's matrix for a panel of W x H and a turned
	 * destination: clip x = 1 - 2 y / H, clip y = 1 - 2 x / W, over a picture of H x W whose row 0 is at clip y 1. */
	struct b2l_turn_map m;
	const int32_t PW = 1179, PH = 2556;
	CHECK(b2l_turn_map(3, (uint32_t)PW, (uint32_t)PH, &m));
	int wrong = 0;
	for (int32_t y = 0; y < PH; y += 5) {
		for (int32_t x = 0; x < PW; x += 3) {
			const double cx = 1.0 - 2.0 * (y + 0.5) / PH, cy = 1.0 - 2.0 * (x + 0.5) / PW;
			const int32_t column = (int32_t)((cx + 1.0) / 2.0 * PH), row = (int32_t)((1.0 - cy) / 2.0 * PW);
			wrong += at(m.x, x, y) != column || at(m.y, x, y) != row;
		}
	}
	CHECK(wrong == 0);
	/* so the picture's top left corner is at the panel's bottom left, and going up the panel is going right in it */
	CHECK(b2l_turn_map(3, 1440, 3040, &m));
	CHECK(at(m.x, 0, 3039) == 0 && at(m.y, 0, 3039) == 0 && at(m.x, 0, 0) == 3039 && at(m.y, 1439, 0) == 1439);
	/* the other way (1): the top left corner at the top right */
	CHECK(b2l_turn_map(1, 1440, 3040, &m));
	CHECK(at(m.x, 1439, 0) == 0 && at(m.y, 1439, 0) == 0);
	CHECK(at(m.x, 1439, 3039) == 3039 && at(m.y, 1439, 3039) == 0);
	CHECK(at(m.x, 0, 0) == 0 && at(m.y, 0, 0) == 1439);
	/* upside down (2) */
	CHECK(b2l_turn_map(2, 1440, 3040, &m));
	CHECK(at(m.x, 1439, 3039) == 0 && at(m.y, 1439, 3039) == 0 && at(m.x, 0, 0) == 1439 && at(m.y, 0, 0) == 3039);

	/* one quarter turn and then one or two more are 2 and 3 */
	const int32_t W = 30, H = 14;
	struct b2l_turn_map q, r, two, three;
	CHECK(b2l_turn_map(1, W, H, &q) && b2l_turn_map(1, H, W, &r) && b2l_turn_map(2, W, H, &two) && b2l_turn_map(3, W, H, &three));
	for (int32_t y = 0; y < H; y++) {
		for (int32_t x = 0; x < W; x++) {
			const int32_t ax = at(q.x, x, y), ay = at(q.y, x, y);           /* in H x W */
			const int32_t bx = at(r.x, ax, ay), by = at(r.y, ax, ay);       /* in W x H */
			CHECK(bx == at(two.x, x, y) && by == at(two.y, x, y));
			CHECK(at(q.x, bx, by) == at(three.x, x, y) && at(q.y, bx, by) == at(three.y, x, y));
		}
	}

	/* what is not a turn, or no size */
	uint32_t a = 77, d = 77;
	CHECK(!b2l_turn_surface(0, 10, 10, &a, &d) && !b2l_turn_surface(4, 10, 10, &a, &d));
	CHECK(!b2l_turn_surface(3, 0, 10, &a, &d) && !b2l_turn_surface(3, 10, 0, &a, &d));
	CHECK(!b2l_turn_surface(3, 16385, 10, &a, &d) && !b2l_turn_surface(3, 10, 0xffffffffu, &a, &d));
	CHECK(a == 77 && d == 77 && !b2l_turn_map(0, 10, 10, &m) && !b2l_turn_map(4, 10, 10, &m));
	printf("%d failed\n", failed);
	return failed != 0;
}
'''
BROKEN = [
    ('{ 0, -1, bottom }, { 1, 0, 0 }', '{ 0, 1, 0 }, { -1, 0, right }'),   # rounds 136 to 138: upside down
    ('{ 0, -1, bottom }, { 1, 0, 0 }', '{ 0, 1, 0 }, { 1, 0, 0 }'),
    ('{ 0, 1, 0 }, { -1, 0, right }', '{ 0, 1, 0 }, { 1, 0, 0 }'),
    ('{ 0, 1, 0 }, { -1, 0, right }', '{ 0, -1, bottom }, { 1, 0, 0 }'),
    ('(int32_t)across - 1', '(int32_t)across'),
    ('*across = turn == 2 ? width : height;', '*across = width;'),
    ('{ -1, 0, right }, { 0, -1, bottom }', '{ 1, 0, 0 }, { 0, 1, 0 }'),
]

def build(folder, header):
    folder.mkdir(exist_ok=True)
    (folder / 'b2l_turn.h').write_text(header, encoding='utf-8')
    (folder / 'turn.c').write_text(SRC, encoding='utf-8')
    exe = folder / 'turn'
    subprocess.run(['cc', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I', str(folder),
                    str(folder / 'turn.c'), '-o', str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=True, text=True)

with tempfile.TemporaryDirectory() as td:
    text = HEADER.read_text(encoding='utf-8')
    r = build(Path(td) / 'good', text)
    assert r.returncode == 0, r.stdout + r.stderr
    for i, (old, new) in enumerate(BROKEN):
        assert text.count(old) == 1, old
        r = build(Path(td) / f'bad{i}', text.replace(old, new))
        assert r.returncode != 0, f'the test does not see: {new}'

# the Metal layer's side
mtl = (ROOT / 'scripts/mesa/b2l-target/b2l_mtl.c').read_text(encoding='utf-8')
run = mtl[mtl.index('\ncmdbuf_execute('):]
assert run.index('turned_write(cb, st') < run.index('settle(dev);'), 'the surface is written after the wait for the GPU'
assert run.index('OP_GENERATE_MIPMAPS') < run.index('turned_write(cb, st'), 'the picture is taken before the commands have run'
drawn = mtl[mtl.index('\nshadow_drawn('):mtl.index('\n}\n', mtl.index('\nshadow_drawn('))]
assert drawn.index('turned[i].drawn = true') < drawn.index('shadow_made == 0'), 'without shadows no turned picture is written'
# under dev->lock the one, after it the other (gone_put, tests/test_shared_buffer.py)
gone = mtl[mtl.index('\ntexture_gone_locked('):mtl.index('\n}\n', mtl.index('\ntexture_destroy('))]
assert gone.index('turned_forget(t)') < gone.index('\ntexture_gone_last(') < gone.index('obj_unref(t->turn_into)')
assert 'gone_put(t->dev, &t->base, texture_gone_locked, texture_gone_last);' in gone
assert 'obj_unref(t->turn_root)' in gone
plugin = (ROOT / 'userspace/b2l-metal.c').read_text(encoding='utf-8')
assert 'out->rotation = responds(d, "rotation")' in plugin and 'S("rotation"), (IMP)texture_rotation' in plugin
# every header of ours the library's sources ask for is one the build puts beside them (round 136: this one was not)
target = ROOT / "scripts/mesa/b2l-target"
build = (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text(encoding="utf-8")
for source in sorted(target.glob("*.[ch]")):
    assert f"/b2l-target/{source.name}\"" in build, source.name + " is not copied into Mesa's tree"
    for name in re.findall(r'^#include "(b2l_\w+\.h)"', source.read_text(encoding="utf-8"), re.M):
        assert name == "b2l_gli_table.h" or f"/{name}\"" in build, name
print('turned textures: the map for three turns, five shapes, %d broken variants seen: PASS' % len(BROKEN))
