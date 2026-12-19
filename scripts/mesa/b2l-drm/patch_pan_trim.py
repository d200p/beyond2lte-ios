#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: a process that stopped drawing gives back the objects it freed.

Panfrost keeps freed buffer objects for the next allocation and drops the ones
unused for two seconds, but only looks when another one is freed. An app that
stops drawing never looks again: what it freed on its way to the background
stays wired, and on Linux the kernel's shrinker takes it back (MADV_DONTNEED),
which this port has not got. Boot 126: the 2560 MB of GPU memory were full from
the fifth minute with eight apps open and 4454 creates were refused.

This adds b2l_panfrost_trim() to pan_screen.c, which empties that cache and
says how much it held; b2l_mtl.c calls it once a device has been idle for a
while (trim_main).

Usage: patch_pan_trim.py pan_screen.c   (src/gallium/drivers/panfrost)
"""
import sys

MARK = 'S10 port: the cache of freed objects, emptied'
NEEDS = ('#include "pan_bo.h"', '#include "pan_screen.h"')
NEW = '''
/* ''' + MARK + ''' (scripts/mesa/b2l-drm/patch_pan_trim.py) */
size_t b2l_panfrost_trim(struct pipe_screen *screen);

size_t
b2l_panfrost_trim(struct pipe_screen *screen)
{
   struct panfrost_device *dev = pan_device(screen);
   size_t bytes = 0;

   pthread_mutex_lock(&dev->bo_cache.lock);
   list_for_each_entry(struct panfrost_bo, entry, &dev->bo_cache.lru, lru_link)
      bytes += panfrost_bo_size(entry);
   pthread_mutex_unlock(&dev->bo_cache.lock);
   panfrost_bo_cache_evict_all(dev);
   return bytes;
}
'''


def patch(text, name='pan_screen.c'):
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
    print('panfrost: b2l_panfrost_trim empties the cache of freed objects')


if __name__ == '__main__':
    main()
