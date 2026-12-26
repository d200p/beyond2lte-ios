#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 164: the Bluetooth chip at rest in the dark (b2l_bt_rest.h), between an iOS and a chip of the test's own. The chip sleeps when
the pin is low, loses what is said to it before it is awake, takes one command at a time, and answers after a while; iOS goes on
with its own, changes its scans, resets. It must never notice, and must have its scan back when the display is on. Then a chip
that does not know the sleep, one that says nothing, one that answers late. Then the header broken in each way that matters.
The worker around it: tests/test_bt_serve.py."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include "b2l_bt_rest.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s (at %u ms)\n", __LINE__, #x, now); return 1; } } while (0)
enum { WELL, UNKNOWN, SILENT, LATE, NO_SCAN, NO_SWITCH, SLOW };
static struct {
	unsigned mode, bad, told, op, answer_at, status, on, interval, window, own, heard_own, sleeps, asleep_ms, commands, who, late_op, late_at;
	uint32_t awake_from, nop_at;
	uint8_t pin;
} c;
static struct { unsigned full, next, sent, waits, wants, since, slowest; uint8_t queue[64]; unsigned length; } ios;
static struct b2l_bt_rest r;
static struct b2l_bt_lescan s;
static uint32_t now;
static bool may, busy;

static void chip_takes(const uint8_t *p, unsigned n, bool ours)
{
	const unsigned op = p[1] | (unsigned)p[2] << 8;
	c.bad += n != 4u + p[3];
	c.bad += c.pin == 0 || now - c.awake_from < 10;                                 /* asleep, or not yet awake */
	c.bad += (c.op != 0 && c.mode != SILENT) || c.nop_at;                             /* it takes one at a time */
	c.op = op; c.own = ours; c.commands++; c.status = 0;
	c.answer_at = now + 2 + c.commands % 4 + (c.mode == SLOW && !ours ? 300 : 0);
	if (op == 0xfc27) { c.bad += n != 16 || p[4] != 1 || p[7] != 1 || p[8] != 1; c.told = c.mode != UNKNOWN; c.status = c.mode == UNKNOWN; }
	if (op == 0x1009) { c.who++; }
	if (op == 0x0c03) { c.told = c.on = 0; }
	if (op == 0x2042) { c.status = c.mode == NO_SWITCH && ours ? 0x0c : 0; if (!c.status) { c.on = p[4]; } }
	if (op == 0x2041) {
		c.status = c.on || (c.mode == NO_SCAN && ours) ? 0x0c : 0;               /* not while it scans */
		if (!c.status) { c.interval = p[8] | p[9] << 8; c.window = p[10] | p[11] << 8; }
	}
	if ((c.mode == SILENT || c.mode == LATE) && ours && op == 0x1009) {
		if (c.mode == LATE) { c.late_op = op; c.late_at = now + 900; }
		c.op = 0;
	}
}
static unsigned ios_command(uint8_t *q)
{
	static const uint8_t set[] = { 1, 0x37, 0xfe, 12, 1, 0, 1, 1, 1, 0, 64, 0, 48, 0, 0x1e, 0 } /* 30 of 40 ms */, on[] = { 1, 0x29, 0xfe, 9, 1, 1, 1, 0, 1, 0, 0, 0, 0 },
	    off[] = { 1, 0x29, 0xfe, 9, 0, 1, 1, 0, 1, 0, 0, 0, 0 }, other[] = { 1, 0x14, 0x0c, 0 }, reset[] = { 1, 3, 0x0c, 0 };
	static const struct { const uint8_t *p; unsigned n; } all[] = { { set, 16 }, { on, 13 }, { other, 4 }, { off, 13 }, { reset, 4 } };
	const unsigned k = ios.queue[ios.next % 64];
	memcpy(q, all[k].p, all[k].n);
	return all[k].n;
}
static void wants(const char *list) { for (; *list; list++) { ios.queue[(ios.next + ios.wants++) % 64] = (uint8_t)(*list - '0'); } if (ios.wants) { ios.since = now; } }

/* One pass of the worker's, as B2LBluetooth.cpp makes it. */
static void pass(void)
{
	static unsigned quiet;
	uint8_t e[24] = { 4, 0x0e, 4, 1 }, ours[16], q[32];
	bool hold;
	if (c.late_at && now >= c.late_at) {
		e[4] = (uint8_t)c.late_op; e[5] = (uint8_t)(c.late_op >> 8); c.late_at = 0;
		c.heard_own += !b2l_bt_rest_heard(&r, &s, e, now);
	} else if (c.nop_at && now >= c.nop_at) {                                         /* only: it takes one more */
		c.nop_at = 0; ios.full = 0; quiet = 0; e[2] = 3;
		c.heard_own += b2l_bt_rest_heard(&r, &s, e, now);
	} else if (c.op && now >= c.answer_at) {
		if (c.commands % 3 == 0) { e[3] = 0; c.nop_at = now + 6; }
		e[4] = (uint8_t)c.op; e[5] = (uint8_t)(c.op >> 8); e[6] = (uint8_t)c.status; e[2] = 4;
		c.op = 0; quiet = 0;
		if (b2l_bt_rest_heard(&r, &s, e, now)) { c.bad += !c.own; }
		else {
			c.heard_own += c.own;
			(void)b2l_bt_lescan_in(&s, e, 7, sizeof(e));
			c.bad += !ios.waits; ios.waits = 0; ios.full = e[3] == 0;
		}
	} else if (busy) { quiet = 0; }
	const uint8_t before = r.wake;
	const unsigned n = b2l_bt_rest_step(&r, &s, now, may, ios.wants && !ios.waits && !ios.full, quiet == 0, ours, &hold);
	if (r.wake != before) {
		if (r.wake) { c.awake_from = now; } else { c.bad += c.op != 0 || !c.told; c.sleeps++; }
		c.pin = r.wake;
	}
	if (n) { c.bad += !hold; chip_takes(ours, n, true); quiet = 0; }
	if (!hold && ios.wants && !ios.waits && !ios.full) {
		unsigned len = b2l_bt_lescan_out(&s, q, ios_command(q));
		const unsigned op = q[1] | (unsigned)q[2] << 8;
		b2l_bt_rest_sent(&r, &s, op, now);
		chip_takes(q, len, false);
		if (now - ios.since > ios.slowest) { ios.slowest = now - ios.since; }
		ios.next++; ios.wants--; ios.sent++; ios.waits = 1; ios.since = now; quiet = 0;
	}
	const unsigned ms = !r.wake ? 30 : quiet >= 250 ? 8 : 1;
	quiet = quiet < 250 ? quiet + ms : quiet;
	c.asleep_ms += r.wake ? 0 : ms;
	now += ms;
}
static void run(unsigned ms) { for (const uint32_t end = now + ms; (int32_t)(end - now) > 0;) { pass(); } }
static void fresh(unsigned mode)
{
	memset(&c, 0, sizeof(c)); memset(&ios, 0, sizeof(ios)); memset(&s, 0, sizeof(s));
	c.mode = mode; c.pin = 1; may = busy = false; now += 1000; c.awake_from = now - 1000;
	b2l_bt_rest_begin(&r, now);
}

int main(void)
{
	now = UINT32_MAX - 40000u;                                      /* its clock goes round on the way */
	fresh(WELL);
	wants("4201"); run(1000); NEED(!c.bad && c.on && c.window * 4 == c.interval * 3 && c.pin && !c.told);
	may = true; run(4900); NEED(c.pin && !c.told && c.window == 48 && c.interval == 64);
	run(400); NEED(!c.bad && c.told && c.on && c.interval == 480 && c.window == 48 && !c.pin && s.on && r.scans == 1);
	run(12000); NEED(r.answer == B2L_BT_IN_FORCE && c.who == 3 && !c.bad && !c.heard_own);
	{ const unsigned was = c.commands; const unsigned ms = c.asleep_ms; run(60000); NEED(c.commands == was && c.asleep_ms - ms >= 59900); }
	/* iOS goes on meanwhile: a question, and another scan */
	ios.slowest = 0; wants("2"); run(500); NEED(!c.bad && ios.slowest <= 55 && !c.pin && !ios.wants);
	wants("301"); run(1000); NEED(!c.bad && c.on && c.interval == 480 && c.window == 48 && !c.pin);
	/* the display */
	may = false; run(80); NEED(!c.bad && c.pin && c.on && c.window == 48 && c.interval == 64 && s.on && !s.chip_low);
	run(20000); NEED(c.pin && !c.bad);
	/* the display on in the middle of ours, at each of the first passes */
	for (unsigned k = 0; k < 240; k++) {
		may = true; run(5000 + k % 40); may = false; if (k % 3 == 0) { wants("2"); } run(300);
		NEED(!c.bad && !c.heard_own && c.pin && c.on && c.interval == 64 && c.window == 48 && !ios.wants && r.answer == B2L_BT_IN_FORCE);
	}
	/* iOS in the middle of ours, at each pass */
	for (unsigned k = 0; k < 60; k++) {
		may = true; run(5000 + k); wants("301"); run(400); NEED(!c.bad && !c.heard_own && c.on && c.interval == 480 && !ios.wants);
		may = false; run(k); wants("301"); run(400); NEED(!c.bad && !c.heard_own && c.on && c.interval == 64 && !ios.wants);
	}
	/* a reset: told again, no scan of a dead one */
	may = true; run(6000); wants("4"); run(500); NEED(!c.bad && c.told && !c.on && !s.on && !c.pin);
	wants("01"); run(500); NEED(!c.bad && c.on && c.interval == 480);
	wants("3"); run(500); may = false; run(500); NEED(!c.bad && !c.on && c.pin);
	/* always something passing: it stays awake, and its scan is cut */
	may = busy = true; wants("01"); run(20000); NEED(!c.bad && c.pin && c.interval == 480);
	/* a scan that asks for little is left as it is */
	fresh(WELL); may = true; wants("0"); run(3); s.body[4] = 0xe0; s.body[5] = 1; wants("1"); run(6000); NEED(!c.bad && c.on && r.scans == 0 && !s.chip_low);

	/* one that thinks for a while over iOS's */
	fresh(SLOW); wants("01"); run(2000); may = true; run(6000); wants("2"); run(1000);
	NEED(!c.bad && !c.heard_own && !c.pin && c.interval == 480 && !ios.wants && !ios.waits);

	fresh(UNKNOWN); wants("01"); run(500); may = true; run(30000);
	NEED(!c.bad && r.answer == B2L_BT_IN_FORCE && r.never && c.pin && c.interval == 480 && c.commands == 2 + 4);
	may = false; run(100); NEED(c.interval != 480 && c.on);
	for (unsigned mode = NO_SCAN; mode <= NO_SWITCH; mode++) {
		fresh(mode); wants("01"); run(500); may = true; run(30000);
		NEED(!c.bad && c.on && c.interval == 64 && c.pin && r.answer == B2L_BT_REFUSED && c.commands < 8 && !c.heard_own);
	}
	fresh(LATE); wants("01"); run(500); may = true; run(30000);
	NEED(!c.bad && !c.heard_own && r.answer == B2L_BT_REFUSED && c.pin && c.on && c.interval != 480);
	wants("2301"); run(1000); NEED(!c.bad && !ios.wants && c.on && c.interval != 480);
	fresh(SILENT); wants("01"); run(500); may = true; run(30000); NEED(r.answer == B2L_BT_REFUSED && c.pin && c.who == 1 && c.interval != 480);
	puts("Bluetooth at rest: ok");
	return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_bt_rest.h").write_text(text)
        (d / "b2l_bt_lescan.h").write_text((ARM / "b2l_bt_lescan.h").read_text())
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(d),
                        str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=60)


whole = (ARM / "b2l_bt_rest.h").read_text()
r = run(whole)
assert r.returncode == 0, r.stdout + r.stderr
for what, old, new in [
    ("said before it is awake", "if (now - r->pin_at < B2L_BT_WAKING_MS) {", "if (now - r->pin_at < 1) {"),
    ("two commands at once", "(r->waiting != 0 && now - r->ios_at < B2L_BT_STALE_MS)", "0"),
    ("iOS between two of ours", "*hold = full;           /*", "*hold = false;           /*"),
    ("iOS after the last of ours", "\t\t*hold = full;\n", ""),
    ("the answer given to iOS", "\tr->op = 0;\n\tif (op == B2L_BT_MAY_SLEEP) {\n\t\tr->told = true;", "\tr->op = 0;\n\tif (op == B2L_BT_WHO) {\n\t\tr->asks = false;\n\t\tr->good++;\n\t\treturn false;\n\t}\n\tif (op == B2L_BT_MAY_SLEEP) {\n\t\tr->told = true;"),
    ("a late answer given to iOS", "if (op == r->late && r->waiting == 0) {", "if (op == r->late && r->waiting == 99) {"),
    ("the display's scan not given back", "s->low = r->dark;", "s->low = r->dark || s->chip_low;"),
    ("what was sent forgotten", "s->chip_low = r->sent_low;", "s->chip_low = s->low && b2l_bt_lescan_capped(s);"),
    ("asleep over a question", "(r->waiting == 0 || now - r->ios_at >= B2L_BT_STALE_MS) && ", ""),
    ("a reset not seen", "\t\tr->told = false;\n", ""),
    ("tried for ever", "++r->scan_failed >= 3 ? 0", "++r->scan_failed >= 255 ? 0"),
    ("the scan left off", "r->scan = ++r->scan_failed >= 3 ? 0 : r->scan == 2 ? 3 : 1;", "r->scan_failed = 2; r->scan = 0;"),
    ("a chip that does not know it, asked for ever", "r->never = true;", "r->never = false;"),
    ("at once in the dark", "now - r->since >= B2L_BT_DARK_MS", "now - r->since >= 1"),
]:
    assert whole.count(old) == 1, what
    assert run(whole.replace(old, new)).returncode != 0, "not noticed: " + what
assert "python3 tests/test_bt_rest.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip())
