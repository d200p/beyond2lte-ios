#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""userspace/b2l_say_limit.h: a message repeated without end is said 16 times, then at powers of two."""
import os, pathlib, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
body = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_say_limit.h"
static struct b2l_said said, full;
int main(void)
{
    char text[80];
    unsigned lines = 0, last = 0;
    for (unsigned i = 1; i <= 325000; i++) {
        snprintf(text, sizeof(text), "M2: texture %u at 0x%x not supported", i, i * 4096);
        const uint32_t n = b2l_said(&said, text);
        assert((n != 0) == (i <= 16 || (i & (i - 1)) == 0) && (n == 0 || n == i));
        lines += n != 0; last = n != 0 ? n : last;
    }
    assert(lines == 30 && last == 262144);
    /* another message is another count, and one that differs in a word is another message */
    assert(b2l_said(&said, "M2: texture 1 at 0x0 supported") == 1);
    assert(b2l_said(&said, "") == 1 && b2l_said(&said, "12") == 2);
    /* a full table says everything */
    for (unsigned i = 0; i < B2L_SAID_SLOTS; i++) {
        char name[4] = { (char)('A' + i / 26), (char)('a' + i % 26), 0, 0 };
        assert(b2l_said(&full, name) == 1);
    }
    for (unsigned i = 0; i < 100; i++) assert(b2l_said(&full, "one more") == 1);
    assert(b2l_said(&full, "Aa") == 2);
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-say-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body)
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    subprocess.run([*cc.split(), '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-I', str(root / 'userspace'),
                    str(p / 't.c'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('repeated messages: 325,000 become 30 lines; other messages unaffected PASS')
