#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Rounds 144 and 145: the time iOS gets from the network is given to the PMIC's clock (B2LPlatformExpert.cpp,
setGMTTimeOfDay), and the next start keeps it (b2l_data_volume.c empties timed's file of the start before).

The functions are taken from the source as they are and run on a made-up clock and chip: the calendar follows what iOS
sets, the chip is written when it is 2 s off or more and never with a date from before the kernel was made."""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
source = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LPlatformExpert.cpp').read_text(encoding='utf-8')
a = source.index('/* The calendar less the time since the start')
body = source[a:source.index('\n}\n', source.index('B2LPlatformExpert::setGMTTimeOfDay(long secs)\n{')) + 3]
body = body.replace('B2LPlatformExpert::', '').replace('extern "C" int b2l_pmic_clock_set(int64_t seconds);', '').replace('extern "C" ', 'static ')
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
#define NSEC_PER_SEC 1000000000ull
#define NSEC_PER_USEC 1000ull
#define B2L_BUILD_EPOCH 1798000000LL
#define B2L_RTC_FLOOR 1735689600
#define IOLog(...) ((void)0)
#define PE_parse_boot_argn(n, v, s) (*(v) = allowed)
#define OSCompareAndSwap(a, b, p) (*(p) == (a) ? (*(p) = (b), 1) : 0)
typedef uint32_t UInt32;
static uint64_t uptime;                 /* ns */
static int64_t chip_at_start, b2l_rtc_counter, chip_is;
static uint64_t b2l_rtc_counter_at;
static int allowed = 1, chip_answers = 0, writes;
static uint64_t mach_absolute_time(void) { return uptime; }
static uint64_t mach_continuous_time(void) { return uptime; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static int64_t b2l_pmic_rtc_seconds(void) {
 b2l_rtc_counter = chip_at_start - 946684800; b2l_rtc_counter_at = uptime;
 return chip_at_start >= B2L_RTC_FLOOR ? chip_at_start : 0;
}
static int b2l_pmic_clock_set(int64_t s) { writes++; if (chip_answers == 0) chip_is = s - (int64_t)(uptime / NSEC_PER_SEC); return chip_answers; }
static void b2l_diag_record(const char *f, ...) { (void)f; }
#define S(n) ((uint64_t)(n) * NSEC_PER_SEC)
BODY
int main(int argc, char **argv) {
 (void)argv;
 uptime = S(3);
 if (argc > 1) {                        /* the next start: the chip has the date */
  chip_at_start = 1798064700;
  assert(!b2l_clock_date_known() && b2l_clock_offset_usecs() == 0);
  assert(getGMTTimeOfDay() == 1798064700);
  /* the date is good: timed's file goes, and CoreTime has the offset before timed gives one */
  assert(b2l_clock_date_known() && b2l_clock_offset_usecs() == 1798064697000000);
  uptime = S(60);
  assert(b2l_clock_offset_usecs() == 1798064697000000);
  assert(getGMTTimeOfDay() == 1798064757);
  setGMTTimeOfDay(1798064758);          /* 1 s off: left alone */
  assert(writes == 0 && getGMTTimeOfDay() == 1798064758);
  setGMTTimeOfDay(1798064755);
  assert(writes == 1 && getGMTTimeOfDay() == 1798064755);
  puts("the next start"); return 0;
 }
 chip_at_start = 1550000000;            /* 2019, as this phone's was */
 assert(getGMTTimeOfDay() == B2L_BUILD_EPOCH);
 assert(!b2l_clock_date_known() && b2l_clock_offset_usecs() == 0);      /* the file's date is better than the build's */
 uptime = S(70);
 assert(getGMTTimeOfDay() == B2L_BUILD_EPOCH + 67);
 setGMTTimeOfDay(1700000000);           /* a date from before the kernel was made: not kept */
 assert(!writes && getGMTTimeOfDay() == B2L_BUILD_EPOCH + 67);
 allowed = 0; setGMTTimeOfDay(1798064700); allowed = 1;
 assert(!writes && getGMTTimeOfDay() == 1798064700);    /* b2l_rtc_set=0: the calendar alone */
 chip_answers = 5; setGMTTimeOfDay(1798064700);         /* no answer: tried again the next time */
 assert(writes == 1);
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

with tempfile.TemporaryDirectory() as tmp:
    tmp = pathlib.Path(tmp)
    (tmp / 'clock.c').write_text(PROGRAM.replace('BODY', body), encoding='utf-8')
    exe = tmp / 'clock'
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + ['-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    str(tmp / 'clock.c'), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
    subprocess.run([str(exe), 'again'], check=True)

# the chip is reached on its own turn, and by nobody with the calendar's lock: XNU calls this after the time is set
mali = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LMali.cpp').read_text(encoding='utf-8')
f = mali[mali.index('\nb2l_pmic_clock_set(int64_t seconds)\n{'):]
f = f[:f.index('\n}\n')]
assert f.index('b2l_pmic_take()') < f.index('b2l_rtc_set(') < f.index('b2l_pmic_drop(true)')

# timed's file: emptied once /private/var is there, before any program, never made nor followed, and only with a date
volume = (ROOT / 'xnu-overlay/bsd/kern/b2l_data_volume.c').read_text(encoding='utf-8')
f = volume[volume.index('\nb2l_timed_cache_forget(vfs_context_t ctx)\n{'):]
f = f[:f.index('\n}\n')]
assert f.index('if (!b2l_clock_date_known())') < f.index('return;') < f.index('vnode_open(B2L_TIMED_CACHE, FWRITE, 0, VNODE_LOOKUP_NOFOLLOW')
assert f.index('VATTR_SET(&va, va_data_size, 0);') < f.index('vnode_isreg(vp) ? vnode_setattr(vp, &va, ctx)') < f.index('vnode_close(')
assert 'O_CREAT' not in f and f.count('vnode_close(') == 1
f = volume[volume.index('\nb2l_data_volume_mount(void)\n{'):]
f = f[:f.index('\n}\n')]
assert f.index('kernel_mount(') < f.rindex('return;') < f.index('b2l_timed_cache_forget(ctx);') and f.count('b2l_timed_cache_forget') == 1
diag = (ROOT / 'xnu-overlay/bsd/kern/b2l_diag.c').read_text(encoding='utf-8')
f = diag[diag.index('\nb2l_sysctl_monotonicclock_offset SYSCTL_HANDLER_ARGS'):]
f = f[:f.index('\n}\n')]
assert f.index('if (value == 0) value = b2l_clock_offset_usecs();') < f.index('SYSCTL_OUT(')
print('the clock: what iOS sets, what the PMIC is told, the next start PASS')
