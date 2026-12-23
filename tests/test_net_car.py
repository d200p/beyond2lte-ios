#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: a car's AirPlay as iOS is to see it (xnu-overlay/bsd/net/b2l_net_car.h).

A car that has the bit CarPlayControl in its AirPlay service's features is expected to invite the phone, and the user's
car never does; without the bit iOS calls the car. The frames are built here and go through the real header: only the
one digit and the checksum may change, only for a car; and a refusal from the car's port before any connection is held
back, nothing else.
"""
import pathlib
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
NET = ROOT / 'xnu-overlay/bsd/net'
A4, B4 = bytes([10, 1, 2, 3]), bytes([224, 0, 0, 251])
A6, B6 = bytes.fromhex('fe80' + '00' * 13 + '07'), bytes.fromhex('ff02' + '00' * 13 + 'fb')


def checksum(data):
    data += b'\0' * (len(data) % 2)
    total = sum(struct.unpack('>%dH' % (len(data) // 2), data))
    while total >> 16:
        total = (total & 0xffff) + (total >> 16)
    return ~total & 0xffff


def packet(protocol, segment, six=False, options=b'', piece=0):
    """An Ethernet frame round a UDP or TCP segment, with the checksum that its two addresses give."""
    place = 6 if protocol == 17 else 16
    pseudo = (A6 + B6 + struct.pack('>II', len(segment), protocol)) if six else (
        A4 + B4 + struct.pack('>BBH', 0, protocol, len(segment)))
    value = checksum(pseudo + segment) or 0xffff
    segment = segment[:place] + struct.pack('>H', value) + segment[place + 2:]
    if six:
        head = struct.pack('>IHBB', 0x60000000, len(segment), protocol, 255) + A6 + B6
        return bytes(12) + b'\x86\xdd' + head + segment
    head = struct.pack('>BBHHHBBH', 0x45 + len(options) // 4, 0, 20 + len(options) + len(segment), 0, piece, 255, protocol,
                       0) + A4 + B4 + options
    return bytes(12) + b'\x08\0' + head + segment


def right(frame):
    """The transport checksum of a frame made by packet() is that of what it carries."""
    if frame[12:14] == b'\x86\xdd':
        segment, pseudo, protocol = frame[54:], frame[22:54], frame[20]
        pseudo += struct.pack('>II', len(segment), protocol)
    else:
        start = 14 + (frame[14] & 15) * 4
        segment, protocol = frame[start:14 + struct.unpack('>H', frame[16:18])[0]], frame[23]
        pseudo = frame[26:34] + struct.pack('>BBH', 0, protocol, len(segment))
    return checksum(pseudo + segment) == 0


def label(*parts, to=None):
    packed = b''.join(bytes([len(p)]) + p.encode() for p in parts)
    return packed + (b'\0' if to is None else struct.pack('>H', 0xc000 | to))


def text(*strings):
    return b''.join(bytes([len(s)]) + s.encode() for s in strings)


def record(owner, kind, data, ttl=120):
    return owner + struct.pack('>HHIH', kind, 0x8001, ttl, len(data)) + data


def dns(answers, flags=0x8400, questions=()):
    return struct.pack('>HHHHHH', 0, flags, len(questions), len(answers), 0, 0) + b''.join(list(questions) + list(answers))


def udp(payload, port=5353):
    return struct.pack('>HHHH', port, 5353, 8 + len(payload), 0) + payload


def tcp(port, flags, sequence):
    return struct.pack('>HHIIBBHHH', port, 50000, sequence, 77, 0x50, flags, 0, 0, 0)


AIRPLAY = label('_airplay', '_tcp', 'local')


def announced(features, before=('deviceid=02:00:00:00:00:07',), after=('flags=0x4', 'model=Car'), owner=None):
    """What a car sends: the pointer first, the service's own records with their names shortened to it."""
    strings = [*before, *([features] if features else []), *after]
    return dns([record(AIRPLAY, 12, label('A Car', to=12)),
                record(owner or label('A Car', to=12), 16, text(*strings)),
                record(label('A Car', to=12), 33, struct.pack('>HHH', 0, 0, 7000) + label('host', 'local'))])


def main():
    cases = []          # (name, frame, what is done, the frame after it)

    def answer(what, had, now, padding=b'', **more):
        for six in (False, True):
            for odd in ('', 'x'):       # the digit on an even and on an odd place
                before = ('deviceid=02:00:00:00:00:07', 'pad=' + odd)
                frame = packet(17, udp(announced(had, before)), six=six, **({} if six else more)) + padding
                want = frame if now is None else packet(17, udp(announced(now, before)), six=six, **({} if six else more)) + padding
                cases.append((what, frame, 0 if now is None else 1, want))

    answer('a car', 'features=0x445F8A00,0x1C361', 'features=0x445F8A00,0x1C341')
    answer('a car, small letters', 'features=0x445f8a00,0xef', 'features=0x445f8a00,0xcf')
    answer('a car, capitals', 'features=0x445F8A00,0xBF1', 'features=0x445F8A00,0xBD1')
    answer('a car, capitals, the bit', 'features=0x445F8A00,0xBB', 'features=0x445F8A00,0x9B')
    answer('a car, the key in capitals', 'Features=0x1,0x21', 'Features=0x1,0x01')
    answer('a car behind IP options, and padded', 'features=0x1,0x33', 'features=0x1,0x13', options=bytes([1] * 4), padding=bytes(6))
    answer('a car without the bit', 'features=0x445F8A00,0x1C341', None)
    answer('a car with one digit', 'features=0x445F8A00,0x1', None)
    answer('a television', 'features=0x4A7FDFD5,0x3C177FDE', None)
    answer('a loudspeaker of old', 'features=0x445F8A00', None)
    answer('not a number', 'features=0x445F8A00,0x1C3G1', None)
    answer('nothing after the comma', 'features=0x445F8A00,0x', None)
    answer('no features', None, None)
    car = announced('features=0x1,0x21')
    # not an answer, not from mDNS's port, another service, a piece of a packet, cut short, a name in a circle
    asks = dns([record(AIRPLAY, 16, text('features=0x1,0x21'))], flags=0)
    raop = dns([record(label('A Car', '_raop', '_tcp', 'local'), 16, text('features=0x1,0x21'))])
    for what, frame in (('a question', packet(17, udp(asks))), ('another port', packet(17, udp(car, port=5354))),
                        ('another service', packet(17, udp(raop))), ('a piece', packet(17, udp(car), piece=0x2000)),
                        ('a later piece', packet(17, udp(car), piece=3)), ('cut short', packet(17, udp(car))[:-9]),
                        ('a circle', packet(17, udp(dns([record(struct.pack('>H', 0xc00c), 16, text('features=0x1,0x21'))])))),
                        ('too long a string', packet(17, udp(dns([record(AIRPLAY, 16, b'\x40features=0x1,0x21')]))))):
        cases.append((what, frame, 0, frame))
    # no checksum stays none; two records in one message
    bare = bytearray(packet(17, udp(car)))
    bare[40:42] = b'\0\0'
    cases.append(('no checksum', bytes(bare), 1, bytes(bare).replace(b'0x1,0x21', b'0x1,0x01')))
    twice = [record(label('A', '_airplay', '_tcp', 'local'), 16, text('features=0x1,0x21')),
             record(label('B', '_airplay', '_tcp', 'local'), 16, text('features=0x1,0x23'))]
    after = [record(label('A', '_airplay', '_tcp', 'local'), 16, text('features=0x1,0x01')),
             record(label('B', '_airplay', '_tcp', 'local'), 16, text('features=0x1,0x03'))]
    cases.append(('two in one, after a question', packet(17, udp(dns(twice, questions=[AIRPLAY + struct.pack('>HH', 12, 1)]))), 1,
                  packet(17, udp(dns(after, questions=[AIRPLAY + struct.pack('>HH', 12, 1)])))))
    for what, frame, done, want in cases:
        assert (frame != want) == (done == 1), what
        assert what in ('no checksum', 'cut short') or 'padded' in what or right(want), what
    # the port: refused before a connection (held back), refused later, open, another port, nothing of a car seen yet
    refused = packet(6, tcp(7000, 0x14, 0))
    ports = [(refused, 0, 0), (refused, 1, 2), (packet(6, tcp(7000, 0x14, 0), six=True), 1, 2), (packet(6, tcp(7000, 0x14, 9)), 1, 0),
             (packet(6, tcp(7000, 0x12, 0)), 1, 0), (packet(6, tcp(49153, 0x14, 0)), 1, 0)]

    def words(data):
        return '{' + ','.join(map(str, data)) + '}'

    source = ['#include <stddef.h>', '#include <stdint.h>', '#include <stdio.h>', '#include <string.h>', '#include "b2l_net_car.h"',
              'static uint8_t room[2048 + 64];', 'static int bad;',
              'static void one(const char *what, const uint8_t *in, size_t n, int done, const uint8_t *want) {',
              ' struct b2l_net_car car = { 0, 0, 0 };', ' memset(room, 0xa5, sizeof(room)); memcpy(room, in, n);',
              ' const int did = b2l_net_car_frame(&car, room, n);',
              ' if (did != done || memcmp(room, want, n) || room[n] != 0xa5 || (car.changed != 0) != (done == 1)) {',
              '  printf("%s: %d, wanted %d%s\\n", what, did, done, memcmp(room, want, n) ? ", other bytes" : ""); bad = 1; }',
              ' for (size_t cut = 0; cut < n; cut++) {     /* whatever its length, nothing beyond it is touched */',
              '  memset(room, 0xa5, sizeof(room)); memcpy(room, in, cut); b2l_net_car_frame(&car, room, cut);',
              '  if (room[cut] != 0xa5 || room[cut + 1] != 0xa5) { printf("%s: beyond %u\\n", what, (unsigned)cut); bad = 1; } } }',
              'static void port(unsigned k, const uint8_t *in, size_t n, unsigned cars, int done) {',
              ' struct b2l_net_car car = { cars, 0, 0 };', ' memcpy(room, in, n);',
              ' if (b2l_net_car_frame(&car, room, n) != done || memcmp(room, in, n)) { printf("port case %u\\n", k); bad = 1; } }']
    body = []
    for i, (what, frame, done, want) in enumerate(cases):
        source.append('static const uint8_t in%d[] = %s, out%d[] = %s;' % (i, words(frame), i, words(want)))
        body.append(' one("%s", in%d, sizeof(in%d), %d, out%d);' % (what, i, i, done, i))
    for i, (frame, cars, done) in enumerate(ports):
        source.append('static const uint8_t port%d[] = %s;' % (i, words(frame)))
        body.append(' port(%d, port%d, sizeof(port%d), %d, %d);' % (i, i, i, cars, done))
    source += ['int main(void) {', *body, ' struct b2l_net_car car = { 1, 0, 0 }; unsigned held = 0;',
               ' for (unsigned i = 0; i < 1000; i++) held += b2l_net_car_frame(&car, (uint8_t *)memcpy(room, port1, sizeof(port1)), '
               'sizeof(port1)) == B2L_NET_CAR_DROP;',
               ' if (held != B2L_NET_CAR_HELD) { printf("held %u\\n", held); bad = 1; }',
               ' puts(bad ? "FAIL" : "PASS"); return bad; }']
    with tempfile.TemporaryDirectory() as work:
        work = pathlib.Path(work)
        (work / 'car.c').write_text('\n'.join(source) + '\n')
        built = subprocess.run(['cc', '-Wall', '-I', str(NET), '-o', str(work / 'car'), str(work / 'car.c')],
                               capture_output=True, text=True)
        assert built.returncode == 0, built.stderr
        ran = subprocess.run([str(work / 'car')], capture_output=True, text=True)
        assert ran.returncode == 0 and ran.stdout.strip() == 'PASS', ran.stdout + ran.stderr

    driver = (NET / 'b2l_net.c').read_text(encoding='utf-8')
    enter = driver[driver.index('\nb2l_net_input('):]
    enter = enter[:enter.index('\n}\n')]
    # the trace shows what the car sent; the change is made on the copy that goes up, before it goes
    assert enter.index('b2l_net_trace_note(frame') < enter.index('b2l_net_car_frame(&b2l_net_car, mbuf_data(packet)')
    assert enter.index('b2l_net_car_frame(') < enter.index('ifnet_input(')
    assert '"b2l_net_car"' in driver
    print('net car: %d frames, %d answers of the port: passed' % (len(cases), len(ports)))


if __name__ == '__main__':
    main()
