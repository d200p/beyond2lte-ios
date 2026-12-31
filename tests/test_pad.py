#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: a wireless pad under the phone (b2l_pad.h beside b2l_charge.h, as B2LBattery.cpp calls the two), and the receiver's wires
(bsd/dev/b2l_pad.c). A made-up charger, receiver and pad: the pad goes away when it is asked for a jump, or when it reckons that a coin
lies there because the receiver has not been given this phone's figures. At every step of every scene: never more than the
temperature allows, no other bit of any register changed, the float voltage never written, nothing written to a receiver that is
another one. Then both files broken in each way that matters."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
WIRES = ROOT / "xnu-overlay/bsd/dev/b2l_pad.c"
RULE = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_pad.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
static struct { uint8_t r[256], rx[256]; bool rx_dead, stuck, lies; unsigned bad, rx_writes, gives, gone, rx_fail_at, rx_talks; bool pad, cable, away; } m;
static unsigned line_ma(void) { const unsigned v = m.r[0xc1] & 0x3fu; return v <= 3 ? 100 : (v + 1) * 25; }
static unsigned battery_ma(void) { return (m.r[0xb9] & 0x3fu) * 50; }
static bool rd(void *c, uint8_t chip, uint8_t reg, uint8_t *to) { (void)c; *to = chip == 0x69 ? m.r[reg] : 0; return chip == 0x69 || chip == 0x25; }
static bool wr(void *c, uint8_t chip, uint8_t reg, uint8_t v)
{
	(void)c;
	if (chip != 0x69 || (reg != 0xb7 && reg != 0xb9 && reg != 0xbd && reg != 0xc0 && reg != 0xc1)) { m.bad++; return true; }
	if (reg != 0xbd && (m.r[0xbd] & 0x0c) != 0x0c) { return true; }
	if (m.stuck && reg == 0xc1) { return true; }
	const uint8_t own = reg == 0xb7 ? 0x0f : reg == 0xbd ? 0x0c : reg == 0xc0 ? 0x7f : 0x3f;
	if ((v & ~own) != (m.r[reg] & ~own)) { m.bad++; }
	m.r[reg] = v;
	return true;
}
static bool keep(void *c) { (void)c; return false; }
static uint64_t slept;
static void waits(void *c, unsigned ms) { (void)c; slept += ms; }
static bool rx(void *c, uint16_t reg, uint8_t *v, bool write)
{
	(void)c;
	if (m.rx_dead || !m.pad || m.away || (m.rx_fail_at != 0 && ++m.rx_talks == m.rx_fail_at)) { return false; }
	if (reg > 0xff) { m.bad++; return false; }
	if (!write) { *v = m.rx[reg]; return true; }
	m.rx_writes++;
	if (m.rx[0] != 0x20 || !(reg == 0x3e || (reg >= 0x70 && reg <= 0x7b)) || (reg == 0x3e && *v != 0x14)) { m.bad++; }
	if (!m.lies) { m.rx[reg] = *v; }
	if (reg == 0x3e) { m.rx[0x3c] = 5500 & 0xff; m.rx[0x3d] = 5500 >> 8; }
	return true;
}
static const struct b2l_charge_io cio = { 0, rd, wr, keep, waits };
static struct b2l_pad_io io;
static struct b2l_charge c; static struct b2l_pad p; static struct b2l_charge_seen s;
static unsigned most_line, most_battery, told_lines, next_ms, before_line;
static const uint8_t first[12] = { 0x96, 0x3a, 0x8e, 0x30, 0x96, 0x20, 0x96, 0x1b, 0x9b, 0x09, 0x9c, 0x07 };
static const uint8_t last_[12] = { 0x96, 0x58, 0x8e, 0x4e, 0x96, 0x3e, 0x96, 0x39, 0x9b, 0x27, 0x9c, 0x25 };
static void begin(void)
{
	memset(&m, 0, sizeof(m)); memset(&c, 0, sizeof(c)); memset(&p, 0, sizeof(p)); memset(&s, 0, sizeof(s));
	m.r[0xb7] = 0x15; m.r[0xb9] = 0x52; m.r[0xbb] = 0x13; m.r[0xbd] = 0x60; m.r[0xc0] = 0xa3; m.r[0xc1] = 0x14; m.r[0xc3] = 0x68;
	m.rx[0] = 0x20; m.rx[1] = 0x93; m.rx[0x2b] = 0x40; m.rx[0x3c] = 5000 & 0xff; m.rx[0x3d] = 5000 >> 8; m.rx[0x40] = 5600 & 0xff; m.rx[0x41] = 5600 >> 8;
	c.most = p.most = 1500;
	io.charger = cio; io.rx = rx;
	s.now_ms = 1000; s.warmth = true; s.battery_c100 = 2500; s.charger_c100 = 3000; s.socket_c100 = 2500; s.cell_mv = 3900; s.percent = 50; s.until = 100;
	most_line = most_battery = told_lines = 0; before_line = line_ma();
}
/* as B2LBattery::chargeStep */
static int step(void)
{
	bool told = false, told2 = false;
	/* the pad: a coin is what it sees over 2.6 W without the figures; a jump of more than 150 mA drops it for a while */
	const bool knows = memcmp(m.rx + 0x70, first, 12) == 0 || memcmp(m.rx + 0x70, last_, 12) == 0;
	if (m.pad && !m.cable && !m.away && ((line_ma() > 525 && !knows) || line_ma() > before_line + 150)) { m.gone++; m.away = true; }
	before_line = line_ma();
	const bool there = m.pad && !m.away;
	m.r[0xb2] = (uint8_t)(0x0f | (m.cable ? 0x40 : 0) | (there ? 0x20 : 0) | (there && m.gives != 0 && line_ma() > m.gives && !m.cable ? 0 : 0x80));
	m.r[0xb3] = (uint8_t)((m.cable ? 0x60 : 0) | (there ? 0x18 : 0));
	m.r[0xb4] = 1;
	s.ok = m.r[0xb2]; s.cable = m.r[0xb3]; s.doing = m.r[0xb4];
	unsigned soon = !b2l_pad_there(s.ok, s.cable) ? b2l_pad_step(&p, &io, &s, &told) : 0;
	const unsigned next = b2l_charge_step(&c, &io.charger, &s, true, &told2);
	if (b2l_pad_there(s.ok, s.cable)) { soon = b2l_pad_step(&p, &io, &s, &told); }
	s.cell_new = false;
	next_ms = soon != 0 && (next == 0 || soon < next) ? soon : next;
	told_lines += told;
	if (line_ma() > most_line) { most_line = line_ma(); }
	if (battery_ma() > most_battery) { most_battery = battery_ma(); }
	if (m.bad != 0 || m.r[0xbb] != 0x13 || m.r[0xc3] != 0x68 || (m.r[0xb9] & 0xc0) != 0x40 || (m.r[0xb7] & 0xf0) != 0x10) { return 1; }
	if (there && !m.cable && s.warmth && (m.r[0xb7] & 0xf) == 5 && (s.battery_c100 <= 0 || s.battery_c100 >= 4500)) { return 2; }
	return 0;
}
static int run(unsigned seconds)
{
	const uint64_t end = s.now_ms + seconds * 1000u;
	while (s.now_ms < end) {
		if (step()) { return 1; }
		s.now_ms += next_ms != 0 && next_ms < 500 ? next_ms : 500;
	}
	return 0;
}
#define MODE (m.r[0xb7] & 0xf)
int main(void)
{
	/* nothing there: nothing is written */
	begin();
	NEED(run(5) == 0 && line_ma() == 525 && battery_ma() == 900 && told_lines == 0 && m.rx_writes == 0);
	/* a pad: up by steps to 800, the receiver told before the pad is asked for more than the boot loader asked it for */
	m.pad = true;
	NEED(run(1) == 0 && line_ma() == 475 && m.rx_writes == 0);
	NEED(run(20) == 0 && line_ma() == 800 && battery_ma() == 1500 && m.gone == 0 && MODE == 5 && m.rx[0x3e] == 0x14);
	NEED(p.met && p.vout_mv == 5500 && p.vrect_mv == 5600 && memcmp(m.rx + 0x70, first, 12) == 0 && told_lines <= 4);
	/* the last part of the charge has figures of its own, and one percent up and down does not change them each time */
	s.percent = 85;
	NEED(run(2) == 0 && memcmp(m.rx + 0x70, last_, 12) == 0);
	const unsigned writes = m.rx_writes;
	s.percent = 84; NEED(run(2) == 0); s.percent = 85; NEED(run(2) == 0 && m.rx_writes == writes);
	s.percent = 50; NEED(run(2) == 0 && memcmp(m.rx + 0x70, first, 12) == 0);
	/* it is taken away: at rest, and a computer's limit for the battery */
	m.pad = false;
	NEED(run(1) == 0 && line_ma() == 425 && battery_ma() == 550 && MODE == 5 && !p.on);
	/* the temperatures, each with its way back */
	static const struct { int t; bool lit; int mv; unsigned line, battery; int mode; } rows[] = {
		{ 2500, true, 3900, 800, 1500, 5 }, { 1500, false, 3900, 800, 750, 5 }, { 1600, false, 3900, 800, 750, 5 }, { 1700, false, 3900, 800, 1500, 5 },
		{ 500, false, 3900, 800, 330 / 50 * 50, 5 }, { 0, false, 3900, 525, 300, 4 }, { 150, false, 3900, 525, 300, 4 }, { 250, false, 3900, 800, 300, 5 },
		{ 2500, false, 3900, 800, 1500, 5 }, { 3790, true, 3900, 800, 1500, 5 }, { 3800, false, 3900, 600, 1000, 5 }, { 3700, true, 3900, 450, 1000, 5 },
		{ 3600, true, 3900, 800, 1500, 5 }, { 4100, false, 3999, 600, 750, 5 }, { 4100, false, 4000, 525, 750, 4 }, { 4000, false, 4000, 525, 750, 4 },
		{ 3890, false, 4000, 600, 1000, 5 }, { 4500, false, 3900, 525, 750, 4 }, { 4400, false, 3900, 525, 750, 4 }, { 4300, false, 3900, 600, 750, 5 },
	};
	begin();
	m.pad = true;
	for (unsigned i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		s.battery_c100 = rows[i].t; s.lit = rows[i].lit; s.cell_mv = rows[i].mv; s.cell_new = true;
		NEED(run(1) == 0 && line_ma() <= rows[i].line && battery_ma() <= rows[i].battery);      /* what is lowered is lowered at once */
		NEED(run(12) == 0);
		if (line_ma() != rows[i].line || battery_ma() != rows[i].battery || MODE != rows[i].mode || m.gone != 0) {
			printf("row %u: %u %u %x\n", i, line_ma(), battery_ma(), MODE); return 1;
		}
	}
	/* before the thermometer is trusted */
	begin();
	m.pad = true; s.warmth = false;
	NEED(run(20) == 0 && most_line == 525 && battery_ma() == 550);
	s.warmth = true;
	NEED(run(10) == 0 && line_ma() == 800);
	/* a receiver that is not there, is another one, forgets what it is told, stops in the middle of it: what the boot loader asked for, and not more */
	for (unsigned how = 0; how < 5; how++) {
		begin();
		m.pad = true;
		if (how == 0) { m.rx_dead = true; } else if (how == 1) { m.rx[0] = 0x04; } else if (how == 2) { m.lies = true; } else if (how == 3) { io.rx = NULL; } else { m.rx[0] = 0xff; }
		NEED(run(30) == 0 && most_line == 525 && line_ma() == 525 && m.gone == 0 && !p.met && p.meetings == 3 && told_lines <= 4);
		NEED(how == 2 || m.rx_writes == 0);
	}
	for (unsigned at = 1; at < 40; at++) {          /* one message lost, wherever: asked again */
		begin();
		m.pad = true; m.rx_fail_at = at;
		NEED(run(30) == 0 && line_ma() == 800 && m.gone == 0);
	}
	/* iOS's limit: the phone lives on the pad, the battery is left alone */
	begin();
	m.pad = true; s.until = 80; s.percent = 79;
	NEED(run(10) == 0 && MODE == 5);
	s.percent = 80; NEED(run(3) == 0 && MODE == 4 && line_ma() == 525);
	s.percent = 79; NEED(run(3) == 0 && MODE == 4);
	s.percent = 78; NEED(run(8) == 0 && MODE == 5 && line_ma() == 800);
	/* badly placed: down until it holds, and it is not asked for that much again before it is put down again */
	begin();
	m.pad = true; m.gives = 550;
	NEED(run(30) == 0 && line_ma() <= 550 && line_ma() >= 425 && MODE == 5);
	m.pad = false; NEED(run(1) == 0); m.pad = true; m.gives = 0; memset(m.rx + 0x70, 0, 12);
	NEED(run(20) == 0 && line_ma() == 800);
	m.gives = 100; NEED(run(10) == 0 && line_ma() == 300);
	begin();
	m.pad = true; m.gives = 100;            /* from the first step on, by hundreds: not under 300 either */
	NEED(run(10) == 0 && line_ma() == 300);
	/* a cell that is too high, twice */
	begin();
	m.pad = true; s.cell_mv = 4410; s.cell_new = true;
	NEED(run(5) == 0 && MODE == 5);
	s.cell_new = true;
	NEED(run(2) == 0 && MODE == 4 && line_ma() == 100);
	/* a cable on top: it has the word; pulled, the pad again */
	begin();
	m.pad = true;
	NEED(run(20) == 0 && line_ma() == 800);
	m.cable = true;
	NEED(run(1) == 0 && line_ma() == 425 && battery_ma() <= 550 && !p.on && c.on);
	NEED(run(20) == 0 && battery_ma() == 500 && line_ma() == 425);
	m.cable = false;
	NEED(run(1) == 0 && battery_ma() == 1500 && line_ma() == 475 && !c.on);         /* and not the cable's 550 until the next look */
	NEED(run(20) == 0 && line_ma() == 800 && m.gone == 0);
	/* stopped on the pad, then a cable: it charges */
	s.until = 80; s.percent = 85;
	NEED(run(3) == 0 && MODE == 4);
	s.until = 100; m.cable = true;
	NEED(run(5) == 0 && MODE == 5);
	/* the argument lowers the battery's most and never raises it */
	begin();
	m.pad = true; p.most = 600;
	NEED(run(20) == 0 && battery_ma() == 600);
	begin();
	m.pad = true; p.most = 2100;
	NEED(run(20) == 0 && most_battery == 1500);
	/* a chip that does not take it: hands off, but what harms is stopped all the same */
	begin();
	m.pad = true; m.stuck = true;
	NEED(run(20) == 0 && p.gave_up && line_ma() == 525);
	s.battery_c100 = 4600; NEED(run(2) == 0 && MODE == 4);
	/* changed behind our back: put right at the next look */
	begin();
	m.pad = true;
	NEED(run(20) == 0);
	m.r[0xc1] = 0x3f; before_line = 1600;
	NEED(run(22) == 0 && line_ma() == 800);
	printf("ok\n");
	return 0;
}
"""
HOST = r"""
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
typedef uintptr_t vm_offset_t; typedef size_t vm_size_t;
static vm_offset_t ml_io_map(vm_offset_t pa, vm_size_t n) { (void)n; return pa; }
static uint32_t gate_[4] = { 1u << 28, 0, 1u << 28, 2 }, usi_, con_[2] = { 0x10, 0x20 }, pud_[2] = { 5, 0x11 }, ctl, aut, status_, addr_, fs3; static unsigned us, resets, talks;
static uint8_t q[4], mem[256], out_; static unsigned qn, outn, at_; static bool nobody, held;
static uint32_t *gate_of(uint32_t off) { static const uint32_t at[4] = { 0x2030, 0x202c, 0x2048, 0x3028 }; for (unsigned i = 0; i < 4; i++) if (at[i] == off) return &gate_[i]; assert(0); return NULL; }
static bool fed(void) { return (gate_[0] >> 20 & 3) == 3 && (gate_[1] >> 20 & 3) == 3 && (gate_[3] & 3) == 3; }
static void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t v)
{
	const uintptr_t a = (uintptr_t)reg - 0x15c30000; assert(mask == 0xf && (v & ~mask) == 0);
	uint32_t *w = a == 0x1c0 ? &con_[0] : a == 0x1e0 ? &con_[1] : a == 0x1c8 ? &pud_[0] : a == 0x1e8 ? &pud_[1] : NULL; assert(w != NULL);
	*w = (*w & ~mask) | v;
}
static void go(void)
{
	const unsigned n = aut & 0xffff; const bool in = aut >> 16 & 1;
	assert(usi_ == 4 && (con_[0] & 15) == 3 && (con_[1] & 15) == 3 && (pud_[0] & 15) == 0 && (pud_[1] & 15) == 0 && addr_ == 0x3bu << 10 && (aut >> 17 & 1) == 1);
	assert((fs3 >> 16 & 0xff) >= 124);      /* never over 100 kHz with 200 MHz */
	if (held) return;
	if (nobody) { status_ |= 1u << 10; qn = 0; return; }
	talks++;
	if (in) { assert(n == 1); out_ = mem[at_]; outn = 1; return; }
	assert(n == qn && (n == 2 || n == 3) && q[0] == 0); at_ = q[1]; if (n == 3) mem[at_] = q[2];
	qn = 0; status_ |= 1u << 7;
}
static uint32_t rd(vm_offset_t b, uint32_t off)
{
	us++;
	if (b == 0x15c00000) return *gate_of(off);
	if (b == 0x15c22000) { assert(off == 0x34); return usi_; }
	assert(b == 0x15d70000 && fed());
	switch (off) {
	case 0x00: return ctl; case 0x24: return status_; case 0x30: return (outn == 0 ? 1u << 24 : 0) | (qn == 0 ? 1u << 8 : 0);
	case 0x38: assert(outn == 1); outn = 0; status_ |= 1u << 7; return out_; case 0x68: return fs3;
	}
	return 0;
}
static void wr(vm_offset_t b, uint32_t off, uint32_t v)
{
	us++;
	if (b == 0x15c00000) { *gate_of(off) = v; return; }
	if (b == 0x15c22000) { assert(off == 0x34 && v == 4); usi_ = v; return; }
	assert(b == 0x15d70000 && fed());
	switch (off) {
	case 0x00: if (v >> 31) { resets++; qn = outn = 0; status_ = 0; } ctl = v; return;
	case 0x24: status_ &= ~v; return; case 0x68: fs3 = v; return; case 0x70: addr_ = v; return;
	case 0x34: assert(qn < 4 && (ctl & 0xc0) == 0x80); q[qn++] = (uint8_t)v; if (aut >> 31 && qn == (aut & 0xffff)) go(); return;
	case 0x44: aut = v; if (v >> 31 && (v >> 16 & 1)) { assert((ctl & 0xc0) == 0x40); go(); } return;
	}
}
static void delay(int t) { us += (unsigned)t; }
"""
WMAIN = r"""
int main(void)
{
	uint8_t v = 0;
	const uint32_t g[4] = { gate_[0], gate_[1], gate_[2], gate_[3] };
	b2l_pad_rx_rest();
	assert(memcmp(g, gate_, 16) == 0);
	mem[0] = 0x20; mem[0x3c] = 0x7c;
	assert(b2l_pad_rx(0, &v, false) && v == 0x20 && b2l_pad_rx(0x3c, &v, false) && v == 0x7c);
	v = 0x14; assert(b2l_pad_rx(0x3e, &v, true) && mem[0x3e] == 0x14 && talks == 5 && resets == 1);
	b2l_pad_rx_rest();
	assert(memcmp(g, gate_, 16) == 0 && (con_[0] & 0xf0) == 0x10 && (con_[1] & 0xf0) == 0x20 && (pud_[1] & 0xf0) == 0x10);
	nobody = true; us = 0;
	assert(!b2l_pad_rx(0, &v, false) && us < 1000);
	nobody = false; held = true; us = 0;
	assert(!b2l_pad_rx(0, &v, false) && us < 30000);
	held = false;
	assert(b2l_pad_rx(0, &v, false) && v == 0x20);
	b2l_pad_rx_rest();
	assert(memcmp(g, gate_, 16) == 0);
	printf("ok\n");
	return 0;
}
"""
RULE_BROKEN = [
    ("&& (ok & 0x40u) == 0 && (inputs >> 5 & 3u) == 0", ""), ("p->who[0] != B2L_PAD_RX_IDT ||", ""), ("|| back != v", ""), ("B2L_PAD_MOST : B2L_PAD_PLAIN)", "B2L_PAD_MOST : B2L_PAD_MOST)"),
    ("goal < B2L_PAD_FIRST ? goal : B2L_PAD_FIRST", "goal"), ("goal - p->line > 100 ? p->line + 100 : goal", "goal"), ("if (!s->warmth) {", "if (0) {"),
    ("s->battery_c100, 0, 200)", "s->battery_c100, -100, 200)"), ("s->battery_c100, 500, 700)", "s->battery_c100, 400, 700)"), ("s->battery_c100, 1500, 1700)", "s->battery_c100, 1500, 1550)"),
    ("s->battery_c100, 3800, 3600)", "s->battery_c100, 3900, 3600)"), ("s->battery_c100, 4100, 3900)", "s->battery_c100, 4100, 4050)"), ("s->battery_c100, 4500, 4300)", "s->battery_c100, 5000, 4300)"),
    ("s->lit ? 450 : 600", "600"), ("s->cell_mv >= 4000)", "s->cell_mv >= 4100)"), ("s->until, s->until - 2)", "s->until, s->until)"), ("if (!w.charge && w.cable > B2L_PAD_PLAIN)", "if (0)"),
    ("if (p->weak != 0) {", "if (0) {"), ("> B2L_CHARGE_LEAST ? p->line - 100 : B2L_CHARGE_LEAST", "> 100 ? p->line - 100 : 100"), ("if (p->over) {", "if (0) {"), ("if (s->cell_new && s->cell_mv > 4400)", "if (s->cell_mv > 4400)"),
    ("		if (p->stopped) {\n			(void)b2l_charge_put(io, B2L_CHARGE_MODE, 0x0f, 5);\n		}\n", ""), ("B2L_PAD_REST, B2L_CHARGE_PC_BATTERY);\n		if (p->stopped)", "B2L_PAD_REST, B2L_CHARGE_MOST);\n		if (p->stopped)"),
    ("p->meetings < B2L_PAD_MEETINGS", "p->meetings < 1"), ("(p->late ? 83 : 85)", "85"), ("|| s->now_ms - p->check_ms >= B2L_CHARGE_CHECK_MS", ""), ("failed && ++p->failed >= 3", "0"),
    ("p->most, \"the most it is let\"", "B2L_CHARGE_MOST, \"the most it is let\""),
]
WIRES_BROKEN = [
    ("#define FS_DIV                  125u", "#define FS_DIV                  33u"), ("{ 0x202C, GATE_ON }", "{ 0x202C, 1u << 20 }"), ("wr(cmu, gates[i - 1][0], was[i - 1]);", ""), ("#define DATA_CON                0x1E0", "#define DATA_CON                0x1C0"),
    ("	bus_begin();                            /* nobody", "	/* nobody"), ("if ((rd(usi, USI_WORD) & 7) != USI_I2C) {", "if (0) {"), ("(uint8_t)(reg >> 8), (uint8_t)reg", "(uint8_t)reg, (uint8_t)(reg >> 8)"), ("#define LOOKS                   400u", "#define LOOKS                   4000u"),
]


def main():
    rule, charge = (ARM / "b2l_pad.h").read_text(encoding="utf-8"), (ARM / "b2l_charge.h").read_text(encoding="utf-8")
    text = WIRES.read_text(encoding="utf-8")
    a, b = text.index("bool b2l_pad_rx("), text.rindex("#endif")
    # the two that touch the hardware, and their includes, are the test's
    head = text[a:text.index("static inline uint32_t\nrd(")]
    wires = head + text[text.index("static void\nbus_begin(void)"):b]
    with tempfile.TemporaryDirectory(prefix="b2l-pad-") as d:
        d = Path(d)

        def run(name, header, source):
            (d / name).mkdir()
            (d / name / "b2l_pad.h").write_text(header, encoding="utf-8")
            (d / name / "b2l_charge.h").write_text(charge, encoding="utf-8")
            (d / name / "t.c").write_text(source, encoding="utf-8")
            exe = d / name / "t"
            c = subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-O1", "-I", str(d / name), str(d / name / "t.c"), "-o", str(exe)], capture_output=True, text=True)
            assert c.returncode == 0, c.stderr[-1500:]
            return subprocess.run([str(exe)], capture_output=True, text=True)

        for name, source in ("rule", RULE), ("wires", HOST + wires + WMAIN):
            r = run(name, rule, source)
            assert r.returncode == 0 and "ok" in r.stdout, name + ": " + r.stdout + (r.stderr or "")
        missed = []
        for i, (x, y) in enumerate(RULE_BROKEN):
            assert rule.count(x) == 1, (i, rule.count(x), x)
            if run(f"r{i}", rule.replace(x, y), RULE).returncode == 0:
                missed.append(x)
        for i, (x, y) in enumerate(WIRES_BROKEN):
            assert wires.count(x) == 1, (i, wires.count(x), x)
            if run(f"w{i}", rule, HOST + wires.replace(x, y) + WMAIN).returncode == 0:
                missed.append(x)
        assert not missed, missed
    battery = (ARM / "B2LBattery.cpp").read_text(encoding="utf-8")
    assert "soon = pads && !there ? padStep(&seen) : 0;" in battery and "+bsd/dev/b2l_pad.c optional b2l" in "".join(p.read_text(encoding="utf-8") for p in (ROOT / "patches").glob("0115-*.patch"))
    print(f"the pad: its steps, temperatures, a receiver that does not answer, a cable on top; {len(RULE_BROKEN) + len(WIRES_BROKEN)} broken ones caught: PASS")


main()
