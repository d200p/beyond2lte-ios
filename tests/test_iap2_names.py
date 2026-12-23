#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the phone's names taken away from a car over iAP2 (b2l_iap2_trace.h, `away`; B2LBluetooth.cpp).

Another car with the same maker's head unit invites the phone to CarPlay when it does not hear message 0x4E0E and never
when it hears it. The message cannot be cut out of a packet that iOS has numbered, so it goes out under a number that
nobody has. The streams are built here and go byte by byte through the real header as in the H4 worker: every byte that
comes out must be the one that went in but for that number and the check byte of its packet, which must be right, also
when the packet is sent again and when the message is in two packets.
"""
import pathlib
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'
OUT, IN = 0, 1
SYN, ACK = 0x80, 0x40
NAMES, NOBODY = 0x4e0e, 0x4efe


def check(data):
    return (0x100 - sum(data)) & 0xff


def link(control, sequence, session=0, payload=b''):
    header = struct.pack('>BBHBBBB', 0xff, 0x5a, 9 + (len(payload) + 1 if payload else 0), control, sequence, 7, session)
    header += bytes([check(header)])
    return header + (payload + bytes([check(payload)]) if payload else b'')


def message(number, *data):
    body = b''.join(struct.pack('>HH', 4 + len(d), i) + d for i, d in enumerate(data))
    return struct.pack('>BBHH', 0x40, 0x40, 6 + len(body), number) + body


def acl(data, credit=False, pieces=()):
    length = bytes([len(data) << 1 | 1]) if len(data) < 128 else bytes([(len(data) & 0x7f) << 1, len(data) >> 7])
    frame = bytes([0x0b, 0xff if credit else 0xef]) + length + (b'\x21' if credit else b'') + data + b'\x9a'
    pdu = struct.pack('<HH', len(frame), 0x41) + frame
    cuts = [0, *pieces, len(pdu)]
    return [b'\x02' + struct.pack('<HH', 0x00b | (0x2000 if a == 0 else 0x1000), b - a) + pdu[a:b] for a, b in zip(cuts, cuts[1:])]


def names(number):
    return message(number, b'AA:BB:CC:DD:EE:FF\0', b'0123456789ABCDEF01234567\0')


steps, expected = [], []        # (direction, away, packet)


def send(away, make, direction=OUT, changed=None, **how):
    """make(number): the link packet when the names go out under `number`."""
    changed = away and direction == OUT if changed is None else changed
    for packet, want in zip(acl(make(NAMES), **how), acl(make(NOBODY if changed else NAMES), **how)):
        steps.append((direction, away, packet))
        expected.append(want)


whole = lambda n: link(ACK, 0x11, 10, names(n))
send(0, whole)                                                  # as iOS says it
send(0, lambda n: link(SYN | ACK, 0x20, 0, bytes([1, 4, 8, 0, 5, 220, 0, 73, 30, 3, 10, 0, 1])))
send(1, lambda n: link(ACK, 0x21, 10, names(n)))
send(1, lambda n: link(ACK, 0x21, 10, names(n)), credit=True)   # sent again
send(0, lambda n: link(ACK, 0x21, 10, names(n)), changed=True)  # and again, when it would not be taken away any more
send(1, lambda n: link(ACK, 0x22, 10, message(0x5702) + names(n) + message(0x4e0d, b'\x01')), pieces=(1, 30, 41))
send(1, lambda n: link(ACK, 0x23, 10, message(0x4e0d, b'\x01')))
send(1, lambda n: link(ACK, 0x24, 11, names(NAMES)[2:]))        # not a control session's bytes
for cut in (1, 3, 4, 5, 6, 20):                                 # in two packets, cut before, in and after the number
    send(1, lambda n: link(ACK, 0x30 + cut, 10, names(n)[:cut]))
    send(1, lambda n: link(ACK, 0x50 + cut, 10, names(n)[cut:]))
    send(1, lambda n: link(ACK, 0x50 + cut, 10, names(n)[cut:]))
send(1, lambda n: link(ACK, 0x70, 10, names(n)), direction=IN)  # from the car: never touched
send(1, lambda n: link(ACK, 0x71, 10, message(0x4e09, bytes.fromhex('40400008') + struct.pack('>H', NAMES))), changed=False)
send(1, lambda n: link(ACK, 0x72, 10, names(n)))
send(0, lambda n: link(ACK, 0x73, 10, names(n)))
taken = 1 + 1 + 6 + 1

PROGRAM = r'''
#include <stdio.h>
#include <string.h>
#include "b2l_iap2_trace.h"
static const unsigned char steps[] = { %(steps)s }, want[] = { %(want)s };
static void say(void *context, const char *line) { (void)context; printf("%%s\n", line); }
static struct b2l_iap2 t;
int main(void)
{
	size_t to = 0;
	unsigned bad = 0, number = 0;
	b2l_iap2_begin(&t, say, NULL);
	for (size_t at = 0; at < sizeof(steps); number++) {
		const unsigned direction = steps[at], length = steps[at + 2] | (unsigned)steps[at + 3] << 8;
		const unsigned char *packet = steps + at + 4;
		t.away = steps[at + 1];
		for (unsigned i = 0; i < length; i++, to++) {
			b2l_iap2_h4(&t, direction, packet[0], i, packet[i]);
			const unsigned char b = t.swap && direction == B2L_IAP2_OUT ? t.with : packet[i];
			if (t.swap && direction == B2L_IAP2_IN) { printf("BAD: a byte of the car's changed\n"); bad++; }
			if (b != want[to] && bad++ < 9) { printf("BAD: packet %%u byte %%u: %%02x, wanted %%02x\n", number, i, b, want[to]); }
		}
		at += 4 + length;
	}
	printf("%%u names, %%u taken, %%u bad\n", t.names, t.taken, bad);
	return 0;
}
'''

with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    blob = b''.join(bytes([direction, away]) + struct.pack('<H', len(p)) + p for direction, away, p in steps)
    (d / 'names.c').write_text(PROGRAM % {'steps': ','.join(map(str, blob)), 'want': ','.join(map(str, b''.join(expected)))})
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I' + str(ARM),
                    str(d / 'names.c'), '-o', str(d / 'names')], check=True)
    told = subprocess.run([str(d / 'names')], check=True, capture_output=True, text=True).stdout.splitlines()
said = [line for line in told if 'message 4e0e' in line and 'says' in line]
assert told[-1] == f'{taken + 2} names, {taken} taken, 0 bad', '\n'.join(told)
assert len([line for line in said if 'taken away from the car' in line]) == taken, '\n'.join(said)
assert not any('AA:BB' in line or '01234567' in line for line in told)

worker = (ARM / 'B2LBluetooth.cpp').read_text(encoding='utf-8')
transmit = worker[worker.index('uint8_t b = bt_tx[bt_tx_tail++'):]
# the byte is read first and written after, and the answer is asked for without bt_lock (it takes en0's)
assert transmit.index('b2l_iap2_h4(') < transmit.index('b = bt_iap2.with') < transmit.index('wr(uart, U_TXH, b)')
serve = worker[worker.index('B2LBluetooth::h4Serve'):]
assert serve.index('bt_names_away(bt_iap2.names)') < serve.index('IOLockLock(bt_lock);\n\t\twhile')
print('the names over iAP2: taken away or left, sent again, in two packets, check bytes right PASS')
