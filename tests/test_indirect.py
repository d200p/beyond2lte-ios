#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 179: how much is drawn, read from a buffer (scripts/mesa/b2l-target/b2l_mtl.c and userspace/b2l-metal.c, as they are).

Held to: each number of Metal's three argument structures arrives where the draw has it; what a kernel writes is waited for
before it is read, and only then; numbers outside their buffer draw nothing and say so; the same for the indices, which no
ordinary draw waits for; and the program's side never leaves numbers behind for a draw that did not come."""
from pathlib import Path
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
u = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")
h = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.h").read_text(encoding="utf-8")


def fn(text, name):
    at = text.index("static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", text)[1] + "\n" + name + "(")
    return text[at:text.index("\n}\n", at) + 3]


draw = h[h.index("struct b2l_mtl_draw {"):]
draw = draw[:draw.index("\n};\n") + 4]
SRC = r"""#include <assert.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
#define u_foreach_bit(b, mask) for (uint32_t left_ = (mask), b; left_ != 0 && ((b = (uint32_t)__builtin_ctz(left_)), true); left_ &= left_ - 1)
struct b2l_mtl_buffer { uint8_t *map; const uint8_t *source; uint64_t length, gpu_wrote; };
struct b2l_mtl_device { bool gpu_wrote, gpu_wrote_since; uint64_t settled; };
struct bound { struct b2l_mtl_buffer *buffer; };
""" + draw + r"""
enum op_kind { OP_INDIRECT, OP_DRAW, OP_DISPATCH };
struct op { enum op_kind kind; union { struct b2l_mtl_draw draw; struct { struct b2l_mtl_buffer *buffer; uint64_t offset; } indirect;
    struct { uint32_t groups[3], threads[3]; } dispatch; } u; };
static int waits;
static uint32_t coming[8], *into;       /* what the GPU has not written yet, and where */
static void settle(struct b2l_mtl_device *dev)
{ waits++; dev->gpu_wrote_since = false; dev->settled++; if (into != NULL) { memcpy(into, coming, sizeof(coming)); into = NULL; } }
static uint8_t *buffer_cpu(const struct b2l_mtl_buffer *b) { return b->source != NULL ? (uint8_t *)(uintptr_t)b->source : b->map; }
static void say(char *why, size_t size, const char *f, ...) { va_list a; va_start(a, f); vsnprintf(why, size, f, a); va_end(a); }
MESA
int main(void)
{
    struct b2l_mtl_device dev = { 0 };
    uint32_t words[16] = { 9, 9, 7, 3, 5, (uint32_t)-2, 11, 9 };
    struct b2l_mtl_buffer b = { .map = (uint8_t *)words, .length = sizeof(words) }, index = { .map = (uint8_t *)words, .length = 4096 };
    struct op op = { .kind = OP_INDIRECT, .u.indirect = { &b, 8 } };
    char why[200] = "";

    /* vertexCount, instanceCount, vertexStart, baseInstance */
    struct op next = { .kind = OP_DRAW, .u.draw = { .primitive = 3 } };
    exec_indirect(&dev, &op, &next, why, sizeof(why));
    assert(next.u.draw.count == 7 && next.u.draw.instances == 3 && next.u.draw.start == 5 && next.u.draw.base_instance == (uint32_t)-2);
    /* indexCount, instanceCount, indexStart, baseVertex, baseInstance; the start counts in indices, behind the program's own offset */
    for (unsigned type = 0; type < 2; type++) {
        struct op n = { .kind = OP_DRAW, .u.draw = { .index_buffer = &index, .index_type = type, .index_offset = 100 } };
        exec_indirect(&dev, &op, &n, why, sizeof(why));
        assert(n.u.draw.count == 7 && n.u.draw.instances == 3 && n.u.draw.index_offset == 100 + 5 * (type ? 4 : 2));
        assert(n.u.draw.base_vertex == -2 && n.u.draw.base_instance == 11 && n.u.draw.start == 0);
    }
    struct op grid = { .kind = OP_DISPATCH, .u.dispatch.threads = { 8, 8, 1 } };
    exec_indirect(&dev, &op, &grid, why, sizeof(why));
    assert(grid.u.dispatch.groups[0] == 7 && grid.u.dispatch.groups[1] == 3 && grid.u.dispatch.groups[2] == 5 && grid.u.dispatch.threads[0] == 8);
    assert(waits == 0 && why[0] == 0);

    /* a kernel writes them: waited for, once, and read as it left them */
    const uint32_t made[8] = { 1, 2, 40, 41, 42, 43, 44, 45 };
    memcpy(coming, made, sizeof(made));
    into = words;
    dev.gpu_wrote = dev.gpu_wrote_since = true;
    exec_indirect(&dev, &op, &grid, why, sizeof(why));
    exec_indirect(&dev, &op, &grid, why, sizeof(why));
    assert(waits == 1 && grid.u.dispatch.groups[0] == 40 && grid.u.dispatch.groups[2] == 42);

    /* the last that fits, one byte on, and far outside */
    op.u.indirect.offset = sizeof(words) - 12;
    exec_indirect(&dev, &op, &grid, why, sizeof(why));
    assert(why[0] == 0);
    op.u.indirect.offset++;
    exec_indirect(&dev, &op, &grid, why, sizeof(why));
    assert(strstr(why, "3 numbers at byte 53") != NULL && grid.u.dispatch.groups[0] == 0);
    why[0] = 0;
    op.u.indirect.offset = UINT64_MAX - 3;
    next.u.draw = (struct b2l_mtl_draw){ .index_buffer = &index };
    exec_indirect(&dev, &op, &next, why, sizeof(why));
    assert(strstr(why, "5 numbers") != NULL && next.u.draw.count == 0 && next.u.draw.instances == 0);

    /* the indices: of a buffer that no shader wrote nobody waits, though others were written; of one that a kernel wrote, once */
    uint32_t idx[8] = { 4, 9, 2, 2, 2, 2, 2, 2 };
    struct b2l_mtl_buffer ib = { .map = (uint8_t *)idx, .length = sizeof(idx) }, other = ib;
    struct bound bound[4] = { { &other }, { &ib }, { NULL }, { &other } };
    struct b2l_mtl_draw d = { .index_buffer = &ib, .index_type = 1, .count = 8 };
    unsigned lo, hi;
    waits = 0;
    dev.gpu_wrote = dev.gpu_wrote_since = true;
    gpu_wrote_these(&dev, bound, 0xd);
    assert(index_bounds(&dev, &d, 4, false, &lo, &hi) && lo == 2 && hi == 9 && waits == 0);
    gpu_wrote_these(&dev, bound, 0x6);
    memcpy(coming, (uint32_t[8]){ 30, 31, 32, 33, 34, 35, 36, 37 }, sizeof(coming));
    into = idx;
    assert(index_bounds(&dev, &d, 4, false, &lo, &hi) && lo == 30 && hi == 37 && waits == 1);
    assert(index_bounds(&dev, &d, 4, false, &lo, &hi) && waits == 1);
    /* a count from the GPU that no buffer has, and an offset that turns over */
    d.count = UINT32_MAX;
    assert(!index_bounds(&dev, &d, 4, false, &lo, &hi));
    d.count = (1u << 30) + 1;               /* (one index, in 32 bits) */
    assert(!index_bounds(&dev, &d, 4, false, &lo, &hi));
    d.count = 1;
    d.index_offset = UINT64_MAX - 3;
    assert(!index_bounds(&dev, &d, 4, false, &lo, &hi));
    d.index_offset = sizeof(idx) - 4;
    assert(index_bounds(&dev, &d, 4, false, &lo, &hi) && lo == 37);
    return 0;
}
"""
PROGRAM = r"""#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
typedef void *id;
typedef const char *SEL;
#define nil ((id)0)
typedef struct { unsigned long width, height, depth; } mtl_size;
struct b2l_mtl_cmdbuf { int none; };
struct b2l_mtl_buffer { int ours; };
static char said[64];
static void log_it(char c) { said[strlen(said)] = c; }
static uint64_t at;
static void indirect(struct b2l_mtl_cmdbuf *c, struct b2l_mtl_buffer *b, uint64_t offset) { assert(c && b->ours); at = offset; log_it('i'); }
static void dispatch(struct b2l_mtl_cmdbuf *c, const uint32_t g[3], const uint32_t t[3])
{ assert(c && g[0] + g[1] + g[2] == 0 && t[0] == 4 && t[1] == 5 && t[2] == 6); log_it('g'); }
static const struct { void (*cmdbuf_indirect)(struct b2l_mtl_cmdbuf *, struct b2l_mtl_buffer *, uint64_t);
    void (*cmdbuf_dispatch)(struct b2l_mtl_cmdbuf *, const uint32_t[3], const uint32_t[3]); } *const mtl = &(__typeof__(*mtl)){ indirect, dispatch };
static struct b2l_mtl_cmdbuf *recording(id self) { return self; }
static struct b2l_mtl_buffer *mesa_buffer(id x) { struct b2l_mtl_buffer *b = x; return b != NULL && b->ours ? b : NULL; }
static void foreign(struct b2l_mtl_cmdbuf *c, SEL s, id o) { (void)c; (void)s; (void)o; log_it('f'); }
static void draw(id self, SEL s, unsigned long type, unsigned long start, unsigned long count, unsigned long instances, unsigned long base,
    id ib, unsigned long itype, unsigned long ioffset, long bv)
{ (void)self; (void)s; assert(type == 3 && start + count + instances + base == 0 && bv == 0); assert(ib == nil || (itype == 1 && ioffset == 64)); log_it(ib ? 'x' : 'd'); }
THEIRS
int main(void)
{
    struct b2l_mtl_cmdbuf c;
    struct b2l_mtl_buffer ours = { 1 }, theirs = { 0 };
    const mtl_size t = { 4, 5, 6 };
    render_draw_indirect(&c, "", 3, &ours, 16);
    assert(at == 16);
    render_draw_indexed_indirect(&c, "", 3, 1, &ours, 64, &ours, 32);
    assert(at == 32);
    compute_dispatch_indirect(&c, "", &ours, 48, t);
    assert(at == 48 && strcmp(said, "idixig") == 0);
    memset(said, 0, sizeof(said));
    render_draw_indirect(&c, "", 3, &theirs, 16);
    render_draw_indexed_indirect(&c, "", 3, 1, &theirs, 64, &ours, 32);     /* (no numbers left for the next draw) */
    render_draw_indexed_indirect(&c, "", 3, 1, &ours, 64, nil, 32);
    compute_dispatch_indirect(&c, "", nil, 48, t);
    assert(strcmp(said, "ffff") == 0);
    render_draw_indirect(nil, "", 3, &ours, 16);
    compute_dispatch_indirect(nil, "", &ours, 48, t);
    render_draw_indexed_indirect(nil, "", 3, 1, &theirs, 64, &ours, 32);
    assert(strcmp(said, "ffff") == 0);
    return 0;
}
"""
MESA = "".join(fn(m, n) for n in ("argument_bytes", "gpu_wrote_these", "index_bounds", "exec_indirect"))
THEIRS = "".join(fn(u, n) for n in ("indirect_from", "render_draw_indirect", "render_draw_indexed_indirect", "compute_dispatch_indirect"))
BROKEN = (
    ("the wait", "MESA", "if (dev->gpu_wrote_since) {", "if (false) {"),
    ("the indices' wait", "MESA", "if (b->gpu_wrote == dev->settled + 1) {", "if (false) {"),
    ("every draw waits", "MESA", "if (b->gpu_wrote == dev->settled + 1) {", "if (dev->gpu_wrote_since) {"),
    ("the indexed structure", "MESA", "d->index_buffer != NULL ? 5 : 4", "4"),
    ("the start in bytes", "MESA", "* (d->index_type == 1 ? 4 : 2)", "* 1"),
    ("the end of the buffer", "MESA", "left >= words * sizeof(n[0])", "left > 0"),
    ("a count that turns over", "MESA", "d->count > (b->length - d->index_offset) / size", "d->index_offset + (uint32_t)(d->count * size) > b->length"),
    ("numbers left behind", "THEIRS", "if (mc != NULL && mesa_buffer(buffer) == NULL) {", "if (false) {"),
)


def run(source, mesa, theirs, flags):
    with tempfile.TemporaryDirectory() as t:
        code = Path(t) / "t.c"
        program = Path(t) / ("t.exe" if os.name == "nt" else "t")
        code.write_text(source.replace("MESA\n", mesa).replace("THEIRS\n", theirs), encoding="utf-8")
        subprocess.run([os.environ.get("CC", "clang"), "-std=c11", "-Wall", "-Wextra", "-Werror", "-g", *flags, str(code), "-o", str(program)],
                       check=True)
        return subprocess.run([str(program)], capture_output=True, text=True)


san = ["-fsanitize=address,undefined"]
for source in (SRC, PROGRAM):
    r = run(source, MESA, THEIRS, san)
    assert r.returncode == 0, r.stdout + r.stderr
for what, where, good, bad in BROKEN:
    text = MESA if where == "MESA" else THEIRS
    assert text.count(good) == 1, what
    text = text.replace(good, bad)
    r = run(SRC if where == "MESA" else PROGRAM, text if where == "MESA" else MESA, text if where == "THEIRS" else THEIRS,
            san + ["-Wno-unused-parameter", "-Wno-unused-variable"])
    assert r.returncode != 0, "not noticed: " + what
print("PASS: how much is drawn, from a buffer; %d broken variants noticed" % len(BROKEN))
