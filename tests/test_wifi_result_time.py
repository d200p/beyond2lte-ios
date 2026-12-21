#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 132: when a network of a scan's result was heard (xnu-overlay/bsd/net/b2l_scan_result_time.h).

Boot 132, the second try with a car: the channel was right and iOS still dropped every result of its scans for the
car's network. Its auto-join keeps a result only if the result's timestamp is not before the scan was asked for,
and the 64 bits it reads that from, after the elements, were zeroes here: "heard at boot". Run on the host: the
moment given for a network, its age, where the timestamp goes and that a short result is left alone. Then, as
text, that the station side notes the moment each result comes, that the network joined counts as heard now, and
that what iOS is given has both numbers from the same clock.
"""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_scan_result_time.h"
#define MS 1000000ull
#define S  1000000000ull
int main(void)
{
	static uint8_t result[2280], small[1164], old[2272];

	/* the moment: as heard; now when it is not known or would be ahead of the clock */
	assert(b2l_scan_result_heard(100 * S, 99 * S) == 99 * S && b2l_scan_result_heard(100 * S, 100 * S) == 100 * S);
	assert(b2l_scan_result_heard(100 * S, 0) == 100 * S && b2l_scan_result_heard(100 * S, 101 * S) == 100 * S);
	assert(b2l_scan_result_heard(0, 0) == 0);

	/* the age: whole milliseconds, never negative, never wrapped */
	assert(b2l_scan_result_age_ms(100 * S, 100 * S) == 0 && b2l_scan_result_age_ms(100 * S, 0) == 0);
	assert(b2l_scan_result_age_ms(100 * S, 100 * S - 999999) == 0 && b2l_scan_result_age_ms(100 * S, 100 * S - MS) == 1);
	assert(b2l_scan_result_age_ms(100 * S, 100 * S - 2616 * MS) == 2616);     /* the car's scans took this long */
	assert(b2l_scan_result_age_ms(100 * S, 101 * S) == 0);
	assert(b2l_scan_result_age_ms(4294967295ull * MS + 5, 5) == 4294967295u);
	assert(b2l_scan_result_age_ms(5000000ull * S, 1) == 4294967295u);        /* 57 days: the field's most */
	assert(b2l_scan_result_age_ms(UINT64_MAX, 1) == 4294967295u);

	/* what iOS's auto-join asks of a result: heard within the scan, it is not before the scan's start, and its
	 * age at once after is at most the scan's length; with the zeroes of before it was "before" every start */
	{
		const uint64_t asked = 383 * S, done = asked + 2616 * MS, heard = asked + 1500 * MS;

		assert(b2l_scan_result_heard(done, heard) >= asked && b2l_scan_result_age_ms(done, heard) <= 2616);
		assert(0 < asked);      /* a timestamp of zero is before the moment any scan is asked for */
	}

	/* the timestamp: low byte first at 0x8d0, eight bytes, nothing around them touched; iOS 26's result has it too */
	memset(result, 0xaa, sizeof(result));
	assert(b2l_scan_result_stamp(result, sizeof(result), 0x1122334455667788ull));
	assert(result[0x8d0] == 0x88 && result[0x8d1] == 0x77 && result[0x8d6] == 0x22 && result[0x8d7] == 0x11);
	for (unsigned i = 0; i < sizeof(result); i++) {
		assert(i >= 0x8d0 && i < 0x8d8 ? 1 : result[i] == 0xaa);
	}
	memset(old, 0, sizeof(old));
	assert(b2l_scan_result_stamp(old, sizeof(old), 7) && old[0x8d0] == 7 && old[0x8d1] == 0);
	assert(B2L_SCAN_RESULT_TIMESTAMP_AT == 0x8d0 && B2L_SCAN_RESULT_TIMESTAMP_END == 0x8d8);
	assert(sizeof(old) >= B2L_SCAN_RESULT_TIMESTAMP_END);
	/* a result that ends before the field (Darwin 16.5's 1164 bytes), one that ends inside it, and none */
	memset(small, 0x55, sizeof(small));
	assert(!b2l_scan_result_stamp(small, sizeof(small), 7));
	assert(!b2l_scan_result_stamp(result, 0x8d7, 7) && !b2l_scan_result_stamp(result, 0x8d0, 7));
	assert(b2l_scan_result_stamp(result, 0x8d8, 9) && result[0x8d0] == 9);
	assert(!b2l_scan_result_stamp(NULL, 4096, 7));
	for (unsigned i = 0; i < sizeof(small); i++) {
		assert(small[i] == 0x55);
	}
	printf("wifi result time: the moment a network was heard, its age, the timestamp's place and a short result PASS\n");
	return 0;
}
'''
head = (ROOT / "xnu-overlay/bsd/net/b2l_hakios_sta.h").read_text()
assert "uint64_t heard_ns;" in head and "uint32_t age_ms;" in head
sta = (ROOT / "xnu-overlay/bsd/net/b2l_wifi_sta.c").read_text()
# the moment is the clock that counts through sleep, in nanoseconds
now = sta[sta.index("\nheard_now(void)"):sta.index("\nb2l_wifi_sta_heard_add(")]
assert "absolutetime_to_nanoseconds(mach_continuous_time(), &ns);" in now and "mach_absolute_time" not in now
# every result that comes sets it: a new network, a stronger one, and a weaker one that only says "still there"
add = sta[sta.index("\nb2l_wifi_sta_heard_add("):sta.index("\nb2l_wifi_sta_joined(")]
assert add.count("heard_now()") == 2
assert "if (i < heard_count) {\n\t\t\theard[i].heard_ns = heard_now();" in add
assert add.index("bzero(b, sizeof(*b));") < add.index("b->heard_ns = heard_now();")
# the network joined is heard all the time
joined = sta[sta.index("\nb2l_wifi_sta_joined("):sta.index("\nb2l_wifi_sta_left(")]
assert joined.index("joined = heard[i];") < joined.index("joined.heard_ns = 0;") < joined.index("phase = HAKIOS_STA_JOINED;")
ios = (ROOT / "xnu-overlay/bsd/net/b2l_hakios_apple80211.c").read_text()
assert '#include "b2l_scan_result_time.h"' in ios and "#include <mach/mach_time.h>" in ios and "#include <kern/clock.h>" in ios
give = ios[ios.index("\ngive_network(const struct apple80211req *request"):ios.index("\terror = give(request, result, size);")]
# one reading of the clock for both numbers, after the buffer is cleared and before it goes out
assert give.count("mach_continuous_time()") == 1
assert give.index("bzero(result, sizeof(*result));") < give.index("absolutetime_to_nanoseconds(mach_continuous_time(), &now);")
assert "heard = b2l_scan_result_heard(now, bss->heard_ns);" in give
assert "result->age_ms = b2l_scan_result_age_ms(now, heard);" in give and "result->age_ms = bss->age_ms" not in ios
assert "b2l_scan_result_stamp((uint8_t *)result, size, heard)" in give
# the whole buffer asked for is the result's, zeroed, so the tail is there to write: 2280 bytes for iOS 27
assert "kalloc_data(size, Z_WAITOK | Z_ZERO)" in give and "#define SCAN_RESULT_MOST        4096" in ios
# the elements end before the timestamp
assert "uint8_t elements[1024];" in ios and 0x8c + 1024 <= 0x8d0
# the log has a count and an age, nothing of the network
line = give[give.index('printf("apple80211: a scan\'s network is given'):]
line = line[:line.index(";")]
assert "ssid" not in line and "bssid" not in line and "%s" not in line
assert "python3 tests/test_wifi_result_time.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    exe = tmp / "t"
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", "-fsanitize=address,undefined",
                    "-fno-omit-frame-pointer", "-I", str(ROOT / "xnu-overlay/bsd/net"), str(tmp / "t.c"), "-o", str(exe)], check=True)
    print(subprocess.run([str(exe)], check=True, capture_output=True, text=True).stdout, end="")
