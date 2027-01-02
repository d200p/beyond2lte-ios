#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The station side of iOS's Wi-Fi (xnu-overlay/bsd/net/b2l_wifi_sta.c), round 111.

The kernel is one thread here: when the station side waits for the radio, the radio's next
step (a script, as osfmk/arm64/b2l_wifi_diag.c's wifi_sta_radio would do it) runs. What is
checked: scans and the list of networks heard (one heard twice keeps its strongest signal),
joins with a passphrase and with a key, a join of the network already joined, leaves, power,
the state wifid reads, the channels, the standing network asked for again after a loss or a
failed join (five times, again after a link that lasted), a request that times out, a late answer that must not close the next request,
and that what a request carried is wiped.

Round 134 (boot 134: the scan iOS wanted for CarPlay waited 23 s behind five asks of ours for the network of home,
and was then one of every channel): the channels iOS names and its time on each reach the radio, and a list that
comes to nothing is done once more on every channel until a list has been seen to work; a join that is an ask of
ours is told to the radio as such, gives way when somebody waits, and when the network was not heard the next ask
is owed until the radio has had nothing to do, and forgotten when anything else is asked.

A scan asked for while a network is joined (b2l_wifi_air.h): the radio's service loop is offered it and not the
mailbox; what it hears replaces what was heard before; a scan of every channel takes the networks it did not hear off
the list, but never the one joined; one refused, called off or never answered leaves the list as it was, with the
moments it had; a leave that waits ends it early.
And asked for while that link is ending: the radio's loop takes nothing any more and the phase still says joined. The
loss itself ends the wait and the scan is made as any other (not after 12 s, as it was); one not taken yet is taken
back for a leave or another network, and the radio that comes for it then finds nothing; a late end of a scan given
up on does not answer the next; and the network whose link is ending is joined again when asked for, not "joined".
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
NET = ROOT / 'xnu-overlay/bsd/net'
STUBS = ['kern/clock.h', 'kern/locks.h', 'kern/sched_prim.h', 'libkern/libkern.h', 'mach/mach_time.h', 'mach/mach_types.h',
         'sys/errno.h', 'sys/systm.h']

PROGRAM = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* XNU's errno values (bsd/sys/errno.h), as the radio passes them */
#define ENOENT 2
#define EIO 5
#define EBUSY 16
#define ENXIO 6
#define EINVAL 22
#define EOPNOTSUPP 45
#define ECONNRESET 54
#define ETIMEDOUT 60
#define EAUTH 80
#define bzero(p, n) memset((p), 0, (n))
#define NSEC_PER_SEC 1000000000ull
#define NSEC_PER_MSEC 1000000ull
typedef int lck_grp_t;
typedef struct { int held; } lck_mtx_t;
typedef void *event_t;
typedef int wait_result_t;
#define LCK_GRP_DECLARE(n, s) lck_grp_t n __attribute__((unused))
#define LCK_MTX_DECLARE(n, g) lck_mtx_t n
#define LCK_SLEEP_DEFAULT 0
#define THREAD_UNINT 0
#define THREAD_AWAKENED 0
#define THREAD_TIMED_OUT 1
static unsigned wakeups;
static void lck_mtx_lock(lck_mtx_t *m) { assert(!m->held); m->held = 1; }
static void (*between_looks)(void);     /* what the radio does right after the next unlock of the station side's */
static void lck_mtx_unlock(lck_mtx_t *m) {
    void (*radio)(void) = between_looks;
    assert(m->held);
    m->held = 0;
    between_looks = NULL;
    if (radio) radio();
}
static void clock_interval_to_deadline(uint32_t i, unsigned long long s, uint64_t *d) { *d = i * s; }
static void thread_wakeup(event_t e) { (void)e; wakeups++; }
void b2l_wake_pin_kick(unsigned pin);
void b2l_wake_pin_kick(unsigned pin) { assert(pin == 7); }     /* round 171: tests/test_wake_pins.py */
static wait_result_t lck_mtx_sleep(lck_mtx_t *m, int a, event_t e, int i);
static wait_result_t lck_mtx_sleep_deadline(lck_mtx_t *m, int a, event_t e, int i, uint64_t d);
static uint64_t now_ns;
static uint64_t mach_absolute_time(void) { return now_ns; }
/* the clock that also counts sleep: ahead of the other by what the phone slept (round 132) */
static uint64_t slept_ns = 5 * 1000000000ull;
static uint64_t mach_continuous_time(void) { return now_ns + slept_ns; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
#define KERNEL 1
#include "b2l_wifi_sta.c"

/* HakiOS's boundary, as b2l_wifi_sta.c calls it */
static const struct hakios_sta_ops *attached;
static unsigned standing_asks, again_asks, lost_n, summaries_n;
static bool somebody_waits;
static int last_lost;
static struct hakios_sta_join standing_seen;
void hakios_sta_attach(const struct hakios_sta_ops *o) { attached = o; }
int hakios_sta_ask_join_standing(const struct hakios_sta_join *w) { standing_asks++; standing_seen = *w; return 0; }
/* round 134: an ask of the station side's own (after a loss, after a join that failed), and who waits */
int hakios_sta_ask_join_again(const struct hakios_sta_join *w) { again_asks++; return hakios_sta_ask_join_standing(w); }
bool hakios_sta_waiting(void) { return somebody_waits; }
static unsigned link_waits_after;       /* a leave comes after that many looks (0: none) */
bool hakios_sta_waiting_for_link(void) { assert(!b2l_sta_lock.held); return link_waits_after && !--link_waits_after; }
void hakios_sta_lost(int e) { lost_n++; last_lost = e; }
void hakios_apple80211_summary(void) { summaries_n++; }
static struct b2l_wifi_signal signal_heard;
static unsigned signals_n;
void hakios_apple80211_signal(const struct b2l_wifi_signal *now) { signal_heard = *now; signals_n++; }
static int quality_told = -9;
void b2l_net_quality(int q) { assert(!b2l_sta_lock.held); quality_told = q; }

/* The radio: what it does when the station side waits for it. NULL: it does nothing (the wait times out). */
static void (*radio_do)(void);
static unsigned radio_runs, sleeps_out;
static wait_result_t lck_mtx_sleep(lck_mtx_t *m, int a, event_t e, int i) { (void)m; (void)a; (void)e; (void)i; assert(0); return 0; }
static wait_result_t lck_mtx_sleep_deadline(lck_mtx_t *m, int a, event_t e, int i, uint64_t d) {
    (void)a; (void)i;
    assert(m == &b2l_sta_lock && m->held && d);
    if (e == (event_t)&box.kind || radio_do == NULL) { sleeps_out++; return THREAD_TIMED_OUT; }
    assert(e == (event_t)&box.done || e == (event_t)&air.at);
    m->held = 0;
    void (*step)(void) = radio_do;
    radio_do = NULL;                    /* one step per wait */
    radio_runs++;
    step();
    m->held = 1;
    return THREAD_AWAKENED;
}

static const uint8_t ap1[6] = { 2, 0, 0, 0, 0, 1 }, ap2[6] = { 2, 0, 0, 0, 0, 2 };
static uint64_t scan_began, heard_home, heard_other;   /* on the clock that counts sleep */
static uint8_t r_ssid[32], r_pass[64];
static unsigned r_ssid_len, r_pass_len, r_flags;
static int take(void) { return b2l_wifi_sta_next(5000, r_ssid, &r_ssid_len, r_pass, &r_pass_len, &r_flags); }
static void radio_refused(void) { assert(take() == 2); b2l_wifi_sta_done(EAUTH); }
static void radio_scan(void) {
    static const uint8_t ies[4] = { 48, 2, 1, 0 };
    assert(take() == 1 && !r_ssid_len && !(r_flags & 1) && b2l_wifi_sta_pending());
    b2l_wifi_sta_heard_reset();
    /* round 132: each result that comes sets the moment its network was last heard, 100 ms apart here */
    scan_began = mach_continuous_time();
    b2l_wifi_sta_heard_add(ap1, (const uint8_t *)"HomeNet", 7, 36, -70, 100, 0x11, ies, 4);
    now_ns += 100 * NSEC_PER_MSEC;
    b2l_wifi_sta_heard_add(ap2, (const uint8_t *)"Other", 5, 6, -80, 100, 0x1, NULL, 0);
    now_ns += 100 * NSEC_PER_MSEC;
    b2l_wifi_sta_heard_add(ap1, (const uint8_t *)"HomeNet", 7, 36, -50, 100, 0x11, ies, 4);   /* again, stronger */
    now_ns += 100 * NSEC_PER_MSEC;
    b2l_wifi_sta_heard_add(ap1, (const uint8_t *)"HomeNet", 7, 36, -90, 100, 0x11, ies, 4);   /* again, weaker */
    b2l_wifi_sta_done(0);
}
static void radio_join_pass(void) {
    assert(take() == 2 && r_ssid_len == 7 && !memcmp(r_ssid, "HomeNet", 7));
    assert(r_pass_len == 17 && !memcmp(r_pass, "secret passphrase", 17));
    quality_told = -9;
    b2l_wifi_sta_signal(-60, -90, 433000, 1, 0, 2, NULL, 0);
    assert(quality_told == -9);         /* nothing of a link that is not there yet */
    assert(signals_n == 0);             /* round 144: no network joined, no signal of one */
    b2l_wifi_sta_joined(ap1, r_ssid, r_ssid_len, 36, -52);
    assert(quality_told == 100);
    static const uint8_t ants[16] = { 1, 0, 0, 0, 2, 0, 0, 0, (uint8_t)-63, (uint8_t)-66 };      /* round 175 */
    b2l_wifi_sta_signal(-61, -90, 433000, 1, 0, 2, ants, sizeof(ants));
    assert(signal_heard.antenna[0] == -63 && signal_heard.antenna[1] == -66);
    assert(joined.rssi == -61 && signals_n == 1 && signal_heard.rssi == -61 && signal_heard.heard == 2 && signal_heard.channel == joined.frequency && joined.frequency);
    signals_n = 0;
    joined.rssi = -52;
    assert(!b2l_wifi_sta_pending());
}
static void radio_join_key_refused(void) {
    assert(take() == 2 && r_ssid_len == 7 && r_pass_len == 64);
    for (unsigned i = 0; i < 32; i++) {
        char two[3];
        snprintf(two, sizeof(two), "%02x", (unsigned)(0xa0 + i));
        assert(r_pass[2 * i] == (uint8_t)two[0] && r_pass[2 * i + 1] == (uint8_t)two[1]);
    }
    b2l_wifi_sta_done(EAUTH);
}
static void radio_join_open(void) {
    static const uint8_t none[64];
    assert(take() == 2 && r_ssid_len == 7 && r_pass_len == 0 && !memcmp(r_pass, none, 64));
    b2l_wifi_sta_done(ETIMEDOUT);
}
static void radio_join_after_end(void) {        /* the end of the old link comes first, then the join is taken */
    b2l_wifi_sta_left(ECONNRESET);
    assert(quality_told == 0);          /* no link */
    radio_join_pass();
}
static void radio_leave(void) {
    b2l_wifi_sta_left(0);               /* the service stopped: something was asked */
    assert(take() == 3);
    b2l_wifi_sta_done(0);
}
static void radio_take_only(void) { assert(take() != 0); }          /* taken, then too slow */
static void radio_late_then_scan(void) {
    b2l_wifi_sta_done(EIO);             /* the late answer to the request given up on */
    assert(!box.done);
    radio_scan();
}
static void radio_never(void) { assert(0); }
/* round 134: a scan with (or without) a list, as wifi_sta_radio asks for it and says what came of it */
static unsigned want_n, want_dwell, tell_networks;
static int tell_refused, want_again;
static void radio_scan_listed(void) {
    uint16_t cs[32], one[1];
    unsigned dwell = 99, other = 99;
    assert(take() == 1);
    const unsigned n = b2l_wifi_sta_scan_plan(cs, 32, &dwell);
    assert(n == want_n && dwell == want_dwell);
    if (n == 2) {
        assert(cs[0] == 0xd095 && cs[1] == 0x1006);                     /* channels 149 and 6, 20 MHz wide */
        assert(b2l_wifi_sta_scan_plan(one, 1, &other) == 0 && other == 0);  /* no room for it: no list */
    }
    if (n) assert(b2l_wifi_sta_scan_planned(n, tell_refused, tell_networks) == want_again);
    b2l_wifi_sta_done(0);
}
/* ... and a join of the standing network after it worked: told as ours; the network is not there */
static void radio_ours_not_heard(void) {
    assert(take() == 2 && (r_flags & 2) && r_ssid_len == 7);
    assert(b2l_wifi_sta_gives_way() == (int)somebody_waits);
    b2l_wifi_sta_done(ENOENT);
}
/* round 135: with no standing network the same join, not heard, is nobody's "ours" */
static void radio_ours_not_heard_135(void) {
    assert(take() == 2 && !(r_flags & 2) && r_ssid_len == 7);
    b2l_wifi_sta_done(ENOENT);
}
static void radio_other_refused(void) {
    assert(take() == 2 && !(r_flags & 2) && r_ssid_len == 5 && r_pass_len == 16);
    b2l_wifi_sta_done(EAUTH);
}

/* round 144: the radio takes the scan and ends before it is done */
static void radio_ends(void) { assert(take() == 1); b2l_wifi_sta_gone(); }
/* the same while a scan of a joined network's waits: nobody took it, nobody will */
static void radio_ends_joined(void) { assert(b2l_wifi_sta_air_wanted()); b2l_wifi_sta_gone(); radio_do = NULL; }
/* a scan while a network is joined, as wifi_air_step makes it: it never goes through the mailbox */
static const uint8_t ap3[6] = { 2, 0, 0, 0, 0, 3 };
static unsigned air_want_n, air_want_ssid;
static int air_tell;
static unsigned air_took(void) {
    uint16_t cs[32];
    uint8_t name[32];
    unsigned dwell = 99, len = 99;
    int passive = 9;
    assert(b2l_wifi_sta_air_wanted() && !b2l_wifi_sta_pending());
    const int took = b2l_wifi_sta_air_take(cs, 32, &dwell, name, &len, &passive);
    const unsigned n = (unsigned)took;
    assert(took >= 0 && n == air_want_n && len == air_want_ssid && !passive && dwell == (n ? 80u : 0u));
    assert(!b2l_wifi_sta_air_wanted());
    if (n) assert(cs[0] == 0xd095);
    if (len) assert(!memcmp(name, "Other", 5));
    return n;
}
static void radio_air_no(void) { air_took(); b2l_wifi_sta_air_done(air_tell, 0); }
static void radio_air(void) {           /* home weaker than it was at the join, a new network, the other one gone */
    static const uint8_t ies[4] = { 48, 2, 1, 0 };
    const unsigned n = air_took();
    now_ns += 30 * NSEC_PER_SEC;
    b2l_wifi_sta_air_begun();
    now_ns += 200 * NSEC_PER_MSEC;
    if (!n) b2l_wifi_sta_heard_add(ap1, (const uint8_t *)"HomeNet", 7, 36, -71, 100, 0x11, ies, 4);
    if (!n) b2l_wifi_sta_heard_add(ap1, (const uint8_t *)"HomeNet", 7, 36, -77, 100, 0x11, ies, 4);
    b2l_wifi_sta_heard_add(ap3, (const uint8_t *)"Third", 5, 149, -60, 100, 0x1, NULL, 0);
    b2l_wifi_sta_air_done(air_tell, 2);
}
static void radio_air_many(void) {      /* more networks than the list holds */
    air_took();
    now_ns += NSEC_PER_SEC;
    b2l_wifi_sta_air_begun();
    for (unsigned k = 0; k < 60; k++) {
        const uint8_t ap[6] = { 2, 0, 0, 0, 9, (uint8_t)k };
        now_ns += NSEC_PER_MSEC;
        b2l_wifi_sta_heard_add(ap, (const uint8_t *)"Other", 5, 36, -60, 100, 0x11, NULL, 0);
    }
    b2l_wifi_sta_air_done(B2L_AIR_GO, 60);
}
static void radio_air_cut(void) {       /* taken; still running when a leave comes, and nothing answers any more */
    air_took();
    b2l_wifi_sta_air_begun();
    assert(!b2l_wifi_sta_air_cut());
}
static void radio_air_called_off(void) { assert(b2l_wifi_sta_air_cut()); b2l_wifi_sta_air_done(B2L_AIR_CUT, 0); }
/* taken when the leave is there already, begun, and called off by the next look of the radio's */
static void radio_air_cut_ends(void) { radio_air_cut(); radio_do = radio_air_called_off; }
/* the radio comes for one that was taken back: there is nothing, and nothing is written */
static void air_nothing(void) {
    uint16_t cs[32] = { 0x5a5a };
    uint8_t name[32] = { 0x5a };
    unsigned dwell = 99, len = 99;
    int passive = 9;
    assert(!b2l_wifi_sta_air_wanted() && b2l_wifi_sta_air_take(cs, 32, &dwell, name, &len, &passive) == -1);
    assert(cs[0] == 0x5a5a && name[0] == 0x5a && dwell == 99 && len == 99 && passive == 9);
}
/* the link has ended while the scan waited (the loop was over: nobody took it); what the station side does next is an
 * ordinary scan, in the mailbox */
static void radio_link_ends(void) {
    assert(b2l_wifi_sta_air_wanted() && phase == HAKIOS_STA_JOINED);
    b2l_wifi_sta_left(ECONNRESET);
    assert(!b2l_wifi_sta_air_wanted() && phase == HAKIOS_STA_IDLE);
    radio_do = radio_scan;
}
static void radio_link_ends_only(void) { radio_link_ends(); radio_do = NULL; }
static void link_ends(void) { b2l_wifi_sta_left(ECONNRESET); }
/* the service ends while a scan is made on the link: that one is told so, and what it heard stands */
static void radio_air_link_ends(void) {
    static const uint8_t ies[4] = { 48, 2, 1, 0 };
    air_took();
    now_ns += NSEC_PER_SEC;
    b2l_wifi_sta_air_begun();
    b2l_wifi_sta_heard_add(ap1, (const uint8_t *)"HomeNet", 7, 36, -71, 100, 0x11, ies, 4);
    b2l_wifi_sta_ending();
    b2l_wifi_sta_air_done(B2L_AIR_GONE, 1);
}
/* a scan given up on ends when the next one waits already: nobody's answer; then that one is taken and made */
static void radio_air_late(void) {
    assert(b2l_wifi_sta_air_wanted());
    b2l_wifi_sta_air_done(B2L_AIR_REFUSED, 0);
    assert(b2l_wifi_sta_air_wanted() && air.at == AIR_ASKED);
    radio_air();
}
static unsigned list_has(const uint8_t bssid[6], int *rssi, uint64_t *at) {
    for (unsigned i = 0; i < heard_count; i++) {
        if (!memcmp(heard[i].bssid, bssid, 6)) { *rssi = heard[i].rssi; *at = heard[i].heard_ns; return 1; }
    }
    return 0;
}

static void state(struct hakios_sta_state *s) { memset(s, 0x55, sizeof(*s)); attached->state(s); }
static unsigned heard_n, heard_strong;
static void each(const struct hakios_sta_bss *b, void *c) {
    assert(c == &heard_n);
    heard_n++;
    if (!memcmp(b->bssid, ap1, 6)) {
        assert(b->rssi == -50 && b->frequency == 5180 && b->ssid_length == 7 && !memcmp(b->ssid, "HomeNet", 7));
        assert(b->beacon_interval == 100 && b->capability == 0x11 && b->elements_length == 4 && b->elements[0] == 48);
        heard_strong++;
        heard_home = b->heard_ns;
    } else {
        assert(!memcmp(b->bssid, ap2, 6) && b->frequency == 2437 && b->rssi == -80 && !b->elements_length);
        heard_other = b->heard_ns;
    }
}
static int box_wiped(void) {
    for (unsigned i = 0; i < sizeof(box.pass); i++) if (box.pass[i]) return 0;
    for (unsigned i = 0; i < sizeof(box.ssid); i++) if (box.ssid[i]) return 0;
    return 1;
}

int main(void) {
    static struct hakios_sta_state s;
    static struct hakios_sta_join j;
    static struct hakios_sta_scan sc;
    static struct hakios_sta_channel ch[64];
    const uint8_t mac[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 };

    /* the radio is up: the boundary is attached and the private record's network asked for */
    assert(!b2l_wifi_sta_start(mac, (const uint8_t *)"HomeNet", 7, (const uint8_t *)"secret passphrase", 17));
    assert(attached && !memcmp(attached->address, mac, 6) && standing_asks == 1);
    assert(standing_seen.ssid_length == 7 && standing_seen.passphrase_length == 17 &&
        standing_seen.security == HAKIOS_STA_WPA2_PSK);
    state(&s);
    assert(s.phase == HAKIOS_STA_IDLE && !s.last_error);

    /* the channels: 13 on 2.4 GHz, 24 on 5 GHz, radar ones only listened on */
    const unsigned n = attached->channels(ch, 64);
    assert(n == 37 && ch[0].frequency == 2412 && ch[12].frequency == 2472 && !ch[0].flags);
    assert(ch[13].frequency == 5180 && !ch[13].flags && ch[17].frequency == 5260 && ch[17].flags == 3);
    assert(ch[36].frequency == 5825 && !ch[36].flags && attached->channels(ch, 5) == 5);

    /* power on while on, then a scan: the list keeps one entry per access point, its strongest signal */
    assert(!attached->power(true));
    radio_do = radio_scan;
    assert(!attached->scan(&sc) && radio_runs == 1 && box_wiped());
    state(&s);
    assert(s.phase == HAKIOS_STA_IDLE);
    attached->heard(each, &heard_n);
    assert(heard_n == 2 && heard_strong == 1);
    /* round 132: the moments are the clock that counts sleep, never the other one; the network heard three times
     * has the last of them, though that result was the weakest and changed nothing else */
    assert(scan_began == 5 * NSEC_PER_SEC + (mach_absolute_time() - 300 * NSEC_PER_MSEC));
    assert(heard_other == scan_began + 100 * NSEC_PER_MSEC && heard_home == scan_began + 300 * NSEC_PER_MSEC);
    assert(heard_home == mach_continuous_time() && heard_home != mach_absolute_time());

    /* a join with the passphrase: joined, the state is the access point's */
    memset(&j, 0, sizeof(j));
    memcpy(j.ssid, "HomeNet", 7); j.ssid_length = 7; j.security = HAKIOS_STA_WPA2_PSK;
    memcpy(j.passphrase, "secret passphrase", 17); j.passphrase_length = 17;
    radio_do = radio_join_pass;
    assert(!attached->join(&j) && radio_runs == 2 && box_wiped());
    assert(!(r_flags & 2));                     /* round 134: the first join of a boot is not "ours, again" */
    state(&s);
    assert(s.phase == HAKIOS_STA_JOINED && !memcmp(s.bss.bssid, ap1, 6) && s.bss.frequency == 5180 && s.bss.rssi == -52);
    assert(s.bss.beacon_interval == 100 && s.bss.elements_length == 4 && s.bss.ssid_length == 7);
    assert(s.bss.heard_ns == 0);                /* joined: heard all the time, no moment of a scan (round 132) */

    /* the same network again (wifid powering on asks for it), and a scan, while joined: the link stays */
    radio_do = radio_never;
    assert(!attached->join(&j) && !attached->power(true) && radio_runs == 2);
    radio_do = NULL;
    state(&s);
    assert(s.phase == HAKIOS_STA_JOINED);

    /* a scan asked for while joined */
    {
        int rssi = 0;
        uint64_t at = 0, before;
        const unsigned runs = radio_runs, n0 = heard_count;
        /* nobody answers (the radio is not in its loop): 12 s, and the list stands as it was */
        assert(list_has(ap2, &rssi, &before) && n0 == 2);
        const unsigned sleeps = sleeps_out;
        assert(!attached->scan(&sc) && radio_runs == runs && heard_count == n0 && !b2l_wifi_sta_air_wanted());
        assert(list_has(ap2, &rssi, &at) && at == before && sleeps_out == sleeps + AIR_WAITS);
        /* the rules say no: likewise */
        for (air_tell = B2L_AIR_OFF; air_tell <= B2L_AIR_GONE; air_tell++) {
            radio_do = radio_air_no;
            assert(!attached->scan(&sc) && heard_count == n0 && list_has(ap2, &rssi, &at) && at == before);
        }
        /* a list of channels: the new network is added, the ones not on them stay, with their own moments */
        const uint16_t one[] = { 5745 };
        memset(&sc, 0, sizeof(sc));
        memcpy(sc.frequencies, one, sizeof(one)); sc.frequency_count = 1; sc.dwell_ms = 40;
        air_want_n = 1; air_tell = B2L_AIR_GO; radio_do = radio_air;
        assert(!attached->scan(&sc) && heard_count == n0 + 1);
        assert(list_has(ap2, &rssi, &at) && at == before && list_has(ap3, &rssi, &at) && at > before && rssi == -60);
        state(&s);
        assert(s.bss.rssi == -52);              /* (its own network was not on that channel) */
        /* one by name: the same */
        memset(&sc, 0, sizeof(sc));
        memcpy(sc.ssid, "Other", 5); sc.ssid_length = 5;
        air_want_n = 0; air_want_ssid = 5; air_tell = B2L_AIR_CUT; radio_do = radio_air;
        assert(!attached->scan(&sc) && heard_count == n0 + 1 && list_has(ap2, &rssi, &at) && at == before);
        /* every channel, called off: nothing is dropped, what was heard is new and weaker than at the join */
        memset(&sc, 0, sizeof(sc));
        air_want_ssid = 0; radio_do = radio_air;
        assert(!attached->scan(&sc) && heard_count == n0 + 1 && list_has(ap2, &rssi, &at) && at == before);
        assert(list_has(ap1, &rssi, &at) && rssi == -71 && at == mach_continuous_time());
        state(&s);
        assert(s.phase == HAKIOS_STA_JOINED && s.bss.rssi == -77 && !s.bss.heard_ns);   /* the joined one: its last */
        /* ... to its end: the network not there any more leaves the list */
        air_tell = B2L_AIR_GO; radio_do = radio_air;
        assert(!attached->scan(&sc) && heard_count == 2 && !list_has(ap2, &rssi, &at) && list_has(ap3, &rssi, &at));
        /* sixty networks: the list is full, the old ones gave their place, the one joined kept its own */
        radio_do = radio_air_many;
        assert(!attached->scan(&sc) && heard_count == HEARD_MOST && list_has(ap1, &rssi, &at) && !list_has(ap3, &rssi, &at));
        /* a leave comes while one runs: it is told to end, and waited for (here its end never comes) */
        radio_do = radio_air_cut; link_waits_after = 3;
        unsigned slept = sleeps_out;
        assert(!attached->scan(&sc) && !link_waits_after && air.cut && !air.on && heard_count == HEARD_MOST);
        assert(b2l_wifi_sta_air_cut() && sleeps_out == slept + AIR_WAITS - 1);
        /* ... that one's end comes when the next scan waits: it does not answer it */
        radio_do = radio_air_late; air_tell = B2L_AIR_GO;
        assert(!attached->scan(&sc) && heard_count == 2 && list_has(ap3, &rssi, &at) && !b2l_wifi_sta_air_cut());
        /* a leave is there before the radio has taken it: taken back at the first look, the radio finds nothing */
        radio_do = NULL; link_waits_after = 1; slept = sleeps_out;
        assert(!attached->scan(&sc) && sleeps_out == slept + 1 && heard_count == 2 && box_wiped());
        air_nothing();
        /* ... or as it takes it: called off, and that is waited for */
        radio_do = radio_air_cut_ends; link_waits_after = 1; slept = sleeps_out;
        assert(!attached->scan(&sc) && sleeps_out == slept && heard_count == 2 && !radio_do && air.what == B2L_AIR_CUT);
        air_nothing();
        /* the link ends while one is made: the list stands, and the network is still "joined" until its end is said ... */
        radio_do = radio_air_link_ends; slept = sleeps_out;
        assert(!attached->scan(&sc) && sleeps_out == slept && !radio_do && ending && heard_count == 2);
        state(&s);
        assert(s.phase == HAKIOS_STA_JOINED && s.bss.rssi == -71);
        /* ... and one asked for in that time (nobody takes it) ends with the link, and is a real one then */
        const unsigned lost = lost_n, asks = asked[STA_SCAN];
        radio_do = radio_link_ends;
        assert(!attached->scan(&sc) && sleeps_out == slept && !radio_do && asked[STA_SCAN] == asks + 1 && !ending);
        assert(lost_n == lost + 1 && last_lost == ECONNRESET && again_asks == 1);
        assert(heard_count == 2 && list_has(ap1, &rssi, &at) && rssi == -50 && list_has(ap2, &rssi, &at));
        state(&s);
        assert(s.phase == HAKIOS_STA_IDLE);
        /* the same with another network, a leave or power off waiting: that goes first, and the list stands */
        radio_do = radio_join_pass;
        assert(!attached->join(&j) && !ending);
        radio_do = radio_link_ends_only; link_waits_after = 1; slept = sleeps_out;
        assert(!attached->scan(&sc) && !link_waits_after && sleeps_out == slept && asked[STA_SCAN] == asks + 1);
        /* the link ends between the look at the phase and the ask: seen too, and the scan is a real one */
        radio_do = radio_join_pass;
        assert(!attached->join(&j));
        between_looks = link_ends; radio_do = radio_scan;
        assert(!attached->scan(&sc) && !between_looks && sleeps_out == slept && asked[STA_SCAN] == asks + 2);
        /* the network whose link is ending, asked for again: joined again, and not "joined" of one that goes */
        radio_do = radio_join_pass;
        assert(!attached->join(&j));
        b2l_wifi_sta_ending();
        radio_do = radio_join_after_end;
        assert(!attached->join(&j) && !radio_do && !ending && lost_n == lost + 3);
        state(&s);
        assert(s.phase == HAKIOS_STA_JOINED && !s.last_error);
        /* (what the rest of this test counts from) */
        standing_asks = 1; again_asks = 0; lost_n = 0; rejoins_left = 5;
        /* (what the rest of this test looks for in the list) */
        heard_count = 0;
        b2l_wifi_sta_heard_add(ap1, (const uint8_t *)"HomeNet", 7, 36, -50, 100, 0x11, (const uint8_t *)"\x30\x02\x01", 4);
        radio_runs = runs;
        assert(box_wiped());
    }

    /* a leave */
    radio_do = radio_leave;
    assert(!attached->leave() && radio_runs == 3);
    state(&s);
    assert(s.phase == HAKIOS_STA_IDLE);

    /* a join with the key itself (64 hex digits to the radio), refused: the error, the state idle */
    memset(&j, 0, sizeof(j));
    memcpy(j.ssid, "HomeNet", 7); j.ssid_length = 7; j.security = HAKIOS_STA_WPA2_PSK;
    for (unsigned i = 0; i < 32; i++) j.pmk[i] = (uint8_t)(0xa0 + i);
    radio_do = radio_join_key_refused;
    assert(attached->join(&j) == EAUTH && radio_runs == 4 && box_wiped());
    state(&s);
    assert(s.phase == HAKIOS_STA_IDLE && s.last_error == EAUTH);

    /* round 171: an open network is asked of the radio without a key, whatever else the request holds */
    radio_do = radio_join_open;
    j.security = HAKIOS_STA_OPEN;
    assert(attached->join(&j) == ETIMEDOUT && radio_runs == 5 && box_wiped());
    radio_runs = 4;
    /* a name too long: not asked of the radio */
    radio_do = radio_never;
    j.security = HAKIOS_STA_WPA2_PSK; j.ssid_length = 33;
    assert(attached->join(&j) == EINVAL && radio_runs == 4);
    radio_do = NULL;

    /* the network lets us go, six times: told, the standing network asked for again five times */
    memset(&j, 0, sizeof(j));
    memcpy(j.ssid, "HomeNet", 7); j.ssid_length = 7; j.security = HAKIOS_STA_WPA2_PSK;
    memcpy(j.passphrase, "secret passphrase", 17); j.passphrase_length = 17;
    for (unsigned k = 0; k < 6; k++) {
        radio_do = radio_join_pass;
        assert(!attached->join(&j));
        b2l_wifi_sta_left(ECONNRESET);
        state(&s);
        assert(s.phase == HAKIOS_STA_IDLE && s.last_error == ECONNRESET && lost_n == k + 1 && last_lost == ECONNRESET);
    }
    assert(standing_asks == 1 + 5);
    /* round 115: a link that lasted a minute gives the five asks back */
    radio_do = radio_join_pass;
    assert(!attached->join(&j));
    now_ns += 61 * NSEC_PER_SEC;
    b2l_wifi_sta_left(ECONNRESET);
    assert(standing_asks == 7 && lost_n == 7 && rejoins_left == 4);
    /* the join after it fails: no message 3 is not a wrong passphrase, it joined before; asked for again, four times */
    for (unsigned k = 0; k < 5; k++) {
        radio_do = radio_refused;
        assert(attached->join(&j) == ETIMEDOUT && standing_asks == 8 + (k < 4 ? k : 3) && rejoins_left == (k < 4 ? 3 - k : 0));
    }
    /* the same network with another passphrase: that one may well be wrong, and nothing is asked again */
    j.passphrase[0] ^= 1;
    radio_do = radio_refused;
    assert(attached->join(&j) == EAUTH && standing_asks == 11);
    j.passphrase[0] ^= 1;
    /* left when asked: not lost, nothing asked again */
    radio_do = radio_join_pass;
    assert(!attached->join(&j));
    b2l_wifi_sta_left(0);
    assert(lost_n == 7 && standing_asks == 11);

    /* a scan nobody answers: timed out, idle again, nothing kept */
    radio_do = NULL;
    assert(attached->scan(&sc) == ETIMEDOUT && box_wiped() && !b2l_wifi_sta_pending());
    state(&s);
    assert(s.phase == HAKIOS_STA_IDLE);
    /* a join taken but answered too late: its late answer does not close the next request */
    radio_do = radio_take_only;
    assert(attached->join(&j) == ETIMEDOUT);
    radio_do = radio_late_then_scan;
    heard_n = heard_strong = 0;
    assert(!attached->scan(&sc));
    attached->heard(each, &heard_n);
    assert(heard_n == 2);

    /* power off while joined: the link is left first */
    radio_do = radio_join_pass;
    assert(!attached->join(&j));
    radio_do = radio_leave;
    assert(!attached->power(false));
    state(&s);
    assert(s.phase == HAKIOS_STA_OFF);

    /* the radio waiting with nothing asked: 0, and Apple80211's summary said (twice at most) */
    for (unsigned k = 0; k < 3; k++) assert(take() == 0);
    assert(summaries_n == 2);

    /* ---- round 134 ---- */
    assert(again_asks == standing_asks - 1 && standing_asks == 11);     /* all but the one at the start were "again" */
    assert(!attached->power(true));
    {
        /* no scan with the radio: no list */
        uint16_t cs[32];
        unsigned dwell = 7;
        assert(b2l_wifi_sta_scan_plan(cs, 32, &dwell) == 0 && dwell == 0);
    }
    /* two channels (one named twice), 40 ms asked: 80. Nothing heard and no list believed yet: once more */
    memset(&sc, 0, sizeof(sc));
    sc.frequencies[0] = 5745; sc.frequencies[1] = 2437; sc.frequencies[2] = 5745; sc.frequency_count = 3; sc.dwell_ms = 40;
    want_n = 2; want_dwell = 80; tell_refused = 0; tell_networks = 0; want_again = 1;
    radio_do = radio_scan_listed;
    assert(!attached->scan(&sc));
    /* heard: believed from now on; then nothing heard: the list is taken at its word */
    tell_networks = 3; want_again = 0;
    radio_do = radio_scan_listed;
    assert(!attached->scan(&sc));
    tell_networks = 0;
    radio_do = radio_scan_listed;
    assert(!attached->scan(&sc));
    /* a channel that is not the radio's, or none named: every channel, the firmware's own time */
    sc.frequencies[1] = 5955; want_n = 0; want_dwell = 0;
    radio_do = radio_scan_listed;
    assert(!attached->scan(&sc));
    sc.frequency_count = 0; sc.dwell_ms = 110;
    radio_do = radio_scan_listed;
    assert(!attached->scan(&sc));
    /* the firmware refuses a list: once more on every channel; twice: no more lists in this boot */
    sc.frequencies[1] = 2437; sc.frequency_count = 2; sc.dwell_ms = 300;
    want_n = 2; want_dwell = 200; tell_refused = 1; want_again = 1;
    for (unsigned k = 0; k < 2; k++) {
        radio_do = radio_scan_listed;
        assert(!attached->scan(&sc));
    }
    want_n = 0; want_dwell = 0;
    radio_do = radio_scan_listed;
    assert(!attached->scan(&sc));

    /* a link that lasted, lost: the ask at once is "again", and the join it brings is told to the radio as ours */
    radio_do = radio_join_pass;
    assert(!attached->join(&j) && (r_flags & 2));
    now_ns += 61 * NSEC_PER_SEC;
    b2l_wifi_sta_left(ECONNRESET);
    assert(standing_asks == 12 && again_asks == 11 && rejoins_left == 4);
    /* not heard, somebody waiting: the join ends there, and the next ask is owed, not made */
    somebody_waits = true;
    radio_do = radio_ours_not_heard;
    assert(attached->join(&j) == ENOENT && standing_asks == 12 && rejoins_left == 3);
    state(&s);
    assert(s.phase == HAKIOS_STA_IDLE && s.last_error == ENOENT);
    /* ... until the radio has had nothing to do for a whole wait: made then, once */
    assert(take() == 0 && standing_asks == 13 && again_asks == 12);
    assert(take() == 0 && standing_asks == 13);
    /* owed, then a leave is asked: forgotten */
    somebody_waits = false;
    radio_do = radio_ours_not_heard;
    assert(attached->join(&j) == ENOENT && rejoins_left == 2);
    radio_do = radio_never;
    assert(!attached->leave());
    radio_do = NULL;
    assert(take() == 0 && standing_asks == 13);
    /* owed, then another network is asked for (and refused): forgotten, and that join is nobody's "ours" */
    radio_do = radio_ours_not_heard;
    assert(attached->join(&j) == ENOENT && rejoins_left == 1);
    {
        static struct hakios_sta_join other;
        memcpy(other.ssid, "Other", 5); other.ssid_length = 5; other.security = HAKIOS_STA_WPA2_PSK;
        memcpy(other.passphrase, "other passphrase", 16); other.passphrase_length = 16;
        radio_do = radio_other_refused;
        assert(attached->join(&other) == EAUTH);
    }
    assert(take() == 0 && standing_asks == 13);
    /* owed, then the power goes off: forgotten */
    radio_do = radio_ours_not_heard;
    assert(attached->join(&j) == ENOENT && rejoins_left == 0);
    radio_do = radio_never;
    assert(!attached->power(false) && !attached->power(true));
    radio_do = NULL;
    assert(take() == 0 && standing_asks == 13);
    /* no asks left: nothing is owed */
    radio_do = radio_ours_not_heard;
    assert(attached->join(&j) == ENOENT && rejoins_left == 0);
    assert(take() == 0 && standing_asks == 13 && again_asks == 12);

    /* a standing record given as 64 hex digits is a key */
    char hex[65];
    for (unsigned i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02X", (unsigned)(0x10 + i));
    assert(!b2l_wifi_sta_start(mac, (const uint8_t *)"HomeNet", 7, (const uint8_t *)hex, 64));
    assert(standing_seen.passphrase_length == 0 && standing_seen.pmk[0] == 0x10 && standing_seen.pmk[31] == 0x2f);

    /* ---- round 135: started with no network of its own (the boot argument b2l_wifi_home not given) ---- */
    {
        const unsigned asks = standing_asks, agains = again_asks, lost = lost_n;
        assert(!b2l_wifi_sta_start(mac, NULL, 0, NULL, 0));
        assert(standing_asks == asks);                  /* nothing asked for at the start */
        state(&s);
        assert(s.phase == HAKIOS_STA_IDLE);
        assert(take() == 0 && take() == 0 && standing_asks == asks && again_asks == agains);
        /* the network that used to be the standing one, asked for by iOS: a join like any other, nobody's "ours" */
        radio_do = radio_join_pass;
        assert(!attached->join(&j) && !(r_flags & 2));
        state(&s);
        assert(s.phase == HAKIOS_STA_JOINED);
        /* the link lost after a good while: iOS is told, and this side asks for nothing */
        now_ns += 61 * NSEC_PER_SEC;
        b2l_wifi_sta_left(ECONNRESET);
        assert(lost_n == lost + 1 && standing_asks == asks && again_asks == agains);
        state(&s);
        assert(s.phase == HAKIOS_STA_IDLE && s.last_error == ECONNRESET);
        /* a join that fails: its own error (never turned into a timeout), and nothing owed or asked afterwards */
        radio_do = radio_refused;
        assert(attached->join(&j) == EAUTH);
        radio_do = radio_ours_not_heard_135;
        assert(attached->join(&j) == ENOENT);
        radio_do = NULL;
        for (unsigned k = 0; k < 3; k++) assert(take() == 0);
        assert(standing_asks == asks && again_asks == agains);
        /* where a join's network was last heard, for the radio to look there first: the channel as a chanspec */
        {
            uint16_t on[8] = { 0 };
            memset(&sc, 0, sizeof(sc));
            radio_do = radio_scan;                      /* HomeNet on channel 36 (three results), Other on 6 */
            assert(!attached->scan(&sc));
            assert(b2l_wifi_sta_heard_on((const uint8_t *)"HomeNet", 7, on, 4) == 1 && on[0] == 0xd024);
            assert(b2l_wifi_sta_heard_on((const uint8_t *)"Other", 5, on, 4) == 1 && on[0] == 0x1006);
            assert(b2l_wifi_sta_heard_on((const uint8_t *)"Nobody", 6, on, 4) == 0);
            assert(b2l_wifi_sta_heard_on((const uint8_t *)"HomeNe", 6, on, 4) == 0);    /* a name that only begins alike */
            assert(b2l_wifi_sta_heard_on(NULL, 0, on, 4) == 0 && b2l_wifi_sta_heard_on((const uint8_t *)"x", 33, on, 4) == 0);
            /* the same name from other access points: each channel once; more channels than room: none, every channel */
            for (unsigned k = 0; k < 4; k++) {
                const uint8_t ap[6] = { 2, 0, 0, 0, 1, (uint8_t)k };
                b2l_wifi_sta_heard_add(ap, (const uint8_t *)"HomeNet", 7, k < 2 ? 36 : 149 + 4 * (k - 2), -60, 100, 0x11, NULL, 0);
            }
            assert(b2l_wifi_sta_heard_on((const uint8_t *)"HomeNet", 7, on, 4) == 3 && on[0] == 0xd024 && on[1] == 0xd095 &&
                on[2] == 0xd099);
            assert(b2l_wifi_sta_heard_on((const uint8_t *)"HomeNet", 7, on, 2) == 0);
            assert(b2l_wifi_sta_heard_on((const uint8_t *)"HomeNet", 7, on, 3) == 3);
        }
        /* a half record is no record: a name without a passphrase asks for nothing either */
        assert(!b2l_wifi_sta_start(mac, (const uint8_t *)"HomeNet", 7, NULL, 0) && standing_asks == asks);
        assert(!b2l_wifi_sta_start(mac, NULL, 0, (const uint8_t *)"secret passphrase", 17) && standing_asks == asks);
    }
    /* ---- round 182: the trial of Apple's direct link, asked on the console ---- */
    {
        unsigned channel = 1, seconds = 1;
        radio_do = NULL;
        assert(!b2l_wifi_sta_start(mac, (const uint8_t *)"HomeNet", 7, (const uint8_t *)"secret passphrase", 17) && attached == &ops);
        memset(&j, 0, sizeof(j));
        memcpy(j.ssid, "HomeNet", 7); j.ssid_length = 7; j.security = HAKIOS_STA_WPA2_PSK;
        memcpy(j.passphrase, "secret passphrase", 17); j.passphrase_length = 17;
        radio_do = radio_join_pass;
        assert(!attached->join(&j) && !b2l_wifi_sta_pending() && !b2l_wifi_sta_cell_wanted() && !b2l_wifi_sta_cell_take(&channel, &seconds));
        /* asked with a network joined: the service is to end, one trial waits at a time, nothing of iOS's is in the box */
        const unsigned woken = wakeups, lost = lost_n, asks = standing_asks, out = sleeps_out;
        assert(!b2l_wifi_sta_cell(10, 44, 30) && wakeups == woken + 1 && b2l_wifi_sta_pending() && b2l_wifi_sta_cell_wanted());
        assert(b2l_wifi_sta_cell(2, 6, 5) == EBUSY && wakeups == woken + 1 && box_wiped());
        /* the link counts as lost, and the join that is owed waits for the trial: the radio does not wait either */
        now_ns += 61 * NSEC_PER_SEC;
        b2l_wifi_sta_left(ECONNRESET);
        assert(lost_n == lost + 1 && standing_asks == asks + 1);
        rejoin_owed = 1;
        assert(take() == 0 && sleeps_out == out && rejoin_owed && standing_asks == asks + 1);
        assert(b2l_wifi_sta_cell_take(&channel, &seconds) == 10 && channel == 44 && seconds == 30 && !b2l_wifi_sta_pending() && !b2l_wifi_sta_cell_wanted());
        assert(take() == 0 && sleeps_out == out + 1 && !rejoin_owed && standing_asks == asks + 2);
        /* what iOS asks meanwhile is there when the trial is over */
        assert(!b2l_wifi_sta_cell(1, 6, 5));
        radio_do = radio_scan;
        assert(!attached->scan(&sc) && b2l_wifi_sta_cell_wanted());
        /* the power off, and a radio that has ended: nothing to ask, and what waited is forgotten */
        b2l_wifi_sta_cell_take(&channel, &seconds);
        radio_do = NULL;
        powered = false;
        assert(b2l_wifi_sta_cell(1, 6, 5) == ENXIO && !b2l_wifi_sta_cell_wanted());
        powered = true;
        assert(!b2l_wifi_sta_cell(1, 6, 5));
        b2l_wifi_sta_gone();
        assert(!b2l_wifi_sta_cell_wanted() && !b2l_wifi_sta_pending() && b2l_wifi_sta_cell(1, 6, 5) == ENXIO);
    }
    /* ---- round 144: the radio's thread ends (a failed access to the chip) ---- */
    {
        assert(!b2l_wifi_sta_start(mac, NULL, 0, NULL, 0) && attached == &ops);
        /* a scan is waiting when it does: it ends at once, refused, and not after its 20 s */
        const unsigned out = sleeps_out;
        memset(&sc, 0, sizeof(sc));
        radio_do = radio_ends;
        assert(attached->scan(&sc) == ENXIO && attached == NULL && !b2l_wifi_sta_pending());
        ops.state(&s);
        assert(s.phase == HAKIOS_STA_IDLE);
        /* and nothing asked after it waits for a thread that is not there */
        radio_do = NULL;
        assert(ops.scan(&sc) == ENXIO && ops.join(&j) == ENXIO && sleeps_out == out && !b2l_wifi_sta_pending());
        /* told twice (or before it was ever given): nothing more */
        attached = &ops;
        b2l_wifi_sta_gone();
        assert(attached == &ops);
        /* given again: it serves again */
        assert(!b2l_wifi_sta_start(mac, NULL, 0, NULL, 0));
        radio_do = radio_scan;
        assert(!attached->scan(&sc));
        /* and when it ends with a network joined, a scan does not wait its 12 s either */
        memset(&j, 0, sizeof(j));
        memcpy(j.ssid, "HomeNet", 7); j.ssid_length = 7; j.security = HAKIOS_STA_WPA2_PSK;
        memcpy(j.passphrase, "secret passphrase", 17); j.passphrase_length = 17;
        radio_do = radio_join_pass;
        assert(!attached->join(&j));
        const unsigned before = sleeps_out;
        radio_do = radio_ends_joined;
        assert(ops.scan(&sc) == ENXIO && attached == NULL && sleeps_out == before && !b2l_wifi_sta_air_wanted());
    }
    assert(wakeups >= 2 * radio_runs && sleeps_out >= 5);    /* every request and answer woke the other side */
    puts("ok");
    return 0;
}
'''


def main():
    with tempfile.TemporaryDirectory(prefix='b2l-wifi-sta-') as temporary:
        temporary = pathlib.Path(temporary)
        stubs = temporary / 'stubs'
        for name in STUBS:
            (stubs / name).parent.mkdir(parents=True, exist_ok=True)
            (stubs / name).write_text('#pragma once\n')
        source, binary = temporary / 'sta.c', temporary / 'sta-test'
        source.write_text(PROGRAM)
        subprocess.run(shlex.split(os.environ.get('CC', 'cc')) + [
            '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function',
            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
            '-I', str(stubs), '-I', str(NET), str(source), '-o', str(binary)], check=True)
        run = subprocess.run([str(binary)], capture_output=True, text=True)
        assert run.returncode == 0, (run.stdout or '')[-3000:] + (run.stderr or '')[-1500:]
        assert run.stdout.rstrip().endswith('ok'), run.stdout[-2000:]
        for secret in ('HomeNet', 'secret passphrase', 'Other'):
            assert secret not in run.stdout, secret
    print("Wi-Fi station side: scans, joins (passphrase, key), leaves, power, rejoins after a loss, timeouts and late "
          "answers, wiped requests passed")


if __name__ == '__main__':
    main()
