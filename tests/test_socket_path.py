#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 151: the switch on the USB socket's data wires (b2l_socket_path.h), against a MAX77705 of the test's own making.

The chip keeps its switch, its detection's byte and its events; it answers a command some milliseconds later, once; a PC speaks
some time after the switch is on USB, a real cable is there and the chip looked at it. Tried: the switch open as TWRP leaves it,
a switch that is right, a chip that opens it again after a detection or a reset, one that never answers, one that answers
something else, a bus that fails, a wall charger, a cable pulled at every moment and put back, only looking. Then the logic
broken in each way that matters: every one must be noticed."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_socket_path.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)

static struct {
	uint64_t now, answer_at, talks_at;
	uint8_t control, detect, events, bc, number, value, answer[2];
	bool dumb, odd, dead, volts, need_detect, need_reset, opens_after, hopeless;
	unsigned writes, switch_writes, detects, resets, commands, overlaps, bad;
	uint8_t last_switch;
	bool pending;
} c;
static char said[4096];

static void live(void)
{
	if (c.pending && c.now >= c.answer_at && !c.dumb) {
		c.pending = false;
		c.events |= 0x80;
		c.answer[0] = c.odd ? 0x33 : c.number;
		c.answer[1] = 0;
		switch (c.number) {
		case 0x05: c.answer[1] = c.control; break;
		case 0x06: c.control = c.value; c.switch_writes++; c.last_switch = c.value; break;
		case 0x01: c.answer[1] = c.detect; break;
		case 0x02: c.detect = c.value; c.detects++; c.need_detect = false; if (c.opens_after) { c.control = 0x3f; } break;
		default: c.bad++;
		}
	}
}
static bool pc(void)
{
	live();
	const bool wired = c.volts && (c.control & 0x3f) == 0x09 && !c.need_detect && !c.need_reset && !c.hopeless && c.bc != 0x83;
	if (!wired) { c.talks_at = 0; return false; }
	if (c.talks_at == 0) { c.talks_at = c.now + 400; }
	return c.now >= c.talks_at;
}
static bool rd(void *x, uint8_t reg, uint8_t *to, unsigned n)
{
	assert(x == &c);
	live();
	if (c.dead) { return false; }
	for (unsigned i = 0; i < n; i++) {
		const unsigned at = reg + i;
		to[i] = at == 0x02 ? c.events : at == 0x08 ? c.bc : at == 0x0a ? 0x11 : at == 0x51 ? c.answer[0] : at == 0x52 ? c.answer[1] : 0;
		if (at == 0x02) { c.events = 0; }
	}
	return true;
}
static bool wr(void *x, const uint8_t *b, unsigned n)
{
	assert(x == &c);
	live();
	if (c.dead) { return false; }
	c.writes++;
	if (b[0] == 0x21) {
		if (n != 2 && n != 3) { c.bad++; }
		if (c.pending) { c.overlaps++; }
		c.number = b[1]; c.value = n == 3 ? b[2] : 0;
	} else if (b[0] == 0x41) {
		if (n != 2 || b[1] != 0) { c.bad++; }
		c.pending = true; c.answer_at = c.now + 45; c.commands++;
	} else if (b[0] == 0x80) {
		if (n != 2 || b[1] != 0x0f) { c.bad++; }
		c.resets++; c.pending = false; c.need_reset = false; c.events = 0;
		if (c.opens_after) { c.control = 0x3f; }
	} else { c.bad++; }
	return true;
}
static void tell(void *x, const char *what, uint8_t a, uint8_t b)
{
	assert(x == &c);
	const size_t n = strlen(said);
	snprintf(said + n, sizeof(said) - n, "%s %02x %02x\n", what, a, b);
}
static struct b2l_path p;
static void fresh(uint8_t control)
{
	memset(&c, 0, sizeof(c)); memset(&p, 0, sizeof(p)); said[0] = 0;
	c.now = 7; c.control = control; c.bc = 0x81; c.volts = true; c.detect = 0x40;
	p.read = rd; p.write = wr; p.say = tell; p.ctx = &c;
}
/* the timer, until `until`; true once a PC is heard */
static bool run(uint64_t until)
{
	bool heard = false;
	while (c.now < until) {
		const bool there = pc();
		const unsigned soon = b2l_path_step(&p, c.now, c.volts, there);
		heard |= there;
		assert(soon <= B2L_PATH_SETTLE_MS);
		c.now += soon != 0 && soon < 500 ? soon : 500;
	}
	return heard;
}
int main(void)
{
	/* as TWRP leaves it: closed at the first look, checked, and then nothing more */
	fresh(0x3f); NEED(run(5000)); NEED(c.control == 0x09 && c.switch_writes == 1 && !c.detects && !c.resets && !c.bad && !c.overlaps);
	NEED(strstr(said, "the switch was not on USB: closed now 3f 09") && strstr(said, "the data wires go to USB 09 3f"));
	{ const unsigned n = c.commands; NEED(run(60000) && c.commands == n && n == 3); }
	/* the cable goes: the switch is given back what it had, once; a new cable is a new story */
	c.volts = false; (void)run(62000); NEED(c.control == 0x3f && c.switch_writes == 2 && !p.ours);
	{ const unsigned n = c.commands; (void)run(120000); NEED(c.commands == n); }
	c.volts = true; NEED(run(c.now + 5000)); NEED(c.control == 0x09 && c.switch_writes == 3 && !c.bad && !c.overlaps);
	/* the other bits stay */
	fresh(0xbf); NEED(run(5000)); NEED(c.control == 0x89); c.volts = false; (void)run(8000); NEED(c.control == 0xbf);
	/* UART is not USB either */
	fresh(0x1b); NEED(run(5000)); NEED(c.control == 0x09);
	/* a PC that speaks by itself: nothing is touched */
	fresh(0x09); NEED(run(30000)); NEED(c.writes == 0 && said[0] == 0);
	/* ... and nor is anything once it has spoken, when it goes to sleep */
	{ const uint64_t end = c.now + 60000; while (c.now < end) { NEED(b2l_path_step(&p, c.now, true, false) == 0); c.now += 500; } NEED(c.writes == 0); }
	/* the switch is right and nobody speaks: the chip looks again, whatever the byte of the detection was */
	fresh(0x09); c.need_detect = true; NEED(run(20000)); NEED(c.detects == 1 && c.detect == 0x43 && !c.resets && !c.switch_writes && !c.bad && !c.overlaps);
	/* ... and opens it by that: closed again */
	fresh(0x09); c.need_detect = c.opens_after = true; NEED(run(20000)); NEED(c.detects == 1 && c.control == 0x09 && !c.bad && !c.overlaps);
	/* only a reset helps: the third time, once */
	fresh(0x09); c.need_reset = true; NEED(run(40000)); NEED(c.resets == 1 && c.detects >= 1 && !c.bad && !c.overlaps);
	fresh(0x3f); c.need_reset = c.opens_after = true; NEED(run(40000)); NEED(c.resets == 1 && c.control == 0x09 && !c.bad && !c.overlaps);
	/* nothing helps: three tries for a cable and no more */
	fresh(0x09); c.hopeless = true; NEED(!run(600000));
	NEED(c.resets == 1 && c.detects == 2 && p.tries == B2L_PATH_TRIES);
	{ const unsigned n = c.writes; NEED(!run(c.now + 100000) && c.writes == n); }
	/* a wall charger: left alone */
	fresh(0x3f); c.bc = 0x83; NEED(!run(60000)); NEED(c.writes == 0 && strstr(said, "a wall charger's cable") && c.control == 0x3f);
	/* no cable: not a byte on the bus */
	fresh(0x3f); c.volts = false; NEED(!run(60000)); NEED(c.writes == 0 && c.control == 0x3f && said[0] == 0);
	/* a chip that never answers, one that answers something else, a dead bus: three tries, the switch as it was */
	fresh(0x3f); c.dumb = true; NEED(!run(120000)); NEED(c.commands == 3 && strstr(said, "does not answer 05") && c.control == 0x3f);
	fresh(0x3f); c.odd = true; NEED(!run(120000)); NEED(c.commands == 3 && strstr(said, "something else 05 33") && c.control == 0x3f);
	fresh(0x3f); c.dead = true; NEED(!run(120000)); NEED(c.writes == 0 && p.tries == 3 && strstr(said, "not heard"));
	/* an answer left there by whoever asked before is not taken for ours */
	fresh(0x3f); c.events = 0x80; c.answer[0] = 0x05; c.answer[1] = 0x09; NEED(run(5000)); NEED(c.switch_writes == 1 && !c.detects && !c.overlaps);
	/* only looking: said once, nothing written */
	fresh(0x3f); p.only_look = true; NEED(!run(60000)); NEED(c.commands == 1 && !c.switch_writes && strstr(said, "only looked at 3f"));
	/* the cable pulled at every moment: the switch ends as it was found, and the next cable works */
	for (uint64_t out = 0; out < 9000; out += 35) {
		fresh(0x3f); (void)run(out); c.volts = false; (void)run(c.now + 9000);
		if (c.control != 0x3f || p.step != B2L_PATH_REST || p.tries || p.ours || c.bad) { printf("pulled at %llu\n", (unsigned long long)out); return 1; }
		c.volts = true; if (!run(c.now + 9000) || c.bad) { printf("put back after %llu\n", (unsigned long long)out); return 1; }
	}
	puts("test_socket_path: ok");
	return 0;
}
"""
BROKEN = [
    ("never closed", "#define B2L_PATH_USB            0x09", "#define B2L_PATH_USB            0x3f"),
    ("the other bits lost", "(uint8_t)((v & ~B2L_PATH_WIRES) | B2L_PATH_USB), B2L_PATH_CLOSE", "B2L_PATH_USB, B2L_PATH_CLOSE"),
    ("not given back", "if (p->ours) {\n\t\t\t\tp->ours = false;", "if (false) {\n\t\t\t\tp->ours = false;"),
    ("given back what this put", "if (!p->ours) {\n\t\t\t\tp->had = v;\n\t\t\t}", "p->had = B2L_PATH_USB;"),
    ("a PC that sleeps is no PC", "p->heard = volts && (p->heard || pc);", "p->heard = volts && pc;"),
    ("no end to the tries", "p->tries >= B2L_PATH_TRIES || now < p->next_ms", "now < p->next_ms"),
    ("a wall charger too", "if ((seen[0] & 0x83) == 0x83) {", "if (false) {"),
    ("no end byte", "&& p->write(p->ctx, end, 2);", "&& end[1] == 0;"),
    ("another's answer taken", "&& answer[0] == number)", ")"),
    ("old events kept", "if (!p->read(p->ctx, 0x02, &v, 1) || !p->read", "if (!p->read"),
    ("looks and writes", "if (p->only_look) {", "if (false) {"),
    ("open after the detection", "p->settled = true;\n", "p->settled = true; b2l_path_rest(p, now); return 0;\n"),
    ("the byte of the detection lost", "(uint8_t)(v | 3), B2L_PATH_DETECT)", "3, B2L_PATH_DETECT)"),
    ("never reset", "(void)p->write(p->ctx, reset, 2);", "(void)reset;"),
    ("tries kept for the next cable", "p->tries = 0;\n\t\tp->cable_ms = 0;", "p->cable_ms = 0;"),
]
def run(header, tmp):
    (tmp / "b2l_socket_path.h").write_text(header, encoding="utf-8")
    (tmp / "t.c").write_text(SRC, encoding="utf-8")
    subprocess.run(["cc", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable", "-Wno-unused-but-set-variable",
                    "-I", str(tmp), str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
    return subprocess.run([str(tmp / "t")], capture_output=True, text=True)
header = (HERE / "b2l_socket_path.h").read_text(encoding="utf-8")
with tempfile.TemporaryDirectory() as d:
    good = run(header, Path(d))
    assert good.returncode == 0, good.stdout + good.stderr
    print(good.stdout.strip())
    for name, was, now in BROKEN:
        assert header.count(was) == 1, name
        r = run(header.replace(was, now), Path(d))
        assert r.returncode != 0, name + ": not noticed"
print("test_socket_path:", len(BROKEN), "broken ones noticed")

# what the test cannot run: one step a turn of the battery's timer, on its work loop, and the USB's word for a PC
driver = (HERE / "B2LBattery.cpp").read_text(encoding="utf-8")
poll = driver[driver.index("B2LBattery::poll(OSObject"):]
poll = poll[:poll.index("\n}\n")]
assert poll.index("if (s->halting)") < poll.index("b2l_path_step(&s->path") < poll.index("sender->setTimeoutMS(next)")
assert 'PE_parse_boot_argn("b2l_usb_path"' in driver and driver.index("path.read = ") < driver.index("timer->setTimeoutMS(1)")
gadget = (ROOT / "xnu-overlay/bsd/dev/b2l_usb_gadget.c").read_text(encoding="utf-8")
assert "\nb2l_usb_has_pc(void)\n" in gadget
print("test_socket_path: sources ok")
