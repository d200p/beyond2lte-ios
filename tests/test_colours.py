#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: Night Shift, True Tone, colour filters and "reduce white point" (b2l_colours.h) against a block of the test's own that does
with a picture what the display controller's does: ten bits of eight, a curve to light, the matrix, a curve back, the lower bits gone.
The curves against sRGB's formula; the matrix against floating point; the order of the writes; a block that is gone or forgot. Then the
code broken in each way that matters, and that it is reached with the lock held, at each wake, and by iOS's two methods."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"

def light(v): return v / 12.92 if v <= 0.04045 else ((v + 0.055) / 1.055) ** 2.4
def value(v): return 12.92 * v if v <= 0.0031308 else 1.055 * v ** (1 / 2.4) - 0.055
def matrix(m, rgb):
    l = [light(c / 255) for c in rgb]
    return [round(255 * value(min(1, max(0, sum(m[3 * r + k] * l[k] for k in range(3)))))) for r in range(3)]

WARM = [1, 0, 0, 0, .8, 0, 0, 0, .55]                                   # a night light
ADAPT = [1.02, .03, -.01, .01, .94, .02, 0, .01, .7]                    # a white seen in another light
GREY = [.2126, .7152, .0722] * 3
SWAP = [0, 1, 0, 0, 0, 1, 1, 0, 0]                                      # what comes out red was green, green was blue, blue was red
CASES = [(m, rgb, matrix(m, rgb)) for m in (WARM, ADAPT, GREY, SWAP) for rgb in ((255, 255, 255), (200, 100, 50), (12, 90, 240), (128, 128, 128), (3, 2, 1), (0, 0, 0))]
fix = lambda m: ", ".join("%dll" % round(v * 2 ** 32) for v in m)
DATA = "static const struct { int64_t m[9]; unsigned in[3], out[3]; } cases[] = {\n" + "".join(
    "\t{ { %s }, { %d, %d, %d }, { %d, %d, %d } },\n" % ((fix(m),) + rgb + tuple(out)) for m, rgb, out in CASES) + "};\n"

HALF = [.525 if i % 4 == 0 else 0 for i in range(9)]
PARTS = "static const struct { unsigned in[3], out[3]; } parts[] = { " + ", ".join("{ { %d, %d, %d }, { %d, %d, %d } }" % (rgb + tuple(matrix(HALF, rgb)))
    for rgb in ((255, 255, 255), (200, 100, 50), (12, 90, 240), (0, 0, 0))) + " };\n"

SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_colours.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
""" + DATA + r"""
static uint32_t cm[0x1000 / 4], channel, writes, bad; static bool dead, deaf;
static uint32_t get(void *o, bool c, uint32_t at) { (void)o; if (dead) return UINT32_MAX; if (c) { if (at) bad++; return channel; } return cm[at / 4]; }
static void put(void *o, bool c, uint32_t at, uint32_t v)
{
	(void)o; writes++;
	if (dead || deaf) return;
	if (c) { if (at || (v ^ channel) != 0x800) bad++; channel = v; return; }
	if (at > 0x210 || (at & 3)) bad++;
	if (at >= 4 && (at < 0x184 || at >= 0x198) && (cm[0] & 1)) bad++;               /* the curves only with the block off */
	if (at == 0 && (v & 1) && (!cm[0x210 / 4] || !cm[4 / 4] || !cm[0x20c / 4] || !(channel & 0x800))) bad++;
	cm[at / 4] = v;
}
static const struct b2l_cm_io io = { 0, get, put };
static double line(const unsigned *x, const unsigned *y, unsigned n, double at)
{
	if (at <= x[0]) return y[0] * at / x[0];
	for (unsigned i = 1; i < n; i++) if (at <= x[i]) return y[i - 1] + ((double)y[i] - y[i - 1]) * (at - x[i - 1]) / ((double)x[i] - x[i - 1]);
	return y[n - 1];
}
static void picture(const unsigned in[3], unsigned out[3])
{
	unsigned x[64], y[64], u[30], v[30]; double l[3];
	if (!(cm[0] & 1) || !(channel & 0x800)) { memcpy(out, in, 12); return; }
	if (cm[0] != 0xe1) bad++;
	for (unsigned i = 0; i < 64; i++) { x[i] = cm[(4 + 4 * (i / 2)) / 4] >> (i & 1 ? 16 : 0) & 0xffff; y[i] = cm[(0x84 + 4 * i) / 4]; }
	for (unsigned i = 0; i < 30; i++) { u[i] = cm[(0x198 + 4 * (i / 2)) / 4] >> (i & 1 ? 16 : 0) & 0xffff; v[i] = cm[(0x1d4 + 4 * (i / 2)) / 4] >> (i & 1 ? 16 : 0) & 0xffff; }
	for (unsigned c = 0; c < 3; c++) l[c] = (unsigned)line(x, y, 64, (in[c] << 2 | in[c] >> 6) / 4.0);
	for (unsigned r = 0; r < 3; r++) {
		double s = 0;
		for (unsigned c = 0; c < 3; c++) { const unsigned n = 3 * r + c; s += l[c] * (int16_t)(cm[(0x184 + 4 * (n / 2)) / 4] >> (n & 1 ? 16 : 0)) / 16384.0; }
		s = s < 0 ? 0 : s > 16384 ? 16384 : s;
		const unsigned o = (unsigned)line(u, v, 30, s / 4) >> 4;
		out[r] = o > 255 ? 255 : o;
	}
}
static int near(unsigned a, unsigned b, unsigned by) { return a > b ? a - b <= by : b - a <= by; }
static const int64_t same[9] = { B2L_COLOUR_ONE, 0, 0, 0, B2L_COLOUR_ONE, 0, 0, 0, B2L_COLOUR_ONE };
static void record(uint8_t r[136], const int64_t m[9], int64_t before, int64_t behind)
{
	int64_t w[15] = { 0 }; memset(r, 0, 136); memcpy(w + 3, m, 72); w[1] = before; w[14] = behind; memcpy(r + 8, w, 120); r[128] = 2;
}
int main(void)
{
	struct b2l_colours c; unsigned out[3];
	memset(&c, 0, sizeof(c)); channel = 0x708;
	NEED(b2l_colours_put(&c, &io) == 0 && !writes);                          /* nobody asked: nothing written */
	/* on with "as it comes": every value is itself */
	c.has_light = true; memcpy(c.light, same, 72);
	NEED(b2l_colours_put(&c, &io) == 1 && !bad && channel == 0xf08);
	for (unsigned v = 0; v < 256; v++) { const unsigned in[3] = { v, 255 - v, v / 2 }; picture(in, out); NEED(!memcmp(in, out, 12)); }
	writes = 0; NEED(b2l_colours_put(&c, &io) == 0 && !writes);
	NEED(b2l_colour_same(same) && !b2l_colour_same(cases[0].m) && b2l_colour_sane(cases[0].m));
	for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		memcpy(c.light, cases[i].m, 72); writes = 0;
		NEED(b2l_colours_put(&c, &io) == (i % 6 == 0) && writes <= 5 && !bad);
		picture(cases[i].in, out);
		for (unsigned k = 0; k < 3; k++) if (!near(out[k], cases[i].out[k], cases[i].out[k] < 16 ? 2 : 1)) { printf("case %u: %u %u %u, not %u %u %u\n", i, out[0], out[1], out[2], cases[i].out[0], cases[i].out[1], cases[i].out[2]); return 1; }
	}
	/* a need and a light: grey first, then warm */
	memcpy(c.light, cases[0].m, 72); memcpy(c.need, cases[12].m, 72); c.has_need = true;
	NEED(b2l_colours_put(&c, &io) == 1); { const unsigned in[3] = { 255, 0, 0 }; picture(in, out); }
	NEED(near(out[0], 127, 1) && near(out[1], 115, 1) && near(out[2], 97, 1));
	c.has_light = false; NEED(b2l_colours_put(&c, &io) == 1); { const unsigned in[3] = { 255, 0, 0 }; picture(in, out); } NEED(near(out[0], 127, 1) && out[1] == out[0] && out[2] == out[0]);
	/* over: off with one write, and once */
	c.has_need = false; writes = 0; NEED(b2l_colours_put(&c, &io) == 1 && writes == 1 && !cm[0] && b2l_colours_put(&c, &io) == 0 && writes == 1);
	/* the controller forgot everything: all of it again */
	c.has_light = true; NEED(b2l_colours_put(&c, &io) == 1); memset(cm, 0, sizeof(cm)); channel = 0x708;
	NEED(b2l_colours_put(&c, &io) == 1 && !bad); picture(cases[1].in, out); NEED(near(out[1], cases[1].out[1], 1) && near(out[2], cases[1].out[2], 1));
	memset(cm, 0, sizeof(cm)); deaf = true; NEED(b2l_colours_put(&c, &io) == -1 && !cm[0]); deaf = false; dead = true; writes = 0; NEED(b2l_colours_put(&c, &io) == -1 && !writes); dead = false;
	/* method 69 */
	uint8_t r[136]; int64_t m[9];
	record(r, cases[6].m, 0, 0); NEED(b2l_colour_swap(r, m) && !memcmp(m, cases[6].m, 72));
	record(r, cases[6].m, B2L_COLOUR_ONE / 2, 0); NEED(!b2l_colour_swap(r, m)); record(r, cases[6].m, 0, -B2L_COLOUR_ONE); NEED(!b2l_colour_swap(r, m));
	memset(r, 0xaa, sizeof(r)); r[0] = 1; NEED(b2l_colour_swap(r, m) && b2l_colour_same(m));
	int64_t wild[9]; memcpy(wild, same, 72); wild[5] = 9 * B2L_COLOUR_ONE; NEED(!b2l_colour_sane(wild)); record(r, wild, 0, 0); NEED(!b2l_colour_swap(r, m)); wild[5] = INT64_MIN; NEED(!b2l_colour_sane(wild));
	/* numbers past what the block holds stay at its ends */
	for (unsigned i = 0; i < 9; i++) c.light[i] = i & 1 ? 3 * B2L_COLOUR_ONE : -3 * B2L_COLOUR_ONE;
	uint32_t w[5]; b2l_colour_words(&c, w); NEED(w[0] == 0x7fff8000u && w[4] == 0x8000u);
	/* round 179: a part of the light, by itself and with the two matrices: 0.525 of it is what "Reduce White Point" at a half asks */
	uint32_t less = 7;
	NEED(b2l_colour_part(65536, &less) && less == 0 && b2l_colour_part(34406, &less) && less == 31130 && b2l_colour_part(3276, &less) && less == 62260);
	less = 7; NEED(!b2l_colour_part(65537, &less) && !b2l_colour_part(3275, &less) && !b2l_colour_part(0, &less) && !b2l_colour_part(UINT64_MAX, &less) && less == 7);
	memset(&c, 0, sizeof(c)); NEED(!b2l_colours_any(&c) && b2l_colours_put(&c, &io) == 0 && !cm[0]);
	c.need_less = 31130; NEED(b2l_colours_any(&c) && b2l_colours_put(&c, &io) == 1 && (cm[0] & 1));
	for (unsigned i = 0; i < sizeof(parts) / sizeof(parts[0]); i++) { picture(parts[i].in, out); for (unsigned k = 0; k < 3; k++) NEED(near(out[k], parts[i].out[k], parts[i].out[k] < 16 ? 2 : 1)); }
	writes = 0; NEED(b2l_colours_put(&c, &io) == 0 && !writes);
	c.need_less = 0; c.light_less = 31130; NEED(b2l_colours_any(&c) && b2l_colours_put(&c, &io) == 0);      /* the same factor, whoever asks */
	c.need_less = 32768; c.light_less = 32768; c.has_light = true; memcpy(c.light, same, 72); b2l_colour_words(&c, w); NEED((w[0] & 0xffff) == 0x1000 && w[2] == 0x1000);
	c.need_less = c.light_less = 62260; for (unsigned i = 0; i < 9; i++) c.light[i] = c.need[i] = i & 1 ? -8 * B2L_COLOUR_ONE : 8 * B2L_COLOUR_ONE;
	c.has_need = true; b2l_colour_words(&c, w); NEED((int16_t)w[0] > 0 && (int16_t)w[0] < 0x2000);       /* 64 x 3 x 0.05 x 0.05: no number goes over on the way */
	c.need_less = c.light_less = 0; c.has_light = c.has_need = false; writes = 0; NEED(b2l_colours_put(&c, &io) == 1 && writes == 1 && !cm[0]);
	NEED(!bad);
	printf("ok\n");
	return 0;
}
""".replace("static uint32_t cm[", PARTS + "static uint32_t cm[", 1)

def run(header):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        (d / "b2l_colours.h").write_text(header, encoding="utf-8")
        (d / "t.c").write_text(SRC, encoding="utf-8")
        subprocess.run(["cc", "-std=gnu11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-function", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True, errors="replace", timeout=20)

head = (ARM / "b2l_colours.h").read_text(encoding="utf-8")
r = run(head)
assert r.returncode == 0 and "ok" in r.stdout, r.stdout + r.stderr
broken = [
    ("the matrix by columns", "n[3 * r + k] =", "n[3 * k + r] ="),
    ("the light before the need", "c->has_light ? c->light[3 * r + i] : i == r ? B2L_COLOUR_ONE : 0;\n\t\t\t\tconst int64_t b = c->has_need ? c->need[3 * i + k]",
     "c->has_need ? c->need[3 * r + i] : i == r ? B2L_COLOUR_ONE : 0;\n\t\t\t\tconst int64_t b = c->has_light ? c->light[3 * i + k]"),
    ("numbers that go round at the ends", "v > 0x7fff ? 0x7fff : v < -0x8000 ? -0x8000 : v", "v"),
    ("the curves with the block on", "\t\tio->put(io->owner, false, B2L_CM_ON, 0);\n\t\tio->put(io->owner, false, B2L_CM_BRIGHTER", "\t\tio->put(io->owner, false, B2L_CM_ON, 1);\n\t\tio->put(io->owner, false, B2L_CM_BRIGHTER"),
    ("the channel's other block", "io->put(io->owner, true, 0, channel | B2L_CM_CHANNEL_PICK);", ";"),
    ("a block that is not there believed", "\t\tif (io->get(io->owner, false, B2L_CM_VALUE + 4 * 29) != last) {\n\t\t\treturn -1;", "\t\tif (false) {\n\t\t\treturn -1;"),
    ("nothing added to what falls away", "17, 30, 56, 107, 207, 286, 351, 456, 543, 683, 798, 824, 850, 898, 986, 1140,", "13, 26, 52, 103, 203, 282, 347, 452, 539, 679, 794, 820, 846, 894, 982, 1136,"),
    ("something added passed over", "words[i] / (B2L_COLOUR_ONE / 1024) != 0 ||", "false ||"),
    ("written each time", "if (io->get(io->owner, false, B2L_CM_MATRIX + 4 * i) != m[i]) {", "{"),
    ("a matrix taken away kept", "m[i] = (in[0] & 1) ? (i % 4 == 0 ? B2L_COLOUR_ONE : 0) : words[3 + i];", "m[i] = words[3 + i];"),
    ("the part of the light forgotten", "(B2L_COLOUR_ALL - c->need_less)", "B2L_COLOUR_ALL"),
    ("the whole display's part forgotten", "(B2L_COLOUR_ALL - c->light_less)", "B2L_COLOUR_ALL"),
    ("a part without a matrix is nothing", "return c->has_light || c->has_need || c->light_less != 0 || c->need_less != 0;", "return c->has_light || c->has_need;"),
    ("a screen that nobody can read", "|| part < B2L_COLOUR_LEAST", ""),
    ("the part that is kept back shown", "*less = B2L_COLOUR_ALL - (uint32_t)part;", "*less = (uint32_t)part;"),
    ("never off", "\t\tio->put(io->owner, false, B2L_CM_ON, 0);\n\t\treturn 1;", "\t\treturn 1;"),
]
for name, old, new in broken:
    assert head.count(old) == 1, name
    r = run(head.replace(old, new))
    assert r.returncode != 0 or "ok" not in r.stdout, f"not caught: {name}"

fb = (ARM / "B2LFramebuffer.cpp").read_text(encoding="utf-8")
part = (ARM / "B2LColours.h").read_text(encoding="utf-8")
wake = fb[fb.index("fPanelAsleep = false;\n\t\tif (fAorWanted != 0) {"):]
assert wake.index("coloursApply()") < wake.index("firstLight()") < wake.index("holdFrames(false)"), "at each wake, before a picture"
assert "kB2LFBSetMatrix               = 55" in fb and "kB2LFBSwapSetColorMatrix      = 69" in fb
sets = part[part.index("AppleCLCD::coloursSet"):]
assert sets.index("IOLockLock(fRingLock)") < sets.index("memcpy(") < sets.index("coloursApply()") < sets.index("IOLockUnlock(fRingLock)")
apply = part[part.index("AppleCLCD::coloursApply"):part.index("AppleCLCD::coloursSet")]
assert apply.index("if (fPanelAsleep)") < apply.index("b2l_colours_put(") < apply.index("ringBeside()")
assert "B2L_DECON_UPDATE" not in part, "the request goes through ringBeside(), which counts the picture before it (tests/test_flip.py)"
assert apply.index("!b2l_colours_any(&fColours)") < apply.index("withPhysicalAddress"), "nothing looked at before it is needed"
part179 = part[part.index("AppleCLCD::coloursPart"):]
assert part179.index("fColoursWhole || !b2l_colour_part(part, &less)") < part179.index("IOLockLock(fRingLock)") < part179.index("*has = less;") < part179.index("coloursApply()") < \
    part179.index("IOLockUnlock(fRingLock)"), "a part without sense changes nothing"
assert "kB2LFBSetBrightnessCorrection = 50" in fb and "kB2LFBSetParameter            = 68" in fb
assert "!b2l_colours_any(&fColours)" in (ARM / "B2LPages.h").read_text(encoding="utf-8"), "the enlarger's channel knows of it too"
print(f"test_colours: every value comes back as itself, {len(CASES)} colours right, {len(broken)} broken variants noticed: PASS")
