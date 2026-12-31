#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 177: tags read with the phone's NFC chip (userspace/nfc27: nci.c, ndef.c, nfcd_driver.c), without a phone.

The real reader against a made-up chip that speaks NCI 1.0 as strictly as the documents (an order in the wrong state is refused, a
piece without a credit is a fault of ours, a radio left on is seen) and made-up tags: type 2, 4 (of A and of B, one of the old 1.0)
and 5, a MIFARE Classic, two at once, blank ones, ones that go away in the middle, one that answers too late; a chip that does not
start, hangs, asks for the last message again or talks nonsense. nfcd's part is played by the test, through the very functions the
library puts in the place of Apple's. Then the reader broken on purpose, each time caught.

And b2l-nfc.c: every function that nfcd takes from libPN548_API is answered (their names are listed here), the two link stubs name
the same ones, and the library is built, seeded, inserted and allowed for nfcd alone.
"""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
DIR = ROOT / 'userspace/nfc27'
HARNESS = r'''
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nci.c"
#include "ndef.c"
#include "nfcd_driver.c"

/* ---- time, and the tags ---- */
static uint64_t ms;
enum what { T2, T4, T5, CLASSIC };
struct card {
	enum what what; bool here, b, old, awake, halted; uint8_t uid[10]; unsigned uid_n; uint8_t sak, atqa[2];
	uint8_t ats[20]; unsigned ats_n;
	uint8_t mem[9000]; unsigned size, block; bool several, no_several;
	uint8_t cc[15], file[4000]; unsigned file_n; int app, chosen; unsigned le;     /* T4 */
	unsigned slow, leaves_after, asked, woken;
};
static struct card card[3]; static unsigned cards;

/* ---- the chip ---- */
enum { OFF, FRESH, CLOCKED, RESET, IDLE, LOOK, ALL, SELECT, ACTIVE };
static int st; static bool power_; static unsigned powers, orders, rounds, rf_on_ms;
static struct { uint8_t d[260]; unsigned n; uint64_t at; } q[64]; static unsigned qh, qt;
static uint8_t listen[3]; static unsigned listens; static int act = -1; static unsigned credits; static uint8_t in_[600]; static unsigned in_n;
static bool trailer, dead, no_start, say_again, silent_loss, link_loss, credits_none, never_last; static unsigned payload = 255, hang_after;
static uint8_t last_[260]; static unsigned last_n, again_asked;
static uint8_t clock_[] = { 0x2f, 0x28, 1, 0x12 };

static void out(const uint8_t *d, unsigned n, unsigned after)
{
	assert(qt - qh < 64);
	memcpy(q[qt % 64].d, d, n); q[qt % 64].n = n;
	uint64_t at = ms + after; if (qt != qh && q[(qt - 1) % 64].at > at) at = q[(qt - 1) % 64].at;
	q[qt % 64].at = at; qt++;
}
static void answer(uint8_t g, uint8_t o, uint8_t status) { out((uint8_t[]){ (uint8_t)(0x40 | g), o, 1, status }, 4, 1); }
static bool hears(const struct card *c)
{
	if (!c->here) return false;
	const uint8_t t = c->what == T5 ? 6 : c->b ? 1 : 0;
	for (unsigned i = 0; i < listens; i++) if (listen[i] == t) return true;
	return false;
}
static unsigned about(const struct card *c, uint8_t *p)
{
	unsigned n = 0;
	if (c->what == T5) { p[n++] = 0; p[n++] = 0x2a; memcpy(p + n, c->uid, 8); return n + 8; }
	if (c->b) { p[n++] = 11; memcpy(p + n, c->uid, 4); n += 4; memcpy(p + n, "\1\2\3\4\0\x81\x71", 7); return n + 7; }
	p[n++] = c->atqa[0], p[n++] = c->atqa[1], p[n++] = (uint8_t)c->uid_n; memcpy(p + n, c->uid, c->uid_n); n += c->uid_n;
	p[n++] = 1, p[n++] = c->sak;
	return n;
}
static uint8_t protocol(const struct card *c) { return c->what == T2 ? 2 : c->what == T4 ? 4 : c->what == T5 ? 0x80 : 0x81; }
static uint8_t tech(const struct card *c) { return c->what == T5 ? 6 : c->b ? 1 : 0; }
static void switch_on(int i, unsigned after)
{
	struct card *c = &card[i]; uint8_t d[260]; unsigned n = 3;
	act = i, st = ACTIVE, credits = 1, in_n = 0;
	c->awake = true, c->halted = false, c->app = 0, c->chosen = -1, c->woken++;
	d[n++] = (uint8_t)(i + 1), d[n++] = c->what == T4 ? 2 : 1, d[n++] = protocol(c), d[n++] = tech(c), d[n++] = (uint8_t)payload, d[n++] = 1;
	const unsigned l = about(c, d + n + 1); d[n] = (uint8_t)l; n += 1 + l;
	d[n++] = tech(c), d[n++] = 0, d[n++] = 0;
	if (c->what == T4 && !c->b) { d[n++] = (uint8_t)(c->ats_n + 1), d[n++] = (uint8_t)c->ats_n; memcpy(d + n, c->ats, c->ats_n); n += c->ats_n; }
	else if (c->what == T4) { d[n++] = 2, d[n++] = 1, d[n++] = 0; }
	else d[n++] = 0;
	d[0] = 0x61, d[1] = 5, d[2] = (uint8_t)(n - 3);
	out(d, n, after);
}
static void look_round(void)
{
	unsigned n = 0, k = 0; int one = -1;
	for (unsigned i = 0; i < cards; i++) if (hears(&card[i])) n++, one = (int)i;
	if (n == 0) return;
	if (n == 1) { switch_on(one, 20); return; }
	for (unsigned i = 0; i < cards; i++) if (hears(&card[i])) {
		uint8_t d[64] = { 0x61, 3, 0, (uint8_t)(i + 1), protocol(&card[i]), tech(&card[i]) }; k++;
		const unsigned l = about(&card[i], d + 7); d[6] = (uint8_t)l; d[7 + l] = k == n && !never_last ? 0 : 2; d[2] = (uint8_t)(5 + l);
		out(d, 8 + l, 20);
	}
	st = SELECT;
}
/* RF time passes: a round of the chip's every 300 ms */
static uint64_t next_round;
static void pass(unsigned some)
{
	for (; some > 0; some--) {
		ms++;
		if (st >= LOOK) rf_on_ms++;
		if (st == LOOK && ms >= next_round) { next_round = ms + 300; look_round(); }
		if (st == ACTIVE && link_loss && !card[act].here) { out((uint8_t[]){ 0x61, 6, 2, 3, 2 }, 5, 0); st = LOOK; next_round = ms + 300; act = -1; }
	}
}
static void reply(const uint8_t *d, unsigned n, unsigned after)
{
	const bool more = card[act].what != T4 && (card[act].what != T5 || trailer);
	uint8_t whole[600], m[260]; memcpy(whole, d, n); if (more) whole[n++] = 0;
	for (unsigned at = 0;;) {
		const unsigned some = n - at < payload ? n - at : payload;
		m[0] = at + some < n ? 0x10 : 0, m[1] = 0, m[2] = (uint8_t)some; memcpy(m + 3, whole + at, some); out(m, 3 + some, after);
		if ((at += some) >= n) break;
	}
}
static void nothing(void) { if (!silent_loss) out((uint8_t[]){ 0x60, 8, 2, 0xb2, 0 }, 5, 40); }
static void t4(struct card *c, const uint8_t *d, unsigned n)
{
	uint8_t a[300]; unsigned l = 0; uint16_t sw = 0x9000;
	if (n == 0) { reply(d, 0, 5); return; }
	assert(n >= 4);
	if (d[0] == 0x90 && d[1] == 0x60) { if (c->atqa[1] == 3) { memcpy(a, "\4\1\1\1\0\x18\5\x91\xaf", 9); reply(a, 9, 5); } else reply((uint8_t *)"\x6d\0", 2, 5); return; }
	if (d[0] == 0 && d[1] == 0xa4 && d[2] == 4) {
		assert(n == 5u + d[4] || n == 6u + d[4]);
		c->app = d[4] == 7 && !memcmp(d + 5, "\xd2\x76\0\0\x85\1", 6) && d[11] == !c->old; c->chosen = -1; if (!c->app) sw = 0x6a82;
	} else if (d[1] == 0xa4) {
		assert(n == 7 && d[4] == 2 && d[3] == (c->old ? 0 : 0x0c));
		if (!c->app) sw = 0x6a82; else if (d[5] == 0xe1 && d[6] == 3) c->chosen = 0; else if (d[5] == c->cc[9] && d[6] == c->cc[10]) c->chosen = 1; else sw = 0x6a82;
	} else if (d[1] == 0xb0) {
		assert(n == 5); const unsigned at = d[2] << 8 | d[3], total = c->chosen == 0 ? 15 : c->file_n; const uint8_t *f = c->chosen == 0 ? c->cc : c->file;
		if (c->chosen < 0) sw = 0x6986; else if (at > total) sw = 0x6b00;
		else { assert(d[4] <= c->le || c->chosen == 0); l = d[4] < total - at ? d[4] : total - at; if (l < d[4]) sw = 0x6282; memcpy(a, f + at, l); }
	} else sw = 0x6d00;
	a[l] = (uint8_t)(sw >> 8), a[l + 1] = (uint8_t)sw; reply(a, l + 2, 5);
}
static void t5(struct card *c, const uint8_t *d, unsigned n)
{
	assert(n >= 10 && d[0] == 0x22); if (memcmp(d + 2, c->uid, 8) != 0) { nothing(); return; }
	const bool wide = d[1] >= 0x30, more = (d[1] & 15) == 3; unsigned at = d[10], k = 1, i = 11; uint8_t a[300];
	assert(d[1] == 0x20 || d[1] == 0x23 || d[1] == 0x30 || d[1] == 0x33);
	if (wide) at |= (unsigned)d[i++] << 8;
	if (more) k = d[i++] + 1u;
	if (more && wide) k += (unsigned)d[i++] << 8;
	assert(i == n && (!more || (k <= 32 && at / 32 == (at + k - 1) / 32)));
	if ((at + k) * c->block > c->size || (more && (!c->several || c->no_several))) { reply((uint8_t *)"\1\x10", 2, 5); return; }
	a[0] = 0; memcpy(a + 1, c->mem + at * c->block, k * c->block); reply(a, 1 + k * c->block, 5);
}
static void to_card(void)
{
	struct card *c = &card[act];
	c->asked++;
	if (c->leaves_after && c->asked > c->leaves_after) c->here = false;
	if (!c->here || c->halted) { nothing(); return; }
	if (c->slow) { const unsigned s = c->slow; c->slow = 0; uint8_t a[17]; memset(a, 0xee, 16); reply(a, 16, s); return; }
	if (c->what == T4) t4(c, in_, in_n);
	else if (c->what == T5) t5(c, in_, in_n);
	else if (c->what == T2) {
		if (in_n == 2 && in_[0] == 0x30) {
			if (in_[1] * 4u >= c->size) { c->halted = true; reply((uint8_t *)"\0", 1, 2); return; }
			uint8_t a[16]; for (unsigned i = 0; i < 16; i++) a[i] = c->mem[(in_[1] * 4u + i) % c->size]; reply(a, 16, 2);
		} else if (in_n == 6 && in_[0] == 0xa2) { memcpy(c->mem + in_[1] * 4, in_ + 2, 4); reply((uint8_t *)"\x0a", 1, 5); }
		else { c->halted = true; reply((uint8_t *)"\0", 1, 2); }
	} else assert(!"a Classic was spoken to");
}
static int chip_send(void *ctx, const uint8_t *d, unsigned n)
{
	(void)ctx; assert(power_ && n >= 3 && n == 3u + d[2]); pass(1); orders++;
	if (dead || (hang_after && orders > hang_after)) return dead ? -1 : 0;
	if (say_again && last_n == 0) { memcpy(last_, d, n), last_n = n; out((uint8_t[]){ 0x6f, 1, 0 }, 3, 1); again_asked++; return 0; }
	if (last_n) { assert(last_n == n && !memcmp(last_, d, n)); last_n = 0; say_again = false; }
	if (st == FRESH) { assert(n == 4 && !memcmp(d, clock_, 4)); answer(15, 0x28, 0); st = CLOCKED; return 0; }
	if (d[0] == 0x20 && d[1] == 0) { assert(st == CLOCKED); out((uint8_t[]){ 0x40, 0, 3, 0, 0x10, 1 }, 6, 2); st = RESET; return 0; }
	if (d[0] == 0x20 && d[1] == 1) { assert(st == RESET && n == 3); out((uint8_t[]){ 0x40, 1, 20, 0, 2, 14, 2, 0, 3, 0x80, 0x81, 0x82, 1, 255, 1, 255, 255, 0, 14, 0x45, 0, 9, 2 }, 23, 2); st = IDLE; return 0; }
	assert(st >= IDLE);
	if (d[0] == 0x21 && d[1] == 0) { assert(st == IDLE && d[2] == 1 + 3 * d[3]); answer(1, 0, 0); return 0; }
	if (d[0] == 0x20 && d[1] == 2) { assert(st == IDLE); out((uint8_t[]){ 0x40, 2, 2, 0, 0 }, 5, 1); return 0; }
	if (d[0] == 0x21 && d[1] == 3) {
		rounds++; if (st != IDLE) { answer(1, 3, 6); return 0; }
		listens = d[3]; assert(listens >= 1 && listens <= 3 && d[2] == 1 + 2 * listens);
		for (unsigned i = 0; i < listens; i++) listen[i] = d[4 + 2 * i], assert(d[5 + 2 * i] == 1);
		answer(1, 3, 0); st = LOOK; next_round = ms + 5; return 0;
	}
	if (d[0] == 0x21 && d[1] == 6) {
		const uint8_t how = d[3];
		if (st == IDLE || (how == 1 && st != ACTIVE)) { answer(1, 6, 6); return 0; }
		answer(1, 6, 0);
		if (st == ACTIVE) out((uint8_t[]){ 0x61, 6, 2, how, 0 }, 5, 3);
		if (st == ACTIVE) act = -1;
		st = how == 0 ? IDLE : how == 1 ? SELECT : LOOK; next_round = ms + 5; return 0;
	}
	if (d[0] == 0x21 && d[1] == 4) {
		if (st != SELECT || d[3] == 0 || d[3] > cards) { answer(1, 4, 6); return 0; }
		struct card *c = &card[d[3] - 1]; assert(d[4] == protocol(c) && d[5] == (c->what == T4 ? 2 : 1)); answer(1, 4, 0);
		if (!hears(c)) out((uint8_t[]){ 0x60, 7, 1, 0xa1 }, 4, 10); else switch_on(d[3] - 1, 5);
		return 0;
	}
	assert((d[0] & 0xef) == 0 && d[1] == 0);        /* data */
	if (st != ACTIVE) return 0;
	assert(credits > 0 && d[2] <= payload); credits--;
	memcpy(in_ + in_n, d + 3, d[2]); in_n += d[2];
	if (!credits_none) { out((uint8_t[]){ 0x60, 6, 3, 1, 0, 1 }, 6, 1); credits++; }
	if ((d[0] & 0x10) == 0) { to_card(); in_n = 0; }
	return 0;
}
static int chip_receive(void *ctx, uint8_t *d)
{
	(void)ctx; assert(power_); if (dead) return -1;
	if (qh == qt || q[qh % 64].at > ms) return 0;
	const unsigned n = q[qh % 64].n; memcpy(d, q[qh++ % 64].d, n); return (int)n;
}
static int chip_wait(void *ctx, unsigned most)
{
	(void)ctx; assert(power_); if (dead) return -1;
	for (unsigned i = 0;; i++) { if (qh != qt && q[qh % 64].at <= ms) return 1; if (i >= most) return 0; pass(1); }
}
static uint64_t chip_now(void *ctx) { (void)ctx; return ms; }

/* ---- the library's part, and nfcd's ---- */
static int held; static bool woken; static unsigned lines; static char line[120];
static void lock(void *c, bool l) { (void)c, (void)l; assert(!held); held = 1; }
static void unlock(void *c) { (void)c; assert(held); held = 0; }
static void wake(void *c) { (void)c; assert(!held); woken = true; }
static int on(void *c, struct nci_port *p) { (void)c; assert(held && !power_); if (no_start) return -1; power_ = true, powers++, st = FRESH, qh = qt = 0, act = -1; last_n = 0; ms += 50;
	*p = (struct nci_port){ .send = chip_send, .receive = chip_receive, .wait = chip_wait, .now_ms = chip_now }; return 0; }
static void off(void *c) { (void)c; assert(held && power_); power_ = false; st = OFF; }
static void word(const char *f, long a, long b) { lines++; snprintf(line, sizeof line, f, a, b); }
static const struct nd_host host = { 0, lock, unlock, wake, on, off, word };
static struct nd d; static struct nd_told told[8]; static unsigned told_n, tells;
static void tell(void *ctx, struct nd_told *t, uint32_t n, bool drop) { assert(ctx == &told && !held && !drop && n <= 5); memcpy(told, t, n * sizeof *t); told_n = n; tells++; }
/* the looking thread for so long: how many times something was told of */
static unsigned run(unsigned some)
{
	const unsigned was = tells; const uint64_t end = ms + some; unsigned turns = 0;
	while (ms < end) { turns++; assert(turns < 100000); if (!nd_turn(&d)) { if (woken) { woken = false; continue; } pass(5); } }
	return tells - was;
}
static unsigned seed_ = 1; static unsigned rnd(unsigned n) { seed_ = seed_ * 1103515245u + 12345u; return (seed_ >> 16) % n; }
static uint8_t text[4000];
static void begin(bool background)
{
	memset(card, 0, sizeof card); cards = 0; for (unsigned i = 0; i < sizeof text; i++) text[i] = (uint8_t)(i * 7 + (i >> 8) + 1);
	st = OFF, power_ = false, trailer = dead = no_start = say_again = silent_loss = link_loss = credits_none = never_last = false; payload = 255; hang_after = 0, qh = qt = 0;
	woken = false, tells = told_n = orders = rounds = 0;
	nd_begin(&d, &host, background); nd_listen(&d, tell, &told);
}
static struct card *t2(unsigned length, unsigned skip)
{
	struct card *c = &card[cards++]; c->what = T2, c->here = true, c->uid_n = 7; memcpy(c->uid, "\4\x11\x22\x33\x44\x55\x66", 7); c->uid[6] = (uint8_t)cards; c->atqa[0] = 0x44;
	c->size = 924; memcpy(c->mem + 12, "\xe1\x10\x6d\0", 4); unsigned at = 16; while (skip--) c->mem[at++] = 0;
	c->mem[at++] = 3; if (length > 254) c->mem[at++] = 255, c->mem[at++] = (uint8_t)(length >> 8); c->mem[at++] = (uint8_t)length;
	memcpy(c->mem + at, text, length); c->mem[at + length] = 0xfe; return c;
}
static struct card *t4t(unsigned length, bool b, bool old)
{
	struct card *c = &card[cards++]; c->what = T4, c->here = true, c->b = b, c->old = old; c->uid_n = 7; memcpy(c->uid, "\4\xa1\xa2\xa3\xa4\xa5\xa6", 7); c->uid[1] = (uint8_t)cards;
	c->sak = 0x20, c->atqa[0] = 0x44, c->atqa[1] = 3; memcpy(c->ats, "\x75\x77\x81\x02\x80", 5); c->ats_n = 5; c->le = 59;
	memcpy(c->cc, "\0\x0f\x20\0\x3b\0\x34\4\6\xe1\4\x0f\xa0\0\0", 15); if (old) c->cc[2] = 0x10;
	c->file_n = 4000; c->file[0] = (uint8_t)(length >> 8), c->file[1] = (uint8_t)length; memcpy(c->file + 2, text, length); return c;
}
static struct card *t5t(unsigned length, unsigned block, unsigned size, bool several)
{
	struct card *c = &card[cards++]; c->what = T5, c->here = true; c->uid_n = 8; memcpy(c->uid, "\1\2\3\4\5\x24\2\xe0", 8); c->uid[0] = (uint8_t)cards; c->size = size, c->block = block, c->several = several;
	const unsigned eighths = (size - 8) / 8; unsigned at = 4; c->mem[1] = 0x40, c->mem[3] = several;
	if (eighths > 255) c->mem[0] = 0xe2, c->mem[6] = (uint8_t)(eighths >> 8), c->mem[7] = (uint8_t)eighths, at = 8; else c->mem[0] = 0xe1, c->mem[2] = (uint8_t)eighths;
	c->mem[at++] = 3; if (length > 254) c->mem[at++] = 255, c->mem[at++] = (uint8_t)(length >> 8); c->mem[at++] = (uint8_t)length;
	memcpy(c->mem + at, text, length); c->mem[at + length] = 0xfe; return c;
}
static uint8_t got[33000];
/* nfcd's way with a message */
static int message(unsigned i, unsigned length)
{
	struct nd_ndef n; struct nd_told t; uint32_t l = 77;
	int e = nd_connect(&d, told[i].handle, &t); if (e) return e;
	assert(t.handle == told[i].handle && t.kind == told[i].kind && t.uid_length == told[i].uid_length && !memcmp(t.uid, told[i].uid, 16));
	if ((e = nd_check(&d, told[i].handle, &n)) != 0) return e;
	assert(n.length == length && n.room >= n.length && n.readable == 1 && n.writable == 0);
	memset(got, 0xcc, sizeof got);
	if ((e = nd_read(&d, told[i].handle, got, (uint32_t)n.length, &l)) != 0) return e;
	assert(l == length && !memcmp(got, text, length) && got[length] == 0xcc);
	return nd_disconnect(&d, told[i].handle, false);
}
static void once(unsigned length)
{
	assert(nd_who(&d, ND_APP) && run(1000) == 1 && told_n == 1);
	const int e = message(0, length); if (e) printf("message: %d\n", e); assert(e == 0);
	assert(run(2000) == 0);                         /* it was told of: not again before somebody asks */
	assert(nd_again(&d) && run(1000) == 1 && told_n == 1 && message(0, length) == 0);
	assert(nd_who(&d, ND_NOBODY) && !power_ && st == OFF && run(500) == 0);
}
int main(void)
{
	uint8_t a[300]; uint32_t l, k; struct nd_ndef n; struct nd_told t;
	/* type 2 */
	begin(false); t2(100, 0); once(100);
	assert(told[0].kind == 4 && told[0].uid_length == 7 && !memcmp(told[0].uid, "\4\x11\x22\x33\x44\x55\1", 7) && told[0].a.atqa[0] == 0x44 && told[0].a.sak == 0 && powers == 1);
	begin(false); t2(700, 3); once(700);
	begin(false); t2(0, 0); once(0);
	begin(false); t2(254, 0); trailer = true; once(254);
	/* bytes in the middle that are the tag's own: where its locks are (block 40, 4 bytes) and some of its own (block 50, 8) */
	{ begin(false); struct card *c = t2(0, 0); uint8_t *m = c->mem + 16; memcpy(m, "\1\3\xa0\x20\x44\2\3\xc8\x08\x04\3\xff\1\x2c", 14);     /* pages of 16: 10 x 16 = 160; 12 x 16 + 8 = 200 */
	  unsigned at = 30; for (unsigned i = 0; i < 300; i++) { while ((at >= 160 && at < 164) || (at >= 200 && at < 208)) c->mem[at++] = 0x99; c->mem[at++] = text[i]; } once(300); }
	/* none on it: E1 and nothing, not E1 at all, a message longer than the tag, the end before a message */
	{ begin(false); struct card *c = t2(10, 0); assert(nd_who(&d, ND_APP) && run(1000) == 1);
	  c->mem[16] = 0xfe; assert(message(0, 10) == ND_NO_MESSAGE && nd_check(&d, told[0].handle, &n) == ND_NO_MESSAGE && n.readable == 0 && n.length == 0);
	  c->mem[16] = 0; memset(c->mem + 16, 0, 900); assert(message(0, 10) == ND_NO_MESSAGE);
	  c->mem[16] = 3, c->mem[17] = 0xff, c->mem[18] = 0x20; assert(message(0, 10) == ND_TAG_ERROR);
	  c->mem[12] = 0; assert(message(0, 10) == ND_NO_MESSAGE);
	  memcpy(c->mem + 12, "\xe1\x10\xff\0", 4); c->mem[16] = 0x55, c->mem[17] = 0xff, c->mem[18] = 3; c->size = 64;  /* it ends before it says: it goes to sleep, and is woken */
	  const unsigned w = c->woken; const int e = message(0, 10); assert(e == ND_NO_MESSAGE || e == ND_TAG_ERROR); c->size = 924; assert(nd_present(&d, told[0].handle) == 0 && c->woken >= w); }
	/* type 4: a long message in pieces both ways, the old kind, type B, an empty one, one not for everybody */
	begin(false); payload = 40; t4t(3000, false, false); once(3000); assert(told[0].kind == 1 && told[0].variant == 2 && told[0].a.sak == 0x20 && told[0].a.history_length == 1 && told[0].a.history[0] == 0x80 && told[0].a.guard == 1);
	begin(false); t4t(500, false, true); once(500);
	begin(false); t4t(120, true, false); once(120); assert(told[0].kind == 2 && told[0].variant == 1 && told[0].uid_length == 11 && !memcmp(told[0].uid, "\4\1\xa2\xa3\1", 5));
	begin(false); t4t(0, false, false); once(0);
	{ begin(false); struct card *c = t4t(10, false, false); c->cc[13] = 0x80; assert(nd_who(&d, ND_APP) && run(1000) == 1 && message(0, 10) == ND_NO_MESSAGE); }
	/* type 5: blocks of 4 and 8, one and several at once, several promised and refused, more than 256 of them; with and without a byte after the tag's */
	for (int with = 0; with < 2; with++) {
		begin(false); trailer = with; t5t(200, 4, 512, false); once(200); assert(told[0].kind == 5 && told[0].uid_length == 8 && told[0].uid[7] == 0xe0 && told[0].uid[0] == 1);
		begin(false); trailer = with; t5t(230, 8, 256, true); once(230);
		begin(false); trailer = with; t5t(300, 4, 1024, true)->no_several = true; once(300);
		begin(false); trailer = with; t5t(3500, 4, 8192, true); once(3500);
	}
	/* raw messages, as an app sends them */
	begin(false); t2(5, 0); assert(nd_who(&d, ND_APP) && run(1000) == 1);
	assert(nd_card(&d, told[0].handle, &k) == 0 && k == ND_CARD_ULTRALIGHT);
	assert(nd_transceive(&d, told[0].handle, (uint8_t *)"\x30\3", 2, a, 300, &l, 0.1) == 0 && l == 16 && a[0] == 0xe1);
	assert(nd_transceive(&d, told[0].handle, (uint8_t *)"\xa2\x20\1\2\3\4", 6, a, 300, &l, 0.1) == 0 && l == 1 && a[0] == 0x0a && card[0].mem[130] == 3);
	assert(nd_transceive(&d, told[0].handle, (uint8_t *)"\x30\3", 2, a, 15, &l, 0.1) == ND_TAG_ERROR && l == 0);
	assert(nd_transceive(&d, told[0].handle, a, 0, a, 300, &l, 0.1) == ND_WRONG_QUESTION && nd_transceive(&d, told[0].handle, a, 70000, a, 300, &l, 0.1) == ND_WRONG_QUESTION);
	begin(false); t2(5, 0)->uid[0] = 5; assert(nd_who(&d, ND_APP) && run(1000) == 1 && nd_card(&d, told[0].handle, &k) == 0 && k == ND_CARD_NOT_KNOWN);
	begin(false); t4t(5, false, false); assert(nd_who(&d, ND_APP) && run(1000) == 1 && nd_card(&d, told[0].handle, &k) == 0 && k == ND_CARD_DESFIRE);
	{ /* a card chosen on before forgets it when it is connected anew, and only then */
	  const unsigned w = card[0].woken; assert(nd_connect(&d, told[0].handle, &t) == 0 && card[0].woken == w + 1 && card[0].app == 0);
	  assert(nd_transceive(&d, told[0].handle, (uint8_t *)"\0\xa4\4\0\7\xd2\x76\0\0\x85\1\1", 12, a, 300, &l, 5) == 0 && l == 2 && a[0] == 0x90 && card[0].app == 1);
	  assert(nd_present(&d, told[0].handle) == 0 && card[0].app == 1 && card[0].woken == w + 1);
	  assert(nd_connect(&d, told[0].handle, &t) == 0 && card[0].app == 0 && nd_connect(&d, told[0].handle, NULL) == 0 && card[0].woken == w + 2); }
	begin(false); t4t(5, false, false)->ats[4] = 0x55; assert(nd_who(&d, ND_APP) && run(1000) == 1 && nd_card(&d, told[0].handle, &k) == 0 && k == ND_CARD_OTHER_ISO && card[0].asked == 0);
	begin(false); trailer = true; t5t(5, 4, 64, false); assert(nd_who(&d, ND_APP) && run(1000) == 1);
	{ uint8_t ask[11] = { 0x22, 0x20 }; memcpy(ask + 2, told[0].uid, 8); assert(nd_transceive(&d, told[0].handle, ask, 11, a, 300, &l, 0.1) == 0 && l == 5 && a[0] == 0 && a[1] == 0xe1);
	  ask[10] = 200; assert(nd_transceive(&d, told[0].handle, ask, 11, a, 300, &l, 0.1) == 0 && l == 2 && a[0] == 1 && a[1] == 0x10); }
	/* two at once: both told of; each is read, in any order, more than once */
	begin(false); t2(50, 0); t4t(80, false, false); assert(nd_who(&d, ND_APP) && run(1000) == 1 && told_n == 2);
	assert(message(1, 80) == 0 && message(0, 50) == 0 && message(1, 80) == 0 && message(0, 50) == 0);
	begin(false); t2(50, 0); t5t(80, 4, 256, true); never_last = true; assert(nd_who(&d, ND_APP) && run(3000) == 1 && told_n == 2 && message(1, 80) == 0 && message(0, 50) == 0);
	/* not iOS's: never told of, and the radio rests in between */
	{ begin(false); struct card *c = t2(5, 0); c->what = CLASSIC, c->sak = 8; assert(nd_who(&d, ND_APP)); rf_on_ms = 0; assert(run(10000) == 0 && rounds < 40 && rf_on_ms < 5000); c->here = false; t5t(20, 4, 128, false); assert(run(1500) == 1 && message(0, 20) == 0); }
	/* what is not asked for is not looked for */
	begin(false); t5t(20, 4, 128, false); nd_kinds(&d, ND_POLL_A | ND_POLL_B | 16); assert(nd_who(&d, ND_APP) && run(1500) == 0 && listens == 2); nd_kinds(&d, 15); assert(run(1500) == 1 && message(0, 20) == 0);
	begin(false); t2(20, 0); nd_kinds(&d, ND_POLL_F); assert(nd_who(&d, ND_APP)); rf_on_ms = 0; assert(run(1500) == 0 && rf_on_ms == 0);
	/* it goes away: before it is connected, while it is read (told by the chip, or not at all), and comes back */
	for (int how = 0; how < 3; how++) {
		begin(false); silent_loss = how == 1; link_loss = how == 2; struct card *c = t4t(3000, false, false); assert(nd_who(&d, ND_APP) && run(1000) == 1);
		c->leaves_after = 9; assert(message(0, 3000) == ND_GONE && nd_present(&d, told[0].handle) == ND_GONE && nd_connect(&d, told[0].handle, &t) == ND_GONE);
		assert(run(1000) == 0); nd_again(&d); assert(run(2000) == 0); c->here = true, c->leaves_after = 0; assert(run(1000) == 1 && message(0, 3000) == 0);
		c->here = false; assert(nd_present(&d, told[0].handle) == ND_GONE);
	}
	/* the handle of a tag of before is good for nothing */
	{ begin(false); t2(20, 0); assert(nd_who(&d, ND_APP) && run(1000) == 1); void *old = told[0].handle; nd_again(&d); assert(run(1000) == 1 && old != told[0].handle);
	  assert(nd_connect(&d, old, &t) == ND_GONE && nd_check(&d, old, &n) == ND_GONE && nd_read(&d, old, got, 9, &l) == ND_GONE && l == 0 && nd_present(&d, old) == ND_GONE && nd_transceive(&d, old, a, 2, a, 9, &l, 1) == ND_GONE);
	  assert(nd_connect(&d, NULL, &t) == ND_NO_TAG && nd_disconnect(&d, old, true) == 0 && message(0, 20) == 0); }
	/* read, and not told of again before it went: however long it lies there; the radio rests meanwhile */
	{ begin(false); struct card *c = t2(20, 0); assert(nd_who(&d, ND_APP) && run(1000) == 1 && message(0, 20) == 0 && nd_disconnect(&d, told[0].handle, true) == 0);
	  rf_on_ms = 0; assert(run(20000) == 0 && rf_on_ms < 8000); c->here = false; assert(run(2500) == 0); c->here = true; assert(run(1000) == 1 && message(0, 20) == 0);
	  /* another one beside it is told of alone */
	  assert(nd_disconnect(&d, told[0].handle, true) == 0); t5t(30, 4, 128, false); assert(run(2000) == 1 && told_n == 1 && told[0].kind == 5 && message(0, 30) == 0); }
	/* an answer that comes when nobody waits any more is not taken for the next one's */
	{ begin(false); struct card *c = t2(20, 0); assert(nd_who(&d, ND_APP) && run(1000) == 1); c->slow = 400;
	  assert(nd_transceive(&d, told[0].handle, (uint8_t *)"\x30\4", 2, a, 300, &l, 0.1) == ND_GONE);
	  assert(nd_transceive(&d, told[0].handle, (uint8_t *)"\x30\3", 2, a, 300, &l, 1.0) == 0 && l == 16 && a[0] == 0xe1); }
	/* the chip: does not start; hangs while it looks; dies while a tag is read; wants the last message again; is out of credits */
	begin(false); t2(20, 0); no_start = true; assert(!nd_who(&d, ND_APP) && !power_ && run(500) == 0 && !nd_try(&d)); no_start = false; assert(nd_try(&d) && !power_ && nd_who(&d, ND_APP) && run(1000) == 1);
	begin(false); hang_after = 3; { const uint64_t was = ms; assert(!nd_who(&d, ND_APP) && !power_ && ms - was < 3000); }
	begin(false); t2(20, 0); assert(nd_who(&d, ND_APP) && run(1000) == 1); dead = true; powers = 0; assert(message(0, 20) == ND_GONE && powers <= 2 && !power_ && run(5000) == 0 && powers <= 3 && !power_); dead = false; assert(nd_who(&d, ND_APP) && run(1000) == 1 && message(0, 20) == 0);
	begin(false); assert(nd_who(&d, ND_APP)); hang_after = orders + 1; powers = 0; { const uint64_t was = ms; assert(run(20000) == 0 && powers <= 4 && !power_ && ms - was < 21000 && lines > 0 && strstr(line, "lost")); }
	begin(false); t2(20, 0); assert(nd_who(&d, ND_APP)); again_asked = 0; say_again = true; assert(run(1500) == 1 && again_asked == 1 && message(0, 20) == 0);
	begin(false); payload = 10; t4t(20, false, false); assert(nd_who(&d, ND_APP) && run(1000) == 1); credits_none = true; { const uint64_t was = ms; assert(message(0, 20) == ND_GONE && ms - was < 8000); }
	/* who may look for tags: iOS by itself only when it was allowed to; nobody, the end: off */
	begin(false); t2(20, 0); assert(!nd_who(&d, ND_BACKGROUND) && !power_ && run(1000) == 0);
	begin(true); t2(20, 0); assert(nd_who(&d, ND_BACKGROUND) && power_ && run(1000) == 1 && message(0, 20) == 0); nd_end(&d); assert(!power_ && run(1000) == 0);
	begin(true); t2(20, 0); assert(nd_who(&d, ND_SEVERAL) && run(1000) == 1 && nd_who(&d, ND_NOBODY) && !power_ && nd_who(&d, ND_NOBODY) && message(0, 20) == ND_GONE);
	/* nonsense on a tag, and from the chip: always an answer, always within some seconds, never past the end of anything */
	for (unsigned r = 0; r < 400; r++) {
		seed_ = r + 1; begin(false); struct card *c = r % 3 == 0 ? t2(200, rnd(9)) : r % 3 == 1 ? t4t(200, false, false) : t5t(200, rnd(2) ? 4 : 8, 512, rnd(2));
		for (unsigned i = 0, m = 1 + rnd(12); i < m; i++) { if (c->what == T4) { if (rnd(3)) c->cc[rnd(15)] = (uint8_t)rnd(256); else c->file[rnd(2)] = (uint8_t)rnd(256); c->le = 255; } else c->mem[(c->what == T2 ? 12 : 0) + rnd(30)] = (uint8_t)rnd(256); }
		assert(nd_who(&d, ND_APP) && run(1000) == 1); const uint64_t was = ms;
		const int e = nd_check(&d, told[0].handle, &n);
		if (e == 0) { assert(n.length <= NDEF_MOST && n.length <= n.room); memset(got, 0xcc, sizeof got); assert(nd_read(&d, told[0].handle, got, (uint32_t)n.length, &l) >= 0 && l <= n.length && got[n.length] == 0xcc); }
		assert(ms - was < 120000);
	}
	for (unsigned r = 0; r < 600; r++) {
		seed_ = 5000 + r; begin(false); struct card *c = r % 2 ? t2(60, 0) : t4t(60, false, false); assert(nd_who(&d, ND_APP)); (void)c;
		for (unsigned i = 0; i < 12; i++) {
			uint8_t m[258]; const unsigned x = rnd(24); m[0] = (uint8_t)(rnd(4) ? 0x60 | rnd(2) : rnd(256)), m[1] = (uint8_t)rnd(9), m[2] = (uint8_t)x; for (unsigned j = 0; j < x; j++) m[3 + j] = (uint8_t)(rnd(3) ? rnd(12) : rnd(256));
			if (qt - qh < 40) out(m, 3 + x, rnd(30));
			(void)run(100 + rnd(200)); if (told_n) { (void)nd_check(&d, told[0].handle, &n); (void)nd_present(&d, told[0].handle); (void)nd_connect(&d, told[0].handle, &t); }
			if (rnd(4) == 0) nd_again(&d);
		}
		assert(nd_who(&d, ND_NOBODY) && !power_);
	}
	puts("ok");
	return 0;
}
'''
SOURCES = {n: (DIR / n).read_text(encoding='utf-8') for n in ('nci.h', 'nci.c', 'ndef.h', 'ndef.c', 'nfcd_driver.h', 'nfcd_driver.c')}

def once(text, a, b):
    assert text.count(a) == 1, (text.count(a), a)
    return text.replace(a, b)

def ok(tmp, name, sources):
    d = tmp / name; d.mkdir()
    for n, t in sources.items():
        (d / n).write_text(t, encoding='utf-8')
    (d / 'check.c').write_text(HARNESS, encoding='utf-8')
    subprocess.run(['clang', '-std=c11', '-g', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-variable', '-Wno-tautological-constant-out-of-range-compare',
                    '-fsanitize=address,undefined', '-I', str(d),
                    str(d / 'check.c'), '-o', str(d / 'check')], check=True)
    try:
        r = subprocess.run([str(d / 'check')], capture_output=True, text=True, timeout=300)
    except subprocess.TimeoutExpired:
        return False, 'it never ended'
    return r.returncode == 0 and r.stdout.strip().endswith('ok'), r.stdout + r.stderr

BROKEN = (
    ('the clock is not told', 'nci.c', '	int e = order(n, MAKER, 0x28, &clock, 1);\n', '	int e = NCI_OK; (void)clock;\n'),
    ('a piece sent without a credit', 'nci.c', '		while (n->credits == 0) {', '		while (n->credits == 0 && ms == 0) {'),
    ('the byte of how it went taken for the tag\'s', 'nci.c', 'const bool extra = n->active.technology != NCI_V || ', 'const bool extra = '),
    ('a byte after a type 5 tag\'s answer not noticed', 'nci.c', 'n->trailer = (d[0] & 1) != 0 ? got == 3 : (got & 1) == 0;', 'n->trailer = false;'),
    ('a late answer taken for the next one\'s', 'nci.c', '		n->stale = true;                /* its answer', '		;                /* its answer'),
    ('the last message not said again', 'nci.c', '			(void)n->port.send(n->port.ctx, n->last, n->last_length);\n', ''),
    ('the second of two tags not waited for', 'nci.c', '	n->more = p[4 + p[3]] == 2;', '	n->more = false;'),
    ('more tags waited for without an end', 'nci.c', '++n->unfinished >= UNFINISHED', '++n->unfinished >= 1000000'),
    ('what the chip says in between never read', 'nfcd_driver.c', 'if (nci_wait(&d->chip, left > TURN_MS ? TURN_MS : (unsigned)left) == NCI_WIRE) {', 'if (d->chip.port.wait(d->chip.port.ctx, 50) < 0) {'),
    ('the tag\'s own bytes taken for the message\'s', 'ndef.c', '			if (at >= p->holes[i].at && at < p->holes[i].at + p->holes[i].length) {', '			if (false) {'),
    ('a message longer than the tag', 'ndef.c', 'return length > room || length > NDEF_MOST ? NCI_NONSENSE : NCI_OK;', 'return NCI_OK;'),
    ('blocks asked for across a sector', 'ndef.c', '		count = count > 32 - first % 32 ? 32 - first % 32 : count;\n', ''),
    ('several blocks, though the tag refused', 'ndef.c', 'if (got == NCI_REFUSED && count > 1) {', 'if (false) {'),
    ('an old card asked as a new one', 'ndef.c', '			how = version == 0 ? 0x0c : 0;', '			how = 0x0c;'),
    ('more at once than the card gives', 'ndef.c', 'most == 0 ? 15 : most > 250 ? 250 : most', '250'),
    ('told of again while it lies there', 'nfcd_driver.c', 'if (d->leaving && nci_same_tag(&d->chip.tag[i], &d->left)) {', 'if (false) {'),
    ('never told of again', 'nfcd_driver.c', '	if (d->leaving && !d->held && now(d) - d->left_ms > GONE_MS) {', '	if (false) {'),
    ('the chip left on when nobody asks', 'nfcd_driver.c', '			d->found = d->messages = 0;\n		}\n		shut(d);\n', '			d->found = d->messages = 0;\n		}\n'),
    ('a MIFARE Classic told of', 'nfcd_driver.c', '	return t->protocol == NCI_T2T || ', '	return true || t->protocol == NCI_T2T || '),
    ('the handle of an old tag taken', 'nfcd_driver.c', 'h >> 8 == (d->turn & 0xffffff) && ', ''),
    ('a card not switched on afresh', 'nfcd_driver.c', '(afresh && d->used && c->active.protocol == NCI_ISO_DEP)', '(afresh && false)'),
    ('a card forgets in the middle', 'nfcd_driver.c', '(afresh && d->used && ', '((afresh || true) && d->used && '),
    ('iOS looks by itself without leave', 'nfcd_driver.c', '(who == ND_BACKGROUND && d->background)', 'who == ND_BACKGROUND'),
    ('the looking thread told with the lock held', 'nfcd_driver.c', '		lost(d);\n		d->poke = true;\n', '		lost(d);\n		d->host.wake(d->host.ctx);\n'),
    ('no rest for the radio', 'nfcd_driver.c', '#define AGAIN_MS        250u', '#define AGAIN_MS        0u'),
    ('a chip that hangs not noticed', 'nfcd_driver.c', '#define ANEW_MS         10000u', '#define ANEW_MS         100000000u'),
    ('started for ever', 'nfcd_driver.c', 'if (++d->lost >= LOST_MOST || !start(d)) {', 'if (!start(d) && ++d->lost > 100) {'),
    ('a type 2 tag told as a plain one', 'nfcd_driver.c', 't->protocol == NCI_ISO_DEP ? 1 : 4;', '1;'),
    ('it says it could write', 'nfcd_driver.c', '.writable = 0 };', '.writable = 1 };'),
)

# ---- the library ----
NAMES = '''ClearAutomaticMultiTagPollingState Close ConfigureAutomaticMultiTagPolling ConfigureExpressFelicaEntry ConfigureReaderModeRFForTransitPartner
ContinuousWave CopyAndClearAssertion CopySEIDFromFDR CopySMBLog CrashNFCC DisableHeadlessModeMiniNV DumpLPMDebugLog DumpSPMIEventLog EnableAntiRelay
EnableAutomaticRFOverride EnableFelicaTxEndPatternV2 EnableGreenCarThreshold EnableHeadlessModeMiniNV EnableHeadlessTestMode EnableSMBLogging
EnableSPMIEventLogging GetBootMeasurements GetControllerInfo GetFactoryPage GetFlashWriteCounter GetHeadlessModeFlags GetMultiTagState GetOSUpdateLog
GetPowerCounter GetRFState GetSWIOTemperature GetSecureElementInfo GetUniqueFDRKey GetUnlockRequestInfo HCISoftReset ISO15693SetDataRate IsHostWakeCapable
LoadStack Open PreventReset PrintPageEraseCounter RFSettingsCopy RFSettingsPushSetting RFSettingsReadSetting ReadATETrimVersion ReadDieID
ReadPageEraseCounter RedactLogging RemoteDevCheckNdef RemoteDevCheckPresence RemoteDevConnect RemoteDevDisconnect RemoteDevFormatNdef RemoteDevGetMiFareInfo
RemoteDevReadNdef RemoteDevReceive RemoteDevReceiveAsync RemoteDevSend RemoteDevWriteLockNdef RemoteDevWriteNdef RemoteDeviceFelicaTransceive
RemoteDeviceIso14443Transceive RemoteDeviceIso15693Transceive RestartDiscovery SecureElementGetAttackCounterLog SecureElementGetPresenceOfAttackLog
SecureElementTransceive SendMFGCommand SetCallback SetChipscope SetConfiguration SetExpressConfig SetFelicaSystemCode SetHeadlessMode SetPollingConfig
SetPollingProfile SetRFState SetReaderModeDynamicBBA SetSecureElementAlwaysOn SetSecureElementPower SetTemporaryPollingPeriod SetTypeATagDataRate
SimulateCrash SupportsSecureTimersInOFF ToggleGPIO TriggerCoreDump TriggerDelayedWake UnloadStack'''.split()
assert len(NAMES) == 88         # and CreateErrorCode, which is Apple's still

with tempfile.TemporaryDirectory(prefix='b2l-nfc-reader-') as tmp:
    tmp = Path(tmp)
    good, text = ok(tmp, 'whole', SOURCES)
    assert good, text
    for i, (what, where, a, b) in enumerate(BROKEN):
        assert not ok(tmp, f'broken{i}', {**SOURCES, where: once(SOURCES[where], a, b)})[0], what
library = (DIR / 'b2l-nfc.c').read_text(encoding='utf-8')
assert sorted(re.findall(r'^ANSWERED_BY\(NFDriver(\w+), \w+\)$', library, re.M)) == sorted(NAMES)
stub = lambda name: re.findall(r'\b_(NF\w+)', (DIR / name).read_text(encoding='utf-8'))
assert stub('libPN548_API.tbd') == sorted('NFDriver' + n for n in NAMES)
assert stub('libnfshared.tbd') == ['NFDataCreateWithBytes', 'NFProductHasNFCRadio', 'NFProductSupportsNFCReader'] and all(n in library for n in stub('libnfshared.tbd'))
script = (ROOT / 'scripts/build-gpu-library.py').read_text(encoding='utf-8')
assert all(f"'{f.name}'" in script for f in DIR.iterdir() if f.suffix in ('.c', '.tbd'))
KERN = ROOT / 'xnu-overlay/bsd/kern'
seed, paths, policy = [(KERN / n).read_text(encoding='utf-8') for n in ('b2l_userspace_seed.h', 'b2l_device_paths.h', 'b2l_amfi_constraint.h')]
assert 'if(b2l_nfc_reads()&&!b2l_nfc_ready){' in seed and 'if (!strcmp(path, "/usr/libexec/nfcd")) return B2L_DEVICE_NFCD;' in paths
assert 'which == B2L_DEVICE_NFCD ? b2l_nfc_is_ready() :' in policy and '!b2l_nfc_is_ready()) return B2L_DEVICE_NONE;' in policy
print(f'tags read with the NFC chip: {len(BROKEN)} readers broken on purpose caught, {len(NAMES)} functions answered: PASS')
