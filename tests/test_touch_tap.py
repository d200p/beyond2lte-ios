#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 167: two taps on the dark glass (b2l_touch_tap.h). The driver's own function (B2LInput::touchTap) on a touch chip of the
test's own, which takes the bytes that cross the bus: which gestures, low power, what is left waiting, two taps and other
gestures, a mode that is not taken at once, a chip that is not heard any more. While it changes over the chip holds the clock, and a
question cut off meanwhile has it begin again (round 170: that is why it came back in no boot, and why two taps worked in the first
dark only). The display goes on and off at every moment.
Then the file broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
DRIVER = (ARM / "B2LInput.cpp").read_text(encoding="utf-8")
HEADER = (ARM / "b2l_touch_tap.h").read_text(encoding="utf-8")
at = DRIVER.index("void B2LInput::touchTap(")
TAP = DRIVER[at:DRIVER.index("\n}\n", at) + 3]
SRC = r"""
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "b2l_touch_tap.h"
#define B2L_TOUCH_SETUP_US 100000u
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
static uint64_t now = 9000000;
static struct { uint8_t mode, asked, wants, sensing; unsigned slow, deaf, bad, events, looks, unready, cut, stubborn; uint64_t since; uint8_t event[8]; } c;
static unsigned downs, ups, records; static uint64_t down_at;
static void b2l_hid_key(int k, int down) { NEED(k == 0); if (down) { NEED(downs == ups); downs++; down_at = now; } else { ups++; NEED(downs == ups && now - down_at >= 50000 && now - down_at < 200000); } }
static void b2l_cpu_touch_boost() {}
static void b2l_diag_record(const char *, ...) { records++; }
static uint32_t line[16]; static uint32_t gB2LTouchListens, gB2LSideKey;
struct B2LInput {
	struct b2l_touch_tap tap; bool touch, asking, initPending, stable[4]; uint64_t lastKeyUS, nextInitUS; unsigned initAttempts, failures, timeoutUS, slowWays; uint64_t transferFailures, darkUS;
	uint8_t *gpio; unsigned lifted;
	static uint64_t uptimeUS() { return now; }
	void quiesce() {} void liftAll() { lifted++; }
	void settle() { if (c.asked != c.mode && now - c.since >= 1000ull * c.slow) c.mode = c.asked; line[9] = c.events && c.mode == 1 ? 0 : 1; }
	/* it holds the clock until it has changed over: waited for, or cut off */
	bool heard() {
		settle(); if (c.deaf) { now += timeoutUS; return false; }
		if (c.asked == c.mode) return true;
		const uint64_t left = c.since + 1000ull * c.slow - now;
		if (left <= timeoutUS) { now += left; settle(); return true; }
		now += timeoutUS; c.since = now; c.cut++; return false; }
	bool writeCommand(uint8_t *d, unsigned n) {
		if (!heard()) return false;
		static bool looked; static uint8_t told;
		switch (d[0]) {
		case 0x91: NEED(n == 4 && d[1] == 0 && d[2] == 0 && d[3] == 0x20); told = d[3]; looked = false; break;
		case 0x93: NEED(n == 1); c.wants = told; looked = true; break;
		case 0xe4: NEED(n == 2 && d[1] <= 1); c.bad += d[1] == 1 && (!looked || c.wants != 0x20); c.since = now; if (!d[1] && c.stubborn) c.stubborn--; else c.asked = d[1]; break;
		case 0x62: NEED(n == 1); c.events = 0; break;
		default: NEED(0);
		}
		return true; }
	bool command(uint8_t cmd, uint8_t *d, unsigned n) {
		NEED(cmd != 0xe4 || c.deaf || now - c.since >= 50000);          /* left alone for as long as Samsung does */
		if (!heard()) return false;
		if (cmd == 0xe4) { NEED(n == 1); *d = c.mode; return true; }
		NEED(cmd == 0x60 && n == 8 && c.mode == 1); c.looks++; memset(d, 0, 8); if (c.events) { memcpy(d, c.event, 8); c.events--; } settle(); return true; }
	const char *setUpTouch(uint8_t *, uint8_t *, uint8_t *) { NEED(asking && c.mode == 0 && !touch && timeoutUS == B2L_TOUCH_SETUP_US); if (c.unready) { c.unready--; return "device-id"; } touch = c.sensing = 1; return "ready"; }
	void touchTap(uint64_t now, bool dark, bool wanted);
};
""" + TAP + r"""
static B2LInput in;
static void look(bool dark, bool wanted = true)
{
	in.gpio = (uint8_t *)line; in.settle();
	in.touchTap(now, dark, wanted); NEED(in.timeoutUS == 3000);
	if (in.initPending && now >= in.nextInitUS) { in.initPending = false; in.slowWays++; c.mode = c.asked = 0; in.touch = true; }      /* the slow way */
	now += 1000 * (b2l_tt_soon_ms(&in.tap) || in.tap.held ? 10 : dark ? 30 : 8);
}
static void run(uint64_t us, bool dark, bool wanted = true) { for (const uint64_t to = now + us; now < to;) look(dark, wanted); }
static void fresh() { memset(&c, 0, sizeof(c)); memset(&in, 0, sizeof(in)); in.touch = true; in.timeoutUS = 3000; c.slow = 20; downs = ups = 0; now += 1000000; run(100000, false); }
static void gesture(uint8_t first, unsigned n) { memset(c.event, 0, 8); c.event[0] = first; c.event[1] = 1; c.events = n; }
int main()
{
	/* not wanted, or the display on: nothing */
	fresh(); run(5000000, true, false); NEED(in.touch && !c.asked); run(5000000, false); NEED(in.touch && !c.asked && !in.tap.nights);
	/* in the dark: which gestures, low power, and it listens; two taps are the key, down and up once */
	fresh(); run(900000, true); NEED(in.touch); run(400000, true); NEED(c.mode == 1 && !in.touch && in.lifted == 1 && in.tap.where == B2L_TT_LISTENING && !c.bad);
	run(60000000, true); NEED(!c.looks && !downs);          /* nobody asks it anything while its line is quiet */
	gesture(0x06, 1); run(300000, true); NEED(downs == 1 && ups == 1 && in.tap.wakes == 1);
	uint64_t t = now; while (!in.touch) { look(false); NEED(now - t < 200000); } NEED(c.mode == 0 && now - t <= 80000 && !c.cut && !in.initPending && in.lifted == 1);
	/* another gesture, an event of another kind: read, and not the key; more than one behind it */
	run(1200000, true); gesture(0x12, 1); run(100000, true); gesture(0x01, 2); run(200000, true); NEED(downs == 1 && in.tap.others == 3 && c.looks == 4);
	gesture(0x06, 3); run(400000, true); NEED(downs >= 2 && downs == ups);
	/* a finger that comes as the display goes off is nobody's */
	fresh(); run(1010000, true); gesture(0x06, 2); run(200000, true); NEED(!downs && !c.events && in.tap.where == B2L_TT_LISTENING);
	/* the display at every moment of the way, a chip slow to change: always back, never both */
	for (unsigned slow = 0; slow < 100; slow += 9) for (unsigned ms = 960; ms < 1300; ms += 7) {
		fresh(); c.slow = slow; run(1000ull * ms, true); t = now;
		while (!in.touch || in.tap.where != B2L_TT_AWAKE) { look(false); NEED(now - t < 600000 && !in.initPending && !in.slowWays); }
		NEED(c.mode == 0 && !c.bad && !in.tap.never && !in.tap.out && now - t <= 1000ull * (2 * slow + 140));
	}
	/* the phone of boots 179 to 182, set up only the slow way: two taps wake it in the tenth dark as in the first, and soon enough */
	fresh(); for (unsigned night = 1; night <= 10; night++) {
		c.unready = 1000; run(1300000, true); NEED(in.tap.where == B2L_TT_LISTENING && in.tap.nights == night);
		gesture(0x06, 1); run(60000, true); NEED(downs == night); t = now;
		while (!in.touch) { look(false); NEED(now - t < 400000); }
		NEED(in.slowWays == night && !in.tap.never); run(3000000, false); NEED(ups == night);
	}
	/* set up at the second try: no slow way */
	fresh(); run(1300000, true); c.unready = 1; run(200000, false); NEED(in.touch && !in.slowWays && in.tap.where == B2L_TT_AWAKE);
	/* one that answers, and says it is in low power still: told three times in all, never set up before it is out of it, then the slow way */
	for (unsigned times = 1; times < 6; times++) { fresh(); run(1300000, true); NEED(c.mode == 1); c.stubborn = times; t = now;
		while (!in.touch) { look(false); NEED(now - t < 400000); } NEED(c.stubborn == (times < 3 ? 0 : times - 3) && c.mode == 0 && in.slowWays == (times < 3 ? 0u : 1u) && !in.tap.never && in.tap.where == B2L_TT_AWAKE); }
	/* one that does not go: told five times, back, and left as it is for that dark; asked again in the next, and after three no more */
	fresh(); for (unsigned night = 1; night <= 4; night++) {
		c.slow = 4000000; run(3000000, true); c.mode = c.asked; run(60000000, true);
		NEED(in.touch && in.tap.where == B2L_TT_AWAKE && !in.initPending && in.tap.nights == (night < 3 ? night : 3) && in.tap.never == (night >= 3));
		NEED(!b2l_tt_mine(&in.tap, true) && !b2l_tt_mine(&in.tap, false)); c.slow = 20; run(1000000, false); NEED(b2l_tt_mine(&in.tap, true) == (night < 3));
	}
	/* one that is not heard while it listens: a line that is pulled for nothing. Set up the slow way, not again in that dark */
	fresh(); run(1300000, true); NEED(b2l_tt_mine(&in.tap, false)); c.deaf = 1; c.events = 1; run(2000000, true); NEED(in.tap.out && !in.tap.never && in.tap.where == B2L_TT_AWAKE);
	c.deaf = c.events = 0; run(5000000, true); NEED(in.touch && !in.initPending && !downs && in.tap.nights == 1);
	run(100000, false); run(1300000, true); NEED(in.tap.where == B2L_TT_LISTENING); gesture(0x06, 1); run(60000, true); NEED(downs == 1 && !in.tap.bad);
	/* not wanted any more in the middle: it still comes back when the display does */
	fresh(); run(1300000, true); NEED(in.tap.where == B2L_TT_LISTENING); run(200000, false, false); NEED(in.touch && c.mode == 0);
	/* the key itself is down: two taps do not press it */
	fresh(); run(1300000, true); in.stable[0] = true; gesture(0x06, 1); run(200000, true); NEED(!downs);
	/* SpringBoard's side button: once for each time it is asked, not in the dark, not over a key that is down */
	fresh(); gB2LSideKey = 1; run(1000000, false); NEED(downs == 1 && ups == 1 && in.touch && !gB2LSideKey && in.lastKeyUS);
	gB2LSideKey = 1; look(false); gB2LSideKey = 1; run(500000, false); NEED(downs == 2 && ups == 2);
	in.stable[0] = true; gB2LSideKey = 1; run(500000, false); in.stable[0] = false; run(500000, false); NEED(downs == 2);
	run(1300000, true); gB2LSideKey = 1; run(500000, true); run(500000, false); NEED(downs == 2 && in.touch);
	puts("two taps in the dark: ok"); return 0;
}
"""


def run(header, source=SRC):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_touch_tap.h").write_text(header, encoding="utf-8")
        (d / "t.cpp").write_text(source, encoding="utf-8")
        subprocess.run(["clang++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-Wno-missing-field-initializers", "-I", str(d), str(d / "t.cpp"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=60)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
BROKEN = [
    (0, "return past < B2L_TT_CHECK_US ? B2L_TT_NOTHING : B2L_TT_GONE;", "return B2L_TT_GONE;"),
    (0, "(event[0] >> 2 & 15u) == 1u", "true"),
    (0, "\t\tt->deaf++;\n", ""),
    (0, "\t\t\tt->out = true;\n", ""),
    (0, "++t->bad >= B2L_TT_NIGHTS", "true"),
    (0, "now - t->asked < B2L_TT_CHECK_US", "false"),
    (0, "\t\t\tt->since = now;\n\t\t\treturn B2L_TT_LEAVE;", "\t\t\tt->since = now;\n\t\t\tt->never = true;\n\t\t\treturn B2L_TT_LEAVE;"),
    (1, "timeoutUS=B2L_TOUCH_SETUP_US;\n", "\n"),
    (1, "&&is==1&&writeCommand(&clear,1)", "&&is==1"),
    (1, "if(touch){touch=false;liftAll();}", "touch=false;"),
    (1, "&&!tap.held&&!stable[0]){\n            tap.held=true", "&&!tap.held){\n            tap.held=true"),
    (1, "&&!dark&&!tap.held&&!stable[0]", "&&!tap.held&&!stable[0]"),
    (1, "&&!dark&&!tap.held&&!stable[0]", "&&!dark&&!stable[0]"),
    (1, "heard&&is==0){", "heard){"),
]
for which, old, new in BROKEN:
    text = (HEADER, SRC)[which]
    assert text.count(old) == 1, old
    assert run(*((text.replace(old, new), SRC) if which == 0 else (HEADER, text.replace(old, new)))).returncode != 0, "not noticed: " + old
# who else rests it in the dark: only when this does not
assert "s->touchPower(begin,dark,!b2l_tt_mine(&s->tap,tapWake!=0));" in DRIVER and "may&&gB2LTouchRestAsked!=0" in DRIVER
assert "python3 tests/test_touch_tap.py" in (ROOT / "scripts/ci/host-tests.sh").read_text(encoding="utf-8")
# and SpringBoard alone has the side button pressed
GADGET = (ROOT / "xnu-overlay/bsd/dev/b2l_home_screen.c").read_text(encoding="utf-8")
part = GADGET[GADGET.index("\nsysctl_side_key SYSCTL"):GADGET.index("SYSCTL_PROC(_kern, OID_AUTO, b2l_side_key")]
assert '"SpringBoard"' in GADGET and part.index('from_springboard()') < part.index("return EPERM;") < part.index("SYSCTL_IN(") < part.index("b2l_touch_side_key();")
print(r.stdout.strip())
