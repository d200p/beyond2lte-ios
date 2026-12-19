#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""xnu-overlay/bsd/kern/b2l_wl_owner.h: iOS 27's provisional workloop owners (patch 0079)."""
import os, pathlib, re, shutil, subprocess, tempfile

root = pathlib.Path(__file__).resolve().parents[1]
header = (root / 'xnu-overlay/bsd/kern/b2l_wl_owner.h').as_posix()
patch = (root / 'patches/0079-b2l-workloop-owner.patch').read_text(encoding='utf-8')
bit = re.search(r'^\+#define\s+NOTE_WL_PROVISIONAL_OWNER\s+(0x[0-9a-fA-F]+)', patch, re.M)
assert bit and int(bit[1], 16) == 0x200, 'the bit iOS 27 uses'
body = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* bsd/sys/event_private.h of xnu-12377 */
#define NOTE_WL_THREAD_REQUEST    0x1
#define NOTE_WL_SYNC_WAIT         0x4
#define NOTE_WL_SYNC_WAKE         0x8
#define NOTE_WL_DISCOVER_OWNER    0x80
#define NOTE_WL_PROVISIONAL_OWNER 0x200
#include "@HEADER@"
int main(void)
{
    int a = 1, b = 2;
    const uint32_t wake = NOTE_WL_SYNC_WAKE | NOTE_WL_PROVISIONAL_OWNER;
    /* taken only where nobody owns or serves the workloop */
    assert(b2l_wl_provisional_useful(NULL, NULL, &a));
    assert(!b2l_wl_provisional_useful(&a, NULL, &b) && !b2l_wl_provisional_useful(NULL, &a, &b));
    assert(!b2l_wl_provisional_useful(NULL, NULL, NULL));
    /* an ordinary request says the queue below is free; a search for the owner does not */
    assert(b2l_wl_provisional_ends(NOTE_WL_THREAD_REQUEST, true));
    assert(!b2l_wl_provisional_ends(NOTE_WL_THREAD_REQUEST, false));
    assert(!b2l_wl_provisional_ends(NOTE_WL_THREAD_REQUEST | NOTE_WL_DISCOVER_OWNER, true));
    assert(!b2l_wl_provisional_ends(NOTE_WL_SYNC_WAIT, true) && !b2l_wl_provisional_ends(wake, true));
    /* a new owner is provisional when the kevent says so, and none is nothing */
    assert(b2l_wl_provisional_after(wake, false, NULL, &a) && b2l_wl_provisional_after(wake, false, &b, &a));
    assert(!b2l_wl_provisional_after(NOTE_WL_DISCOVER_OWNER, true, &b, &a));
    assert(!b2l_wl_provisional_after(wake, true, &a, NULL));
    /* the same one stays as it was until an ordinary search finds it */
    assert(b2l_wl_provisional_after(wake, true, &a, &a) && !b2l_wl_provisional_after(wake, false, &a, &a));
    assert(b2l_wl_provisional_after(NOTE_WL_SYNC_WAIT, true, &a, &a));
    assert(!b2l_wl_provisional_after(NOTE_WL_SYNC_WAIT | NOTE_WL_DISCOVER_OWNER, true, &a, &a));
    return 0;
}
'''.replace('@HEADER@', header)
with tempfile.TemporaryDirectory(prefix='b2l-wl-') as td:
    p = pathlib.Path(td)
    (p / 't.c').write_text(body)
    cc = os.environ.get('CC') or shutil.which('clang') or 'clang'
    subprocess.run([*cc.split(), '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(p / 't.c'), '-o', str(p / 't')], check=True)
    subprocess.run([str(p / 't')], check=True)
print('workloop owners: when a provisional one is taken, ended and kept PASS')
