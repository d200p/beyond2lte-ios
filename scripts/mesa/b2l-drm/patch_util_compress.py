#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: the disk shader cache is compressed fast, not small.

Mesa is built here without zstd, so util_compress_deflate() is zlib's deflate at
Z_BEST_COMPRESSION, on the thread that waits for the shader. Boot 124: deflate
was 17% of backboardd's own samples while the screens of the first minute were
compiled, and every round that changes scripts/mesa starts with an empty cache.
Z_BEST_SPEED asks a fraction of that time for entries a little larger; inflate
reads either, so entries written before are still good.

Usage: patch_util_compress.py compress.c   (src/util)
"""
import sys

MARK = 'S10 port: fast, not small'
OLD = '   int ret = deflateInit(&strm, Z_BEST_COMPRESSION);\n'
NEW = '   /* ' + MARK + ' (scripts/mesa/b2l-drm/patch_util_compress.py) */\n   int ret = deflateInit(&strm, Z_BEST_SPEED);\n'


def patch(text, name='compress.c'):
    if MARK in text:
        return text
    if text.count(OLD) != 1:
        sys.exit(f'{name}: expected code not found:\n{OLD}')
    return text.replace(OLD, NEW)


def main():
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    done = patch(text, path.replace('\\', '/').rsplit('/', 1)[-1])
    if done != text:
        open(path, 'w', encoding='utf-8', newline='').write(done)
    print('util: the disk cache deflates at Z_BEST_SPEED')


if __name__ == '__main__':
    main()
