#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 144: the signal of the network joined, told to iOS while the link lasts (b2l_wifi_signal.h, b2l_wifi_signal_pace.h).

The record byte by byte, what is left out when it is not known, how often the chip is asked and iOS told; then, as
text, that the three files that carry it are joined up and that no lock is held while iOS is told.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_wifi_signal.h"
#include "b2l_wifi_signal_pace.h"

static int32_t word(const uint8_t *d, size_t at, unsigned bytes)
{
	uint32_t v = 0;
	for (unsigned i = 0; i < bytes; i++) {
		v |= (uint32_t)d[at + i] << (8 * i);
	}
	return bytes == 2 ? (int16_t)v : (int32_t)v;
}

int main(void)
{
	static uint8_t d[B2L_WIFI_SIGNAL_SIZE + 8];
	struct b2l_wifi_signal s = { .rssi = -57, .noise = -92, .rate = 433000, .sent = 40, .failed = 2, .heard = 70 };

	memset(d, 0xaa, sizeof(d));
	assert(b2l_wifi_signal_fill(d, B2L_WIFI_SIGNAL_SIZE, &s) == 592);
	assert(d[0] == 1 && word(d, 4, 4) == -57 && d[0x0b] == 1 && word(d, 0x0c, 2) == 35 && d[0x0e] == 1 && word(d, 0x10, 2) == -92);
	assert(word(d, 0x64, 4) == 2 && word(d, 0x6c, 4) == 40 && word(d, 0x74, 4) == 70 && word(d, 0x90, 4) == 433000);
	/* not known, so not there: each antenna's own, how busy the channel is, the beacons, the channel; nothing past the end */
	assert(d[0x08] == 0 && d[0x12] == 0 && d[0x80] == 0 && word(d, 0x244, 4) == 0 && word(d, 0x98, 4) == 0);
	assert(d[592] == 0xaa && d[599] == 0xaa);
	unsigned set = 0;
	for (size_t i = 0; i < 592; i++) {
		set += d[i] != 0;
	}
	assert(set == 1 + 4 + 1 + 1 + 1 + 2 + 1 + 1 + 1 + 3);

	/* the channel, when it is told: its number and its flags, together */
	s.channel = 56, s.channel_flags = 0x112;
	assert(b2l_wifi_signal_fill(d, sizeof(d), &s) == 592 && word(d, 0x244, 4) == 56 && word(d, 0x248, 4) == 0x112 && word(d, 0x24c, 4) == 0);
	s.noise = 0;                            /* the noise is not known, or cannot be */
	assert(b2l_wifi_signal_fill(d, sizeof(d), &s) == 592 && d[0x0b] == 0 && d[0x0e] == 0 && word(d, 0x0c, 2) == 0);
	s.noise = -40;
	assert(b2l_wifi_signal_fill(d, sizeof(d), &s) == 592 && d[0x0b] == 0 && d[0x0e] == 0);
	s.rssi = 0;                             /* no signal: nothing is told */
	assert(b2l_wifi_signal_fill(d, sizeof(d), &s) == 0);
	s.rssi = -57;
	assert(b2l_wifi_signal_fill(d, 591, &s) == 0);
	assert(!b2l_wifi_signal_possible(5) && !b2l_wifi_signal_possible(-111) && b2l_wifi_signal_possible(-1));
	for (int32_t v = -200; v < 200; v++) {
		assert(b2l_wifi_signal_possible(v) == b2l_wifi_signal_real(v));
	}

	/* an hour from a clock about to go round: at rest every 10 s, the first after 5 s */
	for (int kind = 0; kind < 3; kind++) {
		struct b2l_wifi_signal_pace p = { 0 };
		const uint32_t start = 0xffffff00u;
		uint32_t first = 0;
		unsigned asked = 0;
		for (uint32_t t = 0; t < 3600000; t += 10) {
			if (b2l_wifi_signal_due(&p, start + t, kind == 1, kind == 2)) {
				first = asked++ == 0 ? t : first;
			}
		}
		assert(kind == 2 ? asked == 0 : kind == 1 ? asked == 120 && first == 25000 : asked == 360 && first == 5000);
	}

	/* told the first time, when it moved by 3 dB, once a minute; never what cannot be */
	struct b2l_wifi_signal_pace p = { 0 };
	assert(!b2l_wifi_signal_tell(&p, 100, 0));
	assert(b2l_wifi_signal_tell(&p, 100, -57) && !b2l_wifi_signal_tell(&p, 10100, -58) && !b2l_wifi_signal_tell(&p, 20100, -55));
	assert(b2l_wifi_signal_tell(&p, 30100, -60) && !b2l_wifi_signal_tell(&p, 40100, -62) && b2l_wifi_signal_tell(&p, 50100, -57));
	assert(!b2l_wifi_signal_tell(&p, 110099, -57) && b2l_wifi_signal_tell(&p, 110100, -57) && !b2l_wifi_signal_tell(&p, 200000, 1));
	/* the link's quality: never 10, which is an order to XNU to close the connections; better comes 3 dB later than worse */
	assert(b2l_wifi_signal_quality(0, 50) == -1 && b2l_wifi_signal_quality(-111, 50) == -1);
	assert(b2l_wifi_signal_quality(-40, -1) == 100 && b2l_wifi_signal_quality(-72, -1) == 100 && b2l_wifi_signal_quality(-73, -1) == 50);
	assert(b2l_wifi_signal_quality(-82, -1) == 50 && b2l_wifi_signal_quality(-83, -1) == 20 && b2l_wifi_signal_quality(-110, -1) == 20);
	assert(b2l_wifi_signal_quality(-72, 100) == 100 && b2l_wifi_signal_quality(-73, 100) == 50 && b2l_wifi_signal_quality(-70, 50) == 50);
	assert(b2l_wifi_signal_quality(-69, 50) == 100 && b2l_wifi_signal_quality(-80, 20) == 20 && b2l_wifi_signal_quality(-79, 20) == 50);
	for (int now = -110; now < 0; now++) for (int before = -1; before <= 100; before++) {
		const int q = b2l_wifi_signal_quality(now, before);
		assert((q == 20 || q == 50 || q == 100) && b2l_wifi_signal_quality(now, q) == q);     /* and it stays there */
	}
	puts("the signal told to iOS: the record, what is not known, how often PASS");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as td:
    d = Path(td)
    (d / 't.c').write_text(SRC)
    subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined',
                    '-I' + str(ROOT / 'xnu-overlay/bsd/net'), '-I' + str(ROOT / 'xnu-overlay/osfmk/arm64'), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)

station = (ROOT / 'xnu-overlay/bsd/net/b2l_wifi_sta.c').read_text(encoding='utf-8')
listener = (ROOT / 'xnu-overlay/bsd/net/b2l_hakios_apple80211.c').read_text(encoding='utf-8')
radio = (ROOT / 'xnu-overlay/osfmk/arm64/b2l_wifi_diag.c').read_text(encoding='utf-8')
told = station[station.index('\nb2l_wifi_sta_signal('):]
told = told[:told.index('\n}\n')]
assert told.index('lck_mtx_unlock(&b2l_sta_lock)') < told.index('hakios_apple80211_signal(')
event = listener[listener.index('\nhakios_apple80211_signal('):]
event = event[:event.index('\n}\n')]
assert event.index('lck_mtx_unlock(&apple80211_lock)') < event.index('post(B2L_WIFI_SIGNAL_EVENT')
assert 'B2L_ASSOC_DONE_IOS27' in event          # iOS 26's record is not known to be the same
serve = radio[radio.index('\nwifi_service('):]
serve = serve[:serve.index('\n}\n')]
assert 'b2l_wifi_signal_due(' in serve and 'wifi_signal_look(' in serve and '"b2l_wifi_signal"' in radio
assert '    b2l_wifi_sta_signal(got[0],' in radio
net = (ROOT / 'xnu-overlay/bsd/net/b2l_net.c').read_text(encoding='utf-8')
quality = net[net.index('\nb2l_net_quality('):]
quality = quality[:quality.index('\n}\n')]
assert 'ifnet_set_link_quality(' in quality and 'lck_mtx' not in quality and 'THRESH_ABORT' not in quality and 'THRESH_BAD' not in quality
print('the signal: from the radio by the station side to iOS, no lock held PASS')

# round 148: the country. What the firmware answered is told to iOS, never what was asked of it; iOS setting the same one is
# done, another one is refused as before
assert radio.count('b2l_wifi_sta_country(') == 3 and 'if (italy) b2l_wifi_sta_country("IT");' in radio
after = radio[radio.index('country after the setting: %s rev'):]
assert after.index('b2l_wifi_sta_country(abbrev);') < after.index('} else {')
asked = listener[listener.index('\nset(const struct apple80211req'):]
asked = asked[:asked.index('\n}\n')]
assert 'return same ? 0 : EOPNOTSUPP;' in asked and 'b2l_wifi_country[0] != 0 &&' in asked
assert 'b2l_wifi_country[0] == 0 ? ENXIO : give(request, b2l_wifi_country, sizeof(b2l_wifi_country))' in listener
print('the country: the radio\'s own PASS')
