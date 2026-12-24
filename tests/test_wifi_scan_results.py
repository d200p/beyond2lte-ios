#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 114: what wifid is given for each network a scan heard (xnu-overlay/bsd/net/b2l_hakios_apple80211.c). CoreWiFi's
own auto-join keeps a result only if its channel is one of those it asked for, flags included. Round 132: and only
if the result says it was heard since the scan was asked for: the moment, 64 bits in the tail, and the age."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

NET = Path(__file__).resolve().parent.parent / 'xnu-overlay/bsd/net'
PRE = r'''
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define EIO 5
#define ENOMEM 12
#define EBUSY 16
#define EINVAL 22
#undef USER_ADDR_NULL                  /* (macOS's own headers have it) */
#define USER_ADDR_NULL 0
#define Z_WAITOK 0
#define Z_ZERO 1
#undef bzero
#define bzero(p, n) memset((p), 0, (n))
#define LCK_GRP_DECLARE(n, s) int n __attribute__((unused))
#define LCK_MTX_DECLARE(n, g) struct { int held; } n
#define lck_mtx_lock(m) do { assert(!(m)->held); (m)->held = 1; } while (0)
#define lck_mtx_unlock(m) do { assert((m)->held); (m)->held = 0; } while (0)
typedef uint64_t user_addr_t;
static void *kalloc_data(size_t n, int flags) { void *p = malloc(n); assert(p); memset(p, flags & Z_ZERO ? 0 : 0xa5, n); return p; }
static void kfree_data(void *p, size_t n) { (void)n; free(p); }
static int copyin(user_addr_t from, void *to, size_t n) { memcpy(to, (const void *)(uintptr_t)from, n); return 0; }
static int copyout(const void *from, user_addr_t to, size_t n) { memcpy((void *)(uintptr_t)to, from, n); return 0; }
/* the clock that counts through sleep, one unit a nanosecond here (round 132) */
static uint64_t clock_now = 700ull * 1000000000ull;
static uint64_t mach_continuous_time(void) { return clock_now; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
bool hakios_sta_present(void);
int hakios_sta_ask_scan(const struct hakios_sta_scan *what);
bool hakios_sta_present(void) { return true; }
static struct hakios_sta_scan scanned;
int hakios_sta_ask_scan(const struct hakios_sta_scan *what) { scanned = *what; return 0; }
'''
POST = r'''
static struct apple80211_scan_request ask;
static unsigned scan_type = 1;
static unsigned scan(unsigned n, unsigned channel, unsigned flags)
{
    static char said[256];
    struct apple80211req request = { .req_type = 10, .req_len = sizeof(ask), .req_data = (user_addr_t)(uintptr_t)&ask };
    memset(&ask, 0, sizeof(ask));
    ask.channel_count = n;
    ask.scan_type = scan_type;
    for (unsigned i = 0; i < n && i < 400; i++)
        ask.channels[i] = (struct apple80211_channel){ 1, i == 0 ? channel : 1 + i % 11, i == 0 ? flags : CHANNEL_2GHZ | 0x4 };
    result_next = 7;
    assert(set_scan(&request, said, sizeof(said)) == 0 && result_next == 0);
    return scanned.frequency_count;
}
static struct apple80211_channel heard(unsigned frequency)
{
    static struct apple80211_scan_result result;
    struct hakios_sta_bss bss = { .frequency = (uint16_t)frequency, .ssid_length = 3, .ssid = "abc" };
    struct apple80211req request = { .req_type = 11, .req_len = sizeof(result), .req_data = (user_addr_t)(uintptr_t)&result };
    memset(&result, 0, sizeof(result));
    result.elements_length = sizeof(result.elements);
    assert(give_network(&request, &bss) == 0 && result.ssid_length == 3 && !memcmp(result.ssid, "abc", 3));
    return result.channel;
}
/* iOS 26 asks for 2272 bytes and 27.2.1 for 2280, filled with 0xaa: the tail says no more than "not known", but
 * for the moment the network was heard (round 132: 64 bits at 0x8d0, nanoseconds), which iOS's auto-join reads.
 * ago_ms: how long ago the scan heard it; UINT32_MAX: no moment kept (the network that is joined). */
static void whole(uint32_t size, uint32_t ago_ms)
{
    static uint8_t room[SCAN_RESULT_MOST + 64];
    const uint64_t heard = ago_ms == UINT32_MAX ? 0 : clock_now - ago_ms * 1000000ull;
    struct hakios_sta_bss bss = { .frequency = 2437, .ssid_length = 3, .ssid = "abc", .elements_length = 2, .elements = { 0, 0 },
        .age_ms = 77777, .heard_ns = heard };
    struct apple80211req request = { .req_type = 11, .req_len = size, .req_data = (user_addr_t)(uintptr_t)room };
    const unsigned given = size < SCAN_RESULT_MOST ? size : SCAN_RESULT_MOST;
    const unsigned before = stamped;
    memset(room, 0xaa, sizeof(room));
    assert(give_network(&request, &bss) == 0);
    const struct apple80211_scan_result *result = (const void *)room;
    assert(size < offsetof(struct apple80211_scan_result, elements) || (result->ssid_length == 3 && result->flags == 0));
    /* the age is worked out, not the field nobody ever set */
    assert(size < offsetof(struct apple80211_scan_result, elements) || result->age_ms == (ago_ms == UINT32_MAX ? 0 : ago_ms));
    for (unsigned i = sizeof(*result); i < given; i++)
        assert(i >= 0x8d0 && i < 0x8d8 ? 1 : room[i] == 0);
    if (given >= 0x8d8) {
        uint64_t stamp = 0;
        for (unsigned i = 0; i < 8; i++)
            stamp |= (uint64_t)room[0x8d0 + i] << (8 * i);
        /* never zero, never ahead of the clock: what was heard in the scan is not before the scan was asked for */
        assert(stamp == (ago_ms == UINT32_MAX ? clock_now : heard) && stamp != 0 && stamp <= clock_now);
        assert(stamped == before + (ago_ms != UINT32_MAX));
    } else {
        assert(stamped == before);
    }
    for (unsigned i = given; i < sizeof(room); i++)
        assert(room[i] == 0xaa);
}
int main(void)
{
    static const uint32_t sizes[] = { 64, 1164, 2272, 2280, SCAN_RESULT_MOST, 0xffffffffu };
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        whole(sizes[i], 0);
        whole(sizes[i], 1500);          /* in the middle of a scan of every channel */
        whole(sizes[i], UINT32_MAX);
    }
    const unsigned own_2 = CHANNEL_20MHZ | CHANNEL_2GHZ | CHANNEL_ACTIVE, own_5 = CHANNEL_20MHZ | CHANNEL_5GHZ | CHANNEL_ACTIVE;
    /* Before any scan was asked for: the radio's own flags. */
    assert(heard(2437).channel == 6 && heard(2437).flags == own_2 && heard(5180).flags == own_5);
    /* Asked for at 80 MHz: the result says so too, and a channel not asked for keeps its own. */
    assert(scan(1, 36, CHANNEL_5GHZ | 0x400) == 1 && scanned.frequencies[0] == 5180);
    assert(heard(5180).channel == 36 && heard(5180).flags == (CHANNEL_5GHZ | 0x400) && heard(5200).flags == own_5);
    /* The next scan's channels replace the last one's. */
    assert(scan(12, 11, CHANNEL_2GHZ | 0x4) == 12);
    assert(heard(2462).flags == (CHANNEL_2GHZ | 0x4) && heard(5180).flags == own_5);
    /* A channel the radio does not have (6 GHz) matches nothing. */
    assert(scan(2, 5, 0x2000 | 0x400) == 1 && heard(5180).flags == own_5);
    /* 64 channels are kept; more than that is "every channel", and nothing is read past the room there is. */
    assert(scan(64, 36, CHANNEL_5GHZ | 0x400) == 64 && heard(5180).flags == (CHANNEL_5GHZ | 0x400));
    assert(scan(65, 36, CHANNEL_5GHZ | 0x400) == 0 && asked_channel_count == 0 && heard(5180).flags == own_5);
    assert(scan(0xffffffffu, 36, CHANNEL_5GHZ | 0x400) == 0 && asked_channel_count == 0 && heard(5180).flags == own_5);
    /* round 149: type 3 is a request what is known already will do for; 2 only listens; 1 is neither */
    scan_type = 3; scan(2, 5, 0x400); assert(scanned.known && !scanned.passive);
    scan_type = 2; scan(2, 5, 0x400); assert(!scanned.known && scanned.passive);
    scan_type = 1; scan(2, 5, 0x400); assert(!scanned.known && !scanned.passive);
    puts("Wi-Fi scan results: the channel flags the scan asked with, the radio's own otherwise; the moment heard in a tail "
        "of zeroes: passed");
    return 0;
}
'''


def between(text, start, end):
    at = text.index(start)
    return text[at:text.index(end, at)]


def main():
    text = (NET / 'b2l_hakios_apple80211.c').read_text(encoding='utf-8')
    source = between(text, 'struct apple80211req {', '/* (as far as they have come by')
    source += between(text, '#define CHANNEL_20MHZ', '/* ---- get ----')
    source += 'static int\n' + between(text, 'set_scan(const struct apple80211req', '\n}\n') + '\n}\n'
    with tempfile.TemporaryDirectory(prefix='b2l-scan-results-') as temporary:
        path, binary = Path(temporary) / 'test.c', Path(temporary) / 'test'
        path.write_text((NET / 'b2l_hakios_sta.h').read_text(encoding='utf-8') +
                        (NET / 'b2l_scan_result_time.h').read_text(encoding='utf-8') +
                        (NET / 'b2l_wifi_scan_plan.h').read_text(encoding='utf-8') +
                        (NET / 'b2l_wifi_signal.h').read_text(encoding='utf-8') + PRE + source + POST, encoding='utf-8')
        subprocess.run(shlex.split(os.environ.get('CC', 'clang')) + ['-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror',
                       '-Wno-unused-function', '-Wno-unused-variable', '-Wno-unused-const-variable',
                       '-fsanitize=address,undefined', str(path), '-o', str(binary)], check=True)
        subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    main()
