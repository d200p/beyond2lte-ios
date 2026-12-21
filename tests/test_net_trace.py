#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""en0's first frames as words (xnu-overlay/bsd/net/b2l_net_trace.h and its use in b2l_net.c), round 135.

Boot 138: on the car's network in 3.4 s, address and CarPlay control service a second later, and the car still never
opened the connection. 20 frames came in and 50 went out, and nothing said what they were. The header turns a frame
into a few words (whom it is for, what it is, ports, TCP flags, what an mDNS message asks or answers and about which
service) and never an address, a name or a byte of content. The frames here are built by Python and worded by the real
header; then the part of b2l_net.c that keeps the lines is compiled with the kernel's calls replaced, and driven.
"""
import pathlib
import re
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / 'xnu-overlay/bsd/net'
NET = (HEADER_DIR / 'b2l_net.c').read_text()

US, CAR, EVERYONE = bytes.fromhex('020000000001'), bytes.fromhex('020000000002'), b'\xff' * 6
GROUP4, GROUP6 = bytes.fromhex('01005e0000fb'), bytes.fromhex('3333000000fb')
SYN, ACK, RST, FIN, PSH = 0x02, 0x10, 0x04, 0x01, 0x08


def ipv4(proto, payload, options=b'', offset=0, src=bytes(4), dst=bytes(4)):
    ihl = 5 + len(options) // 4
    return struct.pack('>BBHHHBBH4s4s', 0x40 | ihl, 0, 20 + len(options) + len(payload), 0, offset, 64, proto, 0,
                       src, dst) + options + payload


def ipv6(next_header, payload):
    return struct.pack('>IHBB16s16s', 0x60000000, len(payload), next_header, 255, bytes(16), bytes(16)) + payload


def udp(src, dst, payload=bytes(12)):
    return struct.pack('>HHHH', src, dst, 8 + len(payload), 0) + payload


def tcp(src, dst, flags, data=b''):
    return struct.pack('>HHIIBBHHH', src, dst, 0, 0, 0x50, flags, 65535, 0, 0) + data


def eth(dst, kind, payload):
    return dst + CAR + struct.pack('>H', kind) + payload


def arp(op, sender, target):
    return struct.pack('>HHBBH6s4s6s4s', 1, 0x0800, 6, 4, op, CAR, sender, bytes(6), target)


def name(*labels, to=None):
    packed = b''.join(bytes([len(label)]) + label.encode() for label in labels)
    return packed + (b'\0' if to is None else struct.pack('>H', 0xc000 | to))


def question(owner, kind, unicast=False):
    return owner + struct.pack('>HH', kind, 1 | (0x8000 if unicast else 0))


def record(owner, kind, data, ttl=120):
    return owner + struct.pack('>HHIH', kind, 0x8001, ttl, len(data)) + data


def dns(flags, questions=(), answers=(), claimed=(), added=()):
    return struct.pack('>HHHHHH', 0, flags, len(questions), len(answers), len(claimed), len(added)) + b''.join(
        list(questions) + list(answers) + list(claimed) + list(added))


def dhcp(kind=None):
    options = b'' if kind is None else b'\x63\x82\x53\x63' + bytes([0, 12, 3, 0x41, 0x42, 0x43, 53, 1, kind, 255])
    return bytes(236) + options


PTR, TXT, SRV, A, AAAA, NSEC, ANY = 12, 16, 33, 1, 28, 47, 255
CONTROL = name('_carplay-ctrl', '_tcp', 'local')
# the service's name is at byte 12 of a message that begins with a question about it
ANSWER = dns(0x8400, [question(CONTROL, PTR)],
             [record(name(to=12), PTR, name('Secret Phone', to=12)),
              record(name('Secret Phone', to=12), SRV, struct.pack('>HHH', 0, 0, 49153) + name('secret-host', 'local')),
              record(name('Secret Phone', to=12), TXT, bytes([20]) + b'id=AA:BB:CC:DD:EE:FF')],
             added=[record(name('secret-host', 'local'), A, bytes([10, 1, 2, 3])),
                    record(name('secret-host', 'local'), AAAA, bytes(16)),
                    record(name('secret-host', 'local'), NSEC, bytes(8))])
LOOP = dns(0, [struct.pack('>H', 0xc00c) + struct.pack('>HH', PTR, 1)])   # a name that points at itself

CASES = [
    # (frame, its words without the length they end with, notable)
    # the car asks who has the CarPlay control service, and wants the answer for itself
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, dns(0, [question(CONTROL, PTR, unicast=True)])))),
     'grp 4 UDP 5353>5353 mDNS ask 1/0/0/0: PTR _carplay-ctrl._tcp QU', 0),
    # the phone answers: the service, its port, a text record's size; never the instance's or the host's name
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, ANSWER))),
     'grp 4 UDP 5353>5353 mDNS answer 1/3/0/3: PTR _carplay-ctrl._tcp, PTR _carplay-ctrl._tcp, '
     'SRV _carplay-ctrl._tcp port 49153, TXT _carplay-ctrl._tcp 21b, A (added), AAAA (added), and 1 more', 0),
    # over IPv6; a subtype's own label is dropped; two questions
    (eth(GROUP6, 0x86dd, ipv6(17, udp(5353, 5353, dns(0, [
        question(name('_a1b2c3d4', '_sub', '_airplay', '_tcp', 'local'), PTR),
        question(name('secret-host', 'local'), ANY)])))),
     'grp 6 UDP 5353>5353 mDNS ask 2/0/0/0: PTR _airplay._tcp (a subtype), ANY', 0),
    # a goodbye, a name being claimed, a kind without a word, the list of all services
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, dns(0x8400, answers=[
        record(name('Secret Phone', '_raop', '_tcp', 'local'), PTR, name('x'), ttl=0)])))),
     'grp 4 UDP 5353>5353 mDNS answer 0/1/0/0: PTR _raop._tcp bye', 0),
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, dns(0, [question(name('secret-host', 'local'), ANY)], claimed=[
        record(name('secret-host', 'local'), A, bytes(4)), record(name('x', 'local'), 65, bytes(3))])))),
     'grp 4 UDP 5353>5353 mDNS ask 1/0/2/0: ANY, A (claimed), type 65 (claimed)', 0),
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, dns(0, [question(name('_services', '_dns-sd', '_udp', 'local'),
                                                                     PTR)])))),
     'grp 4 UDP 5353>5353 mDNS ask 1/0/0/0: PTR _dns-sd._udp', 0),
    # a label that begins with "_" but is not made as a service's name is: not said
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, dns(0, [question(name('_Secret Thing', '_tcp', 'local'), PTR)])))),
     'grp 4 UDP 5353>5353 mDNS ask 1/0/0/0: PTR _tcp', 0),
    # broken: a name that points at itself, a message cut short, one that says more than it has
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, LOOP))), 'grp 4 UDP 5353>5353 mDNS ask 1/0/0/0: 1 not read', 0),
    (eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353, bytes(5)))), 'grp 4 UDP 5353>5353 mDNS, cut short', 0),
    (eth(US, 0x0800, ipv4(17, udp(5353, 61000, dns(0x8400, answers=[record(CONTROL, TXT, bytes(4))])[:-2]))),
     'one 4 UDP 5353>61000 mDNS answer 0/1/0/0: 1 not read', 0),
    # connections: asked for, accepted, refused, data, ended; padding after a short frame is not data
    (eth(US, 0x0800, ipv4(6, tcp(50000, 49153, SYN))), 'one 4 TCP 50000>49153 S', 1),
    (eth(US, 0x86dd, ipv6(6, tcp(50001, 7000, SYN))), 'one 6 TCP 50001>7000 S', 1),
    (eth(US, 0x0800, ipv4(6, tcp(49153, 50000, SYN | ACK))), 'one 4 TCP 49153>50000 SA', 1),
    (eth(US, 0x0800, ipv4(6, tcp(49153, 50000, RST | ACK))), 'one 4 TCP 49153>50000 AR', 1),
    (eth(US, 0x0800, ipv4(6, tcp(49153, 50000, PSH | ACK, bytes(100)))), 'one 4 TCP 49153>50000 AP 100b of data', 0),
    (eth(US, 0x0800, ipv4(6, tcp(49153, 50000, FIN | ACK)) + bytes(6)), 'one 4 TCP 49153>50000 AF', 0),
    (eth(US, 0x0800, ipv4(6, tcp(49153, 50000, 0))), 'one 4 TCP 49153>50000 no flag', 0),
    # DHCP by its message, other UDP by its size
    (eth(EVERYONE, 0x0800, ipv4(17, udp(68, 67, dhcp(1)))), 'all 4 UDP 68>67 DHCP discover', 0),
    (eth(US, 0x0800, ipv4(17, udp(67, 68, dhcp(2)))), 'one 4 UDP 67>68 DHCP offer', 0),
    (eth(US, 0x0800, ipv4(17, udp(67, 68, dhcp(5)))), 'one 4 UDP 67>68 DHCP ack', 0),
    (eth(US, 0x0800, ipv4(17, udp(67, 68, dhcp(13)))), 'one 4 UDP 67>68 DHCP 13', 0),
    (eth(US, 0x0800, ipv4(17, udp(67, 68, dhcp()))), 'one 4 UDP 67>68 DHCP', 0),
    (eth(EVERYONE, 0x0800, ipv4(17, udp(1900, 1900))), 'all 4 UDP 1900>1900 12b of data', 0),
    # ARP: a question, an answer, a probe (no sender yet), an announcement (about itself)
    (eth(EVERYONE, 0x0806, arp(1, bytes([10, 0, 0, 1]), bytes([10, 0, 0, 2]))), 'all ARP ask', 0),
    (eth(US, 0x0806, arp(2, bytes([10, 0, 0, 1]), bytes([10, 0, 0, 2]))), 'one ARP answer', 0),
    (eth(EVERYONE, 0x0806, arp(1, bytes(4), bytes([10, 0, 0, 2]))), 'all ARP ask (a probe)', 0),
    (eth(EVERYONE, 0x0806, arp(1, bytes([10, 0, 0, 2]), bytes([10, 0, 0, 2]))), 'all ARP ask (about itself)', 0),
    (eth(EVERYONE, 0x0806, bytes(8)), 'all ARP', 0),
    # ICMP of both versions; neighbour discovery; a group report behind hop-by-hop options; IGMP
    (eth(US, 0x0800, ipv4(1, bytes([8, 0]) + bytes(6))), 'one 4 ICMP echo ask', 0),
    (eth(US, 0x0800, ipv4(1, bytes([0, 0]) + bytes(6))), 'one 4 ICMP echo answer', 0),
    (eth(US, 0x0800, ipv4(1, bytes([3, 3]) + bytes(6))), 'one 4 ICMP cannot be reached, code 3', 1),
    (eth(US, 0x0800, ipv4(1, bytes([11, 0]) + bytes(6))), 'one 4 ICMP type 11', 0),
    (eth(GROUP6, 0x86dd, ipv6(58, bytes([135, 0]) + bytes(22))), 'grp 6 ICMP neighbour ask', 0),
    (eth(US, 0x86dd, ipv6(58, bytes([136, 0]) + bytes(22))), 'one 6 ICMP neighbour answer', 0),
    (eth(GROUP6, 0x86dd, ipv6(58, bytes([133, 0]) + bytes(6))), 'grp 6 ICMP router ask', 0),
    (eth(GROUP6, 0x86dd, ipv6(58, bytes([134, 0]) + bytes(14))), 'grp 6 ICMP router answer', 0),
    (eth(US, 0x86dd, ipv6(58, bytes([1, 4]) + bytes(6))), 'one 6 ICMP cannot be reached, code 4', 1),
    (eth(GROUP6, 0x86dd, ipv6(0, bytes([58, 0, 5, 2, 0, 0, 1, 0]) + bytes([143, 0]) + bytes(22))),
     'grp 6 ICMP group report', 0),
    (eth(GROUP4, 0x0800, ipv4(2, bytes(8), options=bytes(4))), 'grp 4 IGMP', 0),
    (eth(US, 0x0800, ipv4(47, bytes(8))), 'one 4 protocol 47', 0),
    # pieces of a packet in pieces; the first piece is told as what it is
    (eth(US, 0x0800, ipv4(17, bytes(32), offset=185)), 'one 4 a later piece', 0),
    (eth(US, 0x86dd, ipv6(44, bytes([17, 0, 0x05, 0xa8, 0, 0, 0, 1]) + bytes(32))), 'one 6 a later piece', 0),
    (eth(US, 0x86dd, ipv6(44, bytes([17, 0, 0x00, 0x01, 0, 0, 0, 1]) + udp(4000, 4001))),
     'one 6 UDP 4000>4001 12b of data', 0),
    # too short for what they say they are; another kind of frame; not a frame
    (eth(US, 0x0800, bytes(19)), 'one 4 cut short', 0),
    (eth(US, 0x0800, bytes([0x4f]) + bytes(40)), 'one 4 cut short', 0),
    (eth(US, 0x86dd, bytes(39)), 'one 6 cut short', 0),
    (eth(US, 0x0800, ipv4(6, b'')[:20] + bytes(13)), 'one 4 TCP cut short', 0),
    (eth(US, 0x0800, ipv4(17, bytes(7))), 'one 4 UDP cut short', 0),
    (eth(US, 0x86dd, ipv6(0, bytes([17, 9, 0, 0, 0, 0, 0, 0]))), 'one 6 cut short', 0),
    (eth(GROUP4, 0x88cc, bytes(46)), 'grp kind 35020', 0),
    (US + CAR, 'not a frame', 0),
]

frames = '\n'.join(
    ' { static const uint8_t f[] = {' + ','.join(str(b) for b in frame) + '}; '
    f'unsigned n = b2l_net_trace(f, {len(frame)}, words, sizeof(words)); printf("%u|%s\\n", n, words); }}'
    for frame, _, _ in CASES)

WORDS = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_net_trace.h"
int main(void) {
 char words[B2L_NET_TRACE_WORDS];
''' + frames + r'''
 /* a small room: ended, never written past; no room at all: untouched */
 static const uint8_t syn[54] = { 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 8, 0, 0x45, 0, 0, 40, 0, 0, 0, 0, 64, 6, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0xc3, 0x50, 0xc0, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0x50, 0x02 };
 char small[16];
 memset(small, 0x55, sizeof(small));
 assert(b2l_net_trace(syn, sizeof(syn), small, 12) == B2L_NET_TRACE_NOTABLE);
 assert(strlen(small) == 11 && !strcmp(small, "one 4 TCP 5") && (unsigned char)small[12] == 0x55);
 assert(b2l_net_trace(syn, sizeof(syn), small + 13, 0) == B2L_NET_TRACE_NOTABLE && (unsigned char)small[13] == 0x55);
 return 0;
}
'''

# The part of b2l_net.c that keeps the lines, compiled as it is with the kernel's calls replaced.
start = NET.index('#define B2L_NET_TRACE_FIRST')
end = NET.index('/*\n * Count a frame by kind')
KEEPER = r'''
#include <assert.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_net_trace.h"
typedef struct { int held; } lck_mtx_t;
#define LCK_MTX_DECLARE(name, group) lck_mtx_t name      /* (the file says "static" itself) */
static lck_mtx_t b2l_net_lock;
static lck_mtx_t *trace_lock_seen;
static void lck_mtx_lock(lck_mtx_t *m) {
 assert(!m->held);
 if (m != &b2l_net_lock) { assert(!b2l_net_lock.held); trace_lock_seen = m; }   /* the order: its own lock first */
 m->held = 1;
}
static void lck_mtx_unlock(lck_mtx_t *m) { assert(m->held); m->held = 0; }
static uint64_t uptime;
static void clock_get_uptime(uint64_t *now) { *now = uptime; }
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) { *ns = t; }
static unsigned b2l_net_links = 2;
static char lines[64][700];
static unsigned said;
static void say_line(const char *format, ...) {
 va_list ap;
 va_start(ap, format);
 assert(said < 64);
 assert(!b2l_net_lock.held && trace_lock_seen && trace_lock_seen->held);   /* said outside en0's lock, one at a time */
 const int n = vsnprintf(lines[said], sizeof(lines[said]), format, ap);
 va_end(ap);
 assert(n > 0 && n < 640);                                                 /* a log line is 640 at most */
 said++;
}
#define b2l_diag_record say_line        /* the port's log: 640 characters a line */
''' + NET[start:end] + r'''
#undef b2l_diag_record
static unsigned count(const char *mark) {
 unsigned n = 0;
 for (unsigned i = 0; i < said; i++) for (const char *p = lines[i]; (p = strstr(p, mark)) != NULL; p++) n++;
 return n;
}
static void frame(const uint8_t *f, size_t length, int out) {
 lck_mtx_lock(&b2l_net_lock);
 const int say = b2l_net_trace_note(f, length, out);
 lck_mtx_unlock(&b2l_net_lock);
 if (say) b2l_net_trace_say();
}
int main(void) {
 /* an ARP question from a station that has an address, for another address */
 static const uint8_t ask[60] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 2, 0, 0, 0, 0, 2, 8, 6, 0, 1, 8, 0, 6, 4, 0, 1,
     [28] = 10, [31] = 1, [38] = 10, [41] = 2 };
 static const uint8_t syn[54] = { 2, 0, 0, 0, 0, 1, 2, 0, 0, 0, 0, 2, 8, 0, 0x45, 0, 0, 40, 0, 0, 0, 0, 64, 6, 0, 0, 0, 0, 0, 0,
     0, 0, 0, 0, 0xc3, 0x50, 0xc0, 0x01, 0, 0, 0, 0, 0, 0, 0, 0, 0x50, 0x02 };
 /* nothing waits: nothing is said */
 b2l_net_trace_say();
 assert(said == 0);
 /* a link comes up (as b2l_net_link does); 1.234 s later a frame comes in, then one goes out */
 b2l_net_trace_since = uptime = 5000000000ull;
 uptime += 1234000000ull;
 frame(ask, sizeof(ask), 0);
 uptime += 1000000ull;
 frame(syn, sizeof(syn), 1);
 assert(said == 0);                              /* the line waits until it is full, or a report, or the link's end */
 b2l_net_trace_say();
 assert(said == 1 && !strcmp(lines[0], "B2L NET: link 2 frames: 1.234< all ARP ask 60b; 1.235> one 4 TCP 50000>49153 S 54b\n"));
 b2l_net_trace_say();
 assert(said == 1);
 /* many: the first of each direction, then only the notable ones, then none; every line a whole number of frames */
 said = 0;
 for (unsigned i = 0; i < 400; i++) frame(ask, sizeof(ask), 0);
 for (unsigned i = 0; i < 100; i++) frame(syn, sizeof(syn), 0);
 for (unsigned i = 0; i < 10; i++) frame(ask, sizeof(ask), 1);
 b2l_net_trace_say();
 assert(count("< all ARP ask 60b") == B2L_NET_TRACE_FIRST - 1);     /* one was said before */
 assert(count("< one 4 TCP 50000>49153 S 54b") == B2L_NET_TRACE_LATER);
 assert(count("> all ARP ask 60b") == 10);
 assert(said > 10 && said < 64);
 for (unsigned i = 0; i < said; i++) {
  assert(!strncmp(lines[i], "B2L NET: link 2 frames: 1.235", 29) && lines[i][strlen(lines[i]) - 2] == 'b');
 }
 assert(b2l_net_trace_boot == 2 + (B2L_NET_TRACE_FIRST - 1) + B2L_NET_TRACE_LATER + 10);
 /* the next link has its own (b2l_net_link starts the three counts again), until the boot's share is used up */
 said = 0;
 b2l_net_links = 3;
 b2l_net_trace_first[0] = b2l_net_trace_first[1] = b2l_net_trace_later = 0;
 b2l_net_trace_since = uptime;
 b2l_net_trace_boot = B2L_NET_TRACE_BOOT - 1;
 frame(syn, sizeof(syn), 0);
 frame(syn, sizeof(syn), 0);
 b2l_net_trace_say();
 assert(said == 1 && !strcmp(lines[0], "B2L NET: link 3 frames: 0.000< one 4 TCP 50000>49153 S 54b\n"));
 /* b2l_net_trace=0: none */
 said = 0;
 b2l_net_trace_boot = 0;
 b2l_net_trace_on = 0;
 frame(syn, sizeof(syn), 0);
 b2l_net_trace_say();
 assert(said == 0);
 puts("en0's first frames as words: kept by link, a handful to a line, notable ones after the first, a share for the boot PASS");
 return 0;
}
'''

# b2l_net.c notes a frame where it counts it, says outside its lock, and starts again at each link
assert '#include "b2l_net_trace.h"' in NET
assert NET.count('say = b2l_net_trace_note(b2l_net_frames[slot], length, 1);') == 1
assert NET.count('const int say = b2l_net_up && b2l_net_trace_note(frame, length, 0);') == 1
assert NET.count('b2l_net_trace_say();') == 4       # going out, coming in, the link changing, a report
# the long lines do not go through printf, which ends a line at 255 characters
assert 'b2l_diag_record("B2L NET: link %u frames: %s\\n", link, b2l_net_trace_said);' in NET
assert 'b2l_diag_record("B2L NET: link %u, %s: for one station' in NET and 'b2l_diag_record("B2L NET: en0 link %s; out' in NET
assert not re.search(r'[^_]printf\("B2L NET: (link %u|en0 link %s)', NET)
assert 'b2l_net_trace_first[0] = b2l_net_trace_first[1] = b2l_net_trace_later = 0;' in NET
assert 'clock_get_uptime(&b2l_net_trace_since);' in NET
assert 'PE_parse_boot_argn("b2l_net_trace", &b2l_net_trace_on, sizeof(b2l_net_trace_on));' in NET
link = NET[NET.index('\nb2l_net_link(int up)'):NET.index('/* en0, once:')]
assert link.index('b2l_net_trace_say();') < link.index('lck_mtx_lock(&b2l_net_lock);')    # the old link's, under its number


def run(program, td, name):
    d = pathlib.Path(td)
    (d / f'{name}.c').write_text(program)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(HEADER_DIR), str(d / f'{name}.c'), '-o', str(d / name)], check=True)
    return subprocess.run([str(d / name)], check=True, capture_output=True, text=True).stdout


with tempfile.TemporaryDirectory() as td:
    told = run(WORDS, td, 'words').splitlines()
    assert len(told) == len(CASES), (len(told), len(CASES))
    def whole(frame, words):
        return words if len(frame) < 14 else f'{words} {len(frame)}b'
    wrong = [f'{line!r} is not {notable}|{whole(frame, words)!r}' for line, (frame, words, notable) in zip(told, CASES)
             if line != f'{notable}|{whole(frame, words)}']
    assert not wrong, '\n' + '\n'.join(wrong)
    for line in told:
        # never an address, never a person's name, never what a text record says
        assert not re.search(r'[Ss]ecret|AA:BB|10\.1\.2\.3|id=', line), line
    print(run(KEEPER, td, 'keeper'), end='')
print("en0's first frames as words: whom they are for, what they are, what mDNS asks and answers, never who PASS")
