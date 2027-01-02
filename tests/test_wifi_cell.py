#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 182: the trial of Apple's direct link, apart from the chip (xnu-overlay/osfmk/arm64/b2l_wifi_cell.h as it is).

What we say of ourselves is laid out as the specification has it (read back here by a reader written from it, not by ours), its clock
goes on as a master's does, and its head is the one the firmware's "actframe" takes. What others say: counted, kept once for each, and
believed only if the whole frame is as known; cut short, made longer or changed at random, nothing beyond it is read and nothing of it is
taken. Then the file broken in each way that matters."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = (ROOT / 'xnu-overlay/osfmk/arm64/b2l_wifi_cell.h').read_text(encoding='utf-8').replace('\r\n', '\n')
SRC = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "b2l_wifi_cell.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); exit(1); } } while (0)
static const uint8_t me[6] = { 2, 0x11, 0x22, 0x33, 0x44, 0x55 }, she[6] = { 6, 1, 2, 3, 4, 5 };
static unsigned le(const uint8_t *p, unsigned n) { unsigned v = 0; while (n--) v = v << 8 | p[n]; return v; }
/* the specification's reader: a record by its type, and how long it is */
static const uint8_t *record(const uint8_t *f, unsigned n, unsigned type, unsigned *length, unsigned *place)
{
	unsigned at = 16, i = 0;
	for (; at + 3 <= n; at += 3 + le(f + at + 1, 2), i++) if (f[at] == type) { *length = le(f + at + 1, 2); *place = i; NEED(at + 3 + *length <= n); return f + at + 3; }
	return 0;
}
/* the event as the firmware gives it, in a piece of memory no longer than itself */
static uint8_t *event(int version, int with_head, const uint8_t from[6], int rssi, const uint8_t *f, unsigned n, unsigned *length)
{
	const unsigned head = version == 1 ? 16 : 24, all = 72 + head + (with_head ? 24 : 0) + n, data = all - 72;
	uint8_t *p = calloc(1, all), *d = p + 72;
	NEED(p); p[24 + 7] = 75; p[24 + 22] = (uint8_t)(data >> 8); p[24 + 23] = (uint8_t)data; memcpy(p + 48, from, 6);
	d[1] = (uint8_t)version; uint8_t *r = d + (version == 1 ? 4 : 8); const uint32_t v = (uint32_t)rssi; r[0] = (uint8_t)(v >> 24); r[1] = (uint8_t)(v >> 16); r[2] = (uint8_t)(v >> 8); r[3] = (uint8_t)v;
	if (with_head) { d[head] = 0xd0; memcpy(d + head + 10, from, 6); }
	if (n) memcpy(p + all - n, f, n);
	*length = all; return p;
}
static int hear(struct b2l_cell *c, int version, int with_head, const uint8_t from[6], int rssi, const uint8_t *f, unsigned n)
{
	unsigned all; uint8_t *p = event(version, with_head, from, rssi, f, n, &all); const int r = b2l_cell_event(c, p, all); free(p); return r;
}
static unsigned seed = 7; static unsigned any(void) { seed = seed * 1103515245u + 12345u; return seed >> 8; }

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define WATCHED " (memory watched)"
#endif
#endif
#ifndef WATCHED
#define WATCHED ""
#endif
int main(void)
{
	static const struct { unsigned channel, spec, class_, map; } on[3] = { { 6, 0x1006, 0x51, 1 }, { 44, 0xd02c, 0x80, 2 }, { 149, 0xd095, 0x80, 4 } };
	uint8_t f[B2L_CELL_FRAME_MOST + 8]; unsigned length = 0, place = 0; const uint8_t *v;

	for (unsigned c = 0; c < 256; c++) { int known = c == 6 || c == 44 || c == 149; NEED(!b2l_cell_chanspec(c) == !known); if (!known) NEED(b2l_cell_frame(f, sizeof(f), me, c, 0, 0, "IT") == 0); }
	NEED(b2l_cell_frame(f, B2L_CELL_FRAME_MOST - 1, me, 44, 0, 1, "IT") == 0);
	for (unsigned i = 0; i < 3; i++) for (int mif = 0; mif < 2; mif++) {
		const uint64_t now = 5000000000ull + i * 777; const uint64_t tu = now / 1024;
		memset(f, 0xee, sizeof(f)); const unsigned n = b2l_cell_frame(f, B2L_CELL_FRAME_MOST, me, on[i].channel, now, mif, "IT");
		NEED(n > 200 && n <= B2L_CELL_FRAME_MOST && f[n] == 0xee); NEED(b2l_cell_chanspec(on[i].channel) == on[i].spec);
		static const uint8_t head[6] = { 127, 0, 0x17, 0xf2, 8, 0x10 }; NEED(!memcmp(f, head, 6) && f[6] == (mif ? 3 : 0) && f[7] == 0 && le(f + 8, 4) == (uint32_t)now && le(f + 12, 4) == (uint32_t)now);
		static const uint8_t order[9] = { 4, 5, 18, 24, 6, 7, 16, 12, 21 }; unsigned at = 0;
		for (unsigned k = 0; k < 9; k++) { if (order[k] == 16 && !mif) { NEED(!record(f, n, 16, &length, &place)); continue; } NEED(record(f, n, order[k], &length, &place) && place == at); at++; }
		v = record(f, n, 4, &length, &place); NEED(length == 33 + 38 + 2 && v[0] == on[i].channel && le(v + 1, 2) == 64 - tu % 64 && v[3] == on[i].channel && v[4] == 0 && le(v + 5, 2) == 16 && le(v + 7, 2) == 110 && le(v + 9, 2) == 0x1800);
		NEED(le(v + 11, 2) == 16 && le(v + 13, 2) == 16 && le(v + 15, 2) == 16 - tu % 16 && le(v + 17, 4) == 0x03030303 && !memcmp(v + 21, me, 6) && v[27] == 4 && v[28] == 0 && le(v + 29, 2) == (tu / 16) % 65536 && le(v + 31, 2) == 0);
		const uint8_t *s = v + 33; for (int turn = 0; turn < 2; turn++) { NEED(s[0] == 15 && s[1] == 3 && s[2] == 0 && s[3] == 3 && le(s + 4, 2) == 0xffff); for (int k = 0; k < 16; k++) NEED(s[6 + 2 * k] == on[i].channel && s[7 + 2 * k] == on[i].class_); s = record(f, n, 18, &length, &place); NEED(length == 41); }
		v = record(f, n, 5, &length, &place); NEED(length == 21 && le(v, 4) == 0 && !memcmp(v + 5, me, 6) && le(v + 11, 4) == B2L_CELL_METRIC && le(v + 15, 4) == B2L_CELL_METRIC);
		v = record(f, n, 24, &length, &place); NEED(length == 40 && !memcmp(v, me, 6) && !memcmp(v + 6, me, 6) && le(v + 12, 4) == B2L_CELL_COUNTER && le(v + 16, 4) == 0 && le(v + 20, 4) == B2L_CELL_METRIC && le(v + 24, 4) == B2L_CELL_METRIC && le(v + 28, 4) == 0 && le(v + 32, 4) == 0 && le(v + 36, 4) == B2L_CELL_COUNTER);
		v = record(f, n, 6, &length, &place); NEED(length == 9); for (int k = 0; k < 9; k++) NEED(v[k] == 0);
		v = record(f, n, 7, &length, &place); NEED(length == 8 && v[5] == 0xff && v[6] == 0 && v[7] == 0);
		v = record(f, n, 12, &length, &place); NEED(length == 13 && le(v, 2) == 0x304 && v[2] == 'I' && v[3] == 'T' && v[4] == 0 && le(v + 5, 2) == on[i].map && !memcmp(v + 7, me, 6));
		v = record(f, n, 21, &length, &place); NEED(length == 2 && v[0] >= 0x10 && v[1] == 2);
		if (mif) { v = record(f, n, 16, &length, &place); NEED(length == 4 + v[1] && v[0] == 3 && v[2 + v[1]] == 0xc0 && v[3 + v[1]] == 0x0c); }
	}
	/* the clock: a window every 16384 us, a slot of four, and what is left of each goes down */
	for (uint64_t t = 0; t < 2000000; t += 997) { const unsigned n = b2l_cell_frame(f, sizeof(f), me, 6, t, 0, "IT"); v = record(f, n, 4, &length, &place); const unsigned left = le(v + 1, 2), window = le(v + 15, 2); NEED(left >= 1 && left <= 64 && window >= 1 && window <= 16 && (left - window) % 16 == 0 && le(v + 29, 2) == t / 16384 && (le(v + 29, 2) % 4) == (64 - left) / 16); }

	/* the head "actframe" takes */
	uint8_t h[B2L_CELL_ACTION_HEAD + 1]; h[B2L_CELL_ACTION_HEAD] = 0xee; b2l_cell_action_head(h, 44, 100, 0x01020304, 250); NEED(h[B2L_CELL_ACTION_HEAD] == 0xee);
	NEED(le(h, 2) == 2 && le(h + 2, 2) == 302 && le(h + 4, 4) == 0xd02c && le(h + 8, 4) == 100 && !memcmp(h + 12, b2l_cell_bssid, 6) && le(h + 18, 2) == 0 && le(h + 20, 2) == 0 && le(h + 22, 2) == 282 && le(h + 24, 2) == 32);
	for (int k = 26; k < 32; k++) NEED(h[k] == 0xff); NEED(le(h + 32, 4) == 0x01020304); for (int k = 36; k < 50; k++) NEED(h[k] == 0); NEED(le(h + 50, 2) == 250);

	/* another's frames, in both of the firmware's forms, with and without the 802.11 head */
	struct b2l_cell c; memset(&c, 0, sizeof(c)); memcpy(c.self, me, 6); c.channel = 44;
	unsigned n = b2l_cell_frame(f, sizeof(f), she, 44, 123456, 0, "IT");
	for (int version = 1; version <= 2; version++) for (int head = 0; head < 2; head++) NEED(hear(&c, version, head, she, -60 + version, f, n) == 1);
	NEED(c.action == 4 && c.psf == 4 && c.mif == 0 && c.peers == 1 && c.peer[0].frames == 4 && c.peer[0].rssi == -58 && c.peer[0].slots == 16 && c.peer[0].device == 2 && !c.peer[0].follows && c.peer[0].metric == B2L_CELL_METRIC && !memcmp(c.peer[0].address, she, 6));
	/* she takes us for her master, and is elsewhere half of the time */
	n = b2l_cell_frame(f, sizeof(f), she, 44, 123456, 1, "IT"); uint8_t *w = (uint8_t *)(uintptr_t)record(f, n, 24, &length, &place); memcpy(w, me, 6); w[20] = 0x0a; w[21] = 2; w = (uint8_t *)(uintptr_t)record(f, n, 18, &length, &place); for (int k = 0; k < 8; k++) w[6 + 4 * k] = 149;
	NEED(hear(&c, 1, 0, she, -70, f, n) == 1 && c.mif == 1 && c.peer[0].mif == 1 && c.peer[0].follows && c.peer[0].slots == 8 && c.peer[0].metric == 522 && c.peer[0].rssi == -58);
	/* one or two zeroes at the end are well, three or another byte are not */
	f[n] = f[n + 1] = f[n + 2] = 0; NEED(hear(&c, 1, 0, she, -70, f, n + 1) == 1 && hear(&c, 1, 0, she, -70, f, n + 2) == 1); f[n + 1] = 1; NEED(hear(&c, 1, 0, she, -70, f, n + 2) == -1 && c.malformed == 1); f[n] = 0;
	/* a list of slots in the two older forms, and one that is not known */
	static const uint8_t simple[22] = { 15, 0, 0, 3, 255, 255, 44, 44, 6, 149, 44 }, odd[40] = { 15, 2, 0, 3 }; uint8_t legacy[38] = { 15, 1, 0, 3 }; for (int k = 0; k < 16; k++) { legacy[6 + 2 * k] = 44; legacy[7 + 2 * k] = k < 5 ? 44 : 6; }
	NEED(b2l_cell_slots_on(simple, 22, 44) == 3 && b2l_cell_slots_on(simple, 21, 44) == -1 && b2l_cell_slots_on(legacy, 38, 44) == 5 && b2l_cell_slots_on(legacy, 37, 44) == -1 && b2l_cell_slots_on(odd, 40, 44) == -1 && b2l_cell_slots_on(simple, 5, 44) == -1 && b2l_cell_slots_on(simple, 0, 44) == -1);
	/* a record too short for what it should say says nothing: the bytes after it are another's */
	{ struct b2l_cell d; memset(&d, 0, sizeof(d)); memcpy(d.self, me, 6); d.channel = 44; uint8_t x[sizeof(f)]; const unsigned n = b2l_cell_frame(x, sizeof(x), she, 44, 123456, 0, "IT");
	  w = (uint8_t *)(uintptr_t)record(x, n, 24, &length, &place); memcpy(w, me, 6); w[-2] = 10; w[10] = 0xee; w[11] = 27; w[12] = 0;
	  w = (uint8_t *)(uintptr_t)record(x, n, 21, &length, &place); NEED(w + 2 == x + n); w[-2] = 1;
	  NEED(hear(&d, 1, 0, she, -50, x, n - 1) == 1 && d.peers == 1 && !d.peer[0].follows && d.peer[0].metric == 0 && d.peer[0].version == 0 && d.peer[0].device == 0); }
	/* not Apple's: counted, nothing kept */
	{ const unsigned peers = c.peers; uint8_t x[40]; memcpy(x, f, 40); x[3] = 0xf3; NEED(hear(&c, 1, 0, me, -40, x, 40) == 0 && c.others == 1); x[3] = 0xf2; x[4] = 9; NEED(hear(&c, 1, 0, me, -40, x, 40) == 0); x[4] = 8; x[6] = 7; NEED(hear(&c, 1, 0, me, -40, x, 40) == -1); NEED(hear(&c, 1, 0, me, -40, x, 4) == 0 && hear(&c, 3, 0, me, -40, f, n) == -1 && c.peers == peers); }
	/* cut short anywhere: at the end of a record it is a shorter frame, elsewhere nothing of it is believed */
	n = b2l_cell_frame(f, sizeof(f), she, 44, 999999, 1, "IT"); unsigned whole = 0;
	for (unsigned k = 0; k < n; k++) { struct b2l_cell d; memset(&d, 0, sizeof(d)); memcpy(d.self, me, 6); d.channel = 44; const int r = hear(&d, 2, 0, she, -50, f, k); whole += r == 1; NEED(r == 1 ? d.peers == 1 : d.peers == 0 && d.psf + d.mif == 0); } NEED(whole >= 9 && whole < 30);
	for (unsigned all = 0; all < 100; all++) { uint8_t *p = calloc(1, all ? all : 1); NEED(p); struct b2l_cell d; memset(&d, 0, sizeof(d)); if (all > 47) { p[24 + 22] = 0xff; p[24 + 23] = 0xff; } if (all > 73) p[73] = 1; if (all >= 72) NEED(b2l_cell_event(&d, p, all) == -1 && d.malformed == 1); else if (all >= 1) NEED(b2l_cell_event(&d, p, all) == -1); free(p); }
	for (int turn = 0; turn < 60000; turn++) { uint8_t x[sizeof(f)]; memcpy(x, f, n); for (unsigned k = any() % 6 + 1; k--; ) x[any() % n] = (uint8_t)any(); struct b2l_cell d; memset(&d, 0, sizeof(d)); d.channel = 44; const unsigned m = any() % 3 ? n : any() % n; const int r = hear(&d, 1 + (int)(any() % 2), (int)(any() % 2), she, -50, x, m); NEED(d.action == 1 && d.peers <= 1 && (r == 1) == (d.peers == 1) && (!d.peers || d.peer[0].slots <= 16)); }
	/* more stations than there is room for */
	memset(&c, 0, sizeof(c)); c.channel = 44; for (unsigned k = 0; k < 40; k++) { const uint8_t who[6] = { 2, 2, 2, 2, 2, (uint8_t)(k % 20) }; NEED(hear(&c, 1, 0, who, -50, f, n) == 1); } NEED(c.peers == B2L_CELL_PEERS && c.crowd == 2 * (20 - B2L_CELL_PEERS) && c.mif == 40 && c.peer[3].frames == 2);
	puts("Apple's direct link, what is said and heard: ok" WATCHED); return 0;
}
"""


def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = pathlib.Path(d)
        (d / 'b2l_wifi_cell.h').write_text(header, encoding='utf-8')
        (d / 't.c').write_text(SRC, encoding='utf-8')
        subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wno-unused-function', '-fsanitize=address,undefined', '-fno-sanitize-recover=all', '-I', str(d), str(d / 't.c'), '-o', str(d / 't')], check=True)
        return subprocess.run([str(d / 't')], capture_output=True, text=True, timeout=60)


r = run(HEADER)
assert r.returncode == 0, r.stdout + r.stderr
print(r.stdout.strip())
# (reading past the end and then refusing the frame: only a compiler that watches the memory sees it)
missed = []
watched = 'memory watched' in r.stdout
for old, new in [
    ('0xd000u | channel', '0xc000u | channel'),
    ("(uint32_t)(64 - tu % 64)", "(uint32_t)(tu % 64)"),
    ("(uint32_t)(16 - tu % 16)", "(uint32_t)(tu % 16)"),
    ("(uint32_t)(tu / 16)", "(uint32_t)(tu / 64)"),
    ('(uint32_t)(end - record - 3)', '(uint32_t)(end - record)'),
    ("channel <= 14 ? 0x51 : 0x80", "0x80"),
    ("*p++ = mif ? 3 : 0;\n    *p++ = 0;", "*p++ = 0;\n    *p++ = 0;"),
    ('channel == 6 ? 1 : channel == 44 ? 2 : 4', '7'),
    ('b2l_cell_put(h + 22, 32 + frame_bytes, 2);', 'b2l_cell_put(h + 22, frame_bytes, 2);'),
    ('b2l_cell_put(h + 2, B2L_CELL_ACTION_HEAD + frame_bytes, 2);', 'b2l_cell_put(h + 2, frame_bytes, 2);'),
    ('memset(h + 26, 0xff, 6);', ''),
    *([("if (length > bytes - at - 3) break;", "")] if watched else []),
    ("type == 24 && length >= 24", "type == 24"),
    ("type == 21 && length >= 2", "type == 21"),
    ("!memcmp(v, c->self, 6);", "!memcmp(v + 6, c->self, 6);"),
    ("+ (v[1] == 1)]", "]"),
    ("|| bytes < 6 + 16 * each) return -1;", ") return -1;"),
    ("f[at] == 0 && bytes - at < 3", "bytes - at < 3"),
    ("if (rssi > now.rssi) now.rssi = rssi;", "now.rssi = rssi;"),
    ("if (k == B2L_CELL_PEERS) {", "if (k == B2L_CELL_PEERS + 1) {"),
    ("|| bytes > length - 72 ||", "||"),
    ("version == 2 ? 24 : 0", "24"),
    ("d + (version == 1 ? 4 : 8)", "d + 4"),
    ("bytes > 24 + 5 && ", "false && "),
]:
    assert HEADER.count(old) == 1, (HEADER.count(old), old)
    text = HEADER.replace(old, new).replace('false && d[0]', '0 && d[0]')
    if run(text).returncode == 0:
        missed.append(old)
assert not missed, 'not noticed: ' + ' | '.join(missed)
print('broken in each way that matters: noticed')
