#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 164: the touch chip without power in the dark (b2l_touch_power.h). A chip of the test's own, that wants its supplies in
the right order and 70 ms to start, is taken through trials, nights, keys pressed at every moment, a channel that is busy, and
chips that do not come back. Then the file broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_touch_power.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)

/* The chip and its two supplies, on a clock of the test's own. */
static uint64_t now;
static struct chip {
	uint8_t io, analog;
	uint64_t whole;                 /* since then it has both */
	unsigned boots, half, busy, dead;       /* half: ms spent with the 3.0 V alone; busy: orders to be refused */
	bool set_up, hushed;            /* hushed: told to look for no finger */
	unsigned slow, deaf, quiets;    /* slow: ms more than the usual 85; deaf: does not answer after "sense off" */
	unsigned bad;                   /* an order it must never get */
} c;
static uint64_t io_at, analog_at;
static bool rd(void *x, uint8_t reg, uint8_t *v)
{
	(void)x;
	if (c.busy) { c.busy--; return false; }
	*v = reg == B2L_TP_IO ? c.io : reg == B2L_TP_ANALOG ? c.analog : 0;
	return true;
}
static bool wr(void *x, uint8_t reg, uint8_t v)
{
	(void)x;
	if (c.busy) { c.busy--; return false; }
	c.bad += !b2l_tp_may_write(reg, v);
	const bool on = (v & B2L_TP_ON) != 0, was = ((reg == B2L_TP_IO ? c.io : c.analog) & B2L_TP_ON) != 0;
	if (reg == B2L_TP_IO) {
		c.bad += on && !was && (c.analog & B2L_TP_ON) != 0;             /* the 1.8 V come first */
		c.bad += !on && ((c.analog & B2L_TP_ON) != 0 || now - analog_at < B2L_TP_APART_OFF_US);
		c.io = v; io_at = now;
	} else {
		c.bad += on && !was && ((c.io & B2L_TP_ON) == 0 || now - io_at < B2L_TP_APART_ON_US);
		c.analog = v; analog_at = now;
	}
	if (on && !was && (c.io & B2L_TP_ON) && (c.analog & B2L_TP_ON)) { c.whole = now; c.boots++; }
	if (!on) { c.set_up = c.hushed = false; }
	return true;
}
static const struct b2l_tp_io io = { 0, rd, wr };
static bool powered(void) { return (c.io & B2L_TP_ON) && (c.analog & B2L_TP_ON); }
/* what the driver does at SET_UP */
static bool answers(void)
{
	if (!powered() || now - c.whole < 60000) { c.bad++; }           /* never asked while it cannot */
	if (c.dead || (c.deaf && c.hushed)) { return false; }
	if (!powered() || now - c.whole < 85000 + c.slow * 1000ull) { return false; }
	c.hushed = false;
	return c.set_up = true;
}
static bool works;
static unsigned forgets, leaves, setups;
static struct b2l_touch_power p;
static bool hasty;               /* looked at far more often than it asks for */
static void look(bool dark, bool may)
{
	const enum b2l_tp_do d = b2l_tp_step(&p, &io, now, dark, may, works);
	if (d == B2L_TP_FORGET) { forgets++; works = false; }
	if (d == B2L_TP_QUIET) { c.bad += !works || !powered(); c.quiets++; c.hushed = true; c.set_up = works = false; }
	if (d == B2L_TP_LEAVE) { leaves++; }
	if (d == B2L_TP_SET_UP) { setups++; works = answers(); b2l_tp_set_up(&p, now, works); }
	const uint32_t soon = b2l_tp_soon_ms(&p, dark);
	now += hasty ? 300 : (soon ? soon : dark ? 30 : 8) * 1000;
}
static void run(uint64_t us, bool dark, bool may) { for (const uint64_t to = now + us; now < to;) { look(dark, may); } }
static void fresh(void)
{
	memset(&p, 0, sizeof(p)); memset(&c, 0, sizeof(c));
	c.io = 0xc0 | B2L_TP_IO_1V8; c.analog = 0xc0 | B2L_TP_ANALOG_3V0; c.set_up = works = true;
	forgets = leaves = setups = 0; now = 5000000; io_at = analog_at = 0;
}

int main(void)
{
	NEED(b2l_tp_may_write(0x58, 0xec) && b2l_tp_may_write(0x58, 0x2c) && b2l_tp_may_write(0x60, 0xf0) && b2l_tp_may_write(0x60, 0x30));
	unsigned allowed = 0;
	for (unsigned r = 0; r < 256; r++) { for (unsigned v = 0; v < 256; v++) { allowed += b2l_tp_may_write(r, (uint8_t)v); } }
	NEED(allowed == 8);

	/* not asked for: nothing, however long the dark */
	fresh(); run(60000000, true, false); NEED(!forgets && c.set_up && powered());
	run(60000000, true, true); NEED(!forgets && powered());

	/* the trial: off, on again by itself in the dark, then good, and off again for the night */
	fresh(); run(3000000, true, true); p.answer = B2L_TP_ASKED;
	for (unsigned i = 0; i < 400 && p.answer == B2L_TP_ASKED; i++) { look(true, true); }
	NEED(p.answer == B2L_TP_GOOD && forgets == 1 && c.boots == 1 && c.set_up && works && !c.bad);
	NEED(p.took >= 70000 && p.took < 110000);
	run(1500000, true, true); NEED(powered());
	run(3000000, true, true); NEED(!(c.io & B2L_TP_ON) && !(c.analog & B2L_TP_ON) && forgets == 2 && !works);
	const unsigned asked = setups;
	run(3600000000ull, true, true); NEED(!powered() && setups == asked && c.boots == 1);
	/* the display: back, and fast */
	uint64_t t = now; while (!works && now - t < 1000000) { look(false, true); }
	NEED(works && now - t < 130000 && c.boots == 2 && !c.bad);
	run(5000000, false, true); NEED(powered() && works);
	/* a short dark is none */
	for (unsigned i = 0; i < 20; i++) { run(1500000, true, true); run(100000, false, true); }
	NEED(c.boots == 2 && works);

	/* the display comes on, and goes off again, at every moment of the way: never an order it must not get, always back */
	for (unsigned ms = 1900; ms < 2300; ms++) {
		for (unsigned ms2 = 0; ms2 < 130; ms2 += 7) {
			fresh(); p.answer = B2L_TP_GOOD;
			run(ms * 1000, true, true); run(ms2 * 1000, false, true); run(20000, true, true);
			t = now; while (!works && now - t < 1000000) { look(false, true); }
			NEED(works && powered() && c.set_up && !c.bad && now - t < 260000 && !leaves && !c.quiets);
		}
	}
	/* the channel busy for a while at every step */
	for (unsigned after = 0; after < 40; after++) {
		fresh(); p.answer = B2L_TP_GOOD; run(1990000, true, true);
		for (unsigned i = 0; i < after; i++) { look(true, true); }
		c.busy = 9; run(500000, true, true); c.busy = 9; t = now;
		while (!works && now - t < 1500000) { look(false, true); }
		NEED(works && powered() && c.set_up && !c.bad && !leaves);
	}
	/* one that does not come back: off and on again twice more, then it keeps its power, and is not taken away again */
	fresh(); p.answer = B2L_TP_ASKED; c.dead = 1; run(12000000, true, true);
	NEED(leaves == 1 && powered() && p.answer == B2L_TP_HUSH_ASKED && c.boots == 3 && !c.bad && !p.power_took);
	run(60000000, true, true); NEED(!c.quiets);             /* nothing is asked of one that is not set up */
	/* then the driver's slow way finds it: from now on it keeps its power, and is hushed: tried once, then for the night */
	c.dead = 0; works = c.set_up = true; run(2100000, true, true); NEED(c.quiets == 1 && c.hushed && powered());
	run(1100000, true, true); NEED(p.answer == B2L_TP_HUSH && works && !c.hushed && c.set_up);
	run(60000000, true, true); NEED(c.quiets == 2 && c.hushed && forgets == 1 && powered() && !c.bad);
	const unsigned before = setups; run(3600000000ull, true, true); NEED(setups == before && c.quiets == 2);
	t = now; while (!works && now - t < 1000000) { look(false, true); }
	NEED(works && c.set_up && !c.hushed && now - t < 45000 && forgets == 1);
	/* it does not hear any more: the slow way, and awake from then on */
	run(3000000, true, true); NEED(c.quiets == 3 && c.hushed); c.deaf = 1; run(1500000, false, true);
	NEED(leaves == 2 && p.answer == B2L_TP_BAD && powered());
	c.deaf = 0; c.hushed = false; works = true; run(60000000, true, true); NEED(c.quiets == 3 && works);
	/* one that needs two seconds: found out in the trial, and its power is not taken again */
	for (unsigned slow = 0; slow < 2300; slow += 50) {
		fresh(); p.answer = B2L_TP_ASKED; c.slow = slow; run(9000000, true, true);
		const bool soon = slow <= 190;
		if (slow > 190 && slow < 250) { continue; }
		NEED(p.power_took >= (85 + slow) * 1000 && p.power_took < (85 + slow + 60) * 1000 && !leaves && !c.bad);
		NEED(p.answer == (soon ? B2L_TP_GOOD : B2L_TP_HUSH) && c.boots == 1 && powered() == !soon && forgets == (soon ? 2u : 1u));
	}
	/* the display comes on in the middle of the trial of one that does not come back: not three times 2.5 s without a finger */
	fresh(); p.answer = B2L_TP_ASKED; c.dead = 1; run(3300000, true, true); t = now;
	while (!leaves && now - t < 9000000) { look(false, true); }
	NEED(leaves == 1 && now - t < 2600000);
	/* and the last word is not lost when the channel is busy just then */
	for (unsigned n = 1; n < 12; n++) {
		fresh(); p.answer = B2L_TP_GOOD; c.dead = 1; run(2500000, true, true);
		for (unsigned i = 0; i < 4000 && !leaves; i++) { if (p.losses == B2L_TP_LOSSES - 1 && !c.busy && i % 3 == 0) { c.busy = n % 3; } look(false, true); }
		NEED(leaves == 1 && powered());
	}
	/* looked at every 0.3 ms: the times are its own, not the looks' */
	hasty = true; fresh(); p.answer = B2L_TP_ASKED; run(3500000, true, true); run(200000, false, true); run(3000000, true, true); run(300000, false, true);
	NEED(!c.bad && works && p.answer == B2L_TP_GOOD && c.boots == 3);
	hasty = false;
	/* it comes back at the second try: no harm */
	fresh(); p.answer = B2L_TP_GOOD; run(3000000, true, true); c.dead = 1; run(900000, false, true); NEED(p.losses == 1); c.dead = 0; run(1500000, false, true);
	NEED(works && !leaves && p.losses == 0);
	/* supplies that are not as known */
	fresh(); p.answer = B2L_TP_ASKED; c.io = 0xc0 | 20; run(9000000, true, true); NEED(p.answer == B2L_TP_HUSH && !forgets && c.quiets == 2 && c.io == (0xc0 | 20));
	fresh(); p.answer = B2L_TP_ASKED; c.analog = B2L_TP_ANALOG_3V0; run(9000000, true, true); NEED(p.answer == B2L_TP_BAD && !forgets && c.analog == B2L_TP_ANALOG_3V0);
	/* a chip that is not set up is left alone */
	fresh(); p.answer = B2L_TP_GOOD; works = false; run(60000000, true, true); NEED(!forgets);
	/* found on in another way: goes back to that one */
	fresh(); p.answer = B2L_TP_GOOD; c.analog = 0x80 | B2L_TP_ANALOG_3V0; run(3000000, true, true); NEED(!powered()); run(500000, false, true);
	NEED(c.analog == (0x80 | B2L_TP_ANALOG_3V0) && c.io == (0xc0 | B2L_TP_IO_1V8));
	puts("touch power: ok");
	return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_touch_power.h").write_text(text)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I", str(d),
                        str(d / "t.c"), "-o", str(d / "t")], check=True)
        try:
            return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=60)
        except subprocess.TimeoutExpired:
            return subprocess.CompletedProcess([], 1, "never ends", "")


whole = (ARM / "b2l_touch_power.h").read_text()
r = run(whole)
assert r.returncode == 0, r.stdout + r.stderr
for what, old, new in [
    ("another voltage written", "(v & B2L_TP_VOLTS) == B2L_TP_ANALOG_3V0", "(v & B2L_TP_VOLTS) >= B2L_TP_ANALOG_3V0"),
    ("off without having been asked", "p->answer == B2L_TP_BAD || p->answer == B2L_TP_NOT_ASKED", "p->answer == B2L_TP_BAD"),
    ("off at once", "\t\tif (past < B2L_TP_DARK_US) {", "\t\tif (past < 1000) {"),
    ("the 1.8 V go too soon", "past >= B2L_TP_APART_OFF_US && io->write", "past + 9 >= 1 && io->write"),
    ("the 3.0 V come too soon", "past >= B2L_TP_APART_ON_US && io->write", "past + 9 >= 1 && now % 2 == 0 && b2l_tp_find(p, io) && io->write(io->ctx, B2L_TP_ANALOG, p->analog) && io->write"),
    ("asked before it has started", "past < B2L_TP_BOOT_US || ", "past < 20000 || "),
    ("no trial", "(dark && !(p->trial && past >= B2L_TP_TRIAL_OFF_US) && p->losses == 0)", "dark"),
    ("tried again for ever", "if (++p->losses >= B2L_TP_LOSSES) {", "if (++p->losses >= 90) {"),
    ("left without its power", "\t\tp->where = B2L_TP_POWERED;\n\t\tp->answer = B2L_TP_HUSH_ASKED;", "\t\tio->write(io->ctx, B2L_TP_ANALOG, p->analog & B2L_TP_VOLTS);\n\t\tp->where = B2L_TP_POWERED;\n\t\tp->answer = B2L_TP_HUSH_ASKED;"),
    ("supplies not looked at", "\t\tif (!b2l_tp_fit(p)) {", "\t\tif (p->known && p->io == 0x77) {"),
    ("taken from one that is not set up", "!may || !works ||", "!may || (!works && now == 7) ||"),
    ("slow and yet without its power", "p->took <= B2L_TP_SOON_US ?", "p->took ?"),
    ("cut short in the trial", "p->trial && dark ? B2L_TP_TRIAL_LATE_US", "false ? B2L_TP_TRIAL_LATE_US"),
    ("the trial's patience with the display on", "p->trial && dark ? B2L_TP_TRIAL_LATE_US", "p->trial ? B2L_TP_TRIAL_LATE_US"),
    ("hushed without a trial", "p->trial = p->answer == B2L_TP_HUSH_ASKED;", "p->trial = false;"),
    ("deaf for ever", "if (now - p->back >= B2L_TP_LATE_US) {", "if (now - p->back >= 99000000) {"),
    ("losses kept for ever", "\tp->losses = 0;\n\t/*", "\t/*"),
]:
    assert whole.count(old) == 1, what
    assert run(whole.replace(old, new)).returncode != 0, "not noticed: " + what

driver = (ARM / "B2LInput.cpp").read_text()
# before the events are read, and not while the chip listens for two taps in the dark (round 167)
rests = "touchPower(begin,dark,!b2l_tt_mine(&s->tap,tapWake!=0));"
assert driver.count(rests) == 1 and driver.index(rests) < driver.index("command(0x60,events[0]")
assert "b2l_tp_may_write(reg, v)" in (ARM / "B2LMali.cpp").read_text()
assert "python3 tests/test_touch_power.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip())
