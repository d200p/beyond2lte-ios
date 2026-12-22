#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Which iAP2 messages pass over Bluetooth (xnu-overlay/iokit/Kernel/arm/b2l_iap2_trace.h), round 136.

Seven tests in a car: everything up to the Bonjour announcement is there and the car never opens CarPlay's control
connection; iOS's own log does not keep what is said over iAP2. The header reads the H4 stream's ACL data down to the
message numbers. The streams here are built by Python the way a phone and a car send them (ACL fragments, L2CAP,
RFCOMM with and without the credit byte, iAP2 link packets, messages) and read by the real header; what it says is
compared, and nothing of a parameter's bytes may ever be in it.
"""
import pathlib
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER_DIR = ROOT / 'xnu-overlay/iokit/Kernel/arm'
OUT, IN = 0, 1
HANDLE = 0x00b
SYN, ACK, EAK, RST = 0x80, 0x40, 0x20, 0x10


def check(data):
    return (0x100 - sum(data)) & 0xff


def link(control, sequence, acknowledge, session=0, payload=b''):
    length = 9 + (len(payload) + 1 if payload else 0)
    header = struct.pack('>BBHBBBB', 0xff, 0x5a, length, control, sequence, acknowledge, session)
    header += bytes([check(header)])
    return header + (payload + bytes([check(payload)]) if payload else b'')


def parameter(number, data=b''):
    return struct.pack('>HH', 4 + len(data), number) + data


def message(number, *parameters):
    body = b''.join(parameters)
    return struct.pack('>BBHH', 0x40, 0x40, 6 + len(body), number) + body


def rfcomm(address, data, credit=False):
    length = bytes([len(data) << 1 | 1]) if len(data) < 128 else bytes([(len(data) & 0x7f) << 1, len(data) >> 7])
    return bytes([address, 0xff if credit else 0xef]) + length + (b'\x21' if credit else b'') + data + b'\x9a'


def l2cap(channel, payload):
    return struct.pack('<HH', len(payload), channel) + payload


def acl(pdu, pieces=None, handle=HANDLE):
    """H4 packets of one PDU: whole, or cut where `pieces` says."""
    cuts = [0] + list(pieces or []) + [len(pdu)]
    return [b'\x02' + struct.pack('<HH', handle | (0x2000 if i == 0 else 0x1000), b - a) + pdu[a:b]
            for i, (a, b) in enumerate(zip(cuts, cuts[1:]))]


def sent(direction, data, address=0x0b, channel=0x41, credit=False, pieces=None):
    return [(direction, packet) for packet in acl(l2cap(channel, rfcomm(address, data, credit)), pieces)]


CAR_ADDRESS, PHONE_ADDRESS = 0x09, 0x0b
steps = []
want = []


def say(direction, text):
    want.append(('iOS says on' if direction == OUT else 'iOS hears on') + f' link {HANDLE}: ' + text)


# 1. both ask "iAP2?"
steps += sent(OUT, bytes.fromhex('ff550200ee10'), PHONE_ADDRESS)
say(OUT, 'the six bytes that ask "iAP2?"')
steps += sent(IN, bytes.fromhex('ff550200ee10'), CAR_ADDRESS, credit=True)
say(IN, 'the six bytes that ask "iAP2?"')

# 2. the car's SYN with its settings and two sessions, the phone's SYN+ACK
settings = struct.pack('>BBHHHBB', 1, 4, 2048, 1500, 73, 30, 3) + bytes([10, 0, 1, 11, 2, 1])
steps += sent(IN, link(SYN, 0x2b, 0, 0, settings), CAR_ADDRESS)
say(IN, 'link packet SYN, sequence 43: version 1, packets up to 2048 bytes, 4 outstanding, sent again after 1500 ms up to '
        '30 times; sessions 10:control 11:accessory data')
steps += sent(OUT, link(SYN | ACK, 0x10, 0x2b, 0, settings), PHONE_ADDRESS)
say(OUT, 'link packet SYN+ACK, sequence 16: version 1, packets up to 2048 bytes, 4 outstanding, sent again after 1500 ms '
         'up to 30 times; sessions 10:control 11:accessory data')

# 3. the identification: 300 bytes, in two RFCOMM frames (the first with a two-byte length and the credit byte, cut in
#    three ACL packets), with names that must not be said and the two lists of message numbers
sends, takes = [0x4e09, 0xaa01, 0x1d01, 0x5703], [0x4e0d, 0x4e0e, 0x5702, 0xaa00, 0x1d00]
identification = message(
    0x1d01, parameter(0, b'SecretCarName\0'), parameter(1, b'SecretModel\0'), parameter(3, b'SecretSerial0123456789\0'),
    parameter(6, b''.join(struct.pack('>H', n) for n in sends)), parameter(7, b''.join(struct.pack('>H', n) for n in takes)),
    parameter(8, b'\x00'), parameter(16, b'S' * 150))
packet = link(ACK, 0x2c, 0x10, 10, identification)
steps += sent(IN, packet[:200], CAR_ADDRESS, credit=True, pieces=[1, 90])
steps += sent(IN, packet[200:], CAR_ADDRESS)
say(IN, f'message 1d01, {len(identification)} bytes: the accessory sends 4e09 aa01 1d01 5703; the accessory takes 4e0d 4e0e '
        '5702 aa00 1d00; parameters (number/bytes) 0/14 1/12 3/23 6/8 7/10 8/1 16/150')

# 4. the phone: transport identifiers, the request for the Wi-Fi settings, "available"; two messages in one packet
steps += sent(OUT, link(ACK, 0x11, 0x2c, 10, message(0x4e0e, parameter(0, b'AA:BB:CC:DD:EE:FF\0'), parameter(1, b'U' * 40 + b'\0'))),
              PHONE_ADDRESS)
say(OUT, 'message 4e0e, 73 bytes: parameters (number/bytes) 0/18 1/41')
steps += sent(OUT, link(ACK, 0x12, 0x2c, 10, message(0x5702) + message(0x4e0d, parameter(0, b'\x01'))), PHONE_ADDRESS)
say(OUT, 'message 5702, 6 bytes')
say(OUT, 'message 4e0d, 11 bytes: wireless CarPlay update, its value 1; parameters (number/bytes) 0/1')

# 5. the car's answer: nothing of it but its number and length
answer = message(0x5703, parameter(0, b'SecretNetwork\0'), parameter(1, b'SecretPassphrase\0'), parameter(2, b'\x02'), parameter(3, b'\x95'))
steps += sent(IN, link(ACK, 0x2d, 0x12, 10, answer), CAR_ADDRESS)
say(IN, f'message 5703, {len(answer)} bytes')

# 6. the same packet again (the acknowledgement was lost): said as sent again, its message not said twice
steps += sent(IN, link(ACK, 0x2d, 0x12, 10, answer), CAR_ADDRESS)
say(IN, f'link packet 45 sent again ({9 + len(answer) + 1} bytes)')

# 7. a message in two link packets
long_message = message(0x4e0d, parameter(0, b'\x00'), parameter(9, b'x' * 60))
steps += sent(OUT, link(ACK, 0x13, 0x2d, 10, long_message[:20]), PHONE_ADDRESS)
steps += sent(OUT, link(ACK, 0x14, 0x2d, 10, long_message[20:]), PHONE_ADDRESS)
say(OUT, f'message 4e0d, {len(long_message)} bytes: wireless CarPlay update, its value 0; parameters (number/bytes) 0/1 9/60')

# 8. one number many times: said three times, then counted; an acknowledgement alone is not said
for i in range(5):
    steps += sent(IN, link(ACK, 0x2e + i, 0x14, 10, message(0x4155, parameter(0, bytes([i])))), CAR_ADDRESS)
    steps += sent(OUT, link(ACK, 0x14, 0x2e + i), PHONE_ADDRESS)
say(IN, 'message 4155, 11 bytes: parameters (number/bytes) 0/1')
say(IN, 'message 4155, 11 bytes: parameters (number/bytes) 0/1')
say(IN, 'message 4155, 11 bytes: parameters (number/bytes) 0/1 (this number is only counted from now on)')

# 9. accessory data (not a control session's bytes) is passed over; what is not RFCOMM is not read:
#    signalling, a PDU whose lengths do not add up, a continuation without a beginning
steps += sent(IN, link(ACK, 0x33, 0x14, 11, b'\x01\x02SecretAccessoryData'), CAR_ADDRESS)
steps += [(IN, p) for p in acl(l2cap(0x0001, link(ACK, 1, 1, 10, message(0x4e0d, parameter(0, b'\x01')))))]
steps += [(IN, p) for p in acl(l2cap(0x0043, bytes([CAR_ADDRESS, 0xef, 0x41]) + link(ACK, 1, 1, 10, message(0x4e0d))))]
steps += [(IN, b'\x02' + struct.pack('<HH', 0x1000 | 0x00c, 24) + link(ACK, 1, 1, 10, message(0x4e0d)) + b'pad')]

# 9b. who opens what: L2CAP asks for RFCOMM and is answered (a "not yet" is not said), RFCOMM channels, a channel closed;
#     a signalling PDU cut in two ACL packets; another link's continuation in between is passed over
def signal(direction, code, body, pieces=None):
    return [(direction, p) for p in acl(l2cap(0x0001, bytes([code, 7]) + struct.pack('<H', len(body)) + body), pieces)]


steps += signal(IN, 0x02, struct.pack('<HH', 0x0003, 0x0044))
say(IN, 'L2CAP asks to open a channel for service 0x0003 (RFCOMM)')
steps += signal(OUT, 0x03, struct.pack('<HHHH', 0x0050, 0x0044, 1, 2))
first, second = signal(OUT, 0x03, struct.pack('<HHHH', 0x0050, 0x0044, 0, 0), pieces=[6])
steps += [first, (OUT, b'\x02' + struct.pack('<HH', 0x1000 | 0x00c, 5) + b'\x03\x07\x08\x00\x09'), second]
say(OUT, 'L2CAP answers a request to open: opened (result 0)')
steps += signal(IN, 0x03, struct.pack('<HHHH', 0, 0x0045, 2, 0))
say(IN, 'L2CAP answers a request to open: no such service (result 2)')
steps += [(IN, p) for p in acl(l2cap(0x0044, bytes([0x03, 0x3f, 0x01, 0x1c])))]
say(IN, 'RFCOMM session, channel 0: asks to open')
steps += [(OUT, p) for p in acl(l2cap(0x0050, bytes([0x03, 0x73, 0x01, 0xd7])))]
say(OUT, 'RFCOMM session, channel 0: agrees')
steps += [(IN, p) for p in acl(l2cap(0x0044, bytes([0x2b, 0x3f, 0x01, 0x1c])))]
say(IN, 'RFCOMM channel 5: asks to open')
steps += [(OUT, p) for p in acl(l2cap(0x0050, bytes([0x2b, 0x1f, 0x01, 0xd7])))]
say(OUT, 'RFCOMM channel 5: refuses or is closed')
steps += [(IN, p) for p in acl(l2cap(0x0044, bytes([0x2b, 0x53, 0x01, 0xd7])))]
say(IN, 'RFCOMM channel 5: closes')
steps += signal(IN, 0x06, struct.pack('<HH', 0x0050, 0x0044))
say(IN, 'L2CAP closes a channel')
steps += signal(OUT, 0x01, struct.pack('<H', 2))
say(OUT, 'L2CAP refuses a command (reason 2)')

# 9c. a message in two link packets with another session's packet between them: the message is still whole
halves = message(0x4e09, parameter(0, b'\x01'), parameter(1, b'n' * 30))
steps += sent(IN, link(ACK, 0x40, 0x14, 10, halves[:12]), CAR_ADDRESS)
steps += sent(IN, link(ACK, 0x41, 0x14, 11, b'@@' + b'\x00\x40\x12\x34' + b'SecretAccessoryData'), CAR_ADDRESS)
steps += sent(IN, link(ACK, 0x42, 0x14, 10, halves[12:]), CAR_ADDRESS)
say(IN, f'message 4e09, {len(halves)} bytes: parameters (number/bytes) 0/1 1/30')

# 10. a reset and a refusal, then a new SYN: the numbers are said from the start again
steps += sent(IN, link(RST, 0x43, 0x14), CAR_ADDRESS)
say(IN, 'link packet RST (reset), sequence 67, acknowledging 20')
steps += sent(OUT, link(EAK | ACK, 0x15, 0x33, 0, b'\x34'), PHONE_ADDRESS)
say(OUT, 'link packet EAK (some packets missing), sequence 21, acknowledging 51')
steps += sent(IN, link(SYN, 0x50, 0), CAR_ADDRESS)
say(IN, 'link packet SYN without its settings, sequence 80')
steps += sent(IN, link(ACK, 0x51, 0x15, 10, message(0x4155, parameter(0, b'\x07'))), CAR_ADDRESS)
say(IN, 'message 4155, 11 bytes: parameters (number/bytes) 0/1')

SUMS = ('iAP2 so far: iOS said 4 messages in 11 link packets (0 sent again, 0 with a header check that does not add up), '
        'heard 9 in 16 (1 again, 0); 29 lines said (10 about channels), 2 messages or lines only counted')

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_iap2_trace.h"

static const unsigned char steps[] = { %(bytes)s };
static void say(void *context, const char *line) { (void)context; puts(line); }
static struct b2l_iap2 t;

int main(void)
{
	b2l_iap2_begin(&t, say, NULL);
	for (size_t at = 0; at < sizeof(steps);) {
		const unsigned direction = steps[at], length = steps[at + 1] | (unsigned)steps[at + 2] << 8;
		const unsigned char *packet = steps + at + 3;
		for (unsigned i = 0; i < length; i++) {
			b2l_iap2_h4(&t, direction, packet[0], i, packet[i]);
		}
		at += 3 + length;
	}
	char sums[400];
	(void)b2l_iap2_sums(&t, sums, sizeof(sums));
	puts(sums);
	/* the room for lines runs out without a word more, and is counted */
	t.lines = B2L_IAP2_LINES;
	const unsigned before = t.unsaid;
	b2l_iap2_line(&t, 0, "never said %%d", 1);
	assert(t.unsaid == before + 1 && t.lines == B2L_IAP2_LINES);
	/* other H4 packets are not looked at */
	b2l_iap2_h4(&t, 0, 1, 1, 0xff);
	b2l_iap2_h4(&t, 1, 4, 3, 0x5a);
	return 0;
}
'''

blob = b''.join(bytes([direction]) + struct.pack('<H', len(packet)) + packet for direction, packet in steps)
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 'iap2.c').write_text(PROGRAM % {'bytes': ','.join(str(b) for b in blob)})
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(HEADER_DIR), str(d / 'iap2.c'), '-o', str(d / 'iap2')], check=True)
    told = subprocess.run([str(d / 'iap2')], check=True, capture_output=True, text=True).stdout.splitlines()

wrong = [f'{got!r}\n   is not\n{expected!r}' for got, expected in zip(told, want + [SUMS]) if got != expected]
assert not wrong and len(told) == len(want) + 1, '\n' + '\n'.join(wrong) + f'\n{len(told)} lines, {len(want) + 1} wanted\n' + '\n'.join(told)
for line in told:
    # never a name, a password, an address or an identifier
    assert 'Secret' not in line and 'AA:BB' not in line and 'UUUU' not in line and 'SSSS' not in line, line
    assert len(line) < 600, len(line)
print('iAP2 over Bluetooth, read to the message numbers: links, identification lists, the CarPlay steps, never a value PASS')
