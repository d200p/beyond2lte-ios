#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: the phone's sleep (iokit/Kernel/arm/b2l_sleep.h). When it may, for how long (an alarm rings in time, whatever else is
asked for), and what comes over the network or Bluetooth that a program has to hear. Then a night with a model of powerd. Round 179: what
is written down of it (b2l_sleep_trial.h): the choice that is kept, the trial, the sleep that had no end. Each rule is broken once, and
noticed."""
from pathlib import Path
import subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
HEADER = (ARM / "b2l_sleep.h").read_text(encoding="utf-8")
TRIAL = (ARM / "b2l_sleep_trial.h").read_text(encoding="utf-8")
DRIVER = (ARM / "B2LSleep.h").read_text(encoding="utf-8")
PATCH = (ROOT / "patches/0117-b2l-consumi.patch").read_text(encoding="utf-8")

# What no model sees: off unless asked for; the root domain's watchdog is stopped around the wait and goes on after it; what is awaited
# is looked at again once the wait is announced; whoever has something to say says it.
assert "static int gSleepArgument = -1; " in DRIVER and 'PE_parse_boot_argn("b2l_sleep", &gSleepArgument' in DRIVER
body = DRIVER[DRIVER.index("B2LPlatformExpert::sleepKernel(void)"):]
order = ["gSleepTold = false;", "sleepNot()", "sync_internal()", "b2l_sleep_trial_begin(", "sleepKeep()", "root->stop_watchdog_timer();", "&gSleepStage, 2", "assert_wait_deadline(", "__atomic_load_n(&gSleepEnd", "thread_block(", "root->start_watchdog_timer();", "&gSleepLast.owed, true"]
at = 0
for step in order:              # each after the one before it
    at = body.index(step, at) + len(step)
assert body.count("&gSleepStage, 1") == 2 and body.rindex("&gSleepStage, 1") < body.index("root->start_watchdog_timer();")
# Nothing is written before the note of the last start was read, and none begins before the last one was looked at. The disk is not waited
# for on the battery's timer. Who may sleep is asked by the time that the programs hear nothing, not by what was announced.
def function(name):
    return DRIVER[DRIVER.index("\n" + name):].split("\n}\n")[0]
assert function("sleepNot(void)").index("if (!gSleepKnown) {") < function("sleepNot(void)").index("b2l_sleep_not(&s)")
assert ".since_s = gSleepLast.owed ? 0 :" in function("sleepNot(void)")
assert "tasks_suspend_state" in function("b2l_sleeping(void)")
assert "gSleepStirredAt = " in function("b2l_sleep_end(const char *why)").split("gSleepStage")[0]
for name in ("b2l_sleep_look(unsigned percent", "b2l_sleep_glance(void)", "sleepAfter(uint32_t now", "sleepStuck(uint32_t now)"):
    for slow in ("sleepKeep(", "sleepKnow(", "b2l_try_", "sync_internal", "gSleepFile"):
        assert slow not in function(name), (name, slow)
assert "b2l_sleep_glance();" in (ARM / "B2LBattery.cpp").read_text(encoding="utf-8")
assert 'b2l_sleep_end("a key, or two taps");' in (ARM / "hid/B2LHID.cpp").read_text(encoding="utf-8")
assert "+		if (gSleepDisabledFlag && !b2l_sleep_may()) {" in PATCH
for name, what in (("iokit/Kernel/arm/hid/B2LHID.cpp", "a key"), ("iokit/Kernel/arm/B2LBattery.cpp", "a cable"), ("iokit/Kernel/arm/B2LJack.h", "the headphones"),
                   ("iokit/Kernel/arm/B2LBluetooth.cpp", "somebody calls")):
    assert f'b2l_sleep_end("{what}' in (ROOT / "xnu-overlay" / name).read_text(encoding="utf-8"), name
assert "if (b2l_sleeping() && b2l_sleep_frame_counts(frame, length)) {" in (ROOT / "xnu-overlay/bsd/net/b2l_net.c").read_text(encoding="utf-8")
assert "0117-b2l-consumi.patch" in (ROOT / "scripts/prepare-xnu.sh").read_text(encoding="utf-8")

CODE = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_sleep.h"
static struct b2l_sleep_state good(void)
{
	struct b2l_sleep_state s = { .on = true, .up_s = 5000, .dark_s = 100, .since_s = UINT32_MAX, .apart_s = 30, .stirred_s = UINT32_MAX };
	return s;
}
static unsigned digit(char c) { return (unsigned)(c <= '9' ? c - '0' : c - 'a' + 10); }
static uint32_t from;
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
	if (counts) from = b2l_sleep_frame_from(exact, n);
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
	FORBIDS(cable = 1); FORBIDS(cable = -1); FORBIDS(made = true); FORBIDS(stirred_s = 14); FORBIDS(stirred_s = 0);
	s = good(); s.stirred_s = 15; assert(!b2l_sleep_not(&s));
#define WAITS(change) s = good(); s.change; assert(b2l_sleep_not(&s)); s.asked = true; assert(!b2l_sleep_not(&s))
	WAITS(up_s = 299); WAITS(dark_s = 59); WAITS(since_s = 29); WAITS(since_s = 0);
	s = good(); s.since_s = 30; assert(!b2l_sleep_not(&s)); s.apart_s = 480; assert(b2l_sleep_not(&s));

	/* one that is always ended soon is tried less and less; a long one makes it good again */
	uint32_t apart = B2L_SLEEP_APART_S, tries = 0;
	for (uint32_t t = 0; t < 8 * 3600; tries++) { t += apart + 5; apart = b2l_sleep_apart(apart, 5, false); assert(apart <= 480); }
	assert(tries < 70 && apart == 480 && b2l_sleep_apart(480, 120, false) == 30 && b2l_sleep_apart(480, 119, false) == 480);
	assert(b2l_sleep_apart(30, 5, true) == 30 && b2l_sleep_apart(480, 11, true) == 30);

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
				asleep += lasted; t += lasted; over = t; apart = b2l_sleep_apart(apart, lasted, lasted == how_long);
			} else {
				t += 20;
			}
			since = over ? (uint32_t)(t - over) : UINT32_MAX;
		}
		assert(asleep > 5 * 3600);
	}
	/* and one as boots 185 and 187 had them: locationd wants to be awake every four minutes */
	{
		int64_t t = now, end = now + 8 * 3600, asleep = 0, over = 0;
		apart = B2L_SLEEP_APART_S;
		while (t < end) {
			s = good(); s.since_s = over ? (uint32_t)(t - over) : UINT32_MAX; s.apart_s = apart;
			wake[0] = wake[2] = 0; wake[1] = t + 100 + rand() % 200;
			const uint32_t lasted = b2l_sleep_not(&s) ? 0 : b2l_sleep_for(t, wake, 0, 0, &first);
			asleep += lasted; t += lasted ? lasted : 20;
			if (lasted) { over = t; apart = b2l_sleep_apart(apart, lasted, true); }
		}
		assert(asleep > 6 * 3600);
	}

	/* the network */
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5010 ffff 0000 0000", false);            /* a bare acknowledgement */
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5010 ffff 0000 0000 000000000000", false);  /* the same, filled up to 60 bytes */
	frame(TO_ME IP4("002a", "06") "0050 1234 00000001 00000002 5018 ffff 0000 0000 4142", true);
	assert(from == (6u << 16 | 0x50));
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5011 ffff 0000 0000", true);             /* an end */
	frame(TO_ME IP4("0028", "06") "0050 1234 00000001 00000002 5002 ffff 0000 0000", true);             /* somebody calls */
	frame(TO_ME IP4("0034", "06") "0050 1234 00000001 00000002 8010 ffff 0000 0000 0101080a0000000000000000", false);  /* with options */
	frame(TO_ME IP4("0020", "11") "0035 1234 000c 0000 41424344", true);
	assert(from == (17u << 16 | 53));
	frame(TO_ME IP4("001c", "01") "0800 0000 0000 0000", false);                                       /* a ping: the kernel answers */
	frame("01005e0000fb 020000000002 " IP4("0020", "11") "14e9 14e9 000c 0000 41424344", false);        /* for everybody */
	frame("ffffffffffff 020000000002 0806 0001 0800 06 04 0001 020000000002 0a000001 000000000000 0a000002 00000000", false);
	frame(TO_ME "0806 0001 0800 06 04 0001 020000000002 0a000001 000000000000 0a000002 00000000", false);
	frame(TO_ME IP6("0014", "06") "0050 1234 00000001 00000002 5010 ffff 0000 0000", false);
	frame(TO_ME IP6("0015", "06") "0050 1234 00000001 00000002 5018 ffff 0000 0000 41", true);
	assert(from == (6u << 16 | 0x50));
	frame(TO_ME IP6("0008", "3a") "8700 0000 0000 0000", false);                                       /* a neighbour asks */
	frame(TO_ME IP6("0008", "06") "0050 1234 00000001", false);                                       /* cut off */
	frame(TO_ME "0800 45", false);
	for (unsigned i = 0; i < 200000; i++) {                 /* anything at all: nothing is read past its end */
		const uint32_t n = (uint32_t)rand() % 90; uint8_t *f = malloc(n ? n : 1);
		for (uint32_t k = 0; k < n; k++) f[k] = (uint8_t)rand();
		if (n > 23) { f[0] &= 0xfe; f[12] = i & 1 ? 0x08 : 0x86; f[13] = i & 1 ? 0x00 : 0xdd; if (i & 2) f[i & 1 ? 23 : 20] = 6; }
		if (b2l_sleep_frame_counts(f, n)) (void)b2l_sleep_frame_from(f, n);
		free(f);
	}

	/* Bluetooth */
	const uint8_t call[] = { 4, 0x04, 10, 0 }, link[] = { 4, 0x3e, 19, 0x01 }, heard[] = { 4, 0x3e, 30, 0x02 }, more[] = { 4, 0x3e, 30, 0x0d },
	    done[] = { 4, 0x0e, 4, 1, 3, 0x0c, 0 }, sound[] = { 2, 0x04, 0, 1 };
	assert(b2l_sleep_bt_counts(call, 4) && b2l_sleep_bt_counts(link, 4) && !b2l_sleep_bt_counts(heard, 4) && !b2l_sleep_bt_counts(done, 7) && !b2l_sleep_bt_counts(sound, 4));
	assert(b2l_sleep_bt_stale(heard, 4) && b2l_sleep_bt_stale(more, 4) && !b2l_sleep_bt_stale(link, 4) && !b2l_sleep_bt_stale(done, 7) && !b2l_sleep_bt_stale(call, 4));

	/* the day's sum: what was dark, what of it iOS would have let be slept, and what it cost */
	struct b2l_sleep_day d = { .since_s = 0 };
	b2l_sleep_day_look(&d, 1000, true, false, true, 300);           /* the first look: nothing is behind it */
	assert(d.dark_s == 0 && d.awake_n == 1);
	b2l_sleep_day_look(&d, 1020, true, false, true, 320); b2l_sleep_day_look(&d, 1040, true, false, false, 310);
	b2l_sleep_day_look(&d, 1060, false, false, false, 2000);        /* lit: no part of it */
	b2l_sleep_day_look(&d, 1080, true, true, false, 100); b2l_sleep_day_look(&d, 1100, true, true, false, 120);
	assert(d.dark_s == 80 && d.let_s == 60 && d.awake_mw / d.awake_n == 310 && d.asleep_mw / d.asleep_n == 110);
	b2l_sleep_day_slept(&d, 40, true, false); b2l_sleep_day_slept(&d, 20, false, true);
	assert(d.asleep_s == 60 && d.times == 2 && d.whole == 1 && d.network == 1 && !b2l_sleep_day_over(&d, 86399) && b2l_sleep_day_over(&d, 86400));

	trial();
	puts("the phone's sleep: ok");
	return 0;
}
'''

# The trial, with a disk that keeps what was written and a phone that may start again at any time.
TRIAL_CODE = r'''
#include "b2l_sleep_trial.h"
static char disk[B2L_SLEEP_NOTE_BYTES]; static uint32_t on_disk;
static void keep(const struct b2l_sleep_trial *t) { b2l_sleep_trial_write(t, disk); on_disk = sizeof(disk); }
static bool start_again(struct b2l_sleep_trial *t) { (void)b2l_sleep_trial_read(disk, on_disk, t); const bool fell = b2l_sleep_trial_start(t); if (fell) keep(t); return fell; }
static void slept(struct b2l_sleep_trial *t, unsigned level, uint32_t lasted, bool once, bool seen)
{
	b2l_sleep_trial_begin(t, level, once); keep(t);
	assert(t->asleep);
	b2l_sleep_trial_well(t, lasted, once); keep(t);
	if (seen) { b2l_sleep_trial_seen(t); keep(t); }
}
static void trial(void)
{
	struct b2l_sleep_trial t, u;

	/* nothing written: off. Anything that is not ours: off, and no start fails for it */
	assert(!start_again(&t) && b2l_sleep_trial_level(&t, -1) == 0 && !t.fell);
	b2l_sleep_trial_choose(&t, 2); keep(&t);
	assert(!start_again(&u) && b2l_sleep_trial_level(&u, -1) == 2 && !memcmp(&t, &u, sizeof(t)));
	assert(disk[B2L_SLEEP_NOTE_BYTES - 1] == '\n');
	for (unsigned i = 0; i < sizeof(disk); i++) {
		for (unsigned v = 0; v < 256; v++) {
			char hurt[B2L_SLEEP_NOTE_BYTES]; memcpy(hurt, disk, sizeof(hurt));
			if ((char)v == disk[i]) continue;
			hurt[i] = (char)v;
			assert(!b2l_sleep_trial_read(hurt, sizeof(hurt), &u) && b2l_sleep_trial_level(&u, -1) == 0 && !u.asleep);
		}
	}
	for (uint32_t n = 0; n < sizeof(disk); n++) assert(!b2l_sleep_trial_read(disk, n, &u));
	for (unsigned n = 0; n < 3 * 3 * 3 * 4 * 8; n++) {              /* every note there is comes back as it was */
		u = (struct b2l_sleep_trial){ .wish = n % 3, .of = n / 3 % 3, .step = n / 9 % 3, .good = n / 27 % 4, .lit = n / 108 & 1, .asleep = n / 108 >> 1 & 1, .fell = n / 108 >> 2 & 1 };
		char text[B2L_SLEEP_NOTE_BYTES]; struct b2l_sleep_trial back;
		b2l_sleep_trial_write(&u, text); assert(b2l_sleep_trial_read(text, sizeof(text), &back) && !memcmp(&u, &back, sizeof(u)));
	}

	/* the boot argument: 0 wins; 1 and 2 need no choice; nothing but the console's word undoes a sleep that had no end */
	t = (struct b2l_sleep_trial){ .wish = 2 };
	assert(b2l_sleep_trial_level(&t, 0) == 0 && b2l_sleep_trial_level(&t, 1) == 1 && b2l_sleep_trial_level(&t, 7) == 2 && b2l_sleep_trial_level(&t, -1) == 2);
	t.fell = true;
	assert(!b2l_sleep_trial_level(&t, -1) && !b2l_sleep_trial_level(&t, 1) && !b2l_sleep_trial_level(&t, 2));
	b2l_sleep_trial_choose(&t, 0); assert(t.fell && !b2l_sleep_trial_level(&t, 2));
	b2l_sleep_trial_choose(&t, 1); assert(!t.fell && b2l_sleep_trial_level(&t, -1) == 1);

	/* a minute three times, and the display on after one: five minutes; the same again: as long as iOS wants */
	t = (struct b2l_sleep_trial){ .wish = 0 }; b2l_sleep_trial_choose(&t, 1); keep(&t);
	for (unsigned step = 0; step < 2; step++) {
		assert(b2l_sleep_trial_most(&t) == (step ? 300u : 60u));
		slept(&t, 1, 9, false, true); assert(t.good == 0);              /* too short to say much */
		for (unsigned i = 0; i < 40; i++) slept(&t, 1, 60, false, false);
		assert(t.step == step && t.good == 3 && t.asleep);              /* nobody has seen the display since */
		b2l_sleep_trial_seen(&t); keep(&t);
		assert(t.step == step + 1 && t.good == 0 && !t.asleep && !t.lit);
	}
	assert(b2l_sleep_trial_most(&t) == 0);
	/* seen in between: the third one is enough, but until the display is on again the phone has not shown that it is back */
	u = (struct b2l_sleep_trial){ .wish = 1 };
	slept(&u, 1, 60, false, true); slept(&u, 1, 60, false, false); assert(u.step == 0 && u.asleep);
	slept(&u, 1, 60, false, false); assert(u.step == 1 && u.asleep);

	/* it starts again: between sleeps nothing happens, whatever the step; in one, or before it was seen to be back, it is off for good */
	assert(!start_again(&u) || u.fell);
	keep(&t); assert(!start_again(&u) && b2l_sleep_trial_level(&u, -1) == 1 && u.step == 2);
	slept(&t, 1, 2000, false, false); assert(!t.asleep && !start_again(&u));        /* (proved: the disk and the radio are enough) */
	b2l_sleep_trial_begin(&t, 1, false); keep(&t);
	assert(start_again(&u) && u.fell && !u.asleep && !b2l_sleep_trial_level(&u, -1) && !b2l_sleep_trial_level(&u, 2));
	assert(!start_again(&u) && u.fell && !b2l_sleep_trial_level(&u, -1));           /* said once, and off at the next start too */
	b2l_sleep_trial_choose(&u, 1); assert(b2l_sleep_trial_level(&u, -1) == 1 && b2l_sleep_trial_most(&u) == 60);    /* and from the beginning */
	u = (struct b2l_sleep_trial){ .wish = 1 }; slept(&u, 1, 60, false, false); assert(start_again(&u) && u.fell);

	/* with the chip it begins anew; back to the programs alone it does not, nor to the chip again */
	t = (struct b2l_sleep_trial){ .wish = 1, .of = 1, .step = 2 };
	b2l_sleep_trial_choose(&t, 2); slept(&t, 2, 60, false, true); assert(t.of == 2 && t.step == 0 && t.good == 1);
	t.step = 2; b2l_sleep_trial_choose(&t, 1); slept(&t, 1, 500, false, true); assert(t.of == 2 && t.step == 2);
	/* once, for the console: outside of it, but not without the note */
	t = (struct b2l_sleep_trial){ .wish = 0 };
	slept(&t, 0, 60, true, false); assert(t.good == 0 && t.step == 0 && t.asleep); assert(start_again(&u) && u.fell);
	slept(&t, 0, 60, true, true); assert(!t.asleep && !t.lit && !start_again(&u) && !u.fell);
	t = (struct b2l_sleep_trial){ .wish = 1, .of = 1, .step = 2 }; slept(&t, 1, 60, true, false); assert(t.asleep);
}
'''

BROKEN = [
    ("with a cable in", "\tif (s->cable != 0) {", "\tif (s->cable < 0) {"),
    ("a cable not known of", "\tif (s->cable != 0) {", "\tif (s->cable > 0) {"),
    ("with a car", "\tif (s->car || s->made) {", "\tif (s->made) {"),
    ("with a car whose picture stands still", "\tif (s->car || s->made) {", "\tif (s->car) {"),
    ("over a key pressed just before", "\tif (s->stirred_s < B2L_SLEEP_STIR_S) {", "\tif (0) {"),
    ("after each of locationd's as after a bad one", "if (whole || ", "if ("),
    ("the sum of a lit display", "\tif (!dark) {\n\t\treturn;", "\tif (0) {\n\t\treturn;"),
    ("a port of something else", "at + 2 <= length ? ", "0 ? "),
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

BROKEN_TRIAL = [
    ("b2l_sleep=0 and a choice", "if (argument == 0 || t->fell) {", "if (t->fell) {"),
    ("a fall, and the boot argument", "if (argument == 0 || t->fell) {", "if (argument == 0) {"),
    ("a fall forgotten by `sleep off'", "\tif (wish != 0) {\n\t\tt->fell = false;", "\tif (1) {\n\t\tt->fell = false;"),
    ("a restart while asleep", "\tif (!t->asleep) {\n\t\treturn false;", "\tif (1) {\n\t\treturn false;"),
    ("no note of the sleep", "\tt->asleep = true;\n", ""),
    ("longer without the display", "t->good >= B2L_SLEEP_STEP_TIMES && t->lit", "t->good >= B2L_SLEEP_STEP_TIMES"),
    ("longer after one", "t->good >= B2L_SLEEP_STEP_TIMES && t->lit", "t->good >= 1 && t->lit"),
    ("a short one as proof", "lasted >= B2L_SLEEP_COUNTS_S && ", ""),
    ("the chip without a trial", "if (!once && level > t->of) {", "if (0) {"),
    ("the console's in the trial", "\tif (!once && lasted", "\tif (lasted"),
    ("back before it was seen", "\tif (!once && t->step == B2L_SLEEP_STEPS - 1) {", "\tif (1) {"),
    ("a proved one that waits for the display", "\tif (!once && t->step == B2L_SLEEP_STEPS - 1) {", "\tif (0) {"),
    ("a damaged note", "\t\tif (again[i] != text[i]) {", "\t\tif (0) {"),
    ("half a note", "if (bytes != B2L_SLEEP_NOTE_BYTES) {", "if (bytes == 0) {"),
    ("an hour at once", "return t->step == 0 ? 60 : ", "return t->step == 0 ? 3600 : "),
]

def build(header, tmp, note=TRIAL):
    (tmp / "b2l_sleep.h").write_text(header, encoding="utf-8")
    (tmp / "b2l_sleep_trial.h").write_text(note, encoding="utf-8")
    (tmp / "t.c").write_text(CODE.replace("int main(void)", TRIAL_CODE + "int main(void)"), encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-fsanitize=address,undefined", "-I", str(tmp),
                    str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)

def run(header, quiet, note=TRIAL):
    with tempfile.TemporaryDirectory(prefix="b2l-sleep-") as tmp:
        build(header, Path(tmp), note)
        out = subprocess.DEVNULL if quiet else None
        return subprocess.run([str(Path(tmp) / "t")], timeout=60, stdout=out, stderr=out).returncode

if run(HEADER, False) != 0:
    raise SystemExit("b2l_sleep.h fails")
for name, old, new in BROKEN:
    assert HEADER.count(old) == 1, f"{name}: the line is not there once"
    if run(HEADER.replace(old, new), True) == 0:
        raise SystemExit(f"not noticed: {name}")
for name, old, new in BROKEN_TRIAL:
    assert TRIAL.count(old) == 1, f"{name}: the line is not there once"
    if run(HEADER, True, TRIAL.replace(old, new)) == 0:
        raise SystemExit(f"not noticed: {name}")
print(f"PASS: {len(BROKEN) + len(BROKEN_TRIAL)} broken variants noticed")
