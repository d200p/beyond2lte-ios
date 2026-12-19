#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: a compute dispatch's workgroup memory is not sized by its grid.

Boot 124: the Kaleidoscope wallpaper's extension asked the kernel for one
object of 1472 MiB at every picture it rendered. It was Panfrost's "Workgroup
shared memory": the shader's shared bytes rounded up to a power of two, times
the dispatch's workgroups (each dimension rounded up to a power of two), times
the range of the GPU's core numbers, which is 23 here (shader cores 0x770077).
1472 MiB is 23 times 64 MiB. Whichever process came first got it, 1.6 GiB
stayed wired while it lived, and the other processes were refused what they
asked.

Panfrost's own comment says what the count of instances is for: it "limits
the number of concurrent tasks on a given shader core"; fewer "save memory at
the expense of possible throttling", and an indirect dispatch, whose grid is
not known, gets 128. So every dispatch gets at most 128, and fewer (not under
8) while the whole would be over 32 MiB.

Two more things in the same place, in pan_job.c. One batch has one buffer of
workgroup memory and one of thread-local storage, made for the first job that
needs it; a later job that needs more had only an assert between it and the
smaller buffer (no assertions in a release build). It now gets a buffer of its
own, and the smaller one stays with the jobs that have it: the batch keeps
every buffer it made until it is done.

Usage: patch_pan_wls.py pan_cmdstream.c pan_job.c
(both in src/gallium/drivers/panfrost)
"""
import sys

MARK = 'S10 port: workgroup memory'

CMDSTREAM = (
    ('   if (info.wls.size) {\n'
     '      unsigned size = pan_wls_adjust_size(info.wls.size) * info.wls.instances *\n'
     '                      dev->core_id_range;\n',
     '   if (info.wls.size) {\n'
     '      /* ' + MARK + ' for at most 128 workgroups at a time on a\n'
     '       * core, as an indirect dispatch has, and for fewer while the whole\n'
     '       * is over 32 MiB: see scripts/mesa/b2l-drm/patch_pan_wls.py. */\n'
     '      const uint64_t b2l_one =\n'
     '         (uint64_t)pan_wls_adjust_size(info.wls.size) * dev->core_id_range;\n'
     '      if (info.wls.instances > 128)\n'
     '         info.wls.instances = 128;\n'
     '      while (info.wls.instances > 8 &&\n'
     '             b2l_one * info.wls.instances > (32u << 20))\n'
     '         info.wls.instances /= 2;\n'
     '      unsigned size = pan_wls_adjust_size(info.wls.size) * info.wls.instances *\n'
     '                      dev->core_id_range;\n'),
)

JOB = (
    ('   if (batch->scratchpad) {\n'
     '      assert(panfrost_bo_size(batch->scratchpad) >= size);\n'
     '   } else {\n',
     '   /* ' + MARK + ' and thread storage: a job that needs more than\n'
     '    * the batch has gets its own, the batch keeps both. */\n'
     '   if (!batch->scratchpad || panfrost_bo_size(batch->scratchpad) < size) {\n'),
    ('   if (batch->shared_memory) {\n'
     '      assert(panfrost_bo_size(batch->shared_memory) >= size);\n'
     '   } else {\n',
     '   if (!batch->shared_memory ||\n'
     '       panfrost_bo_size(batch->shared_memory) < size) { /* S10 port, as above */\n'),
)


def patch(name, text, edits):
    """The text with every edit made once; SystemExit when one is not found once."""
    if MARK in text:
        return None
    for old, new in edits:
        if text.count(old) != 1:
            sys.exit('%s: not found once:\n%s' % (name, old))
        text = text.replace(old, new)
    return text


def main(cmdstream, job):
    for path, edits in ((cmdstream, CMDSTREAM), (job, JOB)):
        text = open(path, encoding='utf-8', newline='').read()
        out = patch(path, text, edits)
        if out is None:
            print('%s: already patched' % path)
            continue
        open(path, 'w', encoding='utf-8', newline='').write(out)
        print('%s: workgroup memory for at most 128 workgroups a core' % path)


if __name__ == '__main__':
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    main(sys.argv[1], sys.argv[2])
