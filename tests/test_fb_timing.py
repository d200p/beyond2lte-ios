#!/usr/bin/env python3
"""Exercise actual framebuffer timing counters, including concurrent copies."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

repo = Path(__file__).resolve().parents[1]
source = (repo / 'xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp').read_text()
start = source.index('static uint64_t b2l_fb_swap_count')
body = source[start:source.index('static uint64_t\nb2l_probe_hash', start)]
# The fork's runCopy times the whole queued job once; the S10 merge feeds that
# elapsed time to the same B2L FRAMES copy counters.
assert 'if (copies) b2l_fb_copy_note(ticks);' in source
pre = r'''
#include <cassert>
#include <cstdint>
#include <thread>
#include <cstdio>
#include <cstring>
#include <cstdarg>
constexpr uint64_t NSEC_PER_SEC = 1000000000, NSEC_PER_MSEC = 1000000;
#include "b2l_pace.h"
#include "b2l_answer.h"
struct b2l_fb_picture { uint64_t from, chains; };
static const b2l_fb_picture nothing = {};       /* no chain: tests/test_pace.py */
static uint64_t now;
static uint64_t mach_absolute_time() { return now; }
static void nanoseconds_to_absolutetime(uint64_t ns, uint64_t *ticks) { *ticks = ns; }
static void absolutetime_to_nanoseconds(uint64_t ticks, uint64_t *ns) { *ns = ticks; }
struct IOSimpleLock { int held; };
static void IOSimpleLockLock(IOSimpleLock *l) { assert(!l->held); l->held = 1; }
static void IOSimpleLockUnlock(IOSimpleLock *l) { assert(l->held); l->held = 0; }
static IOSimpleLock *b2l_fb_answer_lock;
static IOSimpleLock answers;
/* While a finger is waited for: 7 of 10 ms in the app, 2 in the kernel, on the fast cores but for the last tenth. */
static unsigned snapshots, recorded;
static char record[4][256];
extern "C" void b2l_use_snapshot(struct b2l_use *u) {
    assert(!answers.held); snapshots++;
    *u = {}; u->main_user = now / 10 * 7; u->main_system = now / 10 * 2; u->main_kind[0] = now / 10 * 8; u->main_kind[1] = now / 10;
    u->ui = now; u->server = now / 10; u->all = now * 2; u->faults = now / 1000000; u->mach = 3 * u->faults; u->bsd = 2 * u->faults;
}
static unsigned watched;
extern "C" void b2l_answer_watch(void) { assert(!answers.held); watched++; }
extern "C" uint64_t b2l_fb_answer_still(void);
__attribute__((format(printf, 1, 2))) static void b2l_diag_record(const char *f, ...) {
    va_list a; va_start(a, f); assert(!answers.held);
    const int n = vsnprintf(record[recorded++ % 4], sizeof(record[0]), f, a); va_end(a);
    assert(n > 0 && n < 250);
}
'''
post = r'''
int main() {
    uint64_t out[7];
    now = 10; b2l_fb_swap_note(&nothing); b2l_fb_copy_note(40);
    now += 3000000000; b2l_fb_swap_note(&nothing);
    b2l_fb_swap_snapshot(out);
    assert(out[0] == 2 && out[1] == 3000000000 && out[2] == 1 && out[3] == now);
    assert(out[4] == 1 && out[5] == 40 && out[6] == 40);
    b2l_fb_swap_snapshot(out);
    assert(!out[1] && !out[6] && out[0] == 2 && out[4] == 1 && out[5] == 40);
    std::thread workers[4];
    for (unsigned i = 0; i < 4; i++) workers[i] = std::thread([] {
        for (unsigned n = 0; n < 1000; n++) b2l_fb_copy_note(17);
    });
    for (auto &worker : workers) worker.join();
    b2l_fb_swap_snapshot(out);
    assert(out[0] == 2 && out[4] == 4001 && out[5] == 68040 && out[6] == 17);
    /* round 141: nothing without a lock, nothing before a finger */
    struct b2l_answer told;
    b2l_fb_answer_finger(0); b2l_fb_swap_note(&nothing);
    assert(!snapshots && !b2l_fb_answer_tell(&told) && !watched && !b2l_fb_answer_still());
    b2l_fb_answer_lock = &answers;
    now = 100000000000; b2l_fb_swap_note(&nothing); assert(!snapshots);
    b2l_fb_answer_finger(1); assert(!snapshots && !watched && !b2l_fb_answer_still());
    b2l_fb_answer_finger(0); assert(snapshots == 1 && watched == 1 && b2l_fb_answer_still() == 1);
    now += 20000000; b2l_fb_swap_note(&nothing); now += 16000000; b2l_fb_swap_note(&nothing); assert(snapshots == 3 && !recorded);
    now += 60000000; assert(b2l_fb_answer_still() == 60000000); now += 250000000; b2l_fb_swap_note(&nothing);
    assert(snapshots == 4 && recorded == 2);
    assert(!strcmp(record[0], "B2L ANSWER: 310 ms without a picture, 36 ms after the finger left: SpringBoard's main thread 217 ms in the app "
        "and 62 in the kernel (fast cores 248, the others 31), 310 faults, 930 Mach calls, 620 others\n"));
    assert(!strcmp(record[1], "B2L ANSWER: meanwhile all of SpringBoard 310 ms, backboardd 31, everything 620\n"));
    assert(!b2l_fb_answer_tell(&told));         /* its second is not over */
    now += 700000000; assert(!b2l_fb_answer_still());
    assert(b2l_fb_answer_tell(&told) && told.looked == 1 && told.classes[B2L_ANSWER_STUCK] == 1 && told.first_worst == 20000000);
    b2l_fb_swap_note(&nothing); assert(snapshots == 4 && !b2l_fb_answer_tell(&told));
    /* no more than so many lines a boot; the counts go on */
    for (unsigned i = 0; i < 500; i++) { b2l_fb_answer_finger(0); now += 150000000; b2l_fb_swap_note(&nothing); }
    assert(recorded == 2 * B2L_ANSWER_LINES);
    b2l_fb_answer_finger(1); assert(b2l_fb_answer_tell(&told) && told.looked == 500 && told.classes[B2L_ANSWER_LONG] == 500);
    puts("Framebuffer timing: frame gaps and copy elapsed time stay separate, interval maxima reset, concurrent totals retained");
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-fb-timing-') as temporary:
    root = Path(temporary)
    c, exe = root / 'test.cpp', root / 'test'
    c.write_text(pre + body + post)
    subprocess.run(shlex.split(os.environ.get('CXX', 'clang++')) +
                   ['-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
                    '-I', str(repo / 'xnu-overlay/iokit/Kernel/arm'),
                    '-pthread', '-fsanitize=address,undefined', str(c), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
