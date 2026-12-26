#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Rounds 144, 145 and 149: the time iOS gets from the network is given to the PMIC's clock (B2LPlatformExpert.cpp,
setGMTTimeOfDay), the next start keeps it, and iOS's own clock goes on from the PMIC's, so that what timed kept on the disk
holds at the next start (b2l_data_volume.c, b2l_timed_pair.h), unless the PMIC's was set in between.

The functions are taken from the source as they are and run on a made-up clock and chip: the calendar follows what iOS
sets, the chip is written when it is 5 s off or more, after the mark on the disk, and never with a date from before the kernel was made."""
import os
import pathlib
import plistlib
import random
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
source = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LPlatformExpert.cpp').read_text(encoding='utf-8')
a = source.index('/*\n * Round 149: kern.monotonicclock_usecs goes on')
c = source.index('/*\n * Round 157: what iOS\'s clocks count from')
d = source.index('extern "C" uint32_t\nb2l_monotonic_seconds(void)')
body = source[c:source.index('\n}\n', c) + 3] + source[d:source.index('\n}\n', d) + 3] + source[a:source.index('\n}\n', source.index('B2LPlatformExpert::setGMTTimeOfDay(long secs)\n{')) + 3]
body = body.replace('B2LPlatformExpert::', '').replace('extern "C" int b2l_pmic_clock_set(int64_t seconds);', '').replace('extern "C" bool b2l_clock_moves(void);', '').replace('extern "C" ', 'static ')
for old, new in (('long\ngetGMTTimeOfDay(void)', 'static long long\ngetGMTTimeOfDay(void)'), ('return calendar ? (long)(', 'return calendar ? (long long)('),
                 ('void\nsetGMTTimeOfDay(long secs)', 'static void\nsetGMTTimeOfDay(long long secs)'), ('static bool read;', 'static int read;'),
                 ('read = true;', 'read = 1;')):
    assert body.count(old) == 1, old
    body = body.replace(old, new)

PROGRAM = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#define NSEC_PER_SEC 1000000000ull
#define USEC_PER_SEC 1000000ull
#define NSEC_PER_USEC 1000ull
#define B2L_BUILD_EPOCH 1798000000LL
#define B2L_RTC_FLOOR 1735689600
#define IOLog(...) ((void)0)
#define PE_parse_boot_argn(n, v, s) (*(v) = strcmp(n, "b2l_clock_kept") ? allowed : kept)
#define OSCompareAndSwap(a, b, p) (*(p) == (a) ? (*(p) = (b), 1) : 0)
typedef uint32_t UInt32;
static uint64_t uptime;                 /* ns */
static int64_t chip_at_start, b2l_rtc_counter, chip_is;
static uint64_t b2l_rtc_counter_at;
static int allowed = 1, kept = 1, chip_answers = 0, writes, marks, mark_kept = 1;
static bool b2l_clock_moves(void) { marks++; return mark_kept != 0; }
static uint64_t mach_absolute_time(void) { return uptime; }
static uint64_t mach_continuous_time(void) { return uptime; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static int64_t b2l_pmic_rtc_seconds(void) {
 if (!chip_at_start) return 0;          /* the chip was not read */
 b2l_rtc_counter = chip_at_start - 946684800; b2l_rtc_counter_at = uptime;
 return chip_at_start >= B2L_RTC_FLOOR ? chip_at_start : 0;
}
static int b2l_pmic_clock_set(int64_t s) { assert(!kept || marks == writes + 1); writes++; if (chip_answers == 0) chip_is = s - (int64_t)(uptime / NSEC_PER_SEC); return chip_answers; }
static void b2l_diag_record(const char *f, ...) { (void)f; }
#define S(n) ((uint64_t)(n) * NSEC_PER_SEC)
#define BUILT (B2L_BUILD_EPOCH - 946684800ull)
BODY
int main(int argc, char **argv) {
 (void)argv;
 uptime = S(3);
 if (argc > 1 && argv[1][0] == 'n') {   /* the next start: the chip has the date, and iOS's clock goes on from it */
  chip_at_start = 1798064700;
  assert(!b2l_clock_date_known() && b2l_clock_offset_usecs() == 0 && !b2l_clock_kept());
  assert(b2l_monotonic_usecs(uptime) == (BUILT + 3) * USEC_PER_SEC);    /* nobody has read the chip: from the kernel's date */
  assert(b2l_monotonic_seconds() == BUILT + 3);
  assert(getGMTTimeOfDay() == 1798064700);
  assert(b2l_clock_date_known() && b2l_clock_kept() && b2l_monotonic_usecs(uptime) == (1798064700 - 946684800) * 1000000ull);
  assert(b2l_monotonic_seconds() == 1798064700 - 946684800);
  assert(b2l_clock_offset_usecs() == 946684800000000);  /* CoreTime has it before timed gives one */
  uptime = S(60) + 7000;
  assert(b2l_monotonic_usecs(uptime) == (1798064757 - 946684800) * 1000000ull + 7);
  assert(b2l_clock_offset_usecs() == 946684800000000);
  assert(getGMTTimeOfDay() == 1798064757);
  setGMTTimeOfDay(1798064761);          /* 4 s off: left alone; iOS's clock does not move with the calendar */
  assert(writes == 0 && marks == 0 && getGMTTimeOfDay() == 1798064761 && b2l_clock_offset_usecs() == 946684804000000 - 7);
  mark_kept = 0; setGMTTimeOfDay(1798064752);
  assert(writes == 0 && marks == 1);    /* a mark that cannot be kept: nor is the chip set */
  mark_kept = 1; marks = 0; setGMTTimeOfDay(1798064752);
  assert(writes == 1 && getGMTTimeOfDay() == 1798064752);
  assert(b2l_monotonic_usecs(uptime) == (1798064757 - 946684800) * 1000000ull + 7);
  puts("the next start"); return 0;
 }
 if (argc > 1 && argv[1][0] == 'u') {   /* the chip was not read: a count from the kernel's date, never from the start */
  assert(getGMTTimeOfDay() == B2L_BUILD_EPOCH && !b2l_clock_date_known() && !b2l_clock_kept() && b2l_clock_offset_usecs() == 0);
  uptime = S(50);
  assert(b2l_monotonic_usecs(uptime) == (BUILT + 50) * USEC_PER_SEC && b2l_monotonic_seconds() == BUILT + 50);
  mark_kept = 0; setGMTTimeOfDay(1798064700);
  assert(!writes && marks == 1);        /* the next start would take this one's pairs for its own: no mark, no date */
  mark_kept = 1; marks = 0; setGMTTimeOfDay(1798064700);
  assert(writes == 1 && marks == 1 && chip_is == 1798064650);
  assert(b2l_monotonic_usecs(uptime) == (BUILT + 50) * USEC_PER_SEC);   /* and it does not jump */
  puts("a chip not read"); return 0;
 }
 if (argc > 1) {                        /* b2l_clock_kept=0: from the start of the phone, and the chip at 2 s, as in round 145 */
  kept = 0; chip_at_start = 1798064700;
  assert(getGMTTimeOfDay() == 1798064700 && !b2l_clock_kept() && b2l_monotonic_usecs(uptime) == 3000000);
  assert(b2l_clock_date_known() && b2l_clock_offset_usecs() == 1798064697000000);
  uptime = S(60); setGMTTimeOfDay(1798064758);
  assert(writes == 0); setGMTTimeOfDay(1798064755);
  assert(writes == 1 && !marks);
  puts("without"); return 0;
 }
 chip_at_start = 1550000000;            /* 2019, as this phone's was */
 assert(getGMTTimeOfDay() == B2L_BUILD_EPOCH);
 assert(!b2l_clock_date_known() && b2l_clock_offset_usecs() == 0);      /* the file's date is better than the build's */
 assert(!b2l_clock_kept() && b2l_monotonic_usecs(uptime) == BUILT * USEC_PER_SEC && b2l_monotonic_seconds() == BUILT);
 uptime = S(70);
 assert(getGMTTimeOfDay() == B2L_BUILD_EPOCH + 67);
 setGMTTimeOfDay(1700000000);           /* a date from before the kernel was made: not kept */
 assert(!writes && getGMTTimeOfDay() == B2L_BUILD_EPOCH + 67);
 allowed = 0; setGMTTimeOfDay(1798064700); allowed = 1;
 assert(!writes && getGMTTimeOfDay() == 1798064700);    /* b2l_rtc_set=0: the calendar alone */
 chip_answers = 5; setGMTTimeOfDay(1798064700);         /* no answer: tried again the next time */
 assert(writes == 1 && marks == 1);
 chip_answers = 0; setGMTTimeOfDay(1798064700);
 assert(writes == 2 && chip_is == 1798064700 - 70);
 uptime = S(3670); setGMTTimeOfDay(1798064700 + 3601);
 assert(writes == 2);
 setGMTTimeOfDay(1798064700 + 3610);
 assert(writes == 3 && getGMTTimeOfDay() == 1798064700 + 3610);
 for (int i = 0; i < 100; i++) setGMTTimeOfDay(1798064700 + 3610 + 5 * (i & 1) + 10 * i);
 assert(writes == 32);                  /* a program that sets it for ever */
 puts("the clock set"); return 0;
}
'''

PAIR = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "b2l_timed_pair.h"
static const uint8_t files[] = { FILES };       /* each: its length in three bytes, then itself */
int main(void) {
 /* a pair of this count, not after now, not from the count of a start, not a year old */
 assert(b2l_timed_pair_good(851379897, 851379897) && b2l_timed_pair_good(851379897, 851379897 + 86400 * 299));
 assert(!b2l_timed_pair_good(851379898, 851379897) && !b2l_timed_pair_good(301, 851379897) && !b2l_timed_pair_good(0, 100));
 assert(!b2l_timed_pair_good(851379897, 851379897 + 86400 * 300) && !b2l_timed_pair_good(UINT64_MAX, 851379897));
 for (size_t at = 0; at < sizeof(files);) {
  const size_t n = files[at] | files[at + 1] << 8 | files[at + 2] << 16;
  uint8_t *b = malloc(n ? n : 1); assert(b);    /* exactly as long: a byte more is a fault */
  memcpy(b, files + at + 3, n); at += 3 + n;
  printf("%llu\n", (unsigned long long)b2l_timed_pair_seconds(b, n));
  free(b);
 }
 return 0;
}
'''

with tempfile.TemporaryDirectory() as tmp:
    tmp = pathlib.Path(tmp)
    (tmp / 'clock.c').write_text(PROGRAM.replace('BODY', body), encoding='utf-8')
    exe = tmp / 'clock'
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(tmp / 'clock.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    subprocess.run([str(exe), 'next'], check=True)
    subprocess.run([str(exe), 'without'], check=True)
    subprocess.run([str(exe), 'unread'], check=True)

    # timed's file: the seconds of its pair, from property lists made here, and from the same with bytes changed or cut off
    # (nothing outside them is read: the sanitizers would say)
    whole = {'TDTF': plistlib.dumps({'a': 1.5}, fmt=plistlib.FMT_BINARY), 'TMLastRtcTime': 851379897.25, 'TMLastNtpFetchAttempt': 56.5,
             'TMVersionKey': 18, 'TMSystemTimeSet': True, 'TMAccessoryUnc_s': 1.7976931348623157e+308, 'HostUUID': 'x' * 36, 'BootUUID': 'y' * 36}
    lists = [(whole, 851379897), ({'TMLastRtcTime': 301.6980075}, 301), ({**whole, 'TMLastRtcTime': 0.25}, 0), ({**whole, 'TMLastRtcTime': -5.0}, 0),
             ({**whole, 'TMLastRtcTime': 7}, 0), ({'TMLastRtcTimes': 5.0}, 0), ({'a': {'TMLastRtcTime': 5.0}}, 0), ({}, 0), (['TMLastRtcTime', 5.0], 0),
             ({**whole, 'TMLastRtcTime': 1e300}, 2**64 - 1), ({'k%d' % i: 1.0 for i in range(20)}, 0), ({**whole, 'x': 'z' * 5000}, 0)]
    files = [(plistlib.dumps(d, fmt=plistlib.FMT_BINARY), want) for d, want in lists] + [(b'', 0), (b'bplist00', 0), (bytes(1084), 0),
             (plistlib.dumps(whole), 0)]
    good = files[0][0]
    pick = random.Random(149)
    broken = [good[:k] for k in range(0, len(good), 7)]
    for _ in range(600):
        b = bytearray(good)
        for _ in range(pick.randint(1, 4)):
            b[pick.choice((pick.randrange(len(b)), len(b) - 1 - pick.randrange(32), 8 + pick.randrange(40)))] = pick.randrange(256)
        broken.append(bytes(b))
    data = b''.join(len(b).to_bytes(3, 'little') + b for b in [f for f, _ in files] + broken)
    (tmp / 'pair.c').write_text(PAIR.replace('FILES', ','.join(map(str, data))), encoding='utf-8')
    exe = tmp / 'pair'
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I', str(ROOT / 'xnu-overlay/bsd/kern'), str(tmp / 'pair.c'), '-o', str(exe)], check=True)
    said = subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout.split()
    assert len(said) == len(files) + len(broken)
    assert [int(x) for x in said[:len(files)]] == [want for _, want in files], said[:len(files)]

# the chip is reached on its own turn, and by nobody with the calendar's lock: XNU calls this after the time is set
mali = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LMali.cpp').read_text(encoding='utf-8')
f = mali[mali.index('\nb2l_pmic_clock_set(int64_t seconds)\n{'):]
f = f[:f.index('\n}\n')]
assert f.index('b2l_pmic_take()') < f.index('b2l_rtc_set(') < f.index('b2l_pmic_drop(true)')

# timed's file: looked at once /private/var is there, before any program, never made nor followed, and only with a date
volume = (ROOT / 'xnu-overlay/bsd/kern/b2l_data_volume.c').read_text(encoding='utf-8')
def part(start):
    f = volume[volume.index(start):]
    return f[:f.index('\n}\n')]
f = part('\nb2l_timed_cache_look(vfs_context_t ctx)\n{')
assert f.index('if (!b2l_clock_date_known())') < f.index('return;') < f.index('moved = b2l_clock_file(B2L_CLOCK_MOVED, &mark, 1, false, ctx) == 1;')
assert f.index('if (b2l_clock_kept() && !moved) {') < f.index('b2l_timed_pair_good(then, now)') < f.index('b2l_clock_file_empty(B2L_TIMED_CACHE, ctx);')
# the mark goes only after the file it speaks of
assert f.index('b2l_clock_file_empty(B2L_TIMED_CACHE, ctx);') < f.index('if (moved && (error == 0 || error == ENOENT)) {') < f.index('b2l_clock_file_empty(B2L_CLOCK_MOVED, ctx);')
f = part('\nb2l_clock_file_empty(const char *path, vfs_context_t ctx)\n{')
assert f.index('vnode_open(path, FWRITE, 0, VNODE_LOOKUP_NOFOLLOW') < f.index('VATTR_SET(&va, va_data_size, 0);') < \
    f.index('vnode_isreg(vp) ? vnode_setattr(vp, &va, ctx)') < f.index('vnode_close(')
assert 'O_CREAT' not in f and f.count('vnode_close(') == 1
f = part('\nb2l_clock_file(const char *path, void *bytes, int n, bool write, vfs_context_t ctx)\n{')
assert f.index('vn_rdwr(') < f.index('F_FULLFSYNC') < f.index('done = n - resid;') < f.index('vnode_close(vp, mode, ctx) == 0 ? done : -1')
f = part('\nb2l_data_volume_mount(void)\n{')
assert f.index('kernel_mount(') < f.rindex('return;') < f.index('b2l_timed_cache_look(ctx);') and f.count('b2l_timed_cache_look') == 1
diag = (ROOT / 'xnu-overlay/bsd/kern/b2l_diag.c').read_text(encoding='utf-8')
f = diag[diag.index('\nb2l_sysctl_monotonicclock_offset SYSCTL_HANDLER_ARGS'):]
f = f[:f.index('\n}\n')]
assert f.index('if (value == 0) value = b2l_clock_offset_usecs();') < f.index('SYSCTL_OUT(')
print('the clock: what iOS sets, what the PMIC is told, the next start PASS')
