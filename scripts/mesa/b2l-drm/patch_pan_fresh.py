#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: a texture drawn anew gets memory of its own again while an unfinished pass still reads the old.

Panfrost goes on with a pass for as long as nobody needs its result: Core Animation draws into the panel, leaves it for a layer of
its own and comes back, and the panel stays one pass (round 144, b2l_mtl.c). But the layers' textures come from a list that
gives out the one put back last (QuartzCore of 24B156), so the next layer is most often drawn into the texture the panel has just
read: Panfrost has to draw the panel first, all its tiles out to memory, and read them back a moment later.

OpenGL drivers give such a texture new memory ("renaming"), and Panfrost does for what the processor writes
(panfrost_ptr_map). This does it for a texture of which a pass is about to clear all that counts (pass_fresh in b2l_mtl.c says when):

- b2l_panfrost_fresh(): new memory for the texture, if an unfinished batch reads the old and none draws into it (where a target
  lies is looked up when its batch goes, so that one would draw into the new). The batches hold the old one until they are done; then it
  is in Panfrost's cache of freed objects, for the next. 0: as it was, and Panfrost orders the passes as ever.
- b2l_panfrost_goes_on(): is the pass that begins one with a batch that has draws already? For the log.

What is compiled does not change: the disk cache's name stays (build-panfrost-ios.sh).

Usage: patch_pan_fresh.py pan_resource.c   (src/gallium/drivers/panfrost)
"""
import sys

MARK = 'S10 port: memory of its own again'
NEEDS = ('#include "pan_bo.h"', '#include "pan_context.h"', '#include "pan_resource.h"',
         'panfrost_any_batch_reads_rsrc(ctx, rsrc)', 'rsrc->image.data.base = newbo->ptr.gpu;')
NEW = '''
/* ''' + MARK + ''' (scripts/mesa/b2l-drm/patch_pan_fresh.py) */
size_t b2l_panfrost_fresh(struct pipe_context *pctx,
                          struct pipe_resource *resource, size_t most);
bool b2l_panfrost_goes_on(struct pipe_context *pctx);

size_t
b2l_panfrost_fresh(struct pipe_context *pctx, struct pipe_resource *resource,
                   size_t most)
{
   struct panfrost_context *ctx = pan_context(pctx);
   struct panfrost_resource *rsrc = pan_resource(resource);
   struct panfrost_bo *bo = rsrc->bo, *newbo;

   /* One plane of one level of colours, all of it ours, with nothing that has
    * to be written before it is drawn into (AFBC's headers). */
   if (resource->target != PIPE_TEXTURE_2D || resource->last_level != 0 ||
       resource->array_size > 1 || resource->next != NULL ||
       (resource->bind & PAN_BIND_SHARED_MASK) ||
       util_format_is_depth_or_stencil(resource->format) ||
       (bo->flags & PAN_BO_SHARED) || rsrc->separate_stencil ||
       rsrc->shadow_image || drm_is_afbc(rsrc->image.layout.modifier) ||
       panfrost_bo_size(bo) > most)
      return 0;

   if (panfrost_any_batch_writes_rsrc(ctx, rsrc) ||
       !panfrost_any_batch_reads_rsrc(ctx, rsrc))
      return 0;

   newbo = panfrost_bo_create(pan_device(pctx->screen), panfrost_bo_size(bo),
                              bo->flags, bo->label);
   if (!newbo)
      return 0;

   panfrost_dirty_state_all(ctx);
   panfrost_bo_unreference(bo);
   rsrc->bo = newbo;
   rsrc->image.data.base = newbo->ptr.gpu;
   /* nothing of the old is in it, its tiles' checksums neither */
   rsrc->valid.crc = false;
   BITSET_ZERO(rsrc->valid.data);
   return panfrost_bo_size(newbo);
}

bool
b2l_panfrost_goes_on(struct pipe_context *pctx)
{
   struct panfrost_context *ctx = pan_context(pctx);

   for (unsigned i = 0; i < PAN_MAX_BATCHES; i++) {
      const struct panfrost_batch *batch = &ctx->batches.slots[i];

      if (batch->seqnum && batch->draw_count != 0 &&
          util_framebuffer_state_equal(&batch->key, &ctx->pipe_framebuffer))
         return true;
   }
   return false;
}
'''


def patch(text, name='pan_resource.c'):
    if MARK in text:
        return text
    for need in NEEDS:
        if need not in text:
            sys.exit(f'{name}: expected code not found:\n{need}')
    return text.rstrip('\n') + '\n' + NEW


def main():
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    done = patch(text, path.replace('\\', '/').rsplit('/', 1)[-1])
    if done != text:
        open(path, 'w', encoding='utf-8', newline='').write(done)
    print('panfrost: b2l_panfrost_fresh gives a texture drawn anew memory of its own')


if __name__ == '__main__':
    main()
