#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the phone's sleep (iokit/Kernel/arm/b2l_sleep.h). When it may, for how long (an alarm rings in time, whatever else is
asked for), and what comes over the network or Bluetooth that a program has to hear. Then a night with a model of powerd. Each rule
is broken once, and noticed."""
from pathlib import Path
import subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
HEADER = (ARM / "b2l_sleep.h").read_text(encoding="utf-8")
DRIVER = (ARM / "B2LSleep.h").read_text(encoding="utf-8")
PATCH = (ROOT / "patches/0117-b2l-consumi.patch").read_text(encoding="utf-8")

# What no model sees: off unless asked for; the root domain's watchdog is stopped around the wait and goes on after it; what is awaited
# is looked at again once the wait is announced; whoever has something to say says it.
assert "static uint32_t gSleepOn; " in DRIVER and 'PE_parse_boot_argn("b2l_sleep", &gSleepOn' in DRIVER
body = DRIVER[DRIVER.index("B2LPlatformExpert::sleepKernel(void)"):]
order = ["sleepNot()", "root->stop_watchdog_timer();", "&gSleepStage, 2", "assert_wait_deadline(", "__atomic_load_n(&gSleepEnd", "thread_block(", "&gSleepStage, 1", "root->start_watchdog_timer();"]
assert [body.index(x) for x in order] == sorted(body.index(x) for x in order)
assert "+		if (gSleepDisabledFlag && !b2l_sleep_may()) {" in PATCH
for name, what in (("iokit/Kernel/arm/hid/B2LHID.cpp", "a key"), ("iokit/Kernel/arm/B2LBattery.cpp", "a cable"), ("iokit/Kernel/arm/B2LJack.h", "the headphones"),
                   ("bsd/net/b2l_net.c", "the network"), ("iokit/Kernel/arm/B2LBluetooth.cpp", "somebody calls")):
    assert f'b2l_sleep_end("{what}' in (ROOT / "xnu-overlay" / name).read_text(encoding="utf-8"), name
assert "0117-b2l-consumi.patch" in (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")

CODE = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_sleep.h"
static struct b2l_sleep_state good(void)
{
	struct b2l_sleep_state s = { .on = true, .up_s = 5000, .dark_s = 100, .since_s = UINT32_MAX, .apart_s = 60 };
	return s;
}
static unsigned digit(char c) { return (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10); }
static void frame(const char *hex, bool counts)
{
	uint8_t f[256]; uint32_t n = 0;
	for (; hex[0] && hex[1]; hex += hex[0] == ' ' ? 1 : 2) {
		if (hex[0] == ' ') continue;
		f[n++] = (uint8_t)(digit(hex[0]) << 4 | digit(hex[1]));
	}
	uint8_t *exact = malloc(n);                     /* (so that a read past its end is seen) */
	memcpy(exact, f, n);
	if (b2l_sleep_frame_counts(exact, n) != counts) { printf("a frame of %u bytes: not %d\n", n, counts); exit(1); }
	free(exact);
	memset(f + n, 0xff, sizeof(f) - n);             /* and what lies after it is of no weight */
	if (b2l_sleep_frame_counts(f, n) != counts) { printf("a frame of %u bytes and what follows it: not %d\n", n, counts); exit(1); }
}
#define TO_ME   "020000000001 020000000002 "
#define IP4(length, protocol) "0800 4500 " length " 0000 0000 40 " protocol " 0000 0a000001 0a000002 "
#define IP6(length, next) "86dd 60000000 " length " " next " 40 20010000000000000000000000000001 20010000000000000000000000000002 "
int main(void)
{
	assert(b2l_sleep_date(0, 0, 0, 0, 0, 0) == 0 && b2l_sleep_date(2026, 13, 1, 0, 0, 0) == 0 && b2l_sleep_date(1970, 1, 1, 0, 0, 0) == 0);
	assert(b2l_sleep_date(2026, 12, 31, 23, 59, 59) == 1798761599 && b2l_sleep_date(2027, 1, 1, 0, 0, 0) == 1798761600);
	assert(b2l_sleep_date(2028, 2, 29, 7, 30, 0) == 1835422200 && b2l_sleep_date(2028, 3, 1, 0, 0, 0) == 1835481600);

	/* each of them forbids it, alone; the console's word passes over the last three only */
	struct b2l_sleep_state s = good();
	assert(!b2l_sleep_not(&s));
	s.on = false; assert(b2l_sleep_not(&s)); s.asked = true; assert(!b2l_sleep_not(&s));
#define FORBIDS(change) s = good(); s.change; assert(b2l_sleep_not(&s)); s.asked = true; assert(b2l_sleep_not(&s))
	FORBIDS(lit = true); FORBIDS(car = true); FORBIDS(linked = true); FORBIDS(sound = true); FORBIDS(camera = true); FORBIDS(low = true);
	FORBIDS(cable = 1); FORBIDS(cable = -1);
#define WAITS(change) s = good(); s.change; assert(b2l_sleep_not(&s)); s.asked = true; assert(!b2l_sleep_not(&s))
	WAITS(up_s = 299); WAITS(dark_s = 59); WAITS(since_s = 59);
	s = good(); s.since_s = 60; assert(!b2l_sleep_not(&s)); s.apart_s = 900; assert(b2l_sleep_not(&s));

	/* one that is always ended soon is tried less and less; a long one makes it good again */
	uint32_t apart = B2L_SLEEP_APART_S, tries = 0;
	for (uint32_t t = 0; t < 8 * 3600; tries++) { t += apart + 5; apart = b2l_sleep_apart(apart, 5); assert(apart <= 900); }
	assert(tries < 40 && apart == 900 && b2l_sleep_apart(900, 600) == 60);

	/* for how long */
	int64_t wake[B2L_WAKES] = { 0 }; unsigned first;
	const int64_t now = 1798700000;
	assert(b2l_sleep_for(now, wake, 0, 0, &first) == B2L_SLEEP_BLIND_S && first == B2L_WAKES);
	wake[B2L_WAKE_ALARM] = now + 500; assert(b2l_sleep_for(now, wake, 0, 0, &first) == 498 && first == B2L_WAKE_ALARM);
	wake[B2L_WAKE_MAINTENANCE] = now + 300; assert(b2l_sleep_for(now, wake, 0, 0, &first) == 298 && first == B2L_WAKE_MAINTENANCE);
	assert(b2l_sleep_for(now, wake, 0, 60, &first) == 60 && first == B2L_WAKES);
	assert(b2l_sleep_for(now, wake, 40, 0, &first) == 40 && b2l_sleep_for(now, wake, 1, 0, &first) == 0);
	wake[B2L_WAKE_SERVICE] = now + 11; assert(b2l_sleep_for(now, wake, 0, 3600, &first) == 0);      /* in a moment: not at all */
	wake[B2L_WAKE_SERVICE] = now - 30; assert(b2l_sleep_for(now, wake, 0, 0, &first) == 0);          /* due now */
	wake[B2L_WAKE_SERVICE] = now - 61; assert(b2l_sleep_for(now, wake, 0, 0, &first) == 298);        /* long over */
	memset(wake, 0, sizeof(wake)); wake[B2L_WAKE_ALARM] = now + 9 * 3600;
	assert(b2l_sleep_for(now, wake, 0, 0, &first) == B2L_SLEEP_MOST_S && first == B2L_WAKES);

	/* a night: whatever the wakes, nothing that is due is slept through, and most of it is asleep */
	srand(5);
	for (unsigned night = 0; night < 300; night++) {
		int64_t t = now, end = now + 8 * 3600, alarm = now + 1 + rand() % (8 * 3600), asleep = 0, over = 0;
		uint32_t since = UINT32_MAX;
		apart = B2L_SLEEP_APART_S;
		while (t < end) {
			if (alarm <= t) alarm = t + 1200 + (rand() % 32768);
			s = good(); s.since_s = since; s.apart_s = apart;
			wake[0] = alarm; wake[1] = t + 60 + rand() % 7200; wake[2] = 0;
			const uint32_t how_long = b2l_sleep_not(&s) ? 0 : b2l_sleep_for(t, wake, 0, 0, &first);
			if (how_long) {
				const uint32_t lasted = rand() % 3 == 0 ? 1 + (uint32_t)rand() % how_long : how_long;
				assert(t + lasted < alarm && t + lasted < wake[1]);
				asleep += lasted; t += lasted; over = t; apart = b2l_sleep_apart(apart, lasted);
			} else {
				t += 20;
			}
			since = over ? (uint32_t)(t - over) : UINT32_MAX;
		}
		assert(asleep > 5 * 3600);
	}

	/* the network */
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5010 ffff 0000 0000", false);            /* a bare acknowledgement */
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5010 ffff 0000 0000 000000000000", false);  /* the same, filled up to 60 bytes */
	frame(TO_ME IP4("002a", "06") "0050 1234 00000001 00000002 5018 ffff 0000 0000 4142", true);
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5011 ffff 0000 0000", true);             /* an end */
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5002 ffff 0000 0000", true);             /* somebody calls */
	frame(TO_ME IP4("0034", "06") "0050 1234 00000001 00000002 8010 ffff 0000 0000 0101080a0000000000000000", false);  /* with options */
	frame(TO_ME IP4("0020", "11") "0035 1234 000c 0000 41424344", true);
	frame(TO_ME IP4("001c", "01") "0800 0000 0000 0000", false);                                       /* a ping: the kernel answers */
	frame("01005e0000fb 020000000002 " IP4("0020", "11") "14e9 14e9 000c 0000 41424344", false);        /* for everybody */
	frame("ffffffffffff 020000000002 0806 0001 0800 06 04 0001 020000000002 0a000001 000000000000 0a000002 00000000", false);
	frame(TO_ME "0806 0001 0800 06 04 0001 020000000002 0a000001 000000000000 0a000002 00000000", false);
	frame(TO_ME IP6("0014", "06") "0050 1234 00000001 00000002 5010 ffff 0000 0000", false);
	frame(TO_ME IP6("0015", "06") "0050 1234 00000001 00000002 5018 ffff 0000 0000 41", true);
	frame(TO_ME IP6("0008", "3a") "8700 0000 0000 0000", false);                                       /* a neighbour asks */
	frame(TO_ME IP6("0008", "06") "0050 1234 00000001", false);                                       /* cut off */
	frame(TO_ME "0800 45", false);
	for (unsigned i = 0; i < 200000; i++) {                 /* anything at all: nothing is read past its end */
		const uint32_t n = (uint32_t)rand() % 90; uint8_t *f = malloc(n ? n : 1);
		for (uint32_t k = 0; k < n; k++) f[k] = (uint8_t)rand();
		if (n > 23) { f[0] &= 0xfe; f[12] = i & 1 ? 0x08 : 0x86; f[13] = i & 1 ? 0x00 : 0xdd; if (i & 2) f[i & 1 ? 23 : 20] = 6; }
		(void)b2l_sleep_frame_counts(f, n);
		free(f);
	}

	/* Bluetooth */
	const uint8_t call[] = { 4, 0x04, 10, 0 }, link[] = { 4, 0x3e, 19, 0x01 }, heard[] = { 4, 0x3e, 30, 0x02 }, more[] = { 4, 0x3e, 30, 0x0d },
	    done[] = { 4, 0x0e, 4, 1, 3, 0x0c, 0 }, sound[] = { 2, 0x04, 0, 1 };
	assert(b2l_sleep_bt_counts(call, 4) && b2l_sleep_bt_counts(link, 4) && !b2l_sleep_bt_counts(heard, 4) && !b2l_sleep_bt_counts(done, 7) && !b2l_sleep_bt_counts(sound, 4));
	assert(b2l_sleep_bt_stale(heard, 4) && b2l_sleep_bt_stale(more, 4) && !b2l_sleep_bt_stale(link, 4) && !b2l_sleep_bt_stale(done, 7) && !b2l_sleep_bt_stale(call, 4));
	puts("the phone's sleep: ok");
	return 0;
}
'''

BROKEN = [
    ("with a cable in", "\tif (s->cable != 0) {", "\tif (s->cable < 0) {"),
    ("a cable not known of", "\tif (s->cable != 0) {", "\tif (s->cable > 0) {"),
    ("with a car", "\tif (s->car) {", "\tif (0) {"),
    ("with something linked", "\tif (s->linked) {", "\tif (0) {"),
    ("while it plays", "\tif (s->sound) {", "\tif (0) {"),
    ("with an empty battery", "\tif (s->low) {", "\tif (0) {"),
    ("on a console's word in the light", "\tif (s->lit) {", "\tif (s->lit && !s->asked) {"),
    ("again and again", "before * 2 > B2L_SLEEP_APART_MOST_S ? B2L_SLEEP_APART_MOST_S : before * 2", "before"),
    ("up to the alarm itself", "wake[i] - now - (int64_t)B2L_SLEEP_EARLY_S", "wake[i] - now"),
    ("the last that is due, not the first", "!known || to < left", "!known || to > left"),
    ("one that was served", "|| wake[i] < now - 60", "|| 0"),
    ("one that is due just now", "|| wake[i] < now - 60", "|| wake[i] < now"),
    ("without a word of iOS's, for an hour", "known ? B2L_SLEEP_MOST_S : B2L_SLEEP_BLIND_S", "B2L_SLEEP_MOST_S"),
    ("any acknowledgement", "(f[at + 13] & 7u) != 0 ||", "1 ||"),
    ("what fills a short frame up", "\tend = end > length ? length : end;\n", "\tend = length;\n"),
    ("read past its end", "at + 20 > end", "0"),
    ("what is for everybody", " || (f[0] & 1u) != 0", ""),
    ("who was heard nearby kept", "(e[3] == 0x02 || ", "("),
    ("February", "- (month <= 2)", "- (month < 2)"),
]

def build(header, tmp):
    (tmp / "b2l_sleep.h").write_text(header, encoding="utf-8")
    (tmp / "t.c").write_text(CODE, encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-fsanitize=address,undefined", "-I", str(tmp),
                    str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)

def run(header, quiet):
    with tempfile.TemporaryDirectory(prefix="b2l-sleep-") as tmp:
        build(header, Path(tmp))
        out = subprocess.DEVNULL if quiet else None
        return subprocess.run([str(Path(tmp) / "t")], timeout=60, stdout=out, stderr=out).returncode

if run(HEADER, False) != 0:
    raise SystemExit("b2l_sleep.h fails")
for name, old, new in BROKEN:
    assert HEADER.count(old) == 1, f"{name}: the line is not there once"
    if run(HEADER.replace(old, new), True) == 0:
        raise SystemExit(f"not noticed: {name}")
print(f"PASS: {len(BROKEN)} broken variants noticed")
