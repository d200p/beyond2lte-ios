#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""en0's frames by kind (xnu-overlay/bsd/net/b2l_net_kinds.h), round 135.

Boot 137 left one question open: the phone was on the car's network with its CarPlay control service announced,
the car never connected, and nothing said whether it had tried. The header counts what would say it: whom a frame
is for, mDNS, TCP connections opened, accepted and refused, and the ports meant; never an address or a payload.
The frames here are built by Python and counted by the real header.
"""
import pathlib
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / 'xnu-overlay/bsd/net'
NET = (HEADER_DIR / 'b2l_net.c').read_text()

US, CAR, EVERYONE = bytes.fromhex('020000000001'), bytes.fromhex('020000000002'), b'\xff' * 6
GROUP4, GROUP6 = bytes.fromhex('01005e0000fb'), bytes.fromhex('3333000000fb')


def ipv4(proto, payload, options=b'', offset=0):
    ihl = 5 + len(options) // 4
    return struct.pack('>BBHHHBBH4s4s', 0x40 | ihl, 0, 20 + len(options) + len(payload), 0, offset, 64, proto, 0,
                       bytes(4), bytes(4)) + options + payload


def ipv6(next_header, payload):
    return struct.pack('>IHBB16s16s', 0x60000000, len(payload), next_header, 255, bytes(16), bytes(16)) + payload


def udp(src, dst, size=12):
    return struct.pack('>HHHH', src, dst, 8 + size, 0) + bytes(size)


def tcp(src, dst, flags):
    return struct.pack('>HHIIBBHHH', src, dst, 0, 0, 0x50, flags, 65535, 0, 0)


def eth(dst, kind, payload):
    return dst + CAR + struct.pack('>H', kind) + payload


SYN, ACK, RST, FIN = 0x02, 0x10, 0x04, 0x01
FRAMES = [
    # the car asks for the phone's control port, twice, and for another port once
    eth(US, 0x0800, ipv4(6, tcp(50000, 49153, SYN))),
    eth(US, 0x0800, ipv4(6, tcp(50000, 49153, SYN))),
    eth(US, 0x86dd, ipv6(6, tcp(50001, 7000, SYN))),
    # a yes, a no, and plain data
    eth(US, 0x0800, ipv4(6, tcp(49153, 50000, SYN | ACK))),
    eth(US, 0x0800, ipv4(6, tcp(49153, 50000, RST | ACK))),
    eth(US, 0x0800, ipv4(6, tcp(49153, 50000, ACK))),
    eth(US, 0x0800, ipv4(6, tcp(49153, 50000, FIN | ACK), options=bytes(8))),
    # mDNS to the group, over both IP versions, and an answer sent to this station alone from port 5353
    eth(GROUP4, 0x0800, ipv4(17, udp(5353, 5353))),
    eth(GROUP6, 0x86dd, ipv6(17, udp(5353, 5353))),
    eth(US, 0x0800, ipv4(17, udp(5353, 61000))),
    # DHCP to everyone; other UDP
    eth(EVERYONE, 0x0800, ipv4(17, udp(67, 68))),
    eth(EVERYONE, 0x0800, ipv4(17, udp(1900, 1900))),
    # ICMP of both kinds, IGMP, a group report behind hop-by-hop options, ARP
    eth(US, 0x0800, ipv4(1, bytes(8))),
    eth(GROUP6, 0x86dd, ipv6(58, bytes(24))),
    eth(GROUP4, 0x0800, ipv4(2, bytes(8), options=bytes(4))),
    eth(GROUP6, 0x86dd, ipv6(0, bytes([58, 0, 5, 2, 0, 0, 1, 0]) + bytes(24))),
    eth(EVERYONE, 0x0806, bytes(28)),
    # a later piece of a packet in pieces (IPv4, and IPv6's fragment header); the first piece of one is counted
    eth(US, 0x0800, ipv4(17, bytes(32), offset=185)),
    eth(US, 0x86dd, ipv6(44, bytes([17, 0, 0x05, 0xa8, 0, 0, 0, 1]) + bytes(32))),
    eth(US, 0x86dd, ipv6(44, bytes([17, 0, 0x00, 0x01, 0, 0, 0, 1]) + udp(4000, 4001))),
    # too short for what they say they are: counted for whom they are for and nothing else
    eth(US, 0x0800, ipv4(6, b'')[:20] + bytes(13)),
    eth(US, 0x0800, bytes(19)),
    eth(US, 0x86dd, bytes(39)),
    eth(US, 0x0800, bytes([0x4f]) + bytes(40)),
    eth(US, 0x86dd, ipv6(0, bytes([17, 9, 0, 0, 0, 0, 0, 0]))),
    US + CAR,                                     # 12 bytes: not a frame at all
]

body = '\n'.join(
    ' { static const uint8_t f[] = {' + ','.join(str(b) for b in frame) + f'}}; b2l_net_kind(&k, f, {len(frame)}); }}'
    for frame in FRAMES)

PROGRAM = r'''
#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "b2l_net_kinds.h"
int main(void) {
 static struct b2l_net_kinds k;
 char text[96];
''' + body + r'''
 /* whom: 17 for one station (the last, 12 bytes, is nobody's), 3 for everyone, 5 for groups ... */
 assert(k.alone == 17 && k.everyone == 3 && k.groups == 5);
 /* ... UDP 6 (3 of them mDNS), TCP 7: opened 3, accepted 1, refused 1; ICMP 3 (one behind options), IGMP 1 */
 assert(k.udp == 6 && k.mdns == 3 && k.tcp == 7 && k.tcp_opened == 3 && k.tcp_accepted == 1 && k.tcp_refused == 1);
 assert(k.icmp == 3 && k.igmp == 1 && k.pieces == 2);
 /* the ports meant, in the order first seen */
 assert(k.opened_to[0].port == 49153 && k.opened_to[0].count == 2 && k.opened_to[1].port == 7000 &&
     k.opened_to[1].count == 1 && !k.opened_to[2].count && !k.opened_to_more);
 b2l_net_ports_text(k.opened_to, k.opened_to_more, text, sizeof(text));
 assert(!strcmp(text, " 49153 x2, 7000 x1"));
 b2l_net_ports_text(k.udp_to, k.udp_to_more, text, sizeof(text));
 assert(!strcmp(text, " 5353 x2, 61000 x1, 68 x1, 1900 x1, 4001 x1"));

 /* nothing: " none"; more ports than places: the rest is a count; a small room: ended, never past it */
 static struct b2l_net_kinds none;
 b2l_net_ports_text(none.udp_to, 0, text, sizeof(text));
 assert(!strcmp(text, " none"));
 for (unsigned p = 0; p < 9; p++) for (unsigned n = 0; n <= p; n++) b2l_net_port_note(none.udp_to, &none.udp_to_more, 1000 + p);
 assert(none.udp_to[5].port == 1005 && none.udp_to[5].count == 6 && none.udp_to_more == 7 + 8 + 9);
 b2l_net_ports_text(none.udp_to, none.udp_to_more, text, sizeof(text));
 assert(!strcmp(text, " 1000 x1, 1001 x2, 1002 x3, 1003 x4, 1004 x5, 1005 x6, 24 to others"));
 memset(text, 0x55, sizeof(text));
 b2l_net_ports_text(none.udp_to, none.udp_to_more, text, 12);
 assert(strlen(text) < 12 && (unsigned char)text[12] == 0x55 && !strncmp(text, " 1000 x1, 1", 11));
 b2l_net_ports_text(none.udp_to, none.udp_to_more, text, 0);
 /* only "to others": no comma before it */
 static struct b2l_net_port empty[B2L_NET_PORTS];
 b2l_net_ports_text(empty, 3, text, sizeof(text));
 assert(!strcmp(text, " 3 to others"));
 puts("en0's frames by kind: whom they are for, mDNS, connections opened, accepted and refused, the ports meant PASS");
 return 0;
}
'''

# b2l_net.c counts both ways with it, starts again at each link, and says both in its report
assert '#include "b2l_net_kinds.h"' in NET
assert NET.count('b2l_net_kind(&b2l_net_kinds_out, b2l_net_frames[slot], length);') == 1
assert NET.count('b2l_net_kind(&b2l_net_kinds_in, frame, length);') == 1
assert 'bzero(&b2l_net_kinds_out, sizeof(b2l_net_kinds_out));' in NET and 'bzero(&b2l_net_kinds_in, sizeof(b2l_net_kinds_in));' in NET
assert "for (unsigned d = 0; d < 2 && (!up || told <= 5 || told % 10 == 0); d++) {" in NET
assert '"B2L NET: link %u, %s: for one station %u, for everyone %u, for groups %u; UDP %u (mDNS %u; to ports%s); "' in NET

with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 't.c').write_text(PROGRAM)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(HEADER_DIR), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
