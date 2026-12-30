#!/usr/bin/env python3
"""Round 174: en0's frames on their way out wait as the stack's own packets (xnu-overlay/bsd/net/b2l_net.c). The file's own
functions with the kernel's calls replaced: in the order they came, each packet freed once whatever becomes of it."""
import pathlib
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
NET = (ROOT / 'xnu-overlay/bsd/net/b2l_net.c').read_text(encoding='utf-8')


def part(start, end):
    at = NET.index(start)
    return NET[at:NET.index(end, at)]


link = part('\nvoid\nb2l_net_link(int up)', '\tuint64_t now, ns;') + '}\n'
PROGRAM = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef int errno_t;
typedef struct packet { size_t length; unsigned number, freed, short_of; } *mbuf_t;
typedef struct ifnet { int unused; } *ifnet_t;
#define ETHER_HDR_LEN 14
#define ETHERMTU 1500
#define ETHERTYPE_ARP 0x0806
#define ETHERTYPE_IP 0x0800
#define ETHERTYPE_IPV6 0x86dd
#define IPPROTO_UDP 17
#define IPPROTO_TCP 6
#define DLT_EN10MB 1
#define bzero(p, n) memset((p), 0, (n))
static int b2l_net_lock_held;
#define LCK_GRP_DECLARE(n, s) int n __attribute__((unused))
#define LCK_MTX_DECLARE(n, g) int n __attribute__((unused))
#define lck_mtx_lock(m) do { assert(!b2l_net_lock_held); b2l_net_lock_held = 1; } while (0)
#define lck_mtx_unlock(m) do { assert(b2l_net_lock_held); b2l_net_lock_held = 0; } while (0)
static unsigned kicks, sent, lost;
static void b2l_wake_pin_kick(unsigned pin) { assert(pin == 7 && !b2l_net_lock_held); kicks++; }
static void ifnet_stat_increment_out(ifnet_t i, uint32_t n, uint32_t bytes, uint32_t errors) { (void)i; (void)bytes; sent += n; lost += errors; }
static void bpf_tap_out(ifnet_t i, uint32_t d, mbuf_t p, void *h, size_t n) { (void)i; (void)d; (void)h; (void)n; assert(!p->freed); }
static size_t mbuf_pkthdr_len(mbuf_t p) { assert(!p->freed); return p->length; }
static void mbuf_freem(mbuf_t p) { assert(!p->freed++ && !b2l_net_lock_held); }
static errno_t mbuf_copydata(mbuf_t p, size_t from, size_t n, void *to)
{
    assert(!p->freed && !from && n == p->length);
    if (p->short_of) return 22;
    memset(to, 0, n);
    memcpy(to, &p->number, sizeof(p->number));
    return 0;
}
''' + part('#define B2L_NET_FRAME_MAX', '/* Round 117') + part('#define B2L_NET_QUEUE', '/*\n * Count a frame by kind').replace(
    'static struct b2l_net_kinds b2l_net_kinds_out, b2l_net_kinds_in;', '#include "b2l_net_kinds.h"\nstatic struct b2l_net_kinds b2l_net_kinds_out, b2l_net_kinds_in;') + part(
    '/*\n * Count a frame by kind', '/*\n * A frame from the network') + link + r'''
static struct packet p[3000];
static uint8_t frame[1536];
static unsigned number(void) { unsigned n; memcpy(&n, frame, sizeof(n)); return n; }
int main(void)
{
    static struct ifnet en0;
    (void)b2l_net_wireless; (void)b2l_net_in;
    for (unsigned i = 0; i < 3000; i++) p[i] = (struct packet){ 60 + i % 1455, i, 0, 0 };
    b2l_net_ifp = &en0;
    assert(!b2l_net_output(&en0, &p[0]) && p[0].freed == 1 && lost == 1 && !kicks && b2l_net_drop_down == 1);   /* no link */
    b2l_net_link(1);
    p[1].length = 1515; p[2].length = 13;       /* not a frame of this network's */
    assert(!b2l_net_output(&en0, &p[1]) && !b2l_net_output(&en0, &p[2]) && p[1].freed && p[2].freed && b2l_net_drop_other == 2);
    /* as many as there is room for, and one more; then on around the queue's end, in their order */
    for (unsigned i = 3; i < 3 + B2L_NET_QUEUE + 1; i++) b2l_net_output(&en0, &p[i]);
    assert(b2l_net_waiting() == B2L_NET_QUEUE && p[3 + B2L_NET_QUEUE].freed && !p[3].freed && b2l_net_drop_full == 1 && kicks == B2L_NET_QUEUE);
    for (unsigned i = 3; i < 503; i++) assert(b2l_net_dequeue(frame, sizeof(frame)) == p[i].length && number() == i && p[i].freed == 1);
    p[1504].short_of = 1;                       /* one that is not what it says: passed over */
    for (unsigned i = 1504; i < 1804; i++) b2l_net_output(&en0, &p[i]);
    for (unsigned i = 503; i < 1027; i++) assert(b2l_net_dequeue(frame, sizeof(frame)) == p[i].length && number() == i);
    assert(b2l_net_dequeue(frame, sizeof(frame)) == p[1505].length && number() == 1505 && p[1504].freed == 1 && b2l_net_drop_other == 3);
    assert(b2l_net_waiting() == 298 && b2l_net_out.frames == 1025 && b2l_net_kinds_out.alone + b2l_net_kinds_out.groups + b2l_net_kinds_out.everyone == 1025);
    /* the link ends: what waited goes, each once */
    b2l_net_link(0);
    assert(!b2l_net_waiting() && !b2l_net_dequeue(frame, sizeof(frame)) && b2l_net_drop_down == 299);
    for (unsigned i = 0; i < 1804; i++) assert(p[i].freed == (i < 1028 || i >= 1504));
    assert(b2l_net_out.dropped == 1 + 2 + 1 + 1 + 298 && !b2l_net_lock_held);
    b2l_net_link(1);                            /* and the next one starts with nothing */
    assert(!b2l_net_dequeue(frame, sizeof(frame)));
    b2l_net_output(&en0, &p[2000]);
    assert(b2l_net_dequeue(frame, sizeof(frame)) && number() == 2000);
    puts("en0's queue: the stack's own packets, in order, each freed once PASS");
    return 0;
}
'''

with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 't.c').write_text(PROGRAM)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(ROOT / 'xnu-overlay/bsd/net'), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
