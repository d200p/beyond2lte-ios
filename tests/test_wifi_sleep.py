#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 164: the radio's whole chip asleep in the dark (b2l_wifi_sleep.h), against a function of the test's own that loses its
configuration on the way back from D3hot, takes a while, may refuse, or be gone. Then the filter's bytes against frames, and
the count of what went wrong. Then the header broken in each way that matters. The driver around it: tests/test_wifi_gen1.py."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_sleep.h"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_wifi_sleep.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)

static uint32_t reg[0x400 / 4], was[0x400 / 4];
static unsigned state, ms, woke_at, wrong, keeps, gone, refuses, slow, no_pme;
static uint32_t rd(void *c, uint32_t at)
{
	(void)c;
	wrong += at % 4 != 0 || at >= 0x400;
	if (gone || (state == 0 && ms < woke_at)) { return UINT32_MAX; }
	return at == 0x4c ? (reg[0x4c / 4] & ~3u) | state : reg[at / 4];
}
static void wr(void *c, uint32_t at, uint32_t v)
{
	(void)c;
	if (gone) { return; }
	wrong += state == 3 && at != 0x4c;                      /* asleep it takes its power state and nothing else */
	wrong += (at == 0xbc || at == 0xb4 || at == 0x04) && v >> 16 != 0;      /* status bits taken away */
	if (at != 0x4c) {
		if (at == 0x04 && (v & 6u) == 6u) { wrong += reg[0x10 / 4] != was[0x10 / 4] || reg[0x80 / 4] != was[0x80 / 4]; }
		reg[at / 4] = v | (at == 0xbc || at == 0xb4 || at == 0x04 ? was[at / 4] & 0xffff0000u : 0);
		return;
	}
	if ((v & 3u) == 3u && !refuses) {
		wrong += (reg[1] & 4u) != 0;                    /* it could still write the phone's memory */
		wrong += ((v & 0x100u) != 0) == (no_pme != 0);
		state = 3;
	} else if ((v & 3u) == 0 && state == 3) {
		state = 0;
		woke_at = ms + slow;
		if (!keeps) {
			for (unsigned i = 1; i < 0x400 / 4; i++) { if (i != 0x34 / 4 && i != 0x48 / 4 && i != 0x58 / 4 && i != 0xac / 4) { reg[i] = i == 1 ? 0x00100000u : 0; } }
		}
	}
	reg[0x4c / 4] = v & 0xffffu;
}
static void wait(void *c, unsigned n) { (void)c; ms += n; }
static const struct b2l_ws_io io = { 0, rd, wr, wait };
static struct b2l_ws w;

static void fresh(void)
{
	memset(reg, 0, sizeof(reg)); memset(&w, 0, sizeof(w));
	state = ms = woke_at = keeps = gone = refuses = no_pme = 0; slow = 3;
	reg[0] = B2L_WS_CHIP; reg[1] = 0x00100006; reg[0x10 / 4] = 0x14400004; reg[0x18 / 4] = 0x14800004; reg[0x34 / 4] = 0x58;
	reg[0x58 / 4] = 0x00804805; reg[0x48 / 4] = 0x4803ac01; reg[0x80 / 4] = 0x18002000; reg[0xac / 4] = 0x00020010;
	reg[0xb4 / 4] = 0x00102037; reg[0xbc / 4] = 0x10110148; reg[0xd4 / 4] = 0x409; reg[0x1b4 / 4] = 0x10031003; reg[0x248 / 4] = 0x40a00b0f; reg[0x24c / 4] = 0x69;
	memcpy(was, reg, sizeof(was));
	w.power = (uint16_t)b2l_ws_find(&io);
}
static int same(void)
{
	for (unsigned i = 0; i < 0x400 / 4; i++) { if (i != 0x4c / 4 && reg[i] != was[i]) { printf("%x: %x for %x\n", i * 4, reg[i], was[i]); return 0; } }
	return 1;
}
static int passes(unsigned n, const uint8_t ip[4], const uint8_t *f, unsigned len)
{
	uint8_t v[B2L_WS_FILTER_ROOM];
	const unsigned bytes = b2l_ws_filter(n, ip, v), at = v[12], size = v[16];
	if (bytes != 20 + 2 * size || bytes > sizeof(v) || v[0] != 164 + n || v[4] || v[8] || at + size > len) { return 0; }
	for (unsigned i = 0; i < size; i++) { if ((f[at + i] & v[20 + i]) != v[20 + size + i]) { return 0; } }
	return 1;
}
static int any(const uint8_t ip[4], const uint8_t *f, unsigned len) { return passes(0, ip, f, len) | passes(1, ip, f, len) << 1 | passes(2, ip, f, len) << 2; }

int main(void)
{
	fresh(); NEED(w.power == 0x4c);
	fresh(); reg[0] = 0x449114e4; NEED(b2l_ws_find(&io) == 0);
	fresh(); reg[0x58 / 4] = 0x00005805; NEED(b2l_ws_find(&io) == 0);        /* a list that goes round */
	fresh(); state = 3; NEED(b2l_ws_find(&io) == 0);

	for (keeps = 0; keeps < 2; keeps++) {
		for (unsigned n = 0; n < 4; n++) {
			const unsigned k = keeps; fresh(); keeps = k; no_pme = n & 1; slow = n * 7;
			if (no_pme) { reg[0x48 / 4] = was[0x48 / 4] = 0x0803ac01; }
			for (unsigned night = 0; night < 3; night++) {
				NEED(b2l_ws_down(&w, &io) == 1 && w.down && state == 3 && wrong == 0);
				ms += 5000;
				NEED(b2l_ws_up(&w, &io) == 1 && !w.down && state == 0 && wrong == 0 && same() && !(reg[0x4c / 4] & 0x103));
				NEED(w.lost_registers == (keeps ? 0 : 9));
			}
		}
	}
	fresh(); NEED(b2l_ws_up(&w, &io) == 1 && ms == 0);
	fresh(); refuses = 1; NEED(b2l_ws_down(&w, &io) == 0 && !w.down && same() && wrong == 0);
	fresh(); gone = 1; NEED(b2l_ws_down(&w, &io) == -1);
	fresh(); NEED(b2l_ws_down(&w, &io) == 1); gone = 1; NEED(b2l_ws_up(&w, &io) == 0 && w.down);

	/* the filter */
	static const uint8_t ip[4] = { 192, 0, 2, 7 };
	uint8_t f[64] = { 0x02, 1, 2, 3, 4, 5 };
	NEED(any(ip, f, 60) == 1);
	memset(f, 0xff, 6); f[12] = 8; f[13] = 6; f[38] = 192; f[40] = 2; f[41] = 7; NEED(any(ip, f, 42) == 2);
	f[41] = 8; NEED(any(ip, f, 42) == 0);                                     /* for somebody else */
	f[41] = 7; f[13] = 0; NEED(any(ip, f, 60) == 0);
	static const uint8_t near[6] = { 0x33, 0x33, 0xff, 1, 2, 3 }, mdns4[6] = { 1, 0, 0x5e, 0, 0, 0xfb }, mdns6[6] = { 0x33, 0x33, 0, 0, 0, 0xfb };
	memset(f, 0, 64); memcpy(f, near, 6); NEED(any(ip, f, 60) == 4);
	memcpy(f, mdns4, 6); NEED(any(ip, f, 60) == 0);
	memcpy(f, mdns6, 6); NEED(any(ip, f, 60) == 0);

	/* what is counted */
	fresh(); NEED(b2l_ws_most(&w) == B2L_WS_FIRST_MS);
	for (unsigned i = 0; i + 1 < B2L_WS_TRIAL; i++) { NEED(!b2l_ws_ended(&w, 10000, B2L_WS_BY_CLOCK, 0)); }
	w.pin = 1; NEED(b2l_ws_most(&w) == B2L_WS_FIRST_MS); w.pin = 0;
	NEED(b2l_ws_ended(&w, 900, B2L_WS_BY_CHIP, 1) && w.answer == B2L_WS_IN_FORCE && b2l_ws_most(&w) == B2L_WS_MOST_MS);
	NEED(!b2l_ws_ended(&w, 10000, B2L_WS_BY_CLOCK, 0) && w.times == B2L_WS_TRIAL + 1 && w.asleep_ms == 60900 && w.by[B2L_WS_BY_CLOCK] == B2L_WS_TRIAL);
	NEED(!b2l_ws_ended(&w, 5000, B2L_WS_BY_FRAMES, 9) && w.fails == 0);       /* an answer to a frame of ours */
	NEED(!b2l_ws_ended(&w, 10000, B2L_WS_BY_CLOCK, 2) && w.fails == 1);
	NEED(!b2l_ws_failed(&w) && b2l_ws_ended(&w, 10000, B2L_WS_BY_CLOCK, 1) && w.answer == B2L_WS_REFUSED);
	fresh(); w.fails = 2; for (unsigned i = 0; i < 64; i++) { (void)b2l_ws_ended(&w, 10000, B2L_WS_BY_CHIP, 1); } NEED(w.fails == 0);
	puts("the radio's chip asleep: ok");
	return 0;
}
"""


def run(text):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / HEADER.name).write_text(text)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, timeout=60)


header = HEADER.read_text()
r = run(header)
assert r.returncode == 0, r.stdout + r.stderr
for what, old, new in [
    ("any chip", "io->read(io->ctx, 0) != B2L_WS_CHIP) {\n\t\treturn 0;", "0) {\n\t\treturn 0;"),
    ("a list without an end", "n < 16 && at", "n < 1 && at"),
    ("a register not kept", "0xd4, 0x1b4,", "0xd4,"),
    ("memory before its place", "0x0c, 0x10, 0x14,", "0x04, 0x10, 0x14,"),
    ("status bits taken away", "at == 0x04 || at == 0xb4 || at == 0xbc ? was & 0xffffu : was", "at == 0 ? 0 : was"),
    ("it still writes the phone's memory", "& 0xffffu & ~4u);", "& 0xffffu);"),
    ("the chip not waited for", "tries < 10", "tries < 1"),
    ("PME left on", "& ~0x103u) | 0x8000u", "& ~0x3u) | 0x8000u"),
    ("a refusal not seen", "if (state != UINT32_MAX && (state & 3u) == 3u) {", "if (state != UINT32_MAX) {"),
    ("a silent pin forgiven", "if (why == B2L_WS_BY_CLOCK && frames != 0) {", "if (why == B2L_WS_BY_CLOCK && frames > 99) {"),
    ("ARP for everybody", "\t\t\tmask[26 + i] = 0xff;\n", "\t\t\tmask[26 + i] = 0;\n"),
    ("every group", "mask[0] = mask[1] = mask[2] = 0xff;", "mask[0] = mask[1] = 0xff;"),
]:
    assert header.count(old) == 1, what
    assert run(header.replace(old, new)).returncode != 0, "not noticed: " + what

driver = (ROOT / "xnu-overlay/osfmk/arm64/b2l_wifi_diag.c").read_text()
battery = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LBattery.cpp").read_text()
assert battery.index("b2l_try_begin(B2L_WIFI_MARK_PATH)") < battery.index("b2l_wifi_sleep_asked = 1;")
# between D3hot and D0 nothing but its configuration may be touched
nap = driver[driver.index("\nwifi_nap(struct wifi_region"):]
nap = nap[nap.index("if (down > 0) {"):nap.index("up = down >= 0 && b2l_ws_up(w, &io)")]
for touches in ("wifi_bp_", "wifi_tcm_", "wifi_ring_view", "wifi_join_", "regions[10]", "wifi_host_view"):
    assert touches not in nap, touches
assert driver.count("wifi_nap(regions,") == 1
assert "python3 tests/test_wifi_sleep.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
print(r.stdout.strip())
