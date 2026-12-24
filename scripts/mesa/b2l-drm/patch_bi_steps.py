#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""S10 port: which part of the compiler takes the time.

Boot 156 said that one shader took Panfrost 37 s and not where. The parts of the last compilation of this thread, in
milliseconds, for the log (b2l_mtl.c, a shader of 300 ms or more) and for b2l-pass-check. No code that comes out changes: like
patch_bi_unhandled.py, not in the disk cache's name.

Usage: patch_bi_steps.py bifrost_compile.c   (src/panfrost/compiler)
"""
import sys

MARK = 'S10 port: patch_bi_steps.py'
STEPS = ('nir', 'instructions', 'optimise', 'order', 'registers', 'clauses', 'code')
FIRST = '''
/* ''' + MARK + ''' */
#include "util/os_time.h"
extern struct b2l_ra_count {
   unsigned nodes, spilled;
} b2l_ra_last; /* patch_bi_ra.py */
static _Thread_local struct {
   int64_t since;
   unsigned us[''' + str(len(STEPS)) + '''], shaders;
} b2l_steps;

static void
b2l_step(unsigned which)
{
   const int64_t now = os_time_get_nano() / 1000;

   b2l_steps.us[which] += (unsigned)(now - b2l_steps.since);
   b2l_steps.since = now;
}

/* What this thread has compiled since the last call, in words; 0: nothing. */
unsigned b2l_compile_steps(char *text, size_t size);
unsigned
b2l_compile_steps(char *text, size_t size)
{
   const unsigned shaders = b2l_steps.shaders, *us = b2l_steps.us;

   snprintf(text, size,
            "''' + ', '.join(f'{s} %u' for s in STEPS) + ''' ms (%u values, %u to memory)",
            ''' + ', '.join(f'us[{i}] / 1000' for i in range(len(STEPS))) + ''',
            b2l_ra_last.nodes, b2l_ra_last.spilled);
   memset(&b2l_steps, 0, sizeof(b2l_steps));
   return shaders;
}

'''
CASES = (
    ('int bifrost_debug = 0;\n', FIRST.lstrip('\n') + 'int bifrost_debug = 0;\n'),
    ('   bifrost_debug = debug_get_option_bifrost_debug();\n',
     '   bifrost_debug = debug_get_option_bifrost_debug();\n'
     '   b2l_steps.since = os_time_get_nano() / 1000;\n   b2l_steps.shaders++;\n'),
    ('   bi_context *ctx = rzalloc(NULL, bi_context);\n\n   /* There may be another program in the dynarray, start at the end */\n',
     '   bi_context *ctx = rzalloc(NULL, bi_context);\n\n   b2l_step(0);\n'
     '   /* There may be another program in the dynarray, start at the end */\n'),
    ('   bi_validate(ctx, "NIR -> BIR");\n', '   bi_validate(ctx, "NIR -> BIR");\n   b2l_step(1);\n'),
    ('   bi_validate(ctx, "Late lowering");\n', '   bi_validate(ctx, "Late lowering");\n   b2l_step(2);\n'),
    ('   bi_register_allocate(ctx);\n', '   b2l_step(3);\n   bi_register_allocate(ctx);\n   b2l_step(4);\n'),
    ('   if (ctx->arch <= 8) {\n      bi_pack_clauses(ctx, binary, offset);\n   } else {\n      bi_pack_valhall(ctx, binary);\n   }\n',
     '   b2l_step(5);\n   if (ctx->arch <= 8) {\n      bi_pack_clauses(ctx, binary, offset);\n   } else {\n'
     '      bi_pack_valhall(ctx, binary);\n   }\n   b2l_step(6);\n'),
)


def patch(text, name='bifrost_compile.c'):
    if MARK in text:
        return text
    for old, new in CASES:
        if text.count(old) != 1:
            sys.exit(f'{name}: expected code not found once ({text.count(old)} times):\n{old}')
        text = text.replace(old, new)
    return text


def main():
    path = sys.argv[1]
    text = open(path, encoding='utf-8', newline='').read()
    done = patch(text, path.replace('\\', '/').rsplit('/', 1)[-1])
    if done != text:
        open(path, 'w', encoding='utf-8', newline='').write(done)
    print('panfrost: the parts of a compilation are timed')


if __name__ == '__main__':
    main()
