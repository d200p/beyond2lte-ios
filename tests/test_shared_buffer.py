#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: a NoCopy buffer that the GPU writes, when its memory is the caller's again, and who frees what goes.

The contents of a buffer made with newBufferWithBytesNoCopy are the caller's memory; the GPU works on a copy
(scripts/mesa/b2l-target/b2l_mtl.c, buffer_refresh). What it wrote there stayed there: the caller read the old bytes,
and the next command buffer took them back over the GPU's. The functions run here as they are, with memory for the
GPU's copies; the places that call them are checked as text, Mesa cannot be built here.

A texture or a buffer let go of while a command buffer runs (dev->lock held until the GPU is done) used to stop the
thread that let go of it. Now it does not wait, and whoever has the lock frees it: each once, with the lock, from many
threads.
"""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
m = (ROOT / "scripts/mesa/b2l-target/b2l_mtl.c").read_text(encoding="utf-8")


def cut(start, end="\n}\n"):
    at = m.index(start)
    return m[at:m.index(end, at) + len(end)]


def fn(name):
    return cut("static " + re.search(r"static ([^\n]*)\n" + name + r"\([^;{]*\)\n\{", m)[1] + "\n" + name + "(")


run = fn("cmdbuf_submit")
refresh = run.index("buffer_refresh(sop->u.copy_buffer.to)")
copy = run.index("buffer_wrote(op->u.copy_buffer.to, op->u.copy_buffer.to_offset,")
fill = run.index("buffer_wrote(op->u.fill.buffer, op->u.fill.offset, op->u.fill.offset + op->u.fill.length)")
back = run.index("buffers_give_back(dev)")
assert refresh < run.index("dev->gpu_wrote = false;") < copy < fill < run.rindex("settle(dev)") < back
assert run.index("buffer_refresh(sop->u.fill.buffer)") < copy and run.index("linear_sync(linear[i], true)") > back
bind = fn("bind_stage_as_is")
assert "if ((b->ssbo_written & (1u << i)) != 0) {\n\t\t\t\t\tbuffer_wrote(bb->buffer, bb->offset, bb->buffer->length);" in bind
cpu = fn("exec_buffer_texture")                 # the CPU reads or writes the buffer in the middle of a command buffer
assert cpu.index("settle(cb->dev)") < cpu.index("buffers_give_back(cb->dev)") < cpu.index("uint8_t *bytes = buffer_cpu(b)")
assert ".buffer_on_release = buffer_on_release," in m
assert run.rindex("pthread_mutex_unlock(&dev->lock);\n\tgone_take(dev);") > back
for name in ("trim_main", "buffer_new", "texture_new_bind"):
    assert "gone_take(dev);" in fn(name)
for name in ("texture_destroy", "buffer_destroy"):
    assert "pthread_mutex_lock" not in fn(name) and "gone_put(" in fn(name)

src = r"""#include <assert.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define MIN2(a, b) ((a) < (b) ? (a) : (b))
#define MAX2(a, b) ((a) > (b) ? (a) : (b))
struct pipe_resource { int refs; };
struct b2l_mtl_buffer;
""" + cut("struct obj {", "\n};\n") + r"""
struct b2l_mtl_device { int lock; bool pending; void *pipe; uint64_t serial; struct b2l_mtl_buffer *wrote; struct obj *gone; };
struct b2l_mtl_buffer { struct obj base; struct b2l_mtl_device *dev; struct pipe_resource *res; uint8_t *map; void *transfer; uint64_t length;
	const uint8_t *source; bool lazy, on_surface; uint32_t handle; uint64_t in_step, wrote_from, wrote_to; struct b2l_mtl_buffer *wrote_next;
	void (*over)(void *context); void *over_context; };
static int handles, alive_lazy_buffers, alive_lazy_bytes, alive_buffers, alive_buffer_bytes;
static void device_worked(struct b2l_mtl_device *dev) { (void)dev; }
static void b2l_handle_free(int *h, uint32_t x) { (void)h; (void)x; }
static void census_buffer(struct b2l_mtl_buffer *b, bool add) { (void)b; (void)add; }
static void alive_add(int *n, int *bytes, int a, int64_t b) { *n += a; *bytes += (int)b; }
static int try_lock(int *l) { int none = 0; return !__atomic_compare_exchange_n(l, &none, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED); }
static void unlock(int *l) { const int was = __atomic_exchange_n(l, 0, __ATOMIC_RELEASE); assert(was == 1); (void)was; }
#define pthread_mutex_trylock try_lock
#define pthread_mutex_unlock unlock
static void pipe_buffer_unmap(void *pipe, void *t) { (void)pipe; (void)t; }
static void pipe_resource_reference(struct pipe_resource **a, struct pipe_resource *b) { assert(b == NULL); *a = NULL; }
static uint64_t align64(uint64_t a, uint64_t b) { return (a + b - 1) & ~(b - 1); }
#define b2l_drm_note(...) ((void)0)
#define b2l_drm_detail b2l_drm_note
static struct pipe_resource gpu;
static uint8_t copies[4][16384];
static unsigned made;
static void settle(struct b2l_mtl_device *dev) { (void)dev; assert(0); }   /* none of these is over a surface */
static bool buffer_gpu_locked(struct b2l_mtl_buffer *b, char *why, size_t n)
{ (void)why; (void)n; b->res = &gpu; b->map = copies[made++ % 4]; b->transfer = &gpu; return true; }
""" + fn("buffer_cpu") + fn("buffer_wrote") + fn("buffers_give_back") + fn("gone_take") + \
    fn("gone_put") + fn("buffer_gone_locked") + fn("buffer_gone_last") + fn("buffer_destroy") + fn("buffer_on_release") + \
    "static unsigned lazy_made, lazy_refused, shared_refreshes, shared_unchanged;\n" + fn("buffer_ready") + fn("buffer_refresh") + \
    fn("argument_buffer_ready") + r"""
static struct b2l_mtl_device dev;
static struct b2l_mtl_buffer *shared(const uint8_t *memory, uint64_t length)
{
	struct b2l_mtl_buffer *b = calloc(1, sizeof(*b));
	b->dev = &dev;
	b->source = memory;
	b->length = length;
	b->lazy = true;
	return b;
}
static unsigned over;
static void done(void *context) { assert(dev.lock == 0); ((uint8_t *)context)[0] = 0xEE; over++; }
/* objects let go of by four threads while another holds the lock on and off, as command buffers do */
enum { EACH = 20000, THREADS = 4 };
struct thing { struct obj base; unsigned locked, last; };
static struct thing *things;
static void thing_locked(void *o) { assert(dev.lock == 1); ((struct thing *)o)->locked++; }
static void thing_last(void *o) { assert(((struct thing *)o)->locked == 1); ((struct thing *)o)->last++; }
static void *let_go(void *from)
{
	for (struct thing *t = from; t < (struct thing *)from + EACH; t++) gone_put(&dev, &t->base, thing_locked, thing_last);
	return NULL;
}
int main(void)
{
	static uint8_t mine[12000], other[64];
	for (unsigned i = 0; i < sizeof(mine); i++) mine[i] = (uint8_t)i;
	struct b2l_mtl_buffer *b = shared(mine, sizeof(mine)), *c = shared(other, sizeof(other));
	dev.serial = 1;
	buffer_refresh(b);
	buffer_refresh(c);
	assert(b->map != NULL && memcmp(b->map, mine, sizeof(mine)) == 0);
	/* the GPU fills 100..200, a shader writes three bytes further on: the caller has them */
	memset(b->map + 100, 0xAA, 100);
	buffer_wrote(b, 100, 200);
	memset(b->map + 9000, 0xBB, 3);
	buffer_wrote(b, 8192, 1 << 20);
	memset(c->map, 0xCC, 8);
	buffer_wrote(c, 0, 8);
	assert(mine[100] == 100 && b->wrote_from == 100 && b->wrote_to == sizeof(mine) && dev.wrote == c);
	mine[5] = 0x55;                 /* the caller, meanwhile, before what was written */
	buffers_give_back(&dev);
	assert(mine[99] == 99 && mine[100] == 0xAA && mine[199] == 0xAA && mine[200] == 200 && mine[9000] == 0xBB && mine[9003] == (uint8_t)9003);
	assert(mine[5] == 0x55 && other[7] == 0xCC && other[8] == 0 && dev.wrote == NULL && b->wrote_to == 0);
	/* and the next command buffer does not take them away again */
	buffer_refresh(b);
	assert(b->map[100] == 0xAA && b->map[5] == 0x55 && b->map[9002] == 0xBB);
	/* a buffer only an argument buffer names: read again unless the GPU has written IT in this command buffer */
	dev.serial = 2;
	mine[0] = 0x11;
	other[0] = 0x22;
	c->map[1] = 0x33;
	buffer_wrote(c, 1, 2);
	assert(argument_buffer_ready(&dev, b) && b->map[0] == 0x11);
	assert(argument_buffer_ready(&dev, c) && c->map[1] == 0x33);
	/* nothing to give back: a buffer of the GPU's own, an empty range */
	struct b2l_mtl_buffer own = { .dev = &dev, .map = copies[3], .length = 64 };
	buffer_wrote(&own, 0, 64);
	buffer_wrote(b, 7, 7);
	assert(dev.wrote == c && c->wrote_next == NULL && b->wrote_to == 0);
	/* one that goes while it is on the list, from the middle and the front; the caller's memory after that, no lock held */
	buffer_wrote(b, 0, 4);
	buffer_on_release(c, done, other);
	buffer_destroy(c);
	assert(dev.wrote == b && b->wrote_next == NULL && over == 1 && other[0] == 0xEE);
	buffer_destroy(b);              /* nobody asked: nobody told */
	assert(dev.wrote == NULL && over == 1);
	/* a command buffer has the lock: the thread does not wait, the caller's memory stays as it is until the lock is
	 * free, and then goes at once */
	b = shared(other, sizeof(other));
	buffer_on_release(b, done, other);
	other[0] = 0;
	assert(pthread_mutex_trylock(&dev.lock) == 0);
	buffer_destroy(b);
	assert(over == 1 && other[0] == 0 && dev.gone == &b->base);
	pthread_mutex_unlock(&dev.lock);
	gone_take(&dev);
	assert(over == 2 && dev.gone == NULL);
	things = calloc(EACH * THREADS, sizeof(*things));
	pthread_t t[THREADS];
	for (unsigned i = 0; i < THREADS; i++) assert(pthread_create(&t[i], NULL, let_go, things + i * EACH) == 0);
	for (unsigned i = 0; i < 20000; i++) {
		if (pthread_mutex_trylock(&dev.lock) == 0) {
			pthread_mutex_unlock(&dev.lock);
			gone_take(&dev);
		}
	}
	for (unsigned i = 0; i < THREADS; i++) pthread_join(t[i], NULL);
	gone_take(&dev);
	for (unsigned i = 0; i < EACH * THREADS; i++) assert(things[i].locked == 1 && things[i].last == 1);
	free(things);
	puts("shared buffer: ok");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    c = Path(d) / "t.c"
    c.write_text(src, encoding="utf-8", newline="\n")
    subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", str(c), "-o",
                    str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)
