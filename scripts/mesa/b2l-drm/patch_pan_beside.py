#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: a pass's geometry may be drawn beside the pixels of the pass before it.

A pass is two job chains: its geometry (vertex and tiler jobs, slot 1 of the GPU) and its pixels (a fragment job, slot 0).
The GPU does both slots at once, and until round 170 the kernel ran one chain at a time: in boots 157 to 164 a quarter of the
GPU's time on the interface was geometry, some 50 us a pass, with the pixels waiting. It could not be otherwise: Panfrost has
one tiler heap for a device, every batch's geometry fills it from its start, and the pixels of that batch read it. Linux
keeps such chains apart for the same reason, by the fence on the heap's buffer object.

Two things here, both only in the process b2l_drm_beside() says (backboardd, whose passes are few triangles and many):

- the heap in parts. A batch that draws gets the next of four parts of the heap (8 MiB each, of the 32 there is memory for)
  instead of the whole;
- marks beside the requirements of each chain, which b2l_drm.c hands to the kernel (B2L_MALI_REQ_MARKS, b2l_mali_uapi.h; here
  they are 8 bits up): the part of the heap; for geometry, that it reads nothing the GPU has drawn or computed: no texture and no
  image in a vertex shader, no compute job in the batch; for pixels, that a shader of theirs writes buffers, which the next
  pass's geometry might read; and, round 176, how many pixels the drawn part has, a diagnosis (b2l_mali_cost.h).

What is run beside what is the kernel's to say (b2l_mali_chain.h). Nothing here changes what is compiled, so the disk cache's
name stays (build-panfrost-ios.sh).

Usage: patch_pan_beside.py pan_jm.c pan_job.h
(both in src/gallium/drivers/panfrost)
"""
import sys

MARK = 'S10 port: geometry beside pixels'

JM = (
    ('#include "pan_jm.h"\n#include "pan_job.h"\n',
     '#include "pan_jm.h"\n#include "pan_job.h"\n'
     '\n'
     '/* ' + MARK + ' (scripts/mesa/b2l-drm/b2l_drm.h) */\n'
     'bool b2l_drm_beside(void);\n'
     'unsigned b2l_drm_heap_part(uint64_t *from, uint64_t *bytes);\n'),
    ('int\nGENX(jm_submit_batch)(struct panfrost_batch *batch)\n{\n',
     '/* ' + MARK + ': see scripts/mesa/b2l-drm/patch_pan_beside.py */\n'
     'static uint32_t\n'
     'b2l_marks(const struct panfrost_batch *batch, bool pixels)\n'
     '{\n'
     '   const uint32_t part = batch->b2l_part ? batch->b2l_part\n'
     '                         : batch->jm.jobs.vtc_jc.first_tiler ? 0 : 7;\n'
     '   uint32_t marks = part << 4;\n'
     '\n'
     '   if (!b2l_drm_beside())\n'
     '      return 0;\n'
     '   if (pixels)\n'
     '      marks |= batch->b2l_writes ? 8 : 0;\n'
     '   else if (batch->b2l_part && !batch->b2l_reads)\n'
     '      marks |= 4;\n'
     '   /* round 176, a diagnosis: the drawn part, as a power of two */\n'
     '   const uint64_t b2l_drawn =\n'
     '      batch->maxx > batch->minx && batch->maxy > batch->miny\n'
     '         ? (uint64_t)(batch->maxx - batch->minx) *\n'
     '              (batch->maxy - batch->miny)\n'
     '         : 1;\n'
     '   marks |= (uint32_t)(63 - __builtin_clzll(b2l_drawn)) << 7;\n'
     '   return marks << 8;\n'
     '}\n'
     '\n'
     'int\nGENX(jm_submit_batch)(struct panfrost_batch *batch)\n{\n'),
    ('      ret = jm_submit_jc(batch, batch->jm.jobs.vtc_jc.first_job, reqs,\n',
     '      ret = jm_submit_jc(batch, batch->jm.jobs.vtc_jc.first_job,\n'
     '                         reqs | b2l_marks(batch, false),\n'),
    ('      ret = jm_submit_jc(batch, batch->jm.jobs.frag, reqs | PANFROST_JD_REQ_FS,\n',
     '      ret = jm_submit_jc(batch, batch->jm.jobs.frag,\n'
     '                         reqs | PANFROST_JD_REQ_FS | b2l_marks(batch, true),\n'),
    ('GENX(jm_launch_grid)(struct panfrost_batch *batch,\n'
     '                     const struct pipe_grid_info *info)\n{\n',
     'GENX(jm_launch_grid)(struct panfrost_batch *batch,\n'
     '                     const struct pipe_grid_info *info)\n{\n'
     '   batch->b2l_reads = true;\n'),
    ('                    const struct pipe_draw_info *info, unsigned count)\n{\n',
     '                    const struct pipe_draw_info *info, unsigned count)\n{\n'
     '   batch->b2l_reads = true;\n'),
    ('   pan_cast_and_pack(t.cpu, TILER_HEAP, heap) {\n'
     '      heap.size = panfrost_bo_size(dev->tiler_heap);\n'
     '      heap.base = dev->tiler_heap->ptr.gpu;\n'
     '      heap.bottom = dev->tiler_heap->ptr.gpu;\n'
     '      heap.top = dev->tiler_heap->ptr.gpu + panfrost_bo_size(dev->tiler_heap);\n'
     '   }\n',
     '   uint64_t b2l_from = 0, b2l_size = panfrost_bo_size(dev->tiler_heap);\n'
     '   batch->b2l_part = b2l_drm_heap_part(&b2l_from, &b2l_size);\n'
     '   pan_cast_and_pack(t.cpu, TILER_HEAP, heap) {\n'
     '      heap.size = b2l_size;\n'
     '      heap.base = dev->tiler_heap->ptr.gpu + b2l_from;\n'
     '      heap.bottom = dev->tiler_heap->ptr.gpu + b2l_from;\n'
     '      heap.top = dev->tiler_heap->ptr.gpu + b2l_from + b2l_size;\n'
     '   }\n'),
    ('   bool secondary_shader = vs->info.vs.secondary_enable;\n'
     '   bool idvs = vs->info.vs.idvs;\n',
     '   bool secondary_shader = vs->info.vs.secondary_enable;\n'
     '   bool idvs = vs->info.vs.idvs;\n'
     '\n'
     '   const struct panfrost_compiled_shader *b2l_fs =\n'
     '      ctx->prog[PIPE_SHADER_FRAGMENT];\n'
     '   batch->b2l_reads |= vs->info.texture_count || vs->info.writes_global ||\n'
     '                       ctx->image_mask[PIPE_SHADER_VERTEX];\n'
     '   batch->b2l_writes |= b2l_fs && b2l_fs->info.writes_global;\n'),
)

JOB = (
    ('   /* The batch contains a time query. */\n   bool has_time_query;\n',
     '   /* The batch contains a time query. */\n   bool has_time_query;\n'
     '\n'
     '   /* ' + MARK + ': the part of the tiler heap (0: the whole),\n'
     '    * whether the geometry reads what the GPU makes, whether the pixels\n'
     '    * write buffers. */\n'
     '   unsigned b2l_part;\n'
     '   bool b2l_reads, b2l_writes;\n'),
)


def patch(name, text, edits):
    """The text with every edit made once; None when they are there; SystemExit when one is not found once."""
    if MARK in text:
        return None
    for old, new in edits:
        if text.count(old) != 1:
            sys.exit('%s: not found once:\n%s' % (name, old))
        text = text.replace(old, new)
    return text


def main(jm, job):
    for path, edits in ((jm, JM), (job, JOB)):
        text = open(path, encoding='utf-8', newline='').read()
        out = patch(path, text, edits)
        if out is None:
            print('%s: already patched' % path)
            continue
        open(path, 'w', encoding='utf-8', newline='').write(out)
        print('%s: geometry may be drawn beside the pixels before it' % path)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
