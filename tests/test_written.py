#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 131: what the CPU wrote into a small texture, kept, and compared with the texture at a glyph's draw
(scripts/mesa/b2l-target/b2l_written.h); a new texture written with zeroes; what a copy takes of its buffer.

Maps' labels miss letters and show filled rectangles. Boot 131's lines cleared what a draw is given; what is left is
whether the atlas of glyphs holds what Maps wrote into it. Run here on the host: which textures get a kept copy;
a replaceRegion's rows going into it, with rows longer than the box and boxes that do not fit; the comparison's
counts (written and gone, never written and there, changed), its rows and its first pixel; the line, word for word
and never longer than its buffer; which new textures are written with zeroes; Metal's rule for the bytes a copy
between a buffer and a texture takes of the buffer. The Metal layer's side is checked as text: it cannot be built
here.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdlib.h>
#include "b2l_written.h"
static void same(const char *got, const char *want) { if (strcmp(got, want) != 0) { printf("got:  %s\nwant: %s\n", got, want); abort(); } }
int main(void)
{
	/* which textures: one level of A8, R8 or RG8, up to 1 MiB; Maps' atlas at both its sizes */
	assert(b2l_written_wanted(30, 256, 448, 1, 2) && b2l_written_wanted(30, 256, 1536, 1, 2));
	assert(b2l_written_wanted(10, 1024, 1024, 1, 1) && b2l_written_wanted(1, 64, 64, 1, 1));
	assert(b2l_written_wanted(30, 256, 2048, 1, 2) && !b2l_written_wanted(30, 256, 2049, 1, 2));
	assert(!b2l_written_wanted(70, 256, 448, 1, 4) && !b2l_written_wanted(80, 64, 64, 1, 4));
	assert(!b2l_written_wanted(30, 256, 448, 2, 2) && !b2l_written_wanted(30, 256, 448, 0, 2));
	assert(!b2l_written_wanted(30, 1, 448, 1, 2) && !b2l_written_wanted(30, 256, 1, 1, 2));
	assert(!b2l_written_wanted(30, 256, 448, 1, 0) && !b2l_written_wanted(30, 256, 448, 1, 4));
	assert(!b2l_written_wanted(30, 65536, 65536, 1, 2));           /* (no 32-bit product) */

	/* a replaceRegion's rows: an 8x4 texture of two bytes a pixel, a 3x2 box at 2,1 from rows of 10 bytes */
	enum { W = 8, H = 4, P = 2 };
	uint8_t kept[W * H * P], now[W * H * P], rows[2 * 10];
	memset(kept, 0, sizeof(kept));
	for (unsigned i = 0; i < sizeof(rows); i++) rows[i] = (uint8_t)(0x10 + i);
	assert(b2l_written_put(kept, W, H, P, 2, 1, 3, 2, rows, 10));
	for (unsigned y = 0; y < H; y++) {
		for (unsigned x = 0; x < W; x++) {
			for (unsigned b = 0; b < P; b++) {
				const int in = x >= 2 && x < 5 && y >= 1 && y < 3;
				assert(kept[(y * W + x) * P + b] == (in ? 0x10 + (y - 1) * 10 + (x - 2) * P + b : 0));
			}
		}
	}
	/* what does not fit copies nothing: outside, too wide, too tall, empty, rows shorter than the box, no memory */
	uint8_t before[sizeof(kept)];
	memcpy(before, kept, sizeof(kept));
	assert(!b2l_written_put(kept, W, H, P, 8, 0, 1, 1, rows, 10) && !b2l_written_put(kept, W, H, P, 0, 4, 1, 1, rows, 10));
	assert(!b2l_written_put(kept, W, H, P, 6, 0, 3, 1, rows, 10) && !b2l_written_put(kept, W, H, P, 0, 3, 1, 2, rows, 10));
	assert(!b2l_written_put(kept, W, H, P, 0, 0, 0, 1, rows, 10) && !b2l_written_put(kept, W, H, P, 0, 0, 1, 0, rows, 10));
	assert(!b2l_written_put(kept, W, H, P, 0, 0, 3, 2, rows, 5) && !b2l_written_put(kept, W, H, P, 0xfffffffeu, 0, 3, 1, rows, 10));
	assert(!b2l_written_put(NULL, W, H, P, 0, 0, 1, 1, rows, 10) && !b2l_written_put(kept, W, H, P, 0, 0, 1, 1, NULL, 10));
	assert(!memcmp(before, kept, sizeof(kept)));
	/* the last pixel, and the whole texture */
	assert(b2l_written_put(kept, W, H, P, 7, 3, 1, 1, rows, 2) && kept[sizeof(kept) - 2] == 0x10 && kept[sizeof(kept) - 1] == 0x11);
	uint8_t whole[W * H * P];
	for (unsigned i = 0; i < sizeof(whole); i++) whole[i] = (uint8_t)(i + 1);
	assert(b2l_written_put(kept, W, H, P, 0, 0, W, H, whole, W * P) && !memcmp(kept, whole, sizeof(whole)));

	/* the comparison: the same */
	struct b2l_written_diff d;
	char line[B2L_WRITTEN_LINE];
	memset(kept, 0, sizeof(kept));
	assert(b2l_written_put(kept, W, H, P, 2, 1, 3, 2, rows, 10));
	memcpy(now, kept, sizeof(kept));
	b2l_written_compare(kept, now, W, H, P, &d);
	assert(d.set == 6 && d.differ == 0 && d.lost == 0 && d.stray == 0 && d.other == 0 && d.rows == 0);
	b2l_written_line(line, sizeof(line), &d, W, H, 1, 1);
	same(line, "1 replaceRegion (1 partial) left 6 of 32 pixels set; it reads back the same");
	/* a pixel written and gone, two never written and there, one changed in its second byte only */
	now[(1 * W + 3) * P] = 0; now[(1 * W + 3) * P + 1] = 0;         /* 3,1: lost */
	now[(0 * W + 7) * P + 1] = 9;                                   /* 7,0: nobody wrote it (the first) */
	now[(3 * W + 0) * P] = 1;                                       /* 0,3: nobody wrote it */
	now[(2 * W + 4) * P + 1] ^= 0x40;                               /* 4,2: changed */
	b2l_written_compare(kept, now, W, H, P, &d);
	assert(d.set == 6 && d.differ == 4 && d.lost == 1 && d.stray == 2 && d.other == 1 && d.rows == 4);
	assert(d.first_x == 7 && d.first_y == 0);
	b2l_written_line(line, sizeof(line), &d, W, H, 57, 55);
	same(line, "57 replaceRegion (55 partial) left 6 of 32 pixels set; it reads back with 4 others on 4 rows (1 lost, "
	    "2 nobody wrote, 1 changed), first at 7,0");
	/* one byte a pixel; a blank texture where everything was written */
	uint8_t k1[6] = { 1, 2, 3, 4, 5, 6 }, n1[6] = { 0 };
	b2l_written_compare(k1, n1, 3, 2, 1, &d);
	assert(d.set == 6 && d.differ == 6 && d.lost == 6 && d.stray == 0 && d.other == 0 && d.rows == 2 && d.first_x == 0);

	/* the largest numbers a kept copy can give (a megabyte of pixels, two wide) stay whole in the line, with the
	 * 39 characters the log puts before it inside its 255 */
	struct b2l_written_diff most = { .set = B2L_WRITTEN_BYTES, .differ = B2L_WRITTEN_BYTES, .lost = B2L_WRITTEN_BYTES,
	    .stray = B2L_WRITTEN_BYTES, .other = B2L_WRITTEN_BYTES, .rows = B2L_WRITTEN_BYTES / 2, .first_x = 1,
	    .first_y = B2L_WRITTEN_BYTES / 2 - 1 };
	assert(b2l_written_line(line, sizeof(line), &most, 2, B2L_WRITTEN_BYTES / 2, 9999999, 9999999) < (int)sizeof(line));
	assert(strlen(line) + strlen("mtl M2: glyph draw 11 texture 30: ") < 255 && strstr(line, "first at 1,524287") != NULL);
	/* numbers that cannot be: cut at the buffer's end, and a short buffer is never overrun */
	struct b2l_written_diff absurd = { .set = ~0ull, .differ = ~0ull, .lost = ~0ull, .stray = ~0ull, .other = ~0ull,
	    .rows = ~0u, .first_x = ~0u, .first_y = ~0u };
	b2l_written_line(line, sizeof(line), &absurd, ~0u, ~0u, ~0u, ~0u);
	assert(strlen(line) == sizeof(line) - 1);
	char *small = malloc(24);
	b2l_written_line(small, 24, &absurd, ~0u, ~0u, ~0u, ~0u);
	assert(strlen(small) == 23);
	free(small);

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
# a texture the CPU fills is written with zeroes as it is made, under the device's lock, before anyone has it; the
# zeroes are then the start of the kept copy, for a few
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
assert "b2l_written_wanted(t->desc.pixel_format, r->width0, r->height0, r->last_level + 1u, pixel);" in born
assert born.index("pipe->texture_subdata(") < born.index("<= B2L_WRITTEN_MOST) {") < born.index("t->written = zeroes;") < \
    born.index("__atomic_sub_fetch(&written_kept, 1, __ATOMIC_RELAXED);") < born.rindex("free(zeroes);")
# the copy goes with the texture, once
forget = part("\nwritten_forget(struct b2l_mtl_texture *t)", "\ntexture_gone_locked(void *self)")
assert forget.index("free(t->written);") < forget.index("t->written = NULL;") < forget.index("__atomic_sub_fetch(&written_kept, 1")
destroy = part("\ntexture_gone_locked(void *self)", "\ntexture_template(const struct b2l_mtl_texture_desc")
assert destroy.index("written_forget(t);") < destroy.rindex("free(t);") and "free(t->written)" not in destroy
# a view starts from zeroes (no copy of its own to free a second time), and its parent's copy goes: what is written
# through the view it would not have
view = part("\ntexture_view_new(struct b2l_mtl_texture *base", "\ntexture_layer(const struct b2l_mtl_texture")
assert "struct b2l_mtl_texture *t = calloc(1, sizeof(*t));" in view and "t->written" not in view
assert view.index("pthread_mutex_lock(&base->dev->lock);") < view.index("written_forget(base);") < \
    view.index("pthread_mutex_unlock(&base->dev->lock);")
# replaceRegion keeps the same rows it gives Panfrost, under the same lock, for the first level only
replace = part("\ntexture_replace(struct b2l_mtl_texture *t", "\ntexture_read_locked(struct b2l_mtl_texture *t")
assert replace.index("pthread_mutex_lock(&t->dev->lock);") < replace.index("texture_subdata(") < \
    replace.index("if (t->written != NULL && level == 0 && slice == 0) {") < replace.index("b2l_written_put(t->written,") < \
    replace.index("pthread_mutex_unlock(&t->dev->lock);")
# a copy from a buffer: Metal's rule for what it takes of the buffer, a line when it is left out, the kept copy
blit = part("\nexec_buffer_texture(struct b2l_mtl_cmdbuf *cb, const struct op *op)", "\n/* M4: the textures on buffers")
assert "b2l_written_source_bytes(rows, used, row, image, (uint64_t)box.depth) : used;" in blit
assert "if (taken == 0 || (row != 0 && row < used) || op->u.buffer_texture.offset + taken > b->length + 16) {" in blit
assert "image * (uint64_t)box.depth" not in blit                # (boot 131's rule)
assert blit.index("a copy between a buffer and a texture left out") < blit.index("\t\treturn;\n\t}\n\t/* the buffer is read")
assert blit.index("texture_subdata(") < blit.index("if (t->written != NULL && level == 0 && box.z == 0) {") < \
    blit.index("b2l_written_put(t->written,")
# a copy between textures: the kept copy follows the source's, or goes
copied = part("\nwritten_copied(struct b2l_mtl_texture *to", "\nexec_buffer_texture(struct b2l_mtl_cmdbuf *cb")
assert "from->written + ((size_t)box->y * fw + (size_t)box->x) * pixel, (uint64_t)fw * pixel)" in copied
assert "(uint32_t)box->width > fw - (uint32_t)box->x || (uint32_t)box->height > fh - (uint32_t)box->y" in copied
assert copied.index("if (to->written == NULL) {\n\t\treturn;") < copied.index("written_forget(to);")
assert "written_copied(to, from, &box, op->u.copy_texture.to_x, op->u.copy_texture.to_y);" in mtl
# the look reads the texture back with rows as packed as the copy's, compares, says a line and frees what it took
look = part("\nglyph_look_written(struct b2l_mtl_texture *t", "\nglyph_first_vertex(const struct b2l_mtl_draw *draw)")
assert "texture_read_locked(t, &box, 0, now, (uint64_t)width * pixel, 0);" in look
assert look.index("calloc((size_t)width * height, pixel)") < look.index("b2l_written_compare(t->written, now, width, height, pixel, &diff);") \
    < look.index("b2l_written_line(line, sizeof(line), &diff,") < look.index("free(now);")
assert "char line[B2L_WRITTEN_LINE];" in look
# the draw's first vertex, never read from outside the index buffer; how the pipeline reads its vertex buffers
first = part("\nglyph_first_vertex(const struct b2l_mtl_draw *draw)", "\nglyph_look_layout(const struct b2l_mtl_render_pipeline")
assert "if (base == NULL || draw->index_offset > ib->length || ib->length - draw->index_offset < size) {\n\t\treturn -1;" in first
assert "return (int64_t)index + draw->base_vertex;" in first
layout = part("\nglyph_look_layout(const struct b2l_mtl_render_pipeline", "\nglyph_look_stage(const struct encoder_state *st")
assert "if (p->desc.attribute[i].format == 0) {\n\t\t\tcontinue;" in layout and '" %u:%u@%u/%u"' in layout
assert "if (at > (int)sizeof(line) - 40) {" in layout and '" %u:%u/%u/%u"' in layout
assert "const struct b2l_mtl_color_desc *c = &p->desc.color[0];" in layout and "c->write_mask, c->blend ?" in layout
assert "c->src_rgb, c->dst_rgb, c->alpha_op, c->src_alpha, c->dst_alpha);" in layout
stage = part("\nglyph_look_stage(const struct encoder_state *st", "\nglyph_look(const struct encoder_state *st")
assert "if (t->written != NULL && s == B2L_MTL_FRAGMENT) {" in stage and "glyph_look_written(t, nth, i);" in stage
assert "if (bytes != NULL && skip != 0 && skip < size) {\n\t\t\tbytes += skip;\n\t\t\tsize -= skip;" in stage
assert "st->pipeline->desc.layout[i].step_function == 1 ? st->pipeline->desc.layout[i].stride : 0;" in stage
assert "4 * (uint64_t)w + 4 <= size && at < (int)sizeof(line) - 10" in stage
glyph = part("\nglyph_look(const struct encoder_state *st", "\n/* M4: where a command buffer's time goes")
assert glyph.index("glyph_look_stage(st, B2L_MTL_FRAGMENT") < glyph.index("glyph_look_layout(p, draw, nth);") < \
    glyph.index("glyph_look_stage(st, B2L_MTL_VERTEX")
assert '"$repo/scripts/mesa/b2l-target/b2l_written.h"' in (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text()
assert "python3 tests/test_written.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(ROOT / "scripts/mesa/b2l-target"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")
