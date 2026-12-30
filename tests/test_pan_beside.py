#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 170, scripts/mesa/b2l-drm/patch_pan_beside.py: what a pass says of its two chains, from Mesa's edit through b2l_drm.c to
the rule in the kernel (b2l_mali_chain_pair, b2l_mali_chain.h).

The places of pan_jm.c and pan_job.h the edit is made to, in a file of their own with the rest of Mesa made up; the edit; and then
passes one after the other: which geometry may go beside the pixels before it, and that no two passes that are on the GPU
together have the same part of the heap."""
from pathlib import Path
import importlib.util, re, subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
spec = importlib.util.spec_from_file_location("patch_pan_beside", ROOT / "scripts/mesa/b2l-drm/patch_pan_beside.py")
edit = importlib.util.module_from_spec(spec)
spec.loader.exec_module(edit)
drm = (ROOT / "scripts/mesa/b2l-drm/b2l_drm.c").read_text(encoding="utf-8")
build = (ROOT / "scripts/mesa/build-panfrost-ios.sh").read_text(encoding="utf-8")


def function(name):
    at = re.search(r"^[\w \*]+\n" + name + r"\([^;{]*\)\n\{", drm, re.M)
    return drm[at.start():drm.index("\n}\n", at.start()) + 3]


JOB_H = """
struct pan_job_jc { uint64_t first_job; unsigned first_tiler; };
struct panfrost_batch {
   struct panfrost_context *ctx;
   struct { struct { struct pan_job_jc vtc_jc; uint64_t frag; } jobs; } jm;
   uint64_t tiler_desc;
   unsigned minx, miny;
   unsigned maxx, maxy;
   /* The batch contains a time query. */
   bool has_time_query;
};
"""
JM_H = """
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define GENX(x) x
#define PANFROST_JD_REQ_FS 1
enum { PIPE_SHADER_VERTEX, PIPE_SHADER_FRAGMENT, PIPE_SHADER_TYPES };
struct panfrost_bo { struct { uint64_t gpu; } ptr; uint64_t size; };
static uint64_t panfrost_bo_size(struct panfrost_bo *bo) { return bo->size; }
struct panfrost_device { struct panfrost_bo *tiler_heap; };
struct pan_shader_info { struct { bool secondary_enable, idvs; } vs; bool writes_global; unsigned texture_count; };
struct panfrost_compiled_shader { struct pan_shader_info info; };
struct panfrost_context { struct panfrost_compiled_shader *prog[PIPE_SHADER_TYPES]; uint32_t image_mask[PIPE_SHADER_TYPES]; };
struct pipe_grid_info { int x; };
struct pipe_draw_info { int x; };
struct heap { uint64_t size, base, bottom, top; };
#define pan_cast_and_pack(at, kind, cfg) for (struct heap cfg = {0}, *once = &cfg; once; put(cfg), once = NULL)
static struct heap last;
static void put(struct heap h) { last = h; }
static struct panfrost_bo heap_bo = { { 0x40000000 }, 128u << 20 };
static struct panfrost_device device = { &heap_bo };
struct panfrost_batch;
static int jm_submit_jc(struct panfrost_batch *batch, uint64_t first, uint32_t reqs, uint32_t out_sync);
"""
JM_C = """#include "pan_jm.h"
#include "pan_job.h"

int
GENX(jm_submit_batch)(struct panfrost_batch *batch)
{
   bool has_draws = batch->jm.jobs.vtc_jc.first_job, has_frag = batch->jm.jobs.frag;
   uint32_t out_sync = 0;
   int ret = 0;
   unsigned reqs = 0;
   if (has_draws) {
      ret = jm_submit_jc(batch, batch->jm.jobs.vtc_jc.first_job, reqs,
                         has_frag ? 0 : out_sync);
   }
   if (has_frag && !ret) {
      ret = jm_submit_jc(batch, batch->jm.jobs.frag, reqs | PANFROST_JD_REQ_FS,
                         out_sync);
   }
   return ret;
}

void
GENX(jm_launch_grid)(struct panfrost_batch *batch,
                     const struct pipe_grid_info *info)
{
   (void)info;
   batch->jm.jobs.vtc_jc.first_job = 1;
}

static uint64_t
jm_emit_tiler_desc(struct panfrost_batch *batch)
{
   struct panfrost_device *dev = &device;
   if (batch->tiler_desc)
      return batch->tiler_desc;
   pan_cast_and_pack(t.cpu, TILER_HEAP, heap) {
      heap.size = panfrost_bo_size(dev->tiler_heap);
      heap.base = dev->tiler_heap->ptr.gpu;
      heap.bottom = dev->tiler_heap->ptr.gpu;
      heap.top = dev->tiler_heap->ptr.gpu + panfrost_bo_size(dev->tiler_heap);
   }
   return batch->tiler_desc = 1;
}

void
GENX(jm_launch_xfb)(struct panfrost_batch *batch,
                    const struct pipe_draw_info *info, unsigned count)
{
   (void)info; (void)count;
   batch->jm.jobs.vtc_jc.first_job = 1;
}

void
GENX(jm_launch_draw)(struct panfrost_batch *batch)
{
   struct panfrost_context *ctx = batch->ctx;
   struct panfrost_compiled_shader *vs = ctx->prog[PIPE_SHADER_VERTEX];
   bool secondary_shader = vs->info.vs.secondary_enable;
   bool idvs = vs->info.vs.idvs;

   (void)secondary_shader; (void)idvs;
   jm_emit_tiler_desc(batch);
   batch->jm.jobs.vtc_jc.first_job = batch->jm.jobs.vtc_jc.first_tiler = 1;
}
"""
MAIN = r'''
#include "b2l_mali_chain.h"
static struct { bool beside; } drm;
struct args { uint32_t requirements; };
DRM

static struct b2l_mali_chain_job chains[64];
static struct heap heaps[64];                   /* of the pass a chain belongs to; size 0: it has no geometry */
static unsigned count, pairs;
static int
jm_submit_jc(struct panfrost_batch *batch, uint64_t first, uint32_t reqs, uint32_t out_sync)
{
	const struct args made = { reqs }, *args = &made;
	uint64_t in[2] = { first, args->requirements & PANFROST_JD_REQ_FS ? B2L_MALI_REQ_FS : 0 };
	(void)out_sync;
	LINE
	assert(!(in[1] & ~(uint64_t)B2L_MALI_REQ_KNOWN));
	struct b2l_mali_chain_job *j = &chains[count];
	memset(j, 0, sizeof(*j));
	j->slot = in[1] & B2L_MALI_REQ_FS ? B2L_MALI_SLOT_FRAGMENT : B2L_MALI_SLOT_TILER;
	j->marks = (uint32_t)in[1] & B2L_MALI_REQ_MARKS;
	j->pid = 1;
	heaps[count] = batch->tiler_desc ? last : (struct heap){ 0 };
	if (count > 0 && b2l_mali_chain_pair(j - 1, j)) {
		const struct heap a = heaps[count - 1], b = heaps[count];
		pairs++;
		assert(b.size != 0 && (a.size == 0 || a.top <= b.base || b.top <= a.base));
	}
	count++;
	return 0;
}
static struct panfrost_compiled_shader vertex, fragment;
static struct panfrost_context context = { { &vertex, &fragment }, { 0, 0 } };
enum { PLAIN, CLEARS, VERTEX_READS, VERTEX_IMAGE, PIXELS_WRITE, COMPUTES, FEEDS_BACK };
static void
pass(int kind)
{
	struct panfrost_batch batch = { .ctx = &context, .jm.jobs.frag = 2, .minx = 60, .miny = 100, .maxx = 124, .maxy = 163 };
	if (kind == COMPUTES) { batch.minx = batch.miny = ~0u; batch.maxx = batch.maxy = 0; }
	memset(&vertex, 0, sizeof(vertex)); memset(&fragment, 0, sizeof(fragment));
	context.image_mask[PIPE_SHADER_VERTEX] = kind == VERTEX_IMAGE;
	vertex.info.texture_count = kind == VERTEX_READS;
	fragment.info.writes_global = kind == PIXELS_WRITE;
	if (kind == COMPUTES) { jm_launch_grid(&batch, NULL); }
	if (kind == FEEDS_BACK) { jm_launch_xfb(&batch, NULL, 1); }
	if (kind != CLEARS) { jm_launch_draw(&batch); }
	/* one more draw with nothing to say takes nothing back */
	vertex.info.texture_count = 0; fragment.info.writes_global = false; context.image_mask[PIPE_SHADER_VERTEX] = 0;
	if (kind != CLEARS) { jm_launch_draw(&batch); }
	assert(jm_submit_batch(&batch) == 0);
}
static unsigned
passes(const int *kinds, unsigned n)
{
	count = pairs = 0;
	for (unsigned i = 0; i < n; i++) { pass(kinds[i]); }
	return pairs;
}
int
main(void)
{
	const int plain[] = { PLAIN, PLAIN, PLAIN, PLAIN, PLAIN, PLAIN, PLAIN, PLAIN, PLAIN };
	/* not this process, or a kernel that does not know: the whole heap for every pass, and no marks */
	assert(passes(plain, 9) == 0 && last.base == 0x40000000 && last.size == 128u << 20 && last.top == last.base + last.size);
	for (unsigned i = 0; i < count; i++) { assert(chains[i].marks == 0); }
	drm.beside = true;
	assert(passes(plain, 9) == 8);
	for (unsigned i = 0; i < count; i++) { assert((chains[i].marks & B2L_MALI_REQ_SIZES) == B2L_MALI_REQ_SIZE(11)); }        /* 64 x 63: 4032 pixels */
	assert(last.size == 8u << 20 && last.bottom == last.base && last.top == last.base + last.size);
	assert(last.top <= 0x40000000 + (uint64_t)B2L_MALI_BO_HEAP_RESIDENT);  /* where there is memory */
	for (int kind = CLEARS; kind <= FEEDS_BACK; kind++) {
		const int three[] = { PLAIN, kind, PLAIN };
		/* a pass with no geometry stops nobody; one whose geometry reads waits itself; one whose pixels write has the next one wait */
		assert(passes(three, 3) == 1);
		if (kind == COMPUTES) { assert((chains[2].marks & B2L_MALI_REQ_SIZES) == 0); }          /* nothing drawn yet: nothing said */
		const int its = kind == PIXELS_WRITE ? 1 : 0;
		if (kind != CLEARS) { assert(b2l_mali_chain_pair(&chains[1], &chains[2]) == its && b2l_mali_chain_pair(&chains[3], &chains[4]) == !its); }
	}
	printf("what a pass says of its chains: ok\n");
	return 0;
}
'''
job_h, jm_c = edit.patch("pan_job.h", JOB_H, edit.JOB), edit.patch("pan_jm.c", JM_C, edit.JM)
assert edit.patch("pan_jm.c", jm_c, edit.JM) is None                       # once
line = re.search(r"if \(drm\.beside\) \{\n\t\tin\[1\] \|= [^\n]*\n\t\}", drm).group(0)
main = MAIN.replace("DRM", function("b2l_drm_beside") + function("b2l_drm_heap_part")).replace("LINE", line)
# only the window server, only with a kernel that knows; made part of the build, and not of the shaders' cache
assert 'drm.beside = drm.async && (probe_out[2] & B2L_MALI_BESIDE) && strcmp(getprogname(), "backboardd") == 0;' in drm
assert build.index("patch_pan_jm_barrier.py\"") < build.index("patch_pan_beside.py\" \\\n  \"$src/src/gallium/drivers/panfrost/pan_jm.c\"")
assert "! -name patch_pan_beside.py | LC_ALL=C sort" in build


def run(job_h, jm_c, main):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "pan_jm.h").write_text(JM_H, encoding="utf-8")
        (d / "pan_job.h").write_text(job_h, encoding="utf-8")
        (d / "t.c").write_text(jm_c + main, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(d), "-I", str(ARM),
                        str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], stderr=subprocess.DEVNULL).returncode


assert run(job_h, jm_c, main) == 0
broken = 0
for old, new in (("vs->info.texture_count ||", "false ||"), ("ctx->image_mask[PIPE_SHADER_VERTEX]", "0"), ("batch->b2l_writes ? 8 : 0", "0"),
                 ("   batch->b2l_reads = true;\n", ""), ("batch->b2l_reads |=", "batch->b2l_reads ="), ("? 0 : 7;", "? 0 : 0;"),
                 ("return marks << 8;", "return marks << 7;"), ("63 - __builtin_clzll", "62 - __builtin_clzll")):
    assert old in jm_c, old
    assert run(job_h, jm_c.replace(old, new), main) != 0, old
    broken += 1
for old, new in (("% B2L_MALI_HEAP_PARTS;", "% 1;"), ("*from = part * *bytes;", "*from = 0;"),
                 ("B2L_MALI_BO_HEAP_RESIDENT / B2L_MALI_HEAP_PARTS;", "B2L_MALI_BO_HEAP_RESIDENT;")):
    assert old in main, old
    assert run(job_h, jm_c, main.replace(old, new)) != 0, old
    broken += 1
print("geometry beside pixels, what Mesa says of it: ok, %d broken variants noticed" % broken)
