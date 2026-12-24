#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 131: a new texture written with zeroes, as an iPhone's reads, and what a copy between a buffer and a texture
takes of its buffer (scripts/mesa/b2l-target/b2l_written.h). Run here on the host; the Metal layer's side is checked as
text: it cannot be built here.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_written.h"
int main(void)
{
	/* a new texture written with zeroes: what the CPU fills, up to 4 MiB in all, not compressed, one sample */
	assert(b2l_written_blank_wanted(1, false, 1) && b2l_written_blank_wanted(256 * 1536 * 2, false, 0));
	assert(b2l_written_blank_wanted(4u << 20, false, 1) && !b2l_written_blank_wanted((4u << 20) + 1, false, 1));
	assert(!b2l_written_blank_wanted(0, false, 1) && !b2l_written_blank_wanted(4096, true, 1));
	assert(!b2l_written_blank_wanted(4096, false, 4) && !b2l_written_blank_wanted(~0ull, false, 1));
	assert(!b2l_written_blank_wanted(1179ull * 2556 * 4, false, 1));        /* (a wallpaper is written whole) */

	/* what a copy takes of its buffer. Boot 131's rule asked a whole bytesPerRow for the last row: a 16x16 glyph
	 * of two bytes a pixel from rows of 64 bytes took 1024 bytes; Metal takes 15 rows of 64 and one of 32 */
	assert(b2l_written_source_bytes(16, 32, 64, 0, 1) == 15 * 64 + 32);
	assert(b2l_written_source_bytes(16, 32, 32, 0, 1) == 16 * 32);          /* packed rows: the same as before */
	assert(b2l_written_source_bytes(1, 32, 64, 0, 1) == 32 && b2l_written_source_bytes(1, 1, 4096, 0, 1) == 1);
	/* several images: all but the last whole, by bytesPerImage when there is one */
	assert(b2l_written_source_bytes(16, 32, 64, 0, 3) == 2 * (16 * 64) + 15 * 64 + 32);
	assert(b2l_written_source_bytes(16, 32, 64, 2048, 3) == 2 * 2048 + 15 * 64 + 32);
	/* no bytesPerRow: packed rows */
	assert(b2l_written_source_bytes(16, 32, 0, 0, 1) == 16 * 32);
	/* never more than the old rule asked, for rows no shorter than their pixels */
	for (uint64_t rows = 1; rows <= 9; rows++) {
		for (uint64_t used = 1; used <= 9; used++) {
			for (uint64_t row = used; row <= 12; row++) {
				for (uint64_t depth = 1; depth <= 3; depth++) {
					const uint64_t got = b2l_written_source_bytes(rows, used, row, 0, depth);
					assert(got != 0 && got <= row * rows * depth && got + (row - used) == row * rows * depth);
				}
			}
		}
	}
	/* nothing, and numbers that cannot be */
	assert(b2l_written_source_bytes(0, 32, 64, 0, 1) == 0 && b2l_written_source_bytes(16, 0, 64, 0, 1) == 0);
	assert(b2l_written_source_bytes(16, 32, 64, 0, 0) == 0 && b2l_written_source_bytes(~0ull, 32, 64, 0, 1) == 0);
	assert(b2l_written_source_bytes(16, 32, ~0ull, 0, 1) == 0 && b2l_written_source_bytes(16, 32, 64, ~0ull, 2) == 0);
	assert(b2l_written_source_bytes(1ull << 40, 1, 1ull << 40, 0, 1) == 0);
	assert(b2l_written_source_bytes(2, 1, 1ull << 40, 1ull << 40, 1ull << 40) == 0);
	printf("written: which textures, a replaceRegion's rows, the comparison and its line, zeroes for a new texture, "
	    "a copy's bytes PASS\n");
	return 0;
}
'''
mtl = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text()
def part(start, end):
    at = mtl.index(start)
    return mtl[at:mtl.index(end, at)]
assert '#include "b2l_written.h"' in mtl
# a texture the CPU fills is written with zeroes as it is made, under the device's lock, before anyone has it
new = part("\ntexture_new_bind(struct b2l_mtl_device *dev", "\ntexture_new(struct b2l_mtl_device *dev")
assert new.index("if (t->res != NULL) {\n\t\ttexture_born_locked(t);\n\t}\n\tpthread_mutex_unlock(&dev->lock);") < \
    new.index("texture_whole(t);")
born = part("\ntexture_born_locked(struct b2l_mtl_texture *t)", "\ntexture_new_bind(struct b2l_mtl_device *dev")
assert "if (!t->cpu_tiled || !b2l_written_blank_wanted(resource_bytes(r), util_format_is_compressed(t->format),\n" \
    "\t    r->nr_samples)) {\n\t\treturn;" in born
assert "calloc((size_t)r->width0 * r->height0, pixel)" in born
assert "for (unsigned level = 0; level <= r->last_level; level++) {" in born and "for (unsigned z = 0; z < layers; z++) {" in born
assert "u_box_3d(0, 0, (int)z, (int)w, (int)h, 1, &box);" in born        # a layer at a time, as replaceRegion writes
assert "pipe->texture_subdata(pipe, t->res, level, PIPE_MAP_WRITE, &box, zeroes, w * pixel," in born
assert born.index("pipe->texture_subdata(") < born.rindex("free(zeroes);")
# a copy from a buffer: Metal's rule for what it takes of the buffer, and a line when it is left out
blit = part("\nexec_buffer_texture(struct b2l_mtl_cmdbuf *cb, const struct op *op)", "\n/* M4: the textures on buffers")
assert "b2l_written_source_bytes(rows, used, row, image, (uint64_t)box.depth) : used;" in blit
assert "if (taken == 0 || (row != 0 && row < used) || op->u.buffer_texture.offset + taken > b->length + 16) {" in blit
assert "image * (uint64_t)box.depth" not in blit                # (boot 131's rule)
assert blit.index("a copy between a buffer and a texture left out") < blit.index("\t\treturn;\n\t}\n\t/* the buffer is read")
# round 149: the look at the letters of Maps and its second copy of the textures are gone
assert "glyph_look" not in mtl and "->written != NULL" not in mtl
assert '"$repo/scripts/mesa/b2l-target/b2l_written.h"' in (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text()
assert "python3 tests/test_written.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(ROOT / "scripts/mesa/b2l-target"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")
