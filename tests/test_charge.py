#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: what the charger may ask of the cable and give the battery (b2l_charge.h), against a MAX77705 of the test's own making:
its write lock, its limits, the program of its USB block that sets the cable's limit by itself until it is told not to, a charger
that gives way over what it has, transfers that fail, a cable pulled at every moment. At every step of every scene: never more than
the port, the temperature and the argument allow, never a charge in the frost, in the heat or of a cell that is too high, no other
bit of any register changed, and the float voltage never written. Then the logic broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_charge.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
static struct {
	uint8_t r[256], usb[256];
	bool locks, meddles, dead, stuck, no_keep;
	unsigned gives;                 /* mA, 0: enough */
	unsigned writes, bad, keeps, fail_at, transfers;
} m;
static unsigned cable_ma(void) { return (m.r[0xc0] & 0x7fu) < 3 ? 100 : ((m.r[0xc0] & 0x7fu) + 1) * 25; }
static unsigned battery_ma(void) { return (m.r[0xb9] & 0x3fu) * 50; }
static bool rd(void *c, uint8_t chip, uint8_t reg, uint8_t *to)
{
	(void)c;
	if (m.dead || (m.fail_at != 0 && ++m.transfers == m.fail_at)) { return false; }
	*to = chip == 0x69 ? m.r[reg] : chip == 0x25 ? m.usb[reg] : 0;
	return true;
}
static bool wr(void *c, uint8_t chip, uint8_t reg, uint8_t v)
{
	(void)c;
	if (m.dead || (m.fail_at != 0 && ++m.transfers == m.fail_at)) { return false; }
	m.writes++;
	if (chip != 0x69 || (reg != 0xb7 && reg != 0xb9 && reg != 0xbd && reg != 0xc0)) { m.bad++; return true; }
	if (reg != 0xbd && (m.r[0xbd] & 0x0c) != 0x0c) { return true; }         /* locked: it says yes and does nothing */
	if (m.stuck && reg == 0xc0) { return true; }
	const uint8_t own = reg == 0xb7 ? 0x0f : reg == 0xb9 ? 0x3f : reg == 0xbd ? 0x0c : 0x7f;
	if ((v & ~own) != (m.r[reg] & ~own)) { m.bad++; }
	m.r[reg] = v;
	return true;
}
static bool keep(void *c) { (void)c; if (m.no_keep) { return false; } m.keeps++; m.meddles = false; m.r[0xb3] |= 0x80; return true; }
static void waits(void *c, unsigned ms) { (void)c; (void)ms; }
static const struct b2l_charge_io io = { 0, rd, wr, keep, waits };
static struct b2l_charge c;
static struct b2l_charge_seen s;
static unsigned told_lines, most_cable, most_battery;

static void chip(uint8_t v, uint8_t wires, uint8_t offers, uint8_t pins)
{
	memset(&m, 0, sizeof(m));
	m.r[0xb7] = 0x15; m.r[0xb9] = 0x40 | 0x0b; m.r[0xbd] = 0x60; m.r[0xc0] = 0x80 | 0x13; m.r[0xbb] = 0x13;
	m.r[0xb2] = 0xe5; m.r[0xb3] = 0x60; m.r[0xb4] = 0x01;
	m.usb[0x06] = v; m.usb[0x08] = wires; m.usb[0x0a] = offers; m.usb[0x0b] = pins;
	m.meddles = true;
	memset(&c, 0, sizeof(c));
	c.most = 2100;
	memset(&s, 0, sizeof(s));
	s.now_ms = 1000; s.warmth = true; s.battery_c100 = 2500; s.charger_c100 = 3000; s.socket_c100 = 2800; s.cell_mv = 3900; s.percent = 50; s.until = 100;
	told_lines = most_cable = most_battery = 0;
}
/* one step, and what must hold whatever happens; 0: it does */
static unsigned next_ms;
static int step(bool act)
{
	bool told = false;
	if (m.meddles && s.now_ms / 1000 % 5 == 4) { m.r[0xc0] = (uint8_t)((m.r[0xc0] & 0x80) | 0x3f); } /* its own idea: 1600 */
	m.r[0xb2] = (uint8_t)((m.r[0xb2] & 0x7f) | (m.gives == 0 || cable_ma() <= m.gives ? 0x80 : 0));
	s.ok = m.r[0xb2]; s.cable = m.r[0xb3]; s.doing = m.r[0xb4];
	next_ms = b2l_charge_step(&c, &io, &s, act, &told);
	s.cell_new = false;
	told_lines += told;
	if (cable_ma() > most_cable) { most_cable = cable_ma(); }
	if (battery_ma() > most_battery) { most_battery = battery_ma(); }
	if (m.bad != 0 || m.r[0xbb] != 0x13) { return 1; }
	return 0;
}
static int run(unsigned seconds, bool act)
{
	const uint64_t end = s.now_ms + seconds * 1000u;
	while (s.now_ms < end) {
		if (step(act)) { return 1; }
		s.now_ms += next_ms != 0 && next_ms < 500 ? next_ms : 500;
	}
	return 0;
}
#define LIMITS(a, b) NEED(cable_ma() == (a) && battery_ma() == (b))
int main(void)
{
	/* the ports, each to its row; for the first two seconds never more than 500 */
	static const struct { uint8_t v, w, o, p; bool pc; unsigned cable, battery; } rows[] = {
		{ 0x20, 0x81, 0x51, 0, false, 475, 550 },       /* a computer */
		{ 0x20, 0x81, 0x51, 0, true, 475, 550 },
		{ 0x20, 0x82, 0x51, 0, true, 1500, 1500 },      /* its charging port */
		{ 0x20, 0x83, 0x51, 0, false, 1800, 2100 },     /* a wall charger */
		{ 0x20, 0x83, 0x51, 0, true, 475, 550 },        /* one that speaks is none */
		{ 0x20, 0x81, 0x61, 0, true, 1500, 1500 },      /* USB-C, 1.5 A */
		{ 0x20, 0x83, 0x61, 0, false, 1500, 1500 },
		{ 0x20, 0x81, 0x71, 0, true, 1800, 2100 },      /* 3 A */
		{ 0x20, 0x81, 0x72, 0, true, 475, 550 },        /* not we who are fed */
		{ 0x20, 0x91, 0x51, 0, false, 1800, 2100 },     /* an old Apple one */
		{ 0x20, 0x80, 0x51, 0, false, 500, 500 },       /* nothing it says */
		{ 0x60, 0x83, 0x71, 0, false, 500, 500 },       /* nine volts: nobody asked for them */
		{ 0x20, 0x83, 0x51, 2, false, 475, 550 },       /* water */
		{ 0x20, 0x83, 0x71, 0x40, false, 475, 550 },    /* a short */
	};
	for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		chip(rows[i].v, rows[i].w, rows[i].o, rows[i].p);
		m.meddles = false;
		s.pc = rows[i].pc;
		NEED(run(2, true) == 0 && most_cable <= 500 && most_battery <= 550);
		NEED(run(20, true) == 0);
		if (cable_ma() != rows[i].cable || battery_ma() != rows[i].battery) { printf("row %u: %u %u\n", i, cable_ma(), battery_ma()); return 1; }
		NEED(m.keeps == 1 && told_lines >= 1 && told_lines < 8 && (m.r[0xb7] & 0xf) == 5);
		/* what the argument lets */
		c.most = 1500;
		NEED(run(2, true) == 0);
		LIMITS(rows[i].cable < 1500 ? rows[i].cable : 1500, rows[i].battery < 1500 ? rows[i].battery : 1500);
		/* the cable goes, and another comes: the computer's until it is asked again */
		m.r[0xb2] &= ~0x40;
		NEED(step(true) == 0);
		LIMITS(475, 550);
		NEED(!c.on && c.most == 1500);
	}
	/* one that speaks late */
	chip(0x20, 0x80, 0x51, 0);
	NEED(run(12, true) == 0);
	LIMITS(500, 500);
	s.pc = true;
	NEED(run(1, true) == 0);
	LIMITS(475, 550);
	/* one whose detection ends late */
	chip(0x20, 0x80, 0x51, 0);
	NEED(run(4, true) == 0);
	m.usb[0x08] = 0x83;
	NEED(run(3, true) == 0);
	LIMITS(1800, 2100);
	/* the USB block's own idea of the limit: put right, and it is told once it can be */
	chip(0x20, 0x81, 0x51, 0);
	m.no_keep = true;
	NEED(run(70, true) == 0 && m.meddles);
	m.no_keep = false;
	NEED(run(6, true) == 0 && !m.meddles);
	LIMITS(475, 550);

	/* the temperature: up and down in quarter degrees, against the table written out once more here */
	chip(0x20, 0x83, 0x51, 0);
	NEED(run(5, true) == 0);
	bool off = false;
	unsigned cell = 0;
	for (int leg = 0; leg < 4; leg++) {
		for (int t = leg % 2 ? 5600 : -600; leg % 2 ? t >= -600 : t <= 5600; t += leg % 2 ? -25 : 25) {
			s.battery_c100 = t;
			s.lit = leg >= 2;
			s.cell_mv = leg >= 2 ? 3700 : 4100;
			NEED(run(1, true) == 0);
			off = (m.r[0xb7] & 0xf) == 4;
			cell = battery_ma();
			NEED(off || (m.r[0xb7] & 0xf) == 5);
			if (t <= 0 || t >= 5000) { NEED(off); }
			if (t >= 200 && t < 3900) { NEED(!off); }
			if (t >= 4100 && s.cell_mv >= 4000) { NEED(off); }
			if (t >= 4100 && t < 4800 && s.cell_mv < 4000) { NEED(!off); }
			if (t <= 500) { NEED(cell <= 330 && cell >= 300); }
			if (t <= 1500) { NEED(cell <= 750); }
			if (t > 700 && t <= 1500) { NEED(cell == 750); }
			if (t > 1700 && t <= 3750) { NEED(cell == 2100 && cable_ma() == 1800); }
			if (t >= 3900 && s.lit) { NEED(cable_ma() <= 1200 && cell <= 1000); }
			if (t >= 4100) { NEED(cell <= 1150); }
			if (leg == 1 && t > 3900 && t < 4100) { NEED(off); }   /* not on again before 39 */
			if (leg == 1 && t == 3875) { NEED(!off); }
		}
	}
	/* no temperature known, and one that is known again */
	chip(0x20, 0x83, 0x51, 0);
	s.warmth = false;
	NEED(run(90, true) == 0);
	LIMITS(475, 550);
	NEED(most_cable <= 500);
	s.warmth = true;
	NEED(run(1, true) == 0);
	LIMITS(1800, 2100);
	/* the socket: hot by itself, or beside a cool battery; off until the cable is pulled */
	for (int k = 0; k < 3; k++) {
		chip(0x20, 0x83, 0x51, 0);
		NEED(run(5, true) == 0);
		s.socket_c100 = k == 0 ? 7000 : 6200;
		s.battery_c100 = k == 2 ? 4250 : 3000;
		s.cell_mv = 3700;
		NEED(run(1, true) == 0);
		NEED(((m.r[0xb7] & 0xf) == 4 && cable_ma() == 100) == (k != 2));
		s.socket_c100 = 3000;
		NEED(run(60, true) == 0 && ((m.r[0xb7] & 0xf) == 4) == (k != 2));
		m.r[0xb2] &= ~0x40;
		NEED(step(true) == 0 && (m.r[0xb7] & 0xf) == 5);
		LIMITS(475, 550);
	}
	/* the cell too high: two readings, not one read twice */
	chip(0x20, 0x81, 0x51, 0);
	NEED(run(5, true) == 0);
	s.cell_mv = 4410; s.cell_new = true;
	NEED(run(19, true) == 0 && (m.r[0xb7] & 0xf) == 5);
	s.cell_new = true;
	NEED(run(1, true) == 0 && (m.r[0xb7] & 0xf) == 4 && cable_ma() == 100);
	/* no further than it was asked to */
	chip(0x20, 0x83, 0x51, 0);
	s.until = 80;
	s.percent = 79;
	NEED(run(5, true) == 0 && (m.r[0xb7] & 0xf) == 5);
	s.percent = 80;
	NEED(run(1, true) == 0 && (m.r[0xb7] & 0xf) == 4 && cable_ma() == 1800);        /* the phone runs from the cable all the same */
	s.percent = 79;
	NEED(run(1, true) == 0 && (m.r[0xb7] & 0xf) == 4);
	s.percent = 78;
	NEED(run(1, true) == 0 && (m.r[0xb7] & 0xf) == 5);
	s.percent = 90; s.until = 100;
	NEED(run(1, true) == 0 && (m.r[0xb7] & 0xf) == 5);

	/* a weak charger: found within two seconds, kept, forgotten with the cable; never under 300 */
	chip(0x20, 0x83, 0x51, 0);
	m.gives = 900;
	NEED(run(6, true) == 0);
	LIMITS(900, 2100);
	NEED(run(100, true) == 0);
	LIMITS(900, 2100);
	m.gives = 120;
	NEED(run(5, true) == 0);
	LIMITS(300, 2100);
	m.r[0xb2] &= ~0x40;
	NEED(step(true) == 0);
	m.r[0xb2] |= 0x40;
	m.gives = 0;
	NEED(run(5, true) == 0);
	LIMITS(1800, 2100);

	chip(0x20, 0x81, 0x51, 0);
	NEED(run(5, true) == 0);
	m.gives = 120;
	NEED(run(8, true) == 0);
	LIMITS(300, 550);

	/* a chip that says yes and does nothing: three times, then the computer's and hands off; the frost still stops it */
	chip(0x20, 0x83, 0x51, 0);
	m.stuck = true;
	NEED(run(20, true) == 0 && c.gave_up && battery_ma() <= 550);
	const unsigned before = m.writes;
	NEED(run(100, true) == 0 && m.writes == before);
	s.battery_c100 = -100;
	NEED(run(2, true) == 0 && (m.r[0xb7] & 0xf) == 4);
	s.battery_c100 = 500;
	NEED(run(2, true) == 0 && (m.r[0xb7] & 0xf) == 5);
	/* one transfer that fails, whichever: it ends as if it had not */
	for (unsigned at = 1; at < 40; at++) {
		chip(0x20, 0x83, 0x51, 0);
		m.fail_at = at;
		NEED(run(8, true) == 0 && !c.gave_up);
		LIMITS(1800, 2100);
	}
	/* a cable pulled at every moment, and a bus that is dead for good */
	for (unsigned at = 0; at < 60; at++) {
		chip(0x20, 0x83, 0x51, 0);
		for (unsigned i = 0; i < at; i++) { NEED(step(true) == 0); s.now_ms += 100; }
		m.r[0xb2] &= ~0x40;
		NEED(step(true) == 0);
		NEED(cable_ma() <= 500 && battery_ma() <= 550 && !c.on);
	}
	chip(0x20, 0x83, 0x51, 0);
	m.dead = true;
	NEED(run(30, true) == 0 && c.gave_up);
	/* only saying it writes nothing */
	chip(0x20, 0x83, 0x51, 0);
	m.meddles = false;
	NEED(run(30, false) == 0 && m.writes == 0 && m.keeps == 0 && c.cable == 1800 && told_lines >= 1 && told_lines < 6);
	/* leaving: a computer's limits, and charging */
	chip(0x20, 0x83, 0x51, 0);
	s.until = 80; s.percent = 85;
	NEED(run(5, true) == 0 && (m.r[0xb7] & 0xf) == 4);
	b2l_charge_leave(&c, &io);
	LIMITS(475, 550);
	NEED((m.r[0xb7] & 0xf) == 5 && m.bad == 0);
	chip(0x20, 0x83, 0x51, 0);
	s.battery_c100 = 5200;
	NEED(run(5, true) == 0);
	b2l_charge_leave(&c, &io);
	NEED((m.r[0xb7] & 0xf) == 4);
	printf("ok\n");
	return 0;
}
"""
MUTANTS = [
    ("if (volts >> 4 != 2)", "if (0)"), ("if ((pins & 2u) || (pins & 0xc0u))", "if (pins & 2u)"), ("if (kind == 3 && !pc)", "if (kind == 3)"),
    ("(offers & 7u) == 1u", "(offers & 7u) != 0u"), ("w.cable = 1800;", "w.cable = 1700;"), ("on > off ? (was ? value > off", "on > off ? (was ? value > on"),
    ("s->battery_c100, 0, 200)", "s->battery_c100, -200, 200)"), ("s->battery_c100, 5000, 4800)", "s->battery_c100, 5100, 4800)"),
    ("s->battery_c100, 4100, 3900)", "s->battery_c100, 4100, 4000)"), ("s->socket_c100 - s->battery_c100 >= 2000", "s->socket_c100 - s->battery_c100 >= 1000"),
    ("if (c->mild && s->lit)", "if (0)"), ("s->cell_mv >= 4000)", "s->cell_mv >= 4200)"), ("if (!s->warmth) {", "if (0) {"),
    ("s->until, s->until - 2)", "s->until, s->until)"), ("v = (uint8_t)((v & ~mask) | value);", "v = value;"),
    ("b2l_charge_put(io, B2L_CHARGE_LOCK, 0x0c, 0x0c)", "true"), ("*c = (struct b2l_charge){ .most = most };", "c->on = false;"),
    ("if (waited < B2L_CHARGE_PORT_MS) {", "if (0) {"), ("if (!s->cell_new) {", "if (0) {"), ("c->weak != 0", "0"),
    ("> B2L_CHARGE_LEAST ? c->cable - 100 : B2L_CHARGE_LEAST", "> 100 ? c->cable - 100 : 100"),
    ("failed && ++c->failed >= 3", "0"), ("c->check_ms = s->now_ms - B2L_CHARGE_CHECK_MS;", ";"),
    ("const bool check = s->now_ms - c->check_ms >= B2L_CHARGE_CHECK_MS;", "const bool check = false;"),
    ("} else if (s->pc && c->port == B2L_PORT_SILENT) {", "} else if (0) {"), ("(p != B2L_PORT_SILENT || waited >= B2L_CHARGE_GIVE_UP_MS)", "true"),
    ("if (c->over || c->scorched) {", "if (c->over) {"), ("ma / 25 - 1)", "ma / 25)"), ("!c->hot && !c->frozen) {", "1) {"),
]


def main():
    text = (ARM / "b2l_charge.h").read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="b2l-charge-") as d:
        d = Path(d)
        (d / "t.c").write_text(SRC)

        def run(header, name):
            (d / name).mkdir()
            (d / name / "b2l_charge.h").write_text(header, encoding="utf-8")
            exe = d / name / "t"
            c = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-O1", "-I", str(d / name), str(d / "t.c"), "-o", str(exe)],
                               capture_output=True, text=True)
            assert c.returncode == 0, c.stderr[-1500:]
            return subprocess.run([str(exe)], capture_output=True, text=True)

        r = run(text, "real")
        assert r.returncode == 0 and "ok" in r.stdout, r.stdout + (r.stderr or "")
        missed = []
        for i, (a, b) in enumerate(MUTANTS):
            assert text.count(a) == 1, (i, text.count(a), a)
            if run(text.replace(a, b), f"m{i}").returncode == 0:
                missed.append((i, a))
        assert not missed, missed
    print(f"the charge: ports, temperatures, a weak charger, a chip that does not obey; {len(MUTANTS)} broken ones caught: PASS")


main()
