#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 178: -setVisibilityResultMode:offset:, whether what is drawn is seen (scripts/mesa/b2l-target/b2l_mtl.c, seen_set).

It was passed over, and the buffer kept what it had. The functions run here as they are, with a Gallium of the test's own that knows which
question each draw belongs to; the places that call them are checked as text, Mesa cannot be built here. Broken variants must be seen.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")
h = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.h").read_text(encoding="utf-8")
u = (ROOT / "userspace/b2l-metal.c").read_text(encoding="utf-8")


def cut(text, start, end="\n}\n"):
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


def fn(text, name):
    return cut(text, "static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", text)[1] + "\n" + name + "(")


run = fn(m, "cmdbuf_submit")
passed = run.index("case OP_PASS_END:")
assert passed < run.index("seen_end(dev);") < run.index("exec_pass_end(dev, pass)")     # closed before the pass is
assert run.index("case OP_SET_VISIBILITY:") < run.index("if (pass != NULL) {\n\t\t\t\tseen_set(dev, op->u.visibility.buffer")
assert run.rindex("seen_end(dev);") < run.index("turned_write(cb, st") < run.index("work_leave(dev,") < run.rindex("settle(dev);")
# what shaders wrote first, whole ranges, then the answers; and before the command buffer lets go of the buffers
assert run.rindex("settle(dev);") < run.index("buffers_give_back(dev);") < run.index("seen_give(dev);") < run.index("pthread_mutex_unlock")
leave = fn(m, "work_leave")
assert "dev->gpu_wrote_since || dev->num_asks != 0 ? KEPT_BUFFER" in leave
assert "case OP_SET_VISIBILITY:\n\t\tobj_unref(op->u.visibility.buffer);" in fn(m, "op_unref")
assert "op->u.visibility.buffer = obj_ref(buffer);" in fn(m, "cmdbuf_set_visibility")
assert "\t.cmdbuf_set_visibility = cmdbuf_set_visibility,\n" in m
version = int(re.search(r"#define B2L_MTL_API_VERSION (\d+)", h)[1])
assert version >= 17 and "17: cmdbuf_set_visibility" in h
assert h.index("(*function_signature)(") < h.index("(*cmdbuf_set_visibility)(")          # to the end of the table

# the encoder: the pass's buffer, held as long as the encoder, and every mode passed on, 0 too
assert 'id seen = msg(pass, "visibilityResultBuffer");' in fn(u, "cmdbuf_render_encoder")
assert "e->visibility = objc_retain(seen);" in fn(u, "cmdbuf_render_encoder")
assert "objc_release(s->visibility);" in fn(u, "encoder_free")
ask = fn(u, "render_visibility")
assert "mtl->cmdbuf_set_visibility(mc, mode <= 2 ? mb : NULL, (uint32_t)mode, offset);" in ask and "if (mc != NULL && can) {" in ask
assert 'boot_arg_word("b2l_visibility=", off, sizeof(off)) && off[0] == \'0\'' in fn(u, "visibility_wanted")

head = r"""#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define CORES 20
enum { PIPE_QUERY_OCCLUSION_COUNTER, PIPE_QUERY_OCCLUSION_PREDICATE };
union pipe_query_result { bool b; uint64_t u64; };
struct pipe_query { unsigned type; uint64_t core[CORES]; bool open, done, given; };
struct pipe_context {
	struct pipe_query *(*create_query)(struct pipe_context *, unsigned type, unsigned index);
	void (*destroy_query)(struct pipe_context *, struct pipe_query *);
	bool (*begin_query)(struct pipe_context *, struct pipe_query *);
	bool (*end_query)(struct pipe_context *, struct pipe_query *);
	bool (*get_query_result)(struct pipe_context *, struct pipe_query *, bool wait, union pipe_query_result *);
};
struct b2l_mtl_buffer { uint8_t *map; const uint8_t *source; uint64_t length; };
struct b2l_mtl_device {
	struct pipe_context *pipe;
	struct seen_ask *asks;
	unsigned num_asks, room_asks;
	struct pipe_query *asking, *free_asks[2][64];
	unsigned num_free_asks[2], seen_said;
};
#define getpid() 1              /* a Mac has both already */
#define getprogname() "test"
static unsigned said;
static void b2l_drm_note(const char *f, ...) { (void)f; said++; }
"""
body = (fn(m, "buffer_cpu") + "\n" + cut(m, "struct seen_ask {", "\n};\n") + "\n" + fn(m, "seen_end") + "\n" + fn(m, "seen_set") + "\n" +
        fn(m, "seen_give"))
tail = r"""
static struct pipe_query *open_now;
static unsigned made, gone;
static bool none_left;
static struct pipe_query *create(struct pipe_context *p, unsigned type, unsigned index)
{
	(void)p; (void)index;
	if (none_left) return NULL;
	struct pipe_query *q = calloc(1, sizeof(*q));
	q->type = type;
	memset(q->core, 0x77, sizeof(q->core));         /* what is there before begin */
	made++;
	return q;
}
static void destroy(struct pipe_context *p, struct pipe_query *q) { (void)p; assert(!q->open); gone++; free(q); }
static bool begin(struct pipe_context *p, struct pipe_query *q)
{
	(void)p;
	assert(open_now == NULL && !q->open);           /* one at a time, or Panfrost loses the first */
	memset(q->core, 0, sizeof(q->core));
	q->open = true;
	q->done = false;
	open_now = q;
	return true;
}
static bool end(struct pipe_context *p, struct pipe_query *q) { (void)p; assert(open_now == q); q->open = false; q->done = true; open_now = NULL; return true; }
static bool result(struct pipe_context *p, struct pipe_query *q, bool wait, union pipe_query_result *r)
{
	(void)p;
	assert(wait && q->done);
	uint64_t all = 0;
	for (unsigned i = 0; i < CORES; i++) all += q->core[i];
	if (q->type == PIPE_QUERY_OCCLUSION_PREDICATE) r->b = q->core[0] != 0;
	else r->u64 = all;
	return true;
}
static struct pipe_context pipe_of = { create, destroy, begin, end, result };
/* `n` samples of a draw are seen */
static void drawn(uint64_t n)
{
	if (open_now == NULL) return;
	if (open_now->type == PIPE_QUERY_OCCLUSION_PREDICATE) open_now->core[0] |= n != 0;
	else for (uint64_t i = 0; i < n; i++) open_now->core[i % CORES]++;
}
static uint64_t at(const uint8_t *b, unsigned offset) { uint64_t v; memcpy(&v, b + offset, 8); return v; }

int main(void)
{
	struct b2l_mtl_device dev = { .pipe = &pipe_of };
	uint8_t own[256], mine[256], copy[256];
	memset(own, 0x99, sizeof(own));
	memset(mine, 0x99, sizeof(mine));
	memset(copy, 0x99, sizeof(copy));
	struct b2l_mtl_buffer a = { .map = own, .length = 256 };                        /* the GPU's own memory */
	struct b2l_mtl_buffer b = { .map = copy, .source = mine, .length = 256 };       /* the caller's, with the GPU's copy */
	struct b2l_mtl_buffer c = { .source = mine, .length = 256 };                    /* and no copy made yet */

	/* nothing asked: nothing happens */
	drawn(5);
	seen_end(&dev);
	seen_give(&dev);
	assert(made == 0 && said == 0 && at(own, 0) == 0x9999999999999999ull);

	/* labels: any seen, none, how many; then a draw that is nobody's */
	seen_set(&dev, &a, 1, 0, 1);
	drawn(0); drawn(300);
	seen_set(&dev, &a, 1, 8, 1);
	drawn(0);
	seen_set(&dev, &a, 2, 16, 1);
	drawn(1000); drawn(23);
	seen_set(&dev, &a, 0, 16, 1);
	drawn(50);
	assert(open_now == NULL && dev.num_asks == 3);
	/* one that is asked and draws nothing: 0, not what was there */
	seen_set(&dev, &a, 2, 24, 1);
	seen_end(&dev);
	/* the numbers come at the end only */
	assert(at(own, 0) == 0x9999999999999999ull);
	seen_give(&dev);
	assert(at(own, 0) == 1 && at(own, 8) == 0 && at(own, 16) == 1023 && at(own, 24) == 0 && at(own, 32) == 0x9999999999999999ull);
	assert(dev.num_asks == 0 && made == 4 && gone == 0 && dev.num_free_asks[0] == 2 && dev.num_free_asks[1] == 2 && said == 1);

	/* the next command buffer asks with the same objects, and does not see the old numbers */
	seen_set(&dev, &a, 2, 16, 1);
	drawn(7);
	seen_set(&dev, &a, 1, 0, 1);
	drawn(0);
	seen_end(&dev);
	seen_give(&dev);
	assert(made == 4 && at(own, 16) == 7 && at(own, 0) == 0 && at(own, 8) == 0 && said == 1);

	/* the same place twice in a pass is one count, in the next pass a new one, in another buffer another */
	seen_set(&dev, &a, 2, 40, 1);
	drawn(10);
	seen_set(&dev, &a, 2, 48, 1);
	drawn(1);
	seen_set(&dev, &a, 2, 40, 1);
	drawn(5);
	seen_set(&dev, &b, 2, 40, 1);
	drawn(3);
	seen_end(&dev);
	seen_give(&dev);
	assert(at(own, 40) == 15 && at(own, 48) == 1 && at(mine, 40) == 3 && at(copy, 40) == 3);
	seen_set(&dev, &a, 2, 40, 1);
	drawn(10);
	seen_end(&dev);
	seen_set(&dev, &a, 2, 40, 2);
	drawn(4);
	seen_end(&dev);
	seen_give(&dev);
	assert(at(own, 40) == 4);

	/* the caller's memory with no copy of the GPU's */
	seen_set(&dev, &c, 1, 248, 1);
	drawn(9);
	seen_end(&dev);
	seen_give(&dev);
	assert(at(mine, 248) == 1);

	/* outside the buffer, not a multiple of 8, no buffer: not asked, and what was open is closed */
	const unsigned was = made;
	seen_set(&dev, &a, 1, 56, 1);
	seen_set(&dev, &a, 1, 256, 1);
	assert(open_now == NULL && dev.num_asks == 1);
	seen_set(&dev, &a, 1, 252, 1);
	seen_set(&dev, &a, 1, ~7ull, 1);
	seen_set(&dev, &a, 1, 12, 1);
	seen_set(&dev, NULL, 1, 0, 1);
	struct b2l_mtl_buffer tiny = { .map = own, .length = 4 };
	seen_set(&dev, &tiny, 1, 0, 1);
	assert(open_now == NULL && dev.num_asks == 1 && made == was);
	seen_give(&dev);

	/* a map full of labels: more than are kept, more than the first room */
	uint8_t *many = malloc(8 * 500);
	memset(many, 0x99, 8 * 500);
	struct b2l_mtl_buffer d = { .map = many, .length = 8 * 500 };
	for (unsigned round = 0; round < 3; round++) {
		for (unsigned i = 0; i < 500; i++) {
			seen_set(&dev, &d, 2, 8 * i, 1);
			drawn((i * 7 + round) % 11);
		}
		seen_end(&dev);
		seen_give(&dev);
		for (unsigned i = 0; i < 500; i++) assert(at(many, 8 * i) == (i * 7 + round) % 11);
	}
	assert(dev.num_free_asks[1] == 64 && made - gone == dev.num_free_asks[0] + dev.num_free_asks[1]);

	/* Panfrost has no memory for a question: nothing is open, nothing given */
	none_left = true;
	for (unsigned i = 0; i < 64; i++) seen_set(&dev, &a, 2, 0, 1);
	const unsigned have = dev.num_asks;
	seen_set(&dev, &a, 2, 0, 1);
	assert(have == 64 && dev.num_asks == 64 && open_now == NULL);
	seen_give(&dev);
	for (unsigned k = 0; k < 2; k++) while (dev.num_free_asks[k] != 0) free(dev.free_asks[k][--dev.num_free_asks[k]]);
	free(dev.asks);
	free(many);
	puts("visibility: ok");
	return 0;
}
"""


def works(text):
    with tempfile.TemporaryDirectory() as d:
        c = Path(d) / "t.c"
        c.write_text(head + text + tail, encoding="utf-8", newline="\n")
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-fsanitize=address,undefined", str(c), "-o", str(Path(d) / "t")],
                       check=True)
        return subprocess.run([str(Path(d) / "t")], capture_output=True, text=True).returncode == 0


assert works(body)
broken = [
    ("\tseen_end(dev);\n\tif (mode == 0", "\tif (mode == 0"),                              # the one before stays open
    ("offset > buffer->length - 8", "offset > buffer->length"),
    ("(offset & 7) != 0 || ", ""),
    ("buffer->length < 8 || ", ""),
    ("const bool counts = mode == 2;", "const bool counts = mode == 1;"),
    ("had += seen;", "had = seen;"),                                                        # the last of two only
    ("if (again) {", "if (true) {"),                                                        # what was there before counts
    (" && dev->asks[k].pass == a->pass", ""),
    ("dev->asks[k].buffer == b && ", ""),
    ("a->counts ? r.u64 : r.b", "r.u64 != 0"),
    ("b->source != NULL ? buffer_cpu(b) : NULL, b->map", "b->map"),                         # the caller does not see it
    ("\tdev->num_asks = 0;\n", ""),
]
for old, new in broken:
    assert body.count(old) == 1, old
    assert not works(body.replace(old, new)), "not seen: " + old
print(f"visibility: {len(broken)} broken variants seen")
