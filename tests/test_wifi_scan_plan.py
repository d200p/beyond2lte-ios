#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 134: the scan iOS asks for does not wait behind our own asks, and is the scan it asked for.

Boot 134, the fourth try with a car. For CarPlay iOS asked for a scan of one channel, 40 ms on it. It got the
scan 23 s later (of the 30 CarPlay gives the whole thing): the phone had just left the network of home, the
station side was asking for that network again by itself, five joins of about 5 s one right after the other, and
in the thread that asks the radio a join goes before a scan. And the scan it got was one of every channel.

Two things are run here on a host.

The decisions of xnu-overlay/bsd/net/b2l_wifi_scan_plan.h: a frequency as the firmware's sixteen bits; the list
of channels (given only when every channel named is the radio's and there are no more than 32); the time on each;
when a scan with a list is done once more on every channel.

And the thread that asks the radio, xnu-overlay/bsd/net/b2l_hakios_sta.c itself, one turn of its loop at a time:
a join the station side asks for again by itself lets a scan that waits go first, twice in a row at most; any
other join goes first as before (iOS's own, the standing one when the radio is turned on, the fallback); and
what "somebody waits" means to a join under way. Then boot 134's order of events with the round's
rules: the scan asked while our join is under way is the next thing the radio does.

Round 149 (boot 157): a request that what is known already answers (type 3, each step of an auto-join) is answered
from the last scan's networks on the channels it names, without the radio: 295 times in 3 h 48 min it was a scan of
2.6 s. Not when nothing has been scanned since the radio came on, nor when a list of every channel is asked for more
than 20 s after the last scan. And a list of channels that hears nobody is done once more three times in a boot.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
NET = ROOT / 'xnu-overlay/bsd/net'
STUBS = ['kern/clock.h', 'mach/mach_time.h', 'kern/kalloc.h', 'kern/locks.h', 'kern/sched_prim.h', 'kern/thread.h', 'libkern/libkern.h', 'mach/mach_types.h',
         'sys/errno.h', 'sys/systm.h']

PLAN = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_wifi_scan_plan.h"

int main(void) {
    /* a frequency as a chanspec: the channel, 20 MHz wide (0x1000), 5 GHz (0xc000) or 2.4 (nothing) */
    assert(b2l_wifi_scan_chanspec(2412) == 0x1001 && b2l_wifi_scan_chanspec(2437) == 0x1006);
    assert(b2l_wifi_scan_chanspec(2472) == 0x100d && b2l_wifi_scan_chanspec(2484) == 0x100e);
    assert(b2l_wifi_scan_chanspec(5180) == 0xd024 && b2l_wifi_scan_chanspec(5280) == 0xd038);
    assert(b2l_wifi_scan_chanspec(5500) == 0xd064 && b2l_wifi_scan_chanspec(5745) == 0xd095);
    assert(b2l_wifi_scan_chanspec(5825) == 0xd0a5);
    /* not a channel of this radio's: between channels, below, above, 6 GHz, nothing */
    static const unsigned none[] = { 0, 1, 2407, 2411, 2413, 2477, 2483, 2485, 4915, 5000, 5175, 5182, 5830, 5955, 6115, 65535 };
    for (unsigned i = 0; i < sizeof(none) / sizeof(none[0]); i++) assert(b2l_wifi_scan_chanspec(none[i]) == 0);
    /* every channel the station side says the radio has is one */
    for (unsigned c = 1; c <= 13; c++) assert(b2l_wifi_scan_chanspec(2407 + 5 * c) == (0x1000 | c));
    static const unsigned five[] = { 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140,
                                     149, 153, 157, 161, 165 };
    for (unsigned i = 0; i < 24; i++) assert(b2l_wifi_scan_chanspec(5000 + 5 * five[i]) == (0xd000 | five[i]));

    uint16_t out[40];
    /* CarPlay's scan: one channel */
    const uint16_t one[] = { 5745 };
    memset(out, 0xee, sizeof(out));
    assert(b2l_wifi_scan_plan(one, 1, out, 32) == 1 && out[0] == 0xd095 && out[1] == 0xeeee);
    /* a few, one of them named twice */
    const uint16_t few[] = { 2412, 2437, 5180, 2437, 2462, 5180 };
    assert(b2l_wifi_scan_plan(few, 6, out, 32) == 4 && out[0] == 0x1001 && out[1] == 0x1006 && out[2] == 0xd024 &&
        out[3] == 0x100b);
    /* none named, one that is not the radio's, more than there is room for: every channel */
    assert(b2l_wifi_scan_plan(few, 0, out, 32) == 0);
    const uint16_t odd[] = { 2412, 5955, 2437 };
    assert(b2l_wifi_scan_plan(odd, 3, out, 32) == 0);
    uint16_t all[37];
    for (unsigned c = 1; c <= 13; c++) all[c - 1] = (uint16_t)(2407 + 5 * c);
    for (unsigned i = 0; i < 24; i++) all[13 + i] = (uint16_t)(5000 + 5 * five[i]);
    assert(b2l_wifi_scan_plan(all, 37, out, 40) == 0);          /* the whole of it, as iOS's first scan names it */
    assert(b2l_wifi_scan_plan(all, 32, out, 40) == 32 && out[31] == (0xd000 | five[18]));
    assert(b2l_wifi_scan_plan(all, 33, out, 40) == 0);
    assert(b2l_wifi_scan_plan(all, 5, out, 4) == 0 && b2l_wifi_scan_plan(all, 4, out, 4) == 4);   /* the caller's room */
    /* (the same 32 with every one named twice is still 32) */
    uint16_t twice[64];
    for (unsigned i = 0; i < 64; i++) twice[i] = all[i / 2];
    assert(b2l_wifi_scan_plan(twice, 64, out, 32) == 32);

    /* the time on each channel: iOS's, between 80 and 200 ms; none asked: the firmware's own */
    assert(b2l_wifi_scan_dwell(0) == 0 && b2l_wifi_scan_dwell(1) == 80 && b2l_wifi_scan_dwell(40) == 80);
    assert(b2l_wifi_scan_dwell(80) == 80 && b2l_wifi_scan_dwell(110) == 110 && b2l_wifi_scan_dwell(200) == 200);
    assert(b2l_wifi_scan_dwell(201) == 200 && b2l_wifi_scan_dwell(65535) == 200);
    /* the list in the request: whole words */
    assert(b2l_wifi_scan_plan_bytes(0) == 0 && b2l_wifi_scan_plan_bytes(1) == 4 && b2l_wifi_scan_plan_bytes(2) == 4);
    assert(b2l_wifi_scan_plan_bytes(3) == 8 && b2l_wifi_scan_plan_bytes(32) == 64);
    /* once more on every channel: a list that heard nothing while no list has been seen to work */
    assert(b2l_wifi_scan_plan_again(1, 0, 0, 0) == 1 && b2l_wifi_scan_plan_again(1, 0, 1, 0) == 0);
    assert(b2l_wifi_scan_plan_again(1, 3, 0, 0) == 0 && b2l_wifi_scan_plan_again(0, 0, 0, 0) == 0);
    /* ... three times in a boot (round 149), not for ever where there is nobody to hear */
    assert(b2l_wifi_scan_plan_again(24, 0, 0, 2) == 1 && b2l_wifi_scan_plan_again(24, 0, 0, 3) == 0);
    /* round 149: what was heard before answers a step of an auto-join, however old (iOS drops what is too old) */
    const uint64_t s = 1000000000ull;
    assert(b2l_wifi_scan_known(1, 24, 37, 100 * s, 99 * s) && b2l_wifi_scan_known(1, 24, 37, 9000 * s, 10 * s));
    assert(b2l_wifi_scan_known(1, 1, 37, 100 * s, 99 * s));
    /* ... never a request that wants a scan, nor with nothing scanned yet */
    assert(!b2l_wifi_scan_known(0, 24, 37, 100 * s, 99 * s) && !b2l_wifi_scan_known(0, 0, 37, 100 * s, 99 * s));
    assert(!b2l_wifi_scan_known(1, 24, 37, 100 * s, 0) && !b2l_wifi_scan_known(1, 0, 37, 100 * s, 0));
    /* ... and every channel (named one by one, or none named) only for 20 s */
    assert(b2l_wifi_scan_known(1, 37, 37, 100 * s, 80 * s) && !b2l_wifi_scan_known(1, 37, 37, 100 * s + 1, 80 * s));
    assert(b2l_wifi_scan_known(1, 0, 37, 100 * s, 80 * s) && !b2l_wifi_scan_known(1, 0, 37, 101 * s, 80 * s));
    puts("ok");
    return 0;
}
'''

QUEUE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* XNU's errno values (bsd/sys/errno.h), whatever the host's own are */
#undef ENOENT
#undef ENXIO
#undef ENOMEM
#undef ENETDOWN
#undef ECONNRESET
#undef EAUTH
#define ENOENT 2
#define ENXIO 6
#define ENOMEM 12
#define ENETDOWN 50
#define ECONNRESET 54
#define EAUTH 80
#define bzero(p, n) memset((p), 0, (n))
#ifndef __unused
#define __unused __attribute__((unused))
#endif
#define Z_WAITOK 0
#define Z_ZERO 1
#define kalloc_data(n, f) calloc(1, (n))
#define kfree_data(p, n) free(p)
#undef KERN_SUCCESS
#define KERN_SUCCESS 0
typedef int lck_grp_t;
typedef struct { int held; } lck_mtx_t;
typedef void *event_t;
typedef int wait_result_t;
typedef int *test_thread_t;             /* (a host may have a thread_t of its own) */
#define thread_t test_thread_t
#define LCK_GRP_DECLARE(n, s) lck_grp_t n __attribute__((unused))
#define LCK_MTX_DECLARE(n, g) lck_mtx_t n
#define LCK_SLEEP_DEFAULT 0
#define THREAD_UNINT 0
static void lck_mtx_lock(lck_mtx_t *m) { assert(!m->held); m->held = 1; }
static void lck_mtx_unlock(lck_mtx_t *m) { assert(m->held); m->held = 0; }
static void thread_wakeup(event_t e) { (void)e; }
static void thread_deallocate(thread_t t) { (void)t; }
/*
 * The thread: its function is kept, and main() runs it once the station side is there. It never returns: when it
 * has nothing to do it sleeps, and while it sleeps the rest of the kernel takes its next step (step(), below):
 * what the thread did since the last one is checked, and new things are asked. The last step ends the test.
 */
static void (*thread_fn)(void *, wait_result_t);
static void step(void);
static int kernel_thread_start(void (*fn)(void *, wait_result_t), void *arg, thread_t *out) {
    static int it;
    (void)arg; assert(!thread_fn); thread_fn = fn; *out = &it; return KERN_SUCCESS;
}
static wait_result_t lck_mtx_sleep(lck_mtx_t *m, int a, event_t e, int i) {
    (void)a; (void)e; (void)i;
    assert(m->held);
    m->held = 0;
    step();
    assert(!m->held);
    m->held = 1;
    return 0;
}
static uint64_t clock_ns = 1000000000000ull;
static uint64_t mach_continuous_time(void) { return clock_ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
#define KERNEL 1
#include "b2l_hakios_sta.c"
void thread_set_thread_name(thread_t thread, const char *name) { (void)thread; assert(!strcmp(name, "wifi-station")); }

/* What the thread did, in order: S a scan, J a join (j: of the network named "again"), L a leave, P power. */
static char did[64];
static unsigned did_n;
static void note(char c) { assert(did_n + 1 < sizeof(did)); did[did_n++] = c; did[did_n] = 0; }
static struct hakios_sta_join home, car;
static struct hakios_sta_scan anything;
/* ... and what each call does while it is under way (the rest of the kernel does not stand still) */
static unsigned scans_asked_in_scan, joins_fail, rejoin_asks, scan_asked_in_join;
static bool waiting_seen_in_join, waiting_seen_in_scan;
static int events[4];

void hakios_apple80211_event(enum hakios_sta_event event, int status) { (void)status; events[event]++; }
static int op_power(bool on) { (void)on; note('P'); return 0; }
static int op_scan(const struct hakios_sta_scan *what) {
    (void)what;
    note('S');
    waiting_seen_in_scan = hakios_sta_waiting();
    if (scans_asked_in_scan) { scans_asked_in_scan--; assert(!hakios_sta_ask_scan(&anything)); }
    return 0;
}
static const uint16_t on_air[] = { 2412, 5180, 5745 };
static void op_heard(void (*each)(const struct hakios_sta_bss *bss, void *context), void *context) {
    static struct hakios_sta_bss one;
    for (unsigned i = 0; i < 3; i++) { one.frequency = on_air[i]; each(&one, context); }
}
static struct hakios_sta_scan step_of_join, whole_list;        /* round 149: what is known already will do */
static unsigned in_list(void) {
    static struct hakios_sta_bss one;
    unsigned n = 0;
    while (hakios_sta_heard(n, &one)) n++;
    return n;
}
static int op_join(const struct hakios_sta_join *what) {
    note(what->ssid[0] == 'h' ? 'j' : 'J');
    if (scan_asked_in_join) { scan_asked_in_join--; assert(!hakios_sta_ask_scan(&anything)); }
    waiting_seen_in_join = hakios_sta_waiting();
    if (joins_fail) {
        joins_fail--;
        /* the station side, as b2l_wifi_sta.c: the network of home, heard but not joined, is asked for again at once */
        if (rejoin_asks) { rejoin_asks--; assert(!hakios_sta_ask_join_again(&home)); }
        return what->ssid[0] == 'h' ? 60 : EAUTH;
    }
    return 0;
}
static int op_leave(void) { note('L'); return 0; }
static void op_state(struct hakios_sta_state *state) { memset(state, 0, sizeof(*state)); state->phase = HAKIOS_STA_IDLE; }
static unsigned op_channels(struct hakios_sta_channel *channels, unsigned most) {
    assert(most >= 37); memset(channels, 0, 37 * sizeof(*channels)); return 37;
}
static const struct hakios_sta_ops ops = { .power = op_power, .scan = op_scan, .heard = op_heard, .join = op_join,
                                           .leave = op_leave, .state = op_state, .channels = op_channels };

/* The thread has nothing to do: what it did since the last step. */
static void expect(const char *order) {
    assert(!sta_lock.held && !hakios_sta_waiting());
    if (strcmp(did, order)) { printf("did \"%s\", not \"%s\"\n", did, order); assert(0); }
    did_n = 0; did[0] = 0;
}

static void step(void) {
    static unsigned n;
    switch (n++) {
    case 0:
        expect("");
        /* as ever: a join anybody asks for goes before a scan */
        assert(!hakios_sta_ask_scan(&anything) && hakios_sta_waiting() && !hakios_sta_waiting_for_link());
        /* (a scan is not something that wants the link itself; a join is, b2l_wifi_air.h) */
        assert(!hakios_sta_ask_join(&car) && hakios_sta_waiting() && hakios_sta_waiting_for_link());
        /* (nor is a join the station side asks for again by itself: the scan goes before that one) */
        assert(!hakios_sta_ask_join_again(&home) && hakios_sta_waiting() && !hakios_sta_waiting_for_link());
        assert(!hakios_sta_ask_join(&car) && hakios_sta_waiting_for_link());
        return;
    case 1:
        expect("JS");
        /* ... and so does the standing network's own first join (the private record's, at the start) */
        assert(!hakios_sta_ask_scan(&anything) && !hakios_sta_ask_join_standing(&home));
        return;
    case 2:
        expect("jS");
        /* round 134: asked for again by the station side: a scan that waits goes first */
        assert(!hakios_sta_ask_join_again(&home) && !hakios_sta_ask_scan(&anything));
        return;
    case 3:
        expect("Sj");
        assert(!hakios_sta_ask_scan(&anything) && !hakios_sta_ask_join_again(&home));
        return;
    case 4:
        expect("Sj");
        /* nothing else waits: it is done at once */
        assert(!hakios_sta_ask_join_again(&home));
        return;
    case 5:
        expect("j");
        /* scans that keep coming (each asks for the next): two go first, then the join has its turn */
        assert(!hakios_sta_ask_join_again(&home) && !hakios_sta_ask_scan(&anything));
        scans_asked_in_scan = 3;
        return;
    case 6:
        expect("SSjSS");
        assert(!scans_asked_in_scan);
        /* the count starts anew with each ask */
        assert(!hakios_sta_ask_join_again(&home) && !hakios_sta_ask_scan(&anything));
        scans_asked_in_scan = 1;
        return;
    case 7:
        expect("SSj");
        /* iOS asks for a network while ours waits: its join takes the place, and goes before the scan */
        assert(!hakios_sta_ask_join_again(&home) && !hakios_sta_ask_scan(&anything) && !hakios_sta_ask_join(&car));
        return;
    case 8:
        expect("JS");
        /* a leave drops ours, and the next join asked is nobody's "again" */
        assert(!hakios_sta_ask_join_again(&home) && !hakios_sta_ask_leave() && !hakios_sta_ask_scan(&anything));
        return;
    case 9:
        expect("LS");
        assert(!hakios_sta_ask_join(&car) && !hakios_sta_ask_scan(&anything));
        return;
    case 10:
        expect("JS");
        assert(!hakios_sta_ask_join_standing(&home));
        return;
    case 11:
        expect("j");
        /* power off drops everything, and nothing can be asked; on again, the standing network's join is the
         * boundary's own and goes first */
        assert(!hakios_sta_ask_join_again(&home) && !hakios_sta_ask_scan(&anything) && !hakios_sta_ask_power(false));
        assert(hakios_sta_ask_join_again(&home) == ENETDOWN);
        return;
    case 12:
        expect("P");
        assert(!hakios_sta_ask_power(true));
        return;
    case 13:
        expect("Pj");
        assert(!hakios_sta_ask_power(false) && !hakios_sta_ask_power(true) && !hakios_sta_ask_scan(&anything));
        return;
    case 14:
        expect("PjS");
        /* a join of iOS's that fails brings the standing network back (the fallback): that one goes first too */
        assert(!hakios_sta_ask_join(&car) && !hakios_sta_ask_scan(&anything));
        joins_fail = 1;
        return;
    case 15:
        expect("JjS");
        /* what a call under way sees: nothing waits ... */
        assert(!hakios_sta_ask_join_again(&home));
        return;
    case 16:
        expect("j");
        assert(!waiting_seen_in_join);
        /* ... or something does */
        assert(!hakios_sta_ask_join_again(&home));
        scan_asked_in_join = 1;
        return;
    case 17:
        expect("jS");
        assert(waiting_seen_in_join && !waiting_seen_in_scan);
        /*
         * Boot 134 with this round's rules. The network of home is lost; the station side asks for it again; while
         * that join is under way iOS asks for a scan (CarPlay's). The join sees that somebody waits and ends, not
         * heard, and the next ask is owed, not made (b2l_wifi_sta.c): the scan is the next thing done. Before, five
         * joins went ahead of it.
         */
        assert(!hakios_sta_ask_join_again(&home));
        scan_asked_in_join = 1; joins_fail = 1; rejoin_asks = 0;
        return;
    case 18:
        expect("jS");
        /* ... and where the network is heard but the join fails, so that the station side asks again at once: the
         * scan asked meanwhile still goes before the next of ours */
        assert(!hakios_sta_ask_join_again(&home));
        scan_asked_in_join = 1; joins_fail = 3; rejoin_asks = 3;
        return;
    case 19:
        expect("jSjjj");
        assert(!joins_fail && !rejoin_asks);
        /* (every scan and every join above was told to iOS as done) */
        assert(events[HAKIOS_STA_SCAN_DONE] == 18 && events[HAKIOS_STA_JOIN_DONE] == 21);
        assert(in_list() == 3);
        /* round 149: half a minute later, a step of an auto-join asks what is known on two channels: told at once,
         * those two networks, and the radio does nothing */
        clock_ns += 30 * 1000000000ull;
        assert(!hakios_sta_ask_scan(&step_of_join));
        return;
    case 20:
        expect("");
        assert(events[HAKIOS_STA_SCAN_DONE] == 19 && in_list() == 2);
        /* every channel, for a list to show: too long ago, a scan */
        assert(!hakios_sta_ask_scan(&whole_list));
        return;
    case 21:
        expect("S");
        assert(events[HAKIOS_STA_SCAN_DONE] == 20 && in_list() == 3);
        /* ... and once more 19 s later: that scan's */
        clock_ns += 19 * 1000000000ull;
        assert(!hakios_sta_ask_scan(&whole_list));
        return;
    case 22:
        expect("");
        assert(events[HAKIOS_STA_SCAN_DONE] == 21 && in_list() == 3);
        /* the radio has been off: nothing is known, the first ask is a scan and the next is not */
        assert(!hakios_sta_ask_power(true) && !hakios_sta_ask_scan(&step_of_join));
        return;
    case 23:
        expect("PjS");
        assert(!hakios_sta_ask_scan(&step_of_join));
        return;
    case 24:
        expect("");
        assert(in_list() == 2);
        /* the station side goes away: nothing waits any more */
        assert(!hakios_sta_ask_join_again(&home) && !hakios_sta_ask_scan(&anything) && hakios_sta_waiting());
        hakios_sta_attach(NULL);
        assert(!hakios_sta_waiting() && hakios_sta_ask_join_again(&home) == ENXIO);
        puts("ok");
        exit(0);
    default:
        assert(0);
    }
}

int main(void) {
    memcpy(home.ssid, "home", 4); home.ssid_length = 4;
    memcpy(car.ssid, "car", 3); car.ssid_length = 3;
    step_of_join.known = whole_list.known = true;
    step_of_join.frequency_count = 2; step_of_join.frequencies[0] = 5745; step_of_join.frequencies[1] = 5180;
    whole_list.frequency_count = 37;
    for (unsigned i = 0; i < 37; i++) whole_list.frequencies[i] = (uint16_t)(i < 13 ? 2412 + 5 * i : i == 13 ? 5180 : 5745);
    /* nobody to ask yet */
    assert(!hakios_sta_waiting() && hakios_sta_ask_join_again(&home) == ENXIO && !hakios_sta_waiting());
    hakios_sta_attach(&ops);
    assert(thread_fn && !hakios_sta_waiting());
    thread_fn(NULL, 0);
    return 1;
}
'''


def build_and_run(temporary, name, program, includes):
    source, binary = temporary / (name + '.c'), temporary / (name + '-test')
    source.write_text(program)
    subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + [
        '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
        '-fsanitize=address,undefined', '-fno-omit-frame-pointer', *includes, str(source), '-o', str(binary)], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    assert run.returncode == 0, (run.stdout or '')[-3000:] + (run.stderr or '')[-1500:]
    assert run.stdout.rstrip().endswith('ok'), run.stdout[-2000:]


def main():
    # the pieces are where the round put them
    sta = (NET / 'b2l_wifi_sta.c').read_text()
    assert '#include "b2l_wifi_scan_plan.h"' in sta
    for name in ('b2l_wifi_scan_plan(', 'b2l_wifi_scan_dwell(', 'b2l_wifi_scan_plan_again('):
        assert name in sta, name
    assert sta.count('hakios_sta_ask_join_again(&standing)') == 3      # after a loss, after a failed join, when owed
    assert sta.count('hakios_sta_ask_join_standing(&standing)') == 1   # the private record's, at the start
    radio = (ROOT / 'xnu-overlay/osfmk/arm64/b2l_wifi_diag.c').read_text()
    for name in ('b2l_wifi_sta_scan_plan(', 'b2l_wifi_sta_scan_planned(', 'b2l_wifi_sta_gives_way('):
        assert name in sta and name in radio, name
    assert 'uint8_t params[80 + 2 * WIFI_PLAN_MOST];' in radio and '#define WIFI_PLAN_MOST 32u' in radio
    assert '#define B2L_SCAN_PLAN_MOST      32u' in (NET / 'b2l_wifi_scan_plan.h').read_text()
    assert 'python3 tests/test_wifi_scan_plan.py' in (ROOT / 'scripts/ci/host-tests.sh').read_text()
    with tempfile.TemporaryDirectory(prefix='b2l-wifi-plan-') as temporary:
        temporary = pathlib.Path(temporary)
        stubs = temporary / 'stubs'
        for name in STUBS:
            (stubs / name).parent.mkdir(parents=True, exist_ok=True)
            (stubs / name).write_text('#pragma once\n')
        build_and_run(temporary, 'plan', PLAN, ['-I', str(NET)])
        print("Wi-Fi scan plan: chanspecs, the list of channels and when there is none, the time, once more on every "
              "channel passed")
        build_and_run(temporary, 'queue', QUEUE, ['-I', str(stubs), '-I', str(NET)])
        print("Wi-Fi station thread: a scan goes before a join of our own asked again (twice at most), any other join "
              "first as before; boot 134's order passed")


if __name__ == '__main__':
    main()
