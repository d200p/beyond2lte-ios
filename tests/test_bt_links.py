#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The life of each Bluetooth link, said as it happens (xnu-overlay/iokit/Kernel/arm/b2l_bt_links.h), round 136.

Boot 139, in a car: the link ended for silence nine seconds after the Wi-Fi join, and the kernel's log could not say
why or how long the car had been silent; iOS's own log, read later from the recovery, could. The header is compiled
here and given packets as the H4 worker of B2LBluetooth.cpp keeps them (the first 12 bytes, the H4 type first, bytes
past a short packet's end left from an older one), with a clock; what it says is compared. And the worker's text: it
gives both headers every packet and byte, and the iAP2 reader is static and can be turned off.
"""
import pathlib
import struct
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
CORE = ROOT / 'xnu-overlay/iokit/Kernel/arm'
driver = (CORE / 'B2LBluetooth.cpp').read_text(encoding='utf-8')

serve = driver[driver.index('B2LBluetooth::h4Serve(void)\n{'):driver.index('B2LBluetooth::hciTest(uint32_t rate, bool faster)')]
assert 'uint8_t cap[12];' in driver and 'if (p->used < sizeof(p->cap))' in driver
assert 'static struct b2l_bt_links bt_links;' in driver and 'static struct b2l_iap2 bt_iap2;' in driver
assert 'struct b2l_iap2 ' not in serve, 'about 5 KB: not on the stack of the worker'
assert 'b2l_iap2_begin(&bt_iap2, bt_iap2_say, NULL);' in serve
assert 'PE_parse_boot_argn("b2l_bt_iap2", &bt_iap2_on, sizeof(bt_iap2_on));' in serve
# each byte is given with its place before the push, which sets `used` back to 0 at a packet's end
receive = 'b2l_iap2_h4(&bt_iap2, B2L_IAP2_IN, rx.used ? rx.cap[0] : b, rx.used, b);'
send = 'b2l_iap2_h4(&bt_iap2, B2L_IAP2_OUT, tx.used ? tx.cap[0] : b, tx.used, b);'
assert serve.index(receive) < serve.index('const bool whole = bt_h4_push(&rx, b);')
assert serve.index(send) < serve.index('const bool sent = bt_h4_push(&tx, b);')
assert 'if (b2l_bt_links_in(&bt_links, rx.cap, bt_now_ms(), words, sizeof(words))) {' in serve
assert 'if (b2l_bt_links_out(&bt_links, tx.cap, bt_now_ms(), words, sizeof(words))) {' in serve
assert serve.count('b2l_diag_record("B2L BLUETOOTH LINK: %s\\n", words);') == 2
assert 'b2l_diag_record("B2L BLUETOOTH IAP2: %u.%03u %s\\n", ' in driver       # round 144: with the time
# the longest line of the iAP2 reader and its prefix fit what b2l_diag_record takes (640)
header = (CORE / 'b2l_iap2_trace.h').read_text(encoding='utf-8')
assert '#define B2L_IAP2_LINE      600u' in header and 600 + len('B2L BLUETOOTH IAP2: \n') < 640

ADDRESS = bytes.fromhex('a1b2c3d4e5f6')
STALE = b'\xee' * 12
steps = []      # (direction, clock in ms, the packet's first 12 bytes as the worker has them)
want = []


def packet(direction, at, data):
    steps.append((direction, at, (data + STALE)[:12]))


def event(at, code, body):
    packet(1, at, bytes([4, code, len(body)]) + body)


def command(at, op, body):
    packet(0, at, bytes([1]) + struct.pack('<HB', op, len(body)) + body)


def data(direction, at, handle):
    packet(direction, at, bytes([2]) + struct.pack('<HH', handle | 0x2000, 20) + b'payload')


# a classic link: made, policy, supervision timeout, encryption, role, sniff in and out, then silence and its end
event(1000, 0x03, bytes([0]) + struct.pack('<H', 0x00b) + ADDRESS + bytes([1, 0]))
want.append('link 11 made')
command(1010, 0x080d, struct.pack('<HH', 0x00b, 5))
want.append('iOS lets link 11: change role sniff')
command(1020, 0x0c37, struct.pack('<HH', 0x00b, 0x3e80))
want.append('iOS sets the supervision timeout of link 11 to 10000 ms')
event(1030, 0x38, struct.pack('<HH', 0x00b, 0x1f40))
want.append('link 11: the supervision timeout is now 5000 ms')
event(1040, 0x08, bytes([0]) + struct.pack('<H', 0x00b) + bytes([1]))
want.append('link 11: encryption on (status 0x00)')
event(1050, 0x12, bytes([0]) + ADDRESS + bytes([1]))
want.append("a link's role is now peripheral (status 0x00)")
for i in range(30):
    data(1, 2000 + i * 10, 0x00b)
    data(0, 2005 + i * 10, 0x00b)
command(3000, 0x0803, struct.pack('<HHHHH', 0x00b, 0x0320, 0x0190, 4, 1))
want.append('iOS asks sniff mode on link 11: an interval of 250 to 500 ms')
event(3010, 0x14, bytes([0]) + struct.pack('<H', 0x00b) + bytes([2]) + struct.pack('<H', 0x0320))
want.append('link 11: mode sniff, interval 500 ms (status 0x00)')
data(1, 4000, 0x00b)            # the last the other side says
data(0, 11990, 0x00b)
data(1, 11995, 0x00c)           # another link's data is not this one's
event(12100, 0x05, bytes([0]) + struct.pack('<H', 0x00b) + bytes([0x08]))
want.append('link 11 ended: reason 0x08 (silence: the supervision timeout), after 11.1 s; data last heard 8100 ms before and '
            'last said 110 ms before; 31 packets heard, 31 said; it was in sniff mode')

# what fails, and a link whose beginning was not seen
event(13000, 0x03, bytes([0x04, 0, 0]) + ADDRESS + bytes([1, 0]))
want.append('a connection failed: status 0x04 (the other side did not answer the page)')
event(13100, 0x05, bytes([0]) + struct.pack('<H', 0x00d) + bytes([0x13]))
want.append('link 13 ended: reason 0x13 (ended by the other side); its beginning was not seen')
event(13200, 0x06, bytes([0x05]) + struct.pack('<H', 0x00e))
want.append('link 14: authentication failed, status 0x05 (authentication failed)')
event(13250, 0x06, bytes([0]) + struct.pack('<H', 0x00e))        # an authentication that went well is not said
event(13300, 0x36, bytes([0x05]) + ADDRESS)
want.append('pairing failed: status 0x05 (authentication failed)')
event(13350, 0x05, bytes([0x02]) + struct.pack('<H', 0x00e) + bytes([0]))   # a disconnection that did not happen

# a low-energy link, ended by iOS at once; a link that never said or heard data has no silences
event(14000, 0x3e, bytes([0x0a, 0]) + struct.pack('<H', 0x040) + bytes([1, 0]) + ADDRESS)
want.append('link 64 made, low-energy, this side peripheral')
command(14500, 0x0406, struct.pack('<HB', 0x040, 0x16))
want.append('iOS ends link 64: reason 0x16 (ended by this side)')
event(14600, 0x05, bytes([0]) + struct.pack('<H', 0x040) + bytes([0x16]))
want.append('link 64 (low-energy) ended: reason 0x16 (ended by this side), after 0.6 s; data last heard 0 ms before and last '
            'said 0 ms before; 0 packets heard, 0 said')
command(14700, 0x0804, struct.pack('<H', 0x00b))
want.append('iOS asks link 11 out of sniff mode')
# a key passes: never read (Link Key Notification), and the events that are too short for what they are say nothing
event(14800, 0x18, ADDRESS + b'K' * 16 + bytes([4]))
event(14900, 0x14, bytes([0]))
event(14950, 0x38, bytes([0]))
command(14960, 0x0406, b'')

PROGRAM = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_bt_links.h"

static const unsigned char steps[] = { %(bytes)s };
static struct b2l_bt_links links;

int main(void)
{
	char line[256];
	for (size_t at = 0; at < sizeof(steps); at += 17) {
		unsigned long long now = 0;
		for (int i = 0; i < 4; i++) {
			now |= (unsigned long long)steps[at + 1 + i] << (8 * i);
		}
		const unsigned n = steps[at] ? b2l_bt_links_in(&links, steps + at + 5, now, line, sizeof(line)) :
		    b2l_bt_links_out(&links, steps + at + 5, now, line, sizeof(line));
		if (n) {
			assert(n == strlen(line) && n < sizeof(line));
			puts(line);
		}
	}
	/* six links at once are followed, the seventh is said and not followed; sniff lines stop at their number */
	memset(&links, 0, sizeof(links));
	for (unsigned handle = 1; handle <= 7; handle++) {
		const unsigned char made[12] = { 4, 3, 11, 0, (unsigned char)handle, 0 };
		assert(b2l_bt_links_in(&links, made, 100, line, sizeof(line)) != 0);
	}
	const unsigned char ended[12] = { 4, 5, 4, 0, 7, 0, 0x13 };
	assert(b2l_bt_links_in(&links, ended, 200, line, sizeof(line)) != 0 && strstr(line, "its beginning was not seen"));
	const unsigned char sniff[12] = { 4, 0x14, 6, 0, 1, 0, 2, 0x20, 0x03 };
	unsigned said = 0;
	for (unsigned i = 0; i < 100; i++) {
		said += b2l_bt_links_in(&links, sniff, 300, line, sizeof(line)) != 0;
	}
	assert(said == B2L_BT_MODE_LINES && links.unsaid == 100 - B2L_BT_MODE_LINES);
	/* and all lines at theirs */
	links.lines = B2L_BT_LINK_LINES;
	assert(b2l_bt_links_in(&links, ended, 400, line, sizeof(line)) == 0);
	puts("ok");
	return 0;
}
'''

blob = b''.join(bytes([direction]) + struct.pack('<I', at) + first for direction, at, first in steps)
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td)
    (d / 'links.c').write_text(PROGRAM % {'bytes': ','.join(str(b) for b in blob)})
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(CORE), str(d / 'links.c'), '-o', str(d / 'links')], check=True)
    told = subprocess.run([str(d / 'links')], check=True, capture_output=True, text=True).stdout.splitlines()

wrong = [f'{got!r}\n   is not\n{expected!r}' for got, expected in zip(told, want + ['ok']) if got != expected]
assert not wrong and len(told) == len(want) + 1, '\n' + '\n'.join(wrong) + f'\n{len(told)} lines, {len(want) + 1} wanted\n' + '\n'.join(told)
for line in told:
    assert 'a1' not in line.lower() and 'KKKK' not in line and 'ee:ee' not in line, line     # never an address or a key
    assert len(line) < 255, len(line)      # a line of the kernel's log
print('Bluetooth links: made, ended and why, both silences, sniff, supervision timeout, never an address or a key PASS')
