#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Beacons left out in the dark, and the chip's own account of its rest (osfmk/arm64/b2l_wifi_beacons.h, round 171)."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HEADER = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_beacons.h").read_text(encoding="utf-8")
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_wifi_beacons.h"
static void word(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
int main(void)
{
	/* 102 ms a beacon: every one, every other, every third announces something */
	assert(b2l_wifi_dtims_apart(100, 1) == 3 && b2l_wifi_dtims_apart(100, 2) == 1 && b2l_wifi_dtims_apart(100, 3) == 1);
	assert(b2l_wifi_dtims_apart(50, 1) == 6 && b2l_wifi_dtims_apart(400, 1) == 1);
	assert(!b2l_wifi_dtims_apart(0, 1) && !b2l_wifi_dtims_apart(100, 0) && !b2l_wifi_dtims_apart(0xffffffffu, 1) && !b2l_wifi_dtims_apart(100, 99));
	/* never further apart than what was meant, whatever the network */
	for (uint32_t b = 20; b <= 2000; b++) for (uint32_t d = 1; d <= 20; d++) {
		const uint32_t n = b2l_wifi_dtims_apart(b, d);
		assert(n >= 1 && (n == 1 || n * (b * d * 1024 / 1000) <= B2L_BEACONS_APART_MS));
	}
	/* the account: another record before it, one of a length that is not a multiple of four, the length's upper bits in use */
	uint8_t a[4 + 12 + 132];
	struct b2l_wifi_rest_account r;
	memset(a, 0, sizeof(a));
	a[0] = 2; a[2] = sizeof(a);
	a[4] = 1; a[6] = 9;                                     /* 9 bytes, 12 with what fills them */
	a[16] = 6; a[18] = 132; a[19] = 0x30;
	for (uint32_t i = 0; i < 32; i++) word(a + 20 + 4 * i, 1000 * (i + 1));
	assert(b2l_wifi_rest_read(a, sizeof(a), &r));
	assert(r.active_ms == 5000 && r.d3_ms == 6000 && r.l0_ms == 9 && r.l1_ms == 11 && r.l12_ms == 15 && r.sleeps == 27000 && r.asleep_ms == 28000);
	for (unsigned n = 0; n < 4 + 12 + 132; n++) {           /* cut short anywhere: no reading past its end, and no account */
		uint8_t *p = a;
		assert(!b2l_wifi_rest_read(p, n, &r));
	}
	a[18] = 100; assert(!b2l_wifi_rest_read(a, sizeof(a), &r)); a[18] = 132;       /* shorter than what is read of it */
	a[6] = 0; assert(!b2l_wifi_rest_read(a, sizeof(a), &r)); a[6] = 9;             /* a length of nothing: not for ever */
	a[0] = 1; assert(!b2l_wifi_rest_read(a, sizeof(a), &r) && !b2l_wifi_rest_read(0, 0, &r));
	return 0;
}
'''
BROKEN = [("length > bytes - at", "length > 4096"), ("length < 4 ||", "0 ||"), ("return n != 0 ? n : 1;", "return n + 1;"),
          ("(length + 3) & ~3u", "length"), ("& 0xfffu", "& 0xffffu"), ("(a[0] | a[1] << 8) != 2", "0")]


def run(folder, name, header):
    (folder / "b2l_wifi_beacons.h").write_text(header, encoding="utf-8")
    (folder / "t.c").write_text(SRC, encoding="utf-8")
    subprocess.run(["clang", "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
                    "-I" + str(folder), str(folder / "t.c"), "-o", str(folder / name)], check=True)
    return subprocess.run([str(folder / name)], capture_output=name != "whole", timeout=60).returncode


with tempfile.TemporaryDirectory() as d:
    assert run(Path(d), "whole", HEADER) == 0
    for k, (old, new) in enumerate(BROKEN):
        assert HEADER.count(old) == 1, old
        try:
            assert run(Path(d), "broken%d" % k, HEADER.replace(old, new)) != 0, (old, new)
        except subprocess.TimeoutExpired:
            pass

radio = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text(encoding="utf-8")
serve = radio[radio.index("\nwifi_service("):]
serve = serve[:serve.index("\n}\n")]
# in the dark only, once the radio may sleep at all, and never with a Bluetooth link: a car's
assert "const int skips = quiet == 1 && doze.on && !b2l_bt_linked();" in serve
# whoever comes next hears every beacon again
assert serve.index("if (wifi_skipping && r >= 0 && wifi_skip_set(regions, info, d2h_mb, last, next, 0)) r = -1;") < serve.index("b2l_wifi_sta_ending();")
print("test_wifi_beacons: PASS (%d broken variants noticed)" % len(BROKEN))
