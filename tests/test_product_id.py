#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Who is told the model's product id (xnu-overlay/iokit/Kernel/arm/b2l_product_id.h), run on a computer.

audiomxd and locationd, by their whole name; nobody else, backboardd least of all (it ends there). locationd, which
with a model does work it never did on this phone, is told no more once it has started over and over soon after it
was told; a locationd that starts again after hours counts for nothing.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'

TEST = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_product_id.h"

int main(void) {
    assert(b2l_product_id_who("audiomxd") == B2L_PRODUCT_ID_AUDIO);
    assert(b2l_product_id_who("locationd") == B2L_PRODUCT_ID_LOCATION);
    static const char *const not_these[] = { "", "backboardd", "location", "locationd2", "audiomx", "audiomxd ",
        "SpringBoard", "geod", "gpsd", "wifid" };
    for (unsigned i = 0; i < sizeof(not_these) / sizeof(not_these[0]); i++) assert(b2l_product_id_who(not_these[i]) == 0);
    assert(B2L_PRODUCT_ID_DEFAULT == 3);

    /* one process asks many times: one start */
    struct b2l_product_id_guard g;
    memset(&g, 0, sizeof(g));
    for (int i = 0; i < 1000; i++) assert(b2l_product_id_tell(&g, 72, 20 + i));
    assert(g.starts == 1 && g.quick == 0);
    /* a crash after an hour, another after ten: never quick */
    assert(b2l_product_id_tell(&g, 500, 3600) && g.quick == 0);
    assert(b2l_product_id_tell(&g, 900, 40000) && g.quick == 0 && g.starts == 3);

    /* it falls every 10 s from the first start: told five times in all, then no more */
    memset(&g, 0, sizeof(g));
    unsigned told = 0, t = 20;
    int pid = 100;
    for (int i = 0; i < 50; i++, t += 10, pid += 7) told += (unsigned)b2l_product_id_tell(&g, pid, t);
    assert(told == B2L_PRODUCT_ID_QUICK_MOST && g.off);
    /* and not the next day either: the boot is over with it */
    assert(!b2l_product_id_tell(&g, 9999, 90000));

    /* three falls at boot (what Scion sees at times) and then it holds: told for good, and forgiven */
    memset(&g, 0, sizeof(g));
    assert(b2l_product_id_tell(&g, 1, 20) && b2l_product_id_tell(&g, 2, 31) && b2l_product_id_tell(&g, 3, 42));
    assert(b2l_product_id_tell(&g, 4, 53) && g.quick == 3);
    assert(b2l_product_id_tell(&g, 5, 53 + B2L_PRODUCT_ID_QUICK_S) && g.quick == 0 && !g.off);
    puts("product id: who is told and when no more ok");
    return 0;
}
'''


def main():
    cc = shlex.split(os.environ.get('CC', 'cc'))
    with tempfile.TemporaryDirectory() as tmp:
        source = pathlib.Path(tmp) / 'test.c'
        program = pathlib.Path(tmp) / 'test'
        source.write_text(TEST, encoding='utf-8')
        subprocess.run([*cc, '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(ARM), str(source), '-o', str(program)],
                       check=True)
        subprocess.run([str(program)], check=True)
    # the caller asks for the bit first, and the property is never put in the registry
    text = (ARM / 'B2LSound.cpp').read_text(encoding='utf-8')
    call = text[text.index('b2l_product_id_for(IORegistryEntry'):text.index('class B2LSound')]
    assert 'b2l_product_id_who(who) & (unsigned)mode' in call and 'setProperty' not in call
    print('product id: the caller ok')


if __name__ == '__main__':
    main()
