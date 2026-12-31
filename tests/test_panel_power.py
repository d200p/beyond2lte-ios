#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: the panel without power while the display is off. b2l_panel_power.h as it is, against a made-up panel, link and supply
chip that know their own rules: the chip listens to two wires and nothing else, a panel without all three supplies (or in its reset)
forgets, wires that are not in their lowest state feed a panel without power, and one that is not awake takes nothing. Then
B2LPanelPower.h as it is, inside a made-up display. Then both broken in each way that matters."""
import pathlib
import re
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
ARM = ROOT / 'xnu-overlay/iokit/Kernel/arm'
MODEL = (ARM / 'b2l_panel_power.h').read_text(encoding='utf-8')
PART = (ARM / 'B2LPanelPower.h').read_text(encoding='utf-8')
DISPLAY = (ARM / 'B2LFramebuffer.cpp').read_text(encoding='utf-8')
BATTERY = (ARM / 'B2LBattery.cpp').read_text(encoding='utf-8')
AON = (ARM / 'B2LAlwaysOn.h').read_text(encoding='utf-8')

HARDWARE = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)

/* ---- the supply chip, on two wires ---- */
static uint8_t chip[256]; static unsigned writes, wrong_writes, chip_deaf, stuck_bits, refuse_on, refuse_off;
static bool line_c = true, line_d = true, hold_d, ours;         /* what the master does with them; what the chip holds down */
static int st, nbits; static uint8_t shift, at_reg; static bool sending, addressed;
static bool wire_d(void) { return line_d && !hold_d; }
static void panel_supplies(void);
static void chip_write(uint8_t reg, uint8_t v)
{
	writes++;
	if (reg != 0x03 || (v & ~0x19u) != (chip[3] & ~0x19u)) wrong_writes++;
	if (refuse_on && (v & 0x19u & ~chip[3])) { refuse_on--; return; }
	if (refuse_off && (chip[3] & 0x19u & ~v)) { refuse_off--; return; }
	chip[reg] = v; panel_supplies();
}
static void edges(bool c0, bool d0)
{
	const bool c1 = line_c, d1 = wire_d();
	if (stuck_bits) { if (c0 && !c1) { if (--stuck_bits == 0) hold_d = false; } return; }
	if (c0 && c1 && d0 && !d1) { st = 1; nbits = 0; shift = 0; sending = addressed = false; hold_d = false; return; }       /* start */
	if (c0 && c1 && !d0 && d1) { st = 0; hold_d = false; return; }                                                          /* stop */
	if (st == 0 || chip_deaf) return;
	if (!c0 && c1) {                                /* the clock rises: a bit is there */
		if (nbits < 8 && !sending) { shift = (uint8_t)(shift << 1 | (d1 ? 1 : 0)); }
		if (nbits == 8 && sending && d1) { st = 0; hold_d = false; return; }           /* no more */
		nbits++;
	} else if (c0 && !c1) {                         /* and falls: what comes next is put there */
		if (nbits == 8 && !sending) {
			bool take = true;
			if (!addressed) { take = shift >> 1 == 0x60; addressed = take; if (take && (shift & 1)) { st = 3; } else if (take) st = 2; if (!take) { st = 0; hold_d = false; return; } }
			else if (st == 2) { at_reg = shift; st = 4; }
			else if (st == 4) { chip_write(at_reg++, shift); }
			hold_d = take;
		} else if (nbits == 9 || (nbits == 0 && sending)) {
			nbits = 0; hold_d = false; if (st == 3) { sending = true; shift = chip[at_reg]; } else shift = 0;
			if (sending) hold_d = !(shift & 0x80);
		} else if (sending) { hold_d = nbits < 8 && !(shift >> (7 - nbits) & 1); }
	}
}
static void io_wire(void *x, unsigned which, bool free) { (void)x; NEED(ours); const bool c0 = line_c, d0 = wire_d(); if (which == 0) line_c = free; else line_d = free; edges(c0, d0); }
static bool io_high(void *x, unsigned which) { (void)x; return which == 0 ? line_c : wire_d(); }
static void io_bus(void *x, bool take) { (void)x; NEED(ours != take); if (!take) NEED(line_c && wire_d()); ours = take; line_c = line_d = true; }

/* ---- the link ---- */
static uint32_t link_r[64], pll_r[256]; static unsigned never_low, never_up, never_lock, fed;
static uint64_t us; static bool wants_low, pll_was_off, tolerant; static unsigned starts_low, never_again, falls;
static bool left_just;
static bool low_now(void) { return (link_r[7] & 0x2f0) == 0x2f0; }
static void link_follow(void)
{
	const uint32_t c = link_r[8], e = link_r[11]; uint32_t s = 0;
	const bool osc = !(c >> 26 & 1), pll = (pll_r[0x100 / 4] >> 12 & 1) != 0;
	if (!osc && !pll) { printf("the link without a clock\n"); exit(1); }
	pll_was_off |= !pll; pll_r[0x140 / 4] = pll && !never_lock && !(never_again && pll_was_off);
	/* It goes down for as long as the bit stands and the way out's does not (boot 189: out, the way out's bits taken back first, and down
	 * it was again); it stays there when the bit goes; and out it goes only from a request to be there, as the stock driver asks. */
	wants_low = (e & 0xa) == 0xa && (e & 5) != 5;
	if (low_now() ? !((e & 0xf) == 0xf && (c >> 16 & 1) && !osc && !never_up) : (wants_low && !(c >> 20 & 1) && (c >> 16 & 1) && !never_low)) s = 0x2f0;
	else s = c >> 20 & 1 ? 0x40f : 0x10f;
	if (falls && s != 0x2f0 && (link_r[7] & 0x2f0) == 0 && (e & 0xf) == 0 && left_just) { falls--; s = 0x2f0; }       /* it does not hold */
	left_just = (e & 5) == 5;
	link_r[7] = s;
}
static uint32_t io_read(void *x, bool pll, uint32_t at) { (void)x; link_follow(); return pll ? pll_r[at / 4] : link_r[at / 4]; }
static void io_write(void *x, bool pll, uint32_t at, uint32_t v)
{
	(void)x; NEED(pll ? at == 0x100 : at == 0x20 || at == 0x2c); (pll ? pll_r : link_r)[at / 4] = v; link_follow();
}

/* ---- the panel ---- */
static const uint8_t line_fix[] = { 1, 0xaf, 0, 0x54, 0x68, 0xcc, 0x78, 0x30, 0xcc, 0x64, 0xff }, gamma_mode[] = { 0, 1, 0, 1, 0, 0 };      /* the same on every panel */
static uint8_t maker[256][160], factory[256][160]; static bool up = true, awake, lit, key2, inside = true, alive = true; static uint8_t from_at, from_reg; static bool sleep_forgets = true; static unsigned latches, blind_after, asked, sent, deaf_panel, garbled;
static bool powered(void) { return (chip[3] & 0x19) == 0x19; }
static void panel_supplies(void) { if (!powered() || !up) { if (inside) { memcpy(maker, factory, sizeof(maker)); inside = false; } awake = lit = key2 = false; from_at = 0; } }
static void io_reset(void *x, bool on) { (void)x; if (on) NEED(powered() || refuse_on || never_low == 77); if (on && !up && low_now()) starts_low++; up = on; panel_supplies(); if (on) inside = true; }
static void io_wait(void *x, uint32_t n) { (void)x; us += n; link_follow(); if (!powered() && !low_now() && n >= 1000) fed++; }
static bool io_send(void *x, const uint8_t *b, uint32_t n)
{
	(void)x; sent++; link_follow();
	if (tolerant && low_now()) return false;        /* boot 189: the link's queue is full, and nothing goes out */
	if (!powered() || !up || low_now() || !(link_r[8] >> 26 & 1)) { printf("said to a panel that cannot hear\n"); exit(1); }
	if (deaf_panel) return true;
	if (b[0] == 0xf0) { NEED(n == 3); key2 = b[1] == 0x5a; return true; }
	if (b[0] == 0x11) { awake = true; return true; }
	/* boot 192: its own sleep costs it the lit part of a line, as every wake has known (it sends that again) and the trial had not */
	if (b[0] == 0x10) { awake = lit = false; if (sleep_forgets) memcpy(maker[0xb1], factory[0xb1], 2); return true; }
	if (b[0] == 0x29) { lit = true; return true; }
	if (b[0] == 0x28) { lit = false; return true; }
	if (b[0] < 0xb0 && b[0] != 0x95 && b[0] != 0x96 && b[0] != 0x86) return true;
	if (!key2 || !awake) return true;               /* a panel does not say that it did not listen */
	if (b[0] == 0xb0) { NEED(n == 3); from_at = b[1]; from_reg = b[2]; return true; }
	if (b[0] == 0xf7) { latches++; return true; }
	const unsigned at = from_at && from_reg == b[0] ? from_at : 0; from_at = 0;
	if (garbled) { garbled--; return true; }
	NEED(at + n - 1 <= 160); memcpy(&maker[b[0]][at], b + 1, n - 1);
	return true;
}
static uint32_t io_ask(void *x, uint8_t reg, uint8_t *b, uint32_t n)
{
	(void)x; link_follow(); asked++; NEED(n <= 160);
	if (!powered() || !up || low_now() || deaf_panel || (blind_after && asked > blind_after)) return 0;
	if (n > 58) return 0;                           /* boot 187: nothing at all, to who wants 155 */
	if (reg == 0x0a) { b[0] = (uint8_t)(0x08 | (awake ? 0x10 : 0) | (lit ? 4 : 0)); return 1; }
	if (!key2 || !awake) return 0;
	memcpy(b, maker[reg], n); return n;
}
static void fresh(void)
{
	memset(chip, 0, sizeof(chip)); chip[3] = 0x19 | 0x40; chip[4] = 12 | 0x80; chip[7] = 12; chip[9] = 0xaf;
	for (unsigned r = 0; r < 256; r++) for (unsigned i = 0; i < 160; i++) { factory[r][i] = (uint8_t)(r * 3 + i); maker[r][i] = (uint8_t)(r * 7 + i * 5 + 1); }
	maker[0xb1][0] = 0x0b; maker[0xb1][1] = 0xc9; memcpy(&maker[0xb1][6], line_fix, 11); memcpy(&maker[0xb1][0x95], gamma_mode, 6); memset(link_r, 0, sizeof(link_r)); memset(pll_r, 0, sizeof(pll_r));
	link_r[8] = 1u << 26 | 1u << 24 | 1u << 20 | 1u << 17 | 1u << 16 | 0x1f07; pll_r[64] = 0x1203; never_low = never_up = never_lock = fed = 0; ours = false; line_c = line_d = true; hold_d = false; st = 0; wants_low = pll_was_off = tolerant = false; starts_low = never_again = falls = 0;
	up = awake = inside = true; lit = key2 = false; from_at = 0; writes = wrong_writes = chip_deaf = stuck_bits = refuse_on = refuse_off = latches = blind_after = asked = sent = deaf_panel = garbled = 0; us = 0; link_follow();
}
'''

PLAIN = HARDWARE + r'''
#include "b2l_panel_power.h"
static const struct b2l_pp_io io = { NULL, io_wire, io_high, io_bus, io_read, io_write, io_reset, io_wait, io_send, io_ask };
static struct b2l_panel_power p;
static void wake(void) { const uint8_t out[] = { 0x11 }; io_send(NULL, out, 1); }
static void begin(void) { fresh(); memset(&p, 0, sizeof(p)); NEED(b2l_pp_find(&p, &io)); NEED(b2l_pp_keep(&p, &io, 0x0bc9)); }
int main(void)
{
	/* the table's sums */
	unsigned sum = 0, most = 0; for (unsigned i = 0; i < B2L_PP_WINDOWS; i++) { sum += b2l_pp_windows[i].bytes; const unsigned e = b2l_pp_windows[i].from + b2l_pp_windows[i].bytes; if (e > most && !b2l_pp_windows[i].told) most = e; NEED(b2l_pp_windows[i].bytes <= 34); }
	NEED(sum == B2L_PP_KEPT && most == B2L_PP_LONGEST && b2l_pp_windows[1].reg == 0xb1 && b2l_pp_windows[1].from == 0);
	/* the two wires: every byte, both ways */
	fresh(); for (unsigned v = 0; v < 256; v++) { uint8_t b = 0; chip[0x55] = (uint8_t)v; NEED(b2l_pp_supply(&io, 0x55, &b, false) && b == v); } NEED(writes == 0 && us > 0);
	for (unsigned v = 0; v < 8; v++) { uint8_t b = (uint8_t)(0x40 | (v & 1) | (v & 6) << 2); NEED(b2l_pp_supply(&io, 3, &b, true) && chip[3] == b); }
	fresh(); chip_deaf = 1; { uint8_t b = 7; NEED(!b2l_pp_supply(&io, 3, &b, false) && b == 7 && !b2l_pp_supply(&io, 3, &b, true)); }
	for (unsigned s = 1; s <= 9; s++) { fresh(); stuck_bits = s; hold_d = true; uint8_t b = 0; NEED(b2l_pp_supply(&io, 4, &b, false) && b == (12 | 0x80)); }
	/* another chip, or other voltages: nothing is written */
	for (unsigned k = 0; k < 6; k++) { fresh(); memset(&p, 0, sizeof(p)); if (k == 0) chip[3] = 0x18; if (k == 1) chip[4] = 13; if (k == 2) chip[7] = 60; if (k == 3) chip[9] = 0xb0; if (k == 4) chip[9] = 0x9e; if (k == 5) chip_deaf = 1;
		NEED(!b2l_pp_find(&p, &io) && p.why && !p.known && writes == 0); NEED(!b2l_pp_cut(&p, &io, true) && writes == 0 && up); }
	/* what the panel had, off, and back: with the PLL and without */
	for (unsigned deep = 0; deep < 2; deep++) {
		begin(); static uint8_t had[256][160]; memcpy(had, maker, sizeof(had)); const uint32_t clock = link_r[8];
		const uint8_t in[] = { 0x10 }; io_send(NULL, in, 1);
		NEED(b2l_pp_cut(&p, &io, deep) && p.cut && p.times == 1 && !powered() && !up && low_now() && fed == 0 && chip[3] == 0x40 && wrong_writes == 0);
		NEED((pll_r[64] >> 12 & 1) == !deep && (link_r[8] >> 26 & 1) == !deep && (link_r[8] >> 20 & 1) == 0);
		NEED(b2l_pp_cut(&p, &io, deep) && p.times == 1);                                /* it is already */
		for (unsigned i = 0; i < 40; i++) io_wait(NULL, 50000); NEED(fed == 0);
		const uint64_t t = us; NEED(b2l_pp_back(&p, &io) && !p.cut && powered() && up && !low_now() && link_r[8] == clock && (link_r[11] & 0xf) == 0 && pll_r[64] == 0x1203 && chip[3] == 0x59);
		NEED(us - t >= 21000 && us - t < 30000 && starts_low == 0);     /* its reset goes up with the wires awake */
		wake(); NEED(b2l_pp_missing(&p, &io) > 90 && b2l_pp_missing(&p, &io) <= B2L_PP_KEPT); NEED(b2l_pp_give(&p, &io) && b2l_pp_missing(&p, &io) == 0 && latches == 1 && !key2);
		for (unsigned w = 0; w < B2L_PP_WINDOWS; w++) NEED(!memcmp(&maker[b2l_pp_windows[w].reg][b2l_pp_windows[w].from], &had[b2l_pp_windows[w].reg][b2l_pp_windows[w].from], b2l_pp_windows[w].bytes));
		NEED(maker[0xb1][3] == factory[0xb1][3] && maker[0xb5][4] == factory[0xb5][4] && maker[0xf6][5] == factory[0xf6][5]);     /* and nothing beside them */
	}
	/* a setup that is not what was sent, or not twice the same, or silent: no cut */
	fresh(); memset(&p, 0, sizeof(p)); NEED(b2l_pp_find(&p, &io) && !b2l_pp_keep(&p, &io, 0x0bca) && !p.kept && !b2l_pp_cut(&p, &io, false) && powered());
	fresh(); memset(&p, 0, sizeof(p)); blind_after = 5; NEED(b2l_pp_find(&p, &io) && !b2l_pp_keep(&p, &io, 0x0bc9) && !p.kept && !key2);
	fresh(); memset(&p, 0, sizeof(p)); blind_after = 20; NEED(b2l_pp_find(&p, &io) && !b2l_pp_keep(&p, &io, 0x0bc9) && !p.kept);
	/* the link that does not go down: nothing else is touched, and it is as before */
	begin(); { const uint32_t c = link_r[8]; never_low = 1; NEED(!b2l_pp_cut(&p, &io, true) && !p.cut && up && powered() && writes == 0 && link_r[8] == c && (link_r[11] & 0xf) == 0 && p.why); }
	/* a supply that does not go off: all of them on again, and the panel is known to have forgotten */
	begin(); refuse_off = 99; NEED(!b2l_pp_cut(&p, &io, true) && p.cut && up && powered() && !low_now() && p.why); refuse_off = 0; NEED(b2l_pp_back(&p, &io) && !p.cut); wake(); NEED(b2l_pp_give(&p, &io) && b2l_pp_missing(&p, &io) == 0);
	/* one that hesitates */
	begin(); refuse_off = 2; NEED(b2l_pp_cut(&p, &io, true)); refuse_on = 2; NEED(b2l_pp_back(&p, &io)); refuse_on = 0;
	/* that does not come back; a PLL that does not lock; a link that does not wake: said, and ended */
	begin(); NEED(b2l_pp_cut(&p, &io, true)); refuse_on = 99; NEED(!b2l_pp_back(&p, &io) && p.why && !p.cut);
	begin(); NEED(b2l_pp_cut(&p, &io, true)); never_lock = 1; NEED(!b2l_pp_back(&p, &io) && p.why && powered() && (link_r[8] >> 26 & 1));
	begin(); NEED(b2l_pp_cut(&p, &io, false)); never_up = 1; NEED(!b2l_pp_back(&p, &io) && p.why && powered());
	/* the link alone, the panel's power as it is: nothing is forgotten */
	begin(); { const uint32_t c = link_r[8]; NEED(b2l_pp_link_trial(&p, &io) && link_r[8] == c && !low_now() && (link_r[11] & 0xf) == 0 && writes == 0 && up && b2l_pp_missing(&p, &io) == 0); }
	begin(); never_up = 1; NEED(!b2l_pp_link_trial(&p, &io) && p.why && powered() && up); never_up = 0;
	/* brought back from anywhere: the link down (boot 189's), without its PLL, supplies off, in its reset; both ways */
	for (unsigned k = 0; k < 18; k++) {
		begin(); { const uint32_t c = link_r[8]; NEED(b2l_pp_link_trial(&p, &io));
		if (k % 6 == 0) { io_write(NULL, false, 0x20, c & ~(1u << 20)); io_write(NULL, false, 0x2c, 0xa); io_write(NULL, false, 0x2c, 0); io_write(NULL, false, 0x20, c); NEED(low_now()); }
		if (k % 6 == 1) NEED(b2l_pp_cut(&p, &io, true)); if (k % 6 == 2) NEED(b2l_pp_cut(&p, &io, false)); if (k % 6 == 3) io_reset(NULL, false);
		if (k % 6 == 4) { io_write(NULL, false, 0x20, c & ~(1u << 26 | 1u << 20)); io_write(NULL, true, 0x100, 0x203); } if (k % 6 == 5) { chip[3] &= (uint8_t)~0x10u; panel_supplies(); }
		const uint64_t t = us; NEED(b2l_pp_revive(&p, &io, k / 6) && powered() && up && !p.cut && !low_now() && link_r[8] == c && (link_r[11] & 0xf) == 0 && pll_r[64] == 0x1203 && (starts_low == 0 || k >= 12) && wrong_writes == 0 && us - t < 280000);
		wake(); NEED(b2l_pp_give(&p, &io) && b2l_pp_missing(&p, &io) == 0); }
	}
	fresh(); memset(&p, 0, sizeof(p)); NEED(!b2l_pp_revive(&p, &io, false) && writes == 0 && up);  /* one it does not know is not touched */
	puts("the panel's power: ok");
	return 0;
}
'''

INSIDE = '#define restrict __restrict\nextern "C" {\n' + HARDWARE.replace('/* ---- the supply chip, on two wires ---- */', '}', 1) + r'''
#include "b2l_panel_power.h"
#define __unused
typedef unsigned long long vm_offset_t; typedef unsigned long long vm_size_t; typedef int IOLock;
#define __ATOMIC_ANY
static int locks, lines; static char said[4000]; static unsigned slept, wish_at;
static void b2l_diag_record(const char *f, ...) { (void)f; lines++; const size_t n = strlen(said), m = strlen(f); if (n + m + 1 < sizeof(said)) memcpy(said + n, f, m + 1); }
static uint32_t wires_r[16], reset_r[8];
#define extern_c extern "C"
#include "part_head.h"
static const uint8_t kPanelKey2On[] = { 0xf0, 0x5a, 0x5a }, kPanelKey2Off[] = { 0xf0, 0xa5, 0xa5 };
#define B2L_PANEL_ON_PACKETS 25u
struct AppleCLCD {
	bool fBlanked, fPanelAsleep, fAonShown, fPanelInit, fPanelSleep, fHoldFrames, fHeldForPanel; int fBlankWanted; uint32_t fAorWanted; IOLock *fPanelLock; volatile uint32_t *fDsim;
	struct b2l_panel_power fPower; volatile uint32_t *fPowerWire[2], *fPowerReset, *fPowerPll; uint32_t fPowerWireWas[2]; bool fPowerDeep;
	bool powerMap(void); void powerCut(void); void powerFailed(const char *when); bool powerGiven(void); bool powerAnswers(bool whole); bool powerRevived(const char *when); void powerSurvey(bool before); int powerTrial(bool first);
	bool dcsWrite(const uint8_t *b, uint32_t n) { return io_send(NULL, b, n); }
	bool dsimRead(uint8_t r, uint8_t *b, unsigned want, unsigned *got, uint32_t *i, uint32_t *rep) { *i = *rep = 0; *got = io_ask(NULL, r, b, want); return *got != 0; }
	bool aorPackets(uint32_t a) { const uint8_t l[] = { 0xb1, (uint8_t)(a >> 8), (uint8_t)a }; return io_send(NULL, kPanelKey2On, 3) && io_send(NULL, l, 3) && io_send(NULL, kPanelKey2Off, 3); }
	unsigned panelSetUp(void) { const uint8_t o[] = { 0x11 }; const bool out = io_send(NULL, o, 1); slept += 120; return out ? 22 : 3; }
	unsigned panelLit(void) { const uint8_t o[] = { 0x29 }; io_send(NULL, o, 1); return 3; }
	unsigned panelOff(void) { const uint8_t o[] = { 0x10 }; io_send(NULL, o, 1); return 6; }
	unsigned panelOn(void);
};
static AppleCLCD d;
static void IOSleep(unsigned ms) { slept += ms; io_wait(NULL, ms * 1000); if (wish_at && slept >= wish_at) d.fBlankWanted = 0; }
static void IODelay(unsigned n) { io_wait(NULL, n); }
static void IOLockLock(IOLock *l) { NEED(*l == 0); *l = 1; } static void IOLockUnlock(IOLock *l) { NEED(*l == 1); *l = 0; }
static uint32_t wild[0x4000 / 4];
/* the registers are places in memory here: what is written to them moves the made-up hardware */
#include "part.h"
#include "on.h"
static void ready(void) { fresh(); wires_r[0] = wires_r[8] = 3; reset_r[0] = 0x00010000; reset_r[1] = 0x10; memset(&d, 0, sizeof(d)); static IOLock l; l = 0; d.fPanelLock = &l; d.fBlanked = d.fPanelAsleep = d.fPanelInit = d.fPanelSleep = d.fHoldFrames = d.fHeldForPanel = true;
	d.fBlankWanted = 1; d.fAorWanted = 0x0bc9; d.fDsim = link_r; awake = false; said[0] = 0; lines = slept = wish_at = 0; }
static void lights(bool restores) { const unsigned n = d.panelOn() + d.panelLit(); d.aorPackets(d.fAorWanted);      /* as every wake does */ NEED(n == 25 && powered() && up && awake && lit && !d.fPower.cut); if (restores) for (unsigned w = 0; w < B2L_PP_WINDOWS; w++) for (unsigned i = 0; i < b2l_pp_windows[w].bytes; i++) { const unsigned r = b2l_pp_windows[w].reg, a = b2l_pp_windows[w].from + i; NEED(maker[r][a] == (r == 0xb1 ? (a < 2 ? (a ? 0xc9 : 0x0b) : a < 0x95 ? line_fix[a - 6] : gamma_mode[a - 0x95]) : (uint8_t)(r * 7 + a * 5 + 1))); } }
static void sleeps(void) { d.panelOff(); d.fPanelAsleep = true; d.powerCut(); }
int main(void)
{
	/* the first dark: tried, with the PLL off too, and in force at once; then every wake */
	ready(); maker[0xb1][1] = 0x11;                                         /* the fade's last step did not reach it */
	NEED(d.powerTrial(true) == 1 && d.fPower.answer == B2L_PP_DEEP && d.fPower.cut && !powered() && fed == 0 && *d.fPanelLock == 0 && !ours && wires_r[0] == 3 && wires_r[8] == 3);
	NEED(strstr(said, "it keeps its power") == NULL && slept < 1900 && starts_low == 0);
	/* the registers are named: the lit part of a line after a sleep; the first four after the power was away */
	ready(); d.fPanelAsleep = true; { const struct b2l_pp_io io = { NULL, io_wire, io_high, io_bus, io_read, io_write, io_reset, io_wait, io_send, io_ask }; NEED(b2l_pp_find(&d.fPower, &io)); d.panelSetUp(); NEED(b2l_pp_keep(&d.fPower, &io, 0x0bc9)); d.panelOff();
		d.panelSetUp(); NEED(b2l_pp_missing(&d.fPower, &io) == 2 && d.fPower.gone == 0xb1); d.panelOff(); NEED(b2l_pp_cut(&d.fPower, &io, false) && b2l_pp_back(&d.fPower, &io)); d.panelSetUp(); NEED(b2l_pp_missing(&d.fPower, &io) > 90 && d.fPower.gone == 0xcab1b5f4); }
	/* a panel whose sleep costs it nothing goes the same way */
	sleep_forgets = false; ready(); NEED(d.powerTrial(true) == 1 && d.fPower.answer == B2L_PP_DEEP && d.fPower.cut); lights(true); sleep_forgets = true;
	for (unsigned i = 0; i < 5; i++) { d.fPanelAsleep = false; lights(true); sleeps(); NEED(d.fPower.cut && !powered() && d.fPower.times == 4 + i); }
	NEED(d.powerTrial(true) == 1);                                          /* asked again: it is */
	/* not now: with the display on or wanted, the time shown, no level known; nothing is touched, and it may be tried later */
	for (unsigned k = 0; k < 6; k++) { ready(); if (k == 0) d.fBlanked = false; if (k == 1) d.fBlankWanted = 0; if (k == 2) d.fAonShown = true; if (k == 3) d.fAorWanted = 0; if (k == 4) d.fPanelAsleep = false; if (k == 5) d.fHeldForPanel = false;
		NEED(d.powerTrial(true) == -1 && sent == 0 && writes == 0 && d.fPower.answer == B2L_PP_NOT_TRIED && *d.fPanelLock == 0); d.powerCut(); NEED(powered() && up); }
	/* the display is wanted in the middle: it is given back a panel that wakes with all it had, and is tried another time */
	for (unsigned at = 1; at < 1900; at += 7) { ready(); wish_at = at; const int r = d.powerTrial(false); NEED(d.fPower.answer == B2L_PP_NOT_TRIED ? r == -1 : r == 1); NEED(!d.fPower.cut || r == 1); NEED(slept < at + 330); wish_at = 0; lights(true); }
	/* a panel that does not keep: with the PLL on it is tried once more, then left with its power for good */
	ready(); never_lock = 1; NEED(d.powerTrial(true) == 1 && d.fPower.answer == B2L_PP_PLAIN); never_lock = 0; lights(true);
	ready(); pll_r[0x140 / 4] = 0; never_lock = 1; link_follow(); NEED(d.powerTrial(true) == 1 && d.fPower.answer == B2L_PP_PLAIN && (pll_r[64] >> 12 & 1)); lights(true);
	ready(); never_low = 1; NEED(d.powerTrial(true) == 0 && d.fPower.answer == B2L_PP_NEVER && powered() && up); lights(false); sleeps(); NEED(powered() && !d.fPower.cut && d.powerTrial(true) == 0);
	ready(); chip[9] = 1; NEED(d.powerTrial(true) == 0 && powered() && writes == 0); lights(false);
	ready(); reset_r[1] = 0; NEED(d.powerTrial(true) == 0 && powered()); ready(); reset_r[0] = 0; NEED(d.powerTrial(true) == 0 && powered());
	/* the PLL that does not lock once it was off: the panel is back, and it is done with the PLL on */
	ready(); never_again = 1; NEED(d.powerTrial(true) == 1 && d.fPower.answer == B2L_PP_PLAIN && d.fPower.cut); never_again = 0; lights(true);
	/* boot 189: a link that falls back. Once: asked again, and nobody notices. In the first step of the trial: the panel is brought back, and keeps
	 * its power. Always: it is silent, and brought back by the first wake that finds the link well */
	ready(); tolerant = true; falls = 1; NEED(d.powerTrial(true) == 1 && d.fPower.answer == B2L_PP_DEEP && falls == 0); lights(true);
	for (unsigned f = 2; f <= 5; f++) { ready(); tolerant = true; falls = f; NEED(d.powerTrial(true) == 0 && d.fPower.answer == B2L_PP_NEVER && falls == 0 && powered() && up && !low_now()); lights(true); sleeps(); NEED(powered() && !d.fPower.cut); }
	ready(); tolerant = true; falls = 1000; NEED(d.powerTrial(true) == 0 && d.fPower.answer == B2L_PP_NEVER); NEED(d.panelOn() < 22); falls = 0; lights(true);
	/* and in a wake, long after the trial was good; or found dark although its power was never cut */
	ready(); NEED(d.powerTrial(true) == 1); tolerant = true; falls = 2; lights(true); NEED(d.fPower.bad == 1); sleeps(); lights(true);
	d.panelOff(); io_write(NULL, false, 0x20, link_r[8] & ~(1u << 20)); io_write(NULL, false, 0x2c, 0xa); io_write(NULL, false, 0x2c, 0); NEED(low_now() && !d.fPower.cut); lights(true); NEED(link_r[8] >> 20 & 1);
	/* in force, and one wake goes wrong: brought back; twice, and it is over */
	ready(); NEED(d.powerTrial(true) == 1); garbled = 45; lights(true); NEED(d.fPower.bad == 1 && d.fPower.answer == B2L_PP_DEEP); sleeps(); NEED(d.fPower.cut);
	garbled = 45; lights(true); NEED(d.fPower.bad == 2 && d.fPower.answer == B2L_PP_NEVER); sleeps(); NEED(!d.fPower.cut && powered());
	garbled = 3; ready(); NEED(d.powerTrial(true) == 1); garbled = 3; lights(true); NEED(d.fPower.bad == 0);    /* a byte lost once: sent again */
	/* a supply that sticks in the night */
	ready(); NEED(d.powerTrial(true) == 1); lights(true); refuse_off = 99; sleeps(); NEED(d.fPower.bad == 1 && powered()); refuse_off = 0; lights(true);
	/* only a panel that sleeps, shows nothing and is sent nothing */
	ready(); NEED(d.powerTrial(true) == 1); lights(true); d.fPanelAsleep = false; d.powerCut(); NEED(powered()); d.panelOff(); d.fPanelAsleep = d.fAonShown = true; d.powerCut(); NEED(powered());
	d.fAonShown = d.fHeldForPanel = false; d.powerCut(); NEED(powered() && !d.fPower.cut); d.fHeldForPanel = true; d.powerCut(); NEED(!powered());
	/* what the survey finds: a register nobody gives back */
	ready(); NEED(d.powerTrial(true) == 1 && strstr(said, "other registers") != NULL); ready(); NEED(d.powerTrial(false) == 1 && strstr(said, "other registers") == NULL);
	puts("the display's part: ok");
	return 0;
}
'''


def split(part):
    """The part as it is, its registers in the made-up hardware: only where they are found changes, and the barrier goes."""
    head = '''static void hw_rmw(volatile uint32_t *r, uint32_t m, uint32_t v);
static void b2l_pins_rmw(volatile uint32_t *r, uint32_t m, uint32_t v) { hw_rmw(r, m, v); }
static void b2l_pins_low(volatile uint32_t *r, unsigned pin);
static void hw_rmw(volatile uint32_t *r, uint32_t m, uint32_t v)
{
	*r = (*r & ~m) | (v & m);
	if (r == wires_r || r == wires_r + 8) {
		const unsigned which = r == wires_r ? 0 : 1; const uint32_t f = *r & 0xf;
		static bool was[2];
		if (f == 3) { was[which] = false; if (!was[0] && !was[1] && ours) io_bus(NULL, false); }
		else { if (!ours) { io_bus(NULL, true); } was[which] = true; if (f == 0) io_wire(NULL, which, true); }
	}
	if (r == reset_r + 1) io_reset(NULL, (*r >> 4 & 1) != 0);
}
static void b2l_pins_low(volatile uint32_t *r, unsigned pin) { NEED(pin == 0); *r = (*r & ~0xfu) | 1; io_wire(NULL, r == wires_r ? 0 : 1, false); }
'''
    text = part
    for old, new in (('extern "C" void b2l_pins_rmw(volatile uint32_t *reg, uint32_t mask, uint32_t value);   /* bsd/dev/b2l_shub.c */\n', ''),
                     ('extern "C" void b2l_pins_low(volatile uint32_t *bank, unsigned pin);\n', ''),
                     ('extern "C" vm_offset_t ml_io_map(vm_offset_t, vm_size_t);\n', ''),
                     ('	__asm__ volatile("dsb sy" ::: "memory");\n', '	link_follow();\n'),
                     ("	return (((AppleCLCD *)owner)->fPowerWire[which][B2L_PP_PIN_LEVEL] & 1u) != 0;", '	return io_high(owner, which);'),
                     ('	return (pll ? fb->fPowerPll : fb->fDsim)[at / 4];', '	link_follow(); return (pll ? fb->fPowerPll : fb->fDsim)[at / 4];')):
        assert text.count(old) == 1, old
        text = text.replace(old, new)
    at = text.index('static volatile uint32_t *\npanelPowerPlace(')
    end = text.index('\n}\n', at) + 3
    text = text[:at] + '''static volatile uint32_t *panelPowerPlace(uint64_t at) { return at == 0x15c30140ull ? wires_r : at == 0x15850060ull ? reset_r : at == 0x19161000ull ? pll_r : NULL; }
''' + text[end:]
    on = DISPLAY[DISPLAY.index('unsigned\nAppleCLCD::panelOn(void)'):]
    return head, text, on[:on.index('\n}\n') + 3]


def run(model, part, display=None):
    head, body, on = split(part)
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        for name, text in (('b2l_panel_power.h', model), ('part_head.h', head), ('part.h', body), ('on.h', display or on), ('p.c', PLAIN), ('i.cpp', INSIDE)):
            (d / name).write_text(text, encoding='utf-8')
        said = ''
        for tool, name, std in (('clang', 'p.c', 'c11'), ('clang++', 'i.cpp', 'c++17')):
            subprocess.run([tool, '-std=' + std, '-O1', '-Wall', '-Wno-unused-const-variable', '-Wno-unused-function', '-Wno-unused-variable', '-I', str(d), str(d / name),
                            '-o', str(d / 't')], check=True, capture_output=True)
            r = subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)
            said += r.stdout + r.stderr
            if r.returncode:
                return False, said
        return True, said


if __name__ == '__main__':
    well, said = run(MODEL, PART)
    print(said, end='')
    assert well
    missed = []
    for old, new in (
            ('	}\n	b2l_pp_change(io, false, B2L_PP_LINK_CLOCK, B2L_PP_CLOCK_FAST, 0);\n', '	}\n'),
            # boot 189: the way out's request taken back before the way in's
            ('B2L_PP_ESCAPE_ENTER, 0);\n	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_LEAVE, 0);',
             'B2L_PP_ESCAPE_LEAVE, 0);\n	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_ENTER, 0);'),
            ('	good = b2l_pp_link_up(p, io) && good;\n	io->reset(io->ctx, true);\n	io->wait(io->ctx, 10000);\n	p->cut = false;\n	return good;\n}\n\n/* The link down',
             '	io->reset(io->ctx, true);\n	good = b2l_pp_link_up(p, io) && good;\n	io->wait(io->ctx, 10000);\n	p->cut = false;\n	return good;\n}\n\n/* The link down'),
            ('	p->deep = (io->read(io->ctx, true, B2L_PP_PLL_CONTROL) & B2L_PP_PLL_ON) == 0;\n', ''),
            ('p->clock == 0 || (clock & B2L_PP_CLOCK_FAST) != 0', 'true'),
            ('	io->reset(io->ctx, false);\n	io->wait(io->ctx, 1000);\n', '	io->wait(io->ctx, 1000);\n'),
            ('{ 0xb1, 0x06, 11, b2l_pp_line }', '{ 0xb1, 0x07, 11, b2l_pp_line }'),
            ('{ 0xb1, 0x95, 6, b2l_pp_gamma_mode }', '{ 0xb1, 0x95, 6, 0 }'),
            ('0x54, 0x68, 0xcc', '0x68, 0x54, 0xcc'),
            ('{ 0xb0, v->from, v->reg }', '{ 0xb0, v->reg, v->from }'),
            ('buck < B2L_PP_BUCK_1V5 || ', ''),
            ('!p->known || !p->kept', '!p->known'),
            ('p->clock & ~B2L_PP_CLOCK_FAST);\n		p->deep = false;', '0);\n		p->deep = false;'),
            ('	b2l_pp_change(io, false, B2L_PP_LINK_ESCAPE, B2L_PP_ESCAPE_ENTER, 0);   /* it stays', '	/* it stays'),
            ('(p->enable & ~B2L_PP_ON) | ', ''),
            ('good && b2l_pp_bit(io, true, &in);       /* no more', 'good && b2l_pp_bit(io, false, &in);       /* no more'),
            ('	if (!good) {\n		p->why = "a supply of the panel\'s did not take its order";\n	}', '	good = true;'),
            ('		(void)b2l_pp_back(p, io);\n', '')):
        assert MODEL.count(old) == 1, old
        missed += [old] if run(MODEL.replace(old, new), PART)[0] else []
    for old, new in (
            ('!fPanelAsleep || fAonShown || !fHeldForPanel || fPower.cut', 'fPower.cut'),
            ('			(void)aorPackets(fAorWanted);', '			//'),
            ('++fPower.bad >= B2L_PP_FAILURES', 'false'),
            ('				now = good_for != B2L_PP_NOT_TRIED;     /* else another time */\n				break;', '				now = good_for != B2L_PP_NOT_TRIED;'),
            (' && !powerRevived("the trial")', ''),
            ('left == 0 && powerAnswers(false) && good', 'true'),
            # boot 192: the first step gives nothing back, and finds the panel without what its sleep took
            ('			good = powerGiven() && good;            /* after', '			good = (step == 0 || powerGiven()) && good;            /* after'),
            ('fPowerWireWas[1] = wires[0x20 / 4] & 0xfu', 'fPowerWireWas[1] = 2'),
            ('	return answer == B2L_PP_NOT_TRIED ? -1 :', '	return')):
        assert PART.count(old) == 1, old
        missed += [old] if run(MODEL, PART.replace(old, new))[0] else []
    on = split(PART)[2]
    for old, new in (('b2l_pp_back(&fPower, &io)', 'true'), ('powerGiven() && back', 'true'),
                     ('powerRevived("a wake") ? B2L_PANEL_ON_PACKETS - 3 : sent', 'sent')):
        assert on.count(old) == 1, old
        missed += [old] if run(MODEL, PART, on.replace(old, new))[0] else []
    assert not missed, missed

    # in the display's code: the power goes after the panel sleeps and before the memory is slow; the way back is in every wake
    off = DISPLAY[DISPLAY.index('unsigned sent = panelOff();'):]
    assert off.index('fPanelAsleep = dark;') < off.index('panelWatch("asleep");') < off.index('powerCut();') < off.index('b2l_mif_for_display(0);')
    dark = AON[AON.index('AppleCLCD::alwaysOnDark(void)'):]
    assert dark.index('fPanelAsleep = true;') < dark.index('fAonShown = false;') < dark.index('powerCut();') < dark.index('\n}\n')
    assert DISPLAY.count('AppleCLCD::panelSetUp(void)') == 1 and len(re.findall(r'\bpanelSetUp\(\)', DISPLAY)) == 1
    now = DISPLAY[DISPLAY.index('b2l_fb_panel_off_now(void)'):]
    assert '!fb->fAonShown)) || fb == NULL) return 0;' in now[:now.index('\n}\n')]       # a phone that goes off in the dark says nothing to it
    # nobody else speaks to the supply chip, or moves its wires
    others = [f.name for f in (ROOT / 'xnu-overlay').rglob('*') if f.is_file() and f.suffix in ('.h', '.c', '.cpp')
              and re.search(r'15[cC]30140|S2DOS05', f.read_text(encoding='utf-8', errors='ignore'))]
    assert sorted(set(others) - {'b2l_panel_meter.h', 'B2LPanelMeter.h'}) == ['B2LPanelPower.h', 'b2l_panel_power.h'], others      # (the meter: test_panel_meter.py)
    trial = BATTERY[BATTERY.index('m == B2L_DARK_PANEL && b2l_try_begin(B2L_PANEL_MARK_PATH)'):]
    assert trial.index('b2l_panel_rest_trial(') < trial.index('b2l_try_end(B2L_PANEL_MARK_PATH);') < trial.index('} else if (m == ')
    print('the panel without power: ok')
