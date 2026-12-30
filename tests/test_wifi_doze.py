#!/usr/bin/env python3
"""Round 148: when the Wi-Fi radio may sleep between beacons (xnu-overlay/osfmk/arm64/b2l_wifi_doze.h), step by step, and
where the driver asks. The chip's side of it is in test_wifi_gen1.py's model."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include "b2l_wifi_doze.h"
static struct b2l_wifi_doze d;
static uint32_t now;
/* Looks every 50 ms for MS; the first thing the radio is told, and when. */
static int until(uint32_t ms, int dark, unsigned frames, unsigned losses, uint32_t *at) {
	const uint32_t from = now;
	for (; now - from < ms; now += 50) {
		const int pm = b2l_wifi_doze_step(&d, now, dark, frames, losses);
		if (pm >= 0) { if (at) *at = now - from; b2l_wifi_doze_told(&d, now, pm); return pm; }
	}
	return -1;
}
int main(void) {
	uint32_t at = 0;
	for (unsigned turn = 0; turn < 2; turn++) {
		d = (struct b2l_wifi_doze){ 0 };
		now = turn ? 0xffffc000u : 0;           /* also across the clock's end */
		assert(until(60000, 0, 0, 0, NULL) == -1 && !b2l_wifi_doze_blamed(&d, now));     /* the display on: never */
		assert(until(60000, 1, 3, 0, &at) == 2 && at == 10000 && d.on);                 /* ten quiet seconds in the dark */
		assert(until(60000, 1, 60, 0, NULL) == -1 && b2l_wifi_doze_blamed(&d, now));     /* some frames: it goes on */
		assert(b2l_wifi_doze_ms(&d, now) == 60000);
		assert(until(1000, 1, 100, 0, &at) == 0 && at == 0 && !d.on);                    /* a stream: it listens */
		assert(until(60000, 1, 30, 0, NULL) == -1);                                      /* not quiet: not again */
		assert(until(60000, 1, 20, 0, &at) == 2 && at == 9950);
		assert(until(1000, 0, 0, 0, &at) == 0 && at == 0);                              /* the display on, or a car's */
		assert(b2l_wifi_doze_blamed(&d, now + 4999) && !b2l_wifi_doze_blamed(&d, now + 5000));
		assert(b2l_wifi_doze_ms(&d, now + 99999) == 60000);
		assert(until(9000, 1, 0, 0, NULL) == -1 && until(500, 1, 21, 0, NULL) == -1);     /* the ten seconds are in one piece */
		assert(until(60000, 1, 0, 0, &at) == 2 && at == 9950);
		assert(until(1000, 1, 0, 2, &at) == 0 && until(60000, 1, 0, 2, NULL) == -1);     /* two links lost: no more */
		d.off = 1;
		assert(until(60000, 1, 0, 0, NULL) == -1);
		/* round 174: two hours of sleep on this link, in pieces or not, and its end is not the sleep's doing */
		d = (struct b2l_wifi_doze){ 0 };
		b2l_wifi_doze_told(&d, now, 2); now += 3600000;
		b2l_wifi_doze_told(&d, now, 0);
		assert(b2l_wifi_doze_blamed(&d, now + 1000));
		b2l_wifi_doze_told(&d, now, 2);
		assert(b2l_wifi_doze_blamed(&d, now + 3599999) && !b2l_wifi_doze_blamed(&d, now + 3600000));
	}
	/* round 171: who reads leaves it to sleep too; not with a car, a finger, or the argument that says only in the dark */
	const uint32_t never = 0xffffffffu;
	assert(b2l_wifi_doze_quiet(1, 0, 1, 0, 1, 0) == 1 && b2l_wifi_doze_quiet(1, 0, 0, 0, 0, never) == 1);        /* the dark: as it was */
	assert(!b2l_wifi_doze_quiet(1, 1, 1, never, 0, never));                         /* a car's picture, the phone's display off */
	assert(b2l_wifi_doze_quiet(0, 0, 1, 10000, 0, never) == 2 && !b2l_wifi_doze_quiet(0, 0, 1, 9999, 0, never));
	assert(!b2l_wifi_doze_quiet(0, 0, 0, never, 0, never) && !b2l_wifi_doze_quiet(0, 0, 1, never, 1, never));
	assert(b2l_wifi_doze_quiet(0, 0, 1, never, 0, 300000) == 2 && !b2l_wifi_doze_quiet(0, 0, 1, never, 0, 299999));
	/* a page read for a minute, with a finger in the middle: asleep ten seconds after it, awake at the look after the next one */
	d = (struct b2l_wifi_doze){ 0 }; now = 0;
	int told = -1; unsigned times = 0; uint32_t slept_at = 0, woke_at = 0;
	for (; now < 60000; now += 10) {
		const uint32_t touched = now < 30000 ? now : now - 30000;
		const int pm = b2l_wifi_doze_step(&d, now, b2l_wifi_doze_quiet(0, 0, 1, touched, 0, never), 3, 0);
		if (pm >= 0) { b2l_wifi_doze_told(&d, now, pm); told = pm; times++; if (pm && !slept_at) slept_at = now; if (!pm) woke_at = now; }
	}
	assert(times == 3 && told == 2 && slept_at == 20000 && woke_at == 30000);
	puts("the radio's sleep: in the dark, after ten quiet seconds, given up for a stream, the display or two lost links PASS");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    d = Path(td)
    (d / "t.c").write_text(SRC)
    subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                    "-I" + str(ROOT / "xnu-overlay/osfmk/arm64"), str(d / "t.c"), "-o", str(d / "t")], check=True)
    subprocess.run([str(d / "t")], check=True)

radio = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text(encoding="utf-8")
serve = radio[radio.index("\nwifi_service("):]
serve = serve[:serve.index("\n}\n")]
# never while a scan runs or a key waits, never for a car's screen; each link starts listening
look = serve[serve.index("if (!wifi_air.running && !j->ptk_after && !j->ptk_pending) {"):]
assert look.index("b2l_wifi_doze_quiet(off, off && b2l_dark_drew_lately(), !off && wifi_doze_on > 1,") < look.index("b2l_wifi_doze_step(&doze, wifi_ms(), quiet,") < look.index("wifi_doze_set(")
# the whole chip sleeps in the dark only
assert "const int sleeps = quiet == 1 && doze.on && b2l_wifi_sleep_asked" in look
assert serve.index('"WLC_SET_PM", one') < serve.index("struct b2l_wifi_doze doze = {")
assert serve.index("if (asked && doze.on)") < serve.index("b2l_wifi_sta_ending();")
# the chip's wish for the deeper sleep is counted wherever its ring is read; it is told of the phone's in one place (round 164)
assert radio.count("wifi_deep_item(c);") == 2 and "] = 0x23;" not in radio
print("the radio's sleep: asked in the right places PASS")
