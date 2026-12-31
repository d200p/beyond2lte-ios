#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""When the radio may leave its network's channel for a scan (xnu-overlay/bsd/net/b2l_wifi_air.h), on a computer.

Not early after the kernel's start nor after a join, not while frames pass at a video's rate, not one after the
other, and no more at all once the link was lost twice right after one (a car switched off is not that). The
milliseconds wrap after 49 days.
What the radio does with the answer is run in tests/test_wifi_gen1.py, the list in tests/test_wifi_sta.py.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]

TEST = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_wifi_air.h"

int main(void) {
    struct b2l_air_rules r;
    memset(&r, 0, sizeof(r));
    /* joined 65 s after the start: neither before 90 s, nor before 20 s of link */
    assert(b2l_air_may(&r, 66000, 65000, 0, 0) == B2L_AIR_SOON && b2l_air_may(&r, 89999, 65000, 0, 0) == B2L_AIR_SOON);
    assert(b2l_air_may(&r, 90000, 65000, 0, 0) == B2L_AIR_GO);
    assert(b2l_air_may(&r, 500000, 480001, 0, 0) == B2L_AIR_SOON && b2l_air_may(&r, 500000, 480000, 0, 0) == B2L_AIR_GO);
    /* frames: a page being read lets every scan through, a video only a short list, a download none */
    assert(b2l_air_may(&r, 100000, 65000, 300, 0) == B2L_AIR_GO && b2l_air_may(&r, 100000, 65000, 301, 0) == B2L_AIR_BUSY);
    assert(b2l_air_may(&r, 100000, 65000, 301, 24) == B2L_AIR_BUSY && b2l_air_may(&r, 100000, 65000, 1500, 1) == B2L_AIR_GO);
    assert(b2l_air_may(&r, 100000, 65000, 1501, 1) == B2L_AIR_BUSY && b2l_air_may(&r, 100000, 65000, 1000, 5) == B2L_AIR_BUSY);
    /* one of every channel: ten seconds of rest from its end; one channel (CarPlay's): a second and a bit */
    b2l_air_began(&r, 100000);
    b2l_air_ended(&r, 103500, 0);
    assert(b2l_air_may(&r, 113499, 65000, 0, 1) == B2L_AIR_SOON && b2l_air_may(&r, 113500, 65000, 0, 1) == B2L_AIR_GO);
    b2l_air_began(&r, 120000);
    b2l_air_ended(&r, 120100, 1);
    assert(b2l_air_may(&r, 121349, 65000, 0, 0) == B2L_AIR_SOON && b2l_air_may(&r, 121350, 65000, 0, 0) == B2L_AIR_GO);
    /* (one that never said it was over still counts from its start) */
    b2l_air_began(&r, 130000);
    assert(b2l_air_may(&r, 139999, 65000, 0, 0) == B2L_AIR_SOON && b2l_air_may(&r, 140000, 65000, 0, 0) == B2L_AIR_GO);
    /* the clock wraps */
    b2l_air_ended(&r, UINT32_MAX - 5000u, 0);
    assert(b2l_air_may(&r, UINT32_MAX - 1000u, 65000, 0, 0) == B2L_AIR_SOON);
    assert(b2l_air_may(&r, 90000, UINT32_MAX - 100000u, 0, 0) == B2L_AIR_GO);

    /* round 177: a short list that only listens, three times in the first five minutes */
    memset(&r, 0, sizeof(r));
    assert(b2l_air_passes(&r, 100000, 65000, 0, 3, 1) == 3 && b2l_air_passes(&r, 299999, 65000, 300, 4, 1) == 3);
    assert(b2l_air_passes(&r, 300000, 65000, 0, 3, 1) == 1);                                                /* later: as asked */
    assert(b2l_air_passes(&r, 100000, 65000, 0, 3, 0) == 1);                                                /* CarPlay's and Settings' ask aloud */
    assert(b2l_air_passes(&r, 100000, 65000, 0, 0, 1) == 1 && b2l_air_passes(&r, 100000, 65000, 0, 5, 1) == 1);
    assert(b2l_air_passes(&r, 100000, 65000, 301, 3, 1) == 1 && b2l_air_may(&r, 100000, 65000, 301, 3) == B2L_AIR_GO);    /* a video: one short hole a channel, not three */

    /* the link lost: not these scans' doing when it comes later or before any; twice right after one, and that is all */
    memset(&r, 0, sizeof(r));
    assert(!b2l_air_link_lost(&r, 100000) && !r.losses);
    b2l_air_began(&r, 100000); b2l_air_ended(&r, 104000, 0);
    assert(!b2l_air_link_lost(&r, 114000) && !r.losses);
    assert(!b2l_air_link_lost(&r, 113999) && r.losses == 1 && b2l_air_may(&r, 200000, 150000, 0, 0) == B2L_AIR_GO);
    assert(!b2l_air_link_lost(&r, 113999) && r.losses == 1);        /* round 174: once for each scan, not for each end after it */
    b2l_air_began(&r, 200000);
    assert(b2l_air_link_lost(&r, 201000) && r.off && b2l_air_may(&r, 900000, 300000, 0, 1) == B2L_AIR_OFF);
    assert(!b2l_air_link_lost(&r, 201001));     /* (said once) */

    /* round 174: ten drives in a boot, a scan every eleven seconds, the car switched off a second after the last one */
    memset(&r, 0, sizeof(r));
    for (unsigned drive = 0, now = 100000; drive < 10; drive++) {
        for (unsigned i = 0; i < 10; i++, now += 11000) {
            assert(b2l_air_may(&r, now, now - 30000, 0, 0) == B2L_AIR_GO);
            b2l_air_began(&r, now); b2l_air_ended(&r, now, 0);
        }
        assert(!b2l_air_link_lost(&r, now - 10000) && r.losses == 1);
    }
    /* and a network whose link every third scan ends: as before */
    memset(&r, 0, sizeof(r));
    for (unsigned i = 0, now = 100000; i < 6; i++, now += 60000) {
        b2l_air_began(&r, now); b2l_air_ended(&r, now, 0);
        if (i % 3 == 2) assert(b2l_air_link_lost(&r, now + 1000) == (i == 5));
    }
    assert(r.off);
    /* the network goes itself: its own word, "leaving"; not the radio's, nor for another reason */
    assert(b2l_air_goes(6, 3) && b2l_air_goes(12, 8) && !b2l_air_goes(5, 3) && !b2l_air_goes(11, 8));
    assert(!b2l_air_goes(6, 4) && !b2l_air_goes(12, 15) && !b2l_air_goes(16, 3));
    for (int i = 0; i <= B2L_AIR_GONE; i++) assert(strlen(b2l_air_word(i)) > 3);
    assert(!strcmp(b2l_air_word(-1), "?") && !strcmp(b2l_air_word(B2L_AIR_GONE + 1), "?"));
    puts("Wi-Fi scan with a network joined: when it may be made ok");
    return 0;
}
'''


BROKEN = [
    ('now < B2L_AIR_FIRST_MS &&', '1 &&'),
    ('return listens && channels', 'return channels'),
    ('frames, channels * B2L_AIR_PASSES)', 'frames, channels)'),
]


def main():
    with tempfile.TemporaryDirectory() as tmp:
        source, program = pathlib.Path(tmp) / 'air.c', pathlib.Path(tmp) / 'air'
        source.write_text(TEST, encoding='utf-8')
        subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=c11', '-Wall', '-Wextra', '-Werror',
                        '-I', str(ROOT / 'xnu-overlay/bsd/net'), str(source), '-o', str(program)], check=True)
        subprocess.run([str(program)], check=True)
        header = (ROOT / 'xnu-overlay/bsd/net/b2l_wifi_air.h').read_text(encoding='utf-8')
        for i, (what, instead) in enumerate(BROKEN):
            assert header.count(what) == 1, what
            folder = pathlib.Path(tmp) / ('b%d' % i)
            folder.mkdir()
            (folder / 'b2l_wifi_air.h').write_text(header.replace(what, instead), encoding='utf-8')
            subprocess.run([*shlex.split(os.environ.get('CC', 'cc')), '-std=c11', '-Wall', '-Wextra', '-Wno-unused-parameter', '-I', str(folder),
                            str(source), '-o', str(program)], check=True)
            assert subprocess.run([str(program)], capture_output=True).returncode != 0, 'not noticed: ' + what


if __name__ == '__main__':
    main()
