#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 131: the channel iOS is told for a network a scan heard (xnu-overlay/osfmk/arm64/b2l_wifi_chanspec.h).

Boot 131, the first try with a car: the accessory named the car's network and its channel, CoreWiFi's auto-join
scanned that channel alone, and every result was dropped because the channel we gave was the middle of the
network's width, not its primary one. Run here on the host: the primary channel of every primary position of
every width, the forms that say none, what a scan result's own primary-channel byte is used for, and that a
channel is always a byte. Then, as text, that the driver gives iOS that channel and keeps the whole chanspec for
the join it sends the firmware.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_wifi_chanspec.h"
enum { G2 = 0x0000, G5 = 0xc000, G6 = 0x8000, W5 = 0x0000, W10 = 0x0800, W20 = 0x1000, W40 = 0x1800, W80 = 0x2000,
       W160 = 0x2800, W8080 = 0x3000 };
#define SB(n) ((unsigned)(n) << 8)
int main(void)
{
	/* one channel wide: the low byte is the channel, on every band */
	assert(b2l_wifi_chanspec_primary(G2 | W20 | 1) == 1 && b2l_wifi_chanspec_width(G2 | W20 | 1) == 20);
	assert(b2l_wifi_chanspec_primary(G2 | W20 | 14) == 14);
	assert(b2l_wifi_chanspec_primary(G5 | W20 | 36) == 36 && b2l_wifi_chanspec_primary(G5 | W20 | 149) == 149);
	assert(b2l_wifi_chanspec_primary(G5 | W20 | 165) == 165 && b2l_wifi_chanspec_primary(G6 | W20 | 233) == 233);
	assert(b2l_wifi_chanspec_primary(G5 | W10 | 149) == 149 && b2l_wifi_chanspec_width(G5 | W10 | 149) == 10);
	assert(b2l_wifi_chanspec_primary(G5 | W5 | 149) == 149 && b2l_wifi_chanspec_width(G5 | W5 | 149) == 5);
	/* the simulation's own networks (tests/test_wifi_gen1.py) */
	assert(b2l_wifi_chanspec_primary(0x1001) == 1 && b2l_wifi_chanspec_primary(0x1006) == 6);
	assert(b2l_wifi_chanspec_primary(0xe02a) == 36 && b2l_wifi_chanspec_primary(0xd897) == 149);

	/* 40 MHz: the centre is between its two channels */
	assert(b2l_wifi_chanspec_width(G5 | W40 | 38) == 40);
	assert(b2l_wifi_chanspec_primary(G5 | W40 | SB(0) | 38) == 36 && b2l_wifi_chanspec_primary(G5 | W40 | SB(1) | 38) == 40);
	assert(b2l_wifi_chanspec_primary(G5 | W40 | SB(0) | 151) == 149 && b2l_wifi_chanspec_primary(G5 | W40 | SB(1) | 151) == 153);
	assert(b2l_wifi_chanspec_primary(G2 | W40 | SB(0) | 3) == 1 && b2l_wifi_chanspec_primary(G2 | W40 | SB(1) | 3) == 5);
	assert(b2l_wifi_chanspec_primary(G2 | W40 | SB(1) | 9) == 11);

	/* 80 MHz: boot 131's two. Home was shown as "58": 52 to 64; a car on 149 was shown as 155 */
	assert(b2l_wifi_chanspec_width(G5 | W80 | 58) == 80);
	for (unsigned i = 0; i < 4; i++) {
		assert(b2l_wifi_chanspec_primary(G5 | W80 | SB(i) | 58) == 52 + 4 * i);
		assert(b2l_wifi_chanspec_primary(G5 | W80 | SB(i) | 155) == 149 + 4 * i);
		assert(b2l_wifi_chanspec_primary(G5 | W80 | SB(i) | 42) == 36 + 4 * i);
		assert(b2l_wifi_chanspec_primary(G6 | W80 | SB(i) | 7) == 1 + 4 * i);
	}
	/* 160 MHz: eight places */
	assert(b2l_wifi_chanspec_width(G5 | W160 | 50) == 160);
	for (unsigned i = 0; i < 8; i++) {
		assert(b2l_wifi_chanspec_primary(G5 | W160 | SB(i) | 50) == 36 + 4 * i);
		assert(b2l_wifi_chanspec_primary(G5 | W160 | SB(i) | 114) == 100 + 4 * i);
	}

	/* what says no channel: none at all, a primary outside the width, a centre too low for the width, 80+80, the
	 * width codes nobody uses */
	assert(b2l_wifi_chanspec_primary(G5 | W20) == 0 && b2l_wifi_chanspec_primary(G5 | W80) == 0);
	assert(b2l_wifi_chanspec_primary(G5 | W40 | SB(2) | 38) == 0 && b2l_wifi_chanspec_primary(G5 | W40 | SB(7) | 38) == 0);
	assert(b2l_wifi_chanspec_primary(G5 | W80 | SB(4) | 58) == 0);
	assert(b2l_wifi_chanspec_primary(G2 | W40 | 2) == 0 && b2l_wifi_chanspec_primary(G2 | W80 | 6) == 0);
	assert(b2l_wifi_chanspec_primary(G5 | W160 | 14) == 0 && b2l_wifi_chanspec_primary(G5 | W160 | 15) == 1);
	assert(b2l_wifi_chanspec_width(G5 | W8080 | 0x9b) == 0 && b2l_wifi_chanspec_primary(G5 | W8080 | 0x9b) == 0);
	assert(b2l_wifi_chanspec_width(0xf89b) == 0 && b2l_wifi_chanspec_primary(0xf89b) == 0);
	/* every sixteen bits: a channel is a byte, and never further from the centre than the width allows */
	for (unsigned c = 0; c < 0x10000; c++) {
		const unsigned p = b2l_wifi_chanspec_primary(c), w = b2l_wifi_chanspec_width(c), centre = c & 0xff;
		assert(p <= 255 && (w == 0 || w == 5 || w == 10 || w == 20 || w == 40 || w == 80 || w == 160));
		assert(p == 0 || w <= 20 ? p == 0 || p == centre : (p > centre ? p - centre : centre - p) <= w / 10 - 2);
		assert(p == 0 || w <= 20 || (p + w / 10 - 2 - centre) % 4 == 0);        /* whole 20 MHz steps from the lowest */
		for (unsigned ctl = 0; ctl < 256; ctl += 51) {
			const unsigned r = b2l_wifi_result_channel(c, ctl);
			assert(r <= 255 && r == (p != 0 ? p : ctl != 0 ? ctl : centre));
			assert(b2l_wifi_result_channel_differs(c, ctl) == (p != 0 && ctl != 0 && p != ctl));
		}
	}

	/* a scan result: the chanspec is believed; its own byte only where the chanspec says nothing; then the low byte */
	assert(b2l_wifi_result_channel(G5 | W80 | 155, 0) == 149 && b2l_wifi_result_channel(G5 | W80 | 155, 149) == 149);
	assert(b2l_wifi_result_channel(G5 | W80 | SB(2) | 155, 149) == 157 && b2l_wifi_result_channel_differs(G5 | W80 | SB(2) | 155, 149));
	assert(!b2l_wifi_result_channel_differs(G5 | W80 | 155, 149) && !b2l_wifi_result_channel_differs(G5 | W80 | 155, 0));
	assert(b2l_wifi_result_channel(G5 | W8080 | 0x9b, 149) == 149 && !b2l_wifi_result_channel_differs(G5 | W8080 | 0x9b, 149));
	assert(b2l_wifi_result_channel(G5 | W8080 | 0x9b, 0) == 0x9b && b2l_wifi_result_channel(G5 | W20 | 36, 0) == 36);
	assert(b2l_wifi_result_channel(0, 0) == 0 && b2l_wifi_result_channel(0, 6) == 6);
	printf("wifi chanspec: the primary channel of every width and place, the forms that say none, a scan result's PASS\n");
	return 0;
}
'''
diag = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text()
assert "#include <arm64/b2l_wifi_chanspec.h>" in diag
event = diag[diag.index("\nwifi_scan_event(struct wifi_scan *s"):diag.index("\nwifi_scan_wait(struct wifi_region *regions")]
# the result's channel is the primary one, with the result's own byte only for 802.11n and later and only if it is there
assert "const unsigned ctl_ch = wifi_le32(bi + 4) > 88 && bi[81] != 0 ? bi[88] : 0u;" in event
assert "const unsigned channel = b2l_wifi_result_channel(chanspec, ctl_ch);" in event
assert "chanspec & 0xff" not in event
# that channel is what iOS is shown, what the band is judged by and what the target keeps
assert "b2l_wifi_sta_heard_add(bi + 8, bi + 19, bi[18] <= 32 ? bi[18] : 32, channel, rssi," in event
assert "s->target_channel = channel;" in event and "s->target_chanspec = chanspec;" in event
assert "b2l_wifi_sta_joined(j->aa, s->target_ssid, s->target_ssid_len, s->target_channel, s->target_rssi);" in diag
# nowhere else is a chanspec's low byte taken for a channel; the firmware is still given the whole chanspec to join
assert "target_chanspec & 0xff" not in diag
assert "wifi_put(join + 48, s->target_chanspec, 2);" in diag
assert "python3 tests/test_wifi_chanspec.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(ROOT / "xnu-overlay/osfmk/arm64"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")
