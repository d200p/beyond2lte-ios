#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 149: what the phone does less of in the dark. The measures one after the other (b2l_dark.h) on readings of the test's
own (round 161: with a cable in too, what an earlier start has proven at once), and the clocks that stop by themselves
(b2l_clock_gates.h) on registers of its own: nothing in a block without power is touched, no bit beside the ones meant,
nothing written that was there. Then both broken in each way that matters."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_dark.h"
#include "b2l_clock_gates.h"
#include "b2l_domains.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)

static struct { uint32_t at, value; } regs[128];
static unsigned count, writes, wrong;
static uint32_t on, sticks;
static uint32_t *reg(uint32_t at)
{
	for (unsigned i = 0; i < count; i++) { if (regs[i].at == at) { return &regs[i].value; } }
	assert(count < 128); regs[count].at = at; regs[count].value = 0x5a5a5a5au & ~B2L_CLOCK_UNIT_STOPS;
	return &regs[count++].value;
}
/* the block an address is in: what stands at the start of a block's megabyte */
static bool powered(uint32_t at)
{
	static const struct { uint32_t from, to; const char *name; } blocks[] = { { 0x19000000, 0x19100000, "display" },
	    { 0x18400000, 0x18600000, "g3d" }, { 0x17000000, 0x17100000, "isppre" }, { 0x18800000, 0x18900000, "mfc" },
	    { 0x18c00000, 0x18f00000, "audio" }, { 0x15500000, 0x15600000, "vts" }, { 0x17900000, 0x17a00000, "npu0" },
	    { 0x17a00000, 0x17b00000, "npu1" }, { 0x17c00000, 0x17e00000, "dspm" }, { 0x17f00000, 0x18000000, "dsps" },
	    { 0x17700000, 0x17800000, "isphq" }, { 0x17400000, 0x17600000, "isplp" }, { 0x17600000, 0x17700000, "vra2" },
	    { 0x18000000, 0x18100000, "iva" }, { 0x18a00000, 0x18c00000, "g2d" }, { 0x10a00000, 0x10d00000, "fsys0a" } };
	for (unsigned i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
		if (at < blocks[i].from || at >= blocks[i].to) { continue; }
		for (unsigned d = 0; d < B2L_DOMAINS_COUNT; d++) { if (!strcmp(b2l_domains[d].name, blocks[i].name)) { return on >> d & 1; } }
		assert(0);
	}
	return true;
}
static uint32_t rd(void *c, uint32_t at) { (void)c; wrong += !powered(at) || at % 4; return *reg(at); }
static void wr(void *c, uint32_t at, uint32_t v)
{
	const struct b2l_gate *g = 0;
	(void)c;
	for (unsigned i = 0; i < B2L_GATES_COUNT; i++) { g = b2l_gates[i].at == at ? &b2l_gates[i] : g; }
	wrong += !powered(at) || g == 0 || ((v ^ *reg(at)) & ~g->mask) != 0 || (v & g->mask) != g->value || (*reg(at) & g->mask) == g->value;
	writes++;
	if (at != sticks) { *reg(at) = v; }
}
static const struct b2l_gates_io io = { 0, rd, wr };

static int gates(void)
{
	char text[128];
	for (unsigned i = 0; i < B2L_GATES_COUNT; i++) {
		NEED((b2l_gates[i].value & ~b2l_gates[i].mask) == 0 && b2l_gates[i].mask != 0);
		for (unsigned j = 0; j < i; j++) { NEED(b2l_gates[i].at != b2l_gates[j].at); }
		for (unsigned j = 0; j < B2L_CLOCK_UNITS_COUNT; j++) { NEED(b2l_gates[i].at != b2l_clock_units[j].at); }
	}
	on = 0xffff;
	struct b2l_gates_end e = b2l_gates_apply(&io, on);
	NEED(wrong == 0 && e.dark == 0 && e.refused == 0 && e.set == writes && e.had + e.set == B2L_GATES_COUNT && e.set > 40);
	const unsigned first = writes;
	e = b2l_gates_apply(&io, on);                   /* again: nothing to write */
	NEED(writes == first && e.had == B2L_GATES_COUNT && e.set == 0);
	count = writes = 0; on = 0;                     /* no block has power: only the ones that always have */
	e = b2l_gates_apply(&io, on);
	NEED(wrong == 0 && e.dark > 15 && e.had + e.set + e.dark == B2L_GATES_COUNT);
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 13 && wrong == 0 && !strstr(text, "g3d"));
	count = writes = 0; on = 0xffff; sticks = 0x1a240850;
	*reg(sticks) = 0;
	e = b2l_gates_apply(&io, on);
	NEED(e.refused == 1 && e.first_refused == sticks && wrong == 0);
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 17 && strstr(text, " top core") == text && strlen(text) < sizeof(text));
	*reg(0x1a240800) |= 1u << 28;                   /* half of it is not enough */
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 17);
	*reg(0x1a240800) |= 1u << 29;
	NEED(b2l_clock_units_awake(&io, on, text, sizeof(text)) == 16 && strstr(text, "top") == 0);
	char small[8];
	NEED(b2l_clock_units_awake(&io, on, small, sizeof(small)) == 16 && strlen(small) < sizeof(small));
	return 0;
}

static const unsigned whole = B2L_DARK_SETTLE + B2L_DARK_READINGS;
static struct b2l_dark_reading at(uint32_t mw, uint32_t disk, int ma) { return (struct b2l_dark_reading){ .whole = mw, .disk = disk, .phone = mw * 2, .battery = ma }; }

/* One stretch from its start to its end: not a word before it, and its mean is of the last readings alone. */
static bool stretch(struct b2l_dark *d, bool cable, uint32_t mw, struct b2l_dark_said *s)
{
	struct b2l_dark_reading r = at(9999, 9999, 9999);
	for (unsigned i = 0; i < B2L_DARK_SETTLE; i++) { if (b2l_dark_feed(d, true, cable, &r, s)) { return false; } }
	for (unsigned i = 0; i + 1 < B2L_DARK_READINGS; i++) { r = at(mw + i * 10, mw / 2, -300); if (b2l_dark_feed(d, true, cable, &r, s)) { return false; } }
	r = at(mw + 10 * (B2L_DARK_READINGS - 1), mw / 2, -300 - 4 * (int)B2L_DARK_READINGS);
	return b2l_dark_feed(d, true, cable, &r, s) && s->measured && s->cable == cable && s->mean.whole == mw + 5 * (B2L_DARK_READINGS - 1) &&
	    s->mean.phone == 2 * s->mean.whole &&
	    s->mean.disk == mw / 2 && s->mean.battery == -304;
}

static int dark(void)
{
	struct b2l_dark d = { 0 };
	struct b2l_dark_said s;
	struct b2l_dark_reading r = at(600, 460, -330);

	/* first the marks are read, whatever the display does; nothing more is asked for until they were */
	NEED(b2l_dark_feed(&d, false, true, &r, &s) && s.next == B2L_DARK_LOOK && !s.measured);
	for (unsigned i = 0; i < 3 * whole; i++) { NEED(!b2l_dark_feed(&d, true, true, &r, &s)); }
	b2l_dark_done(&d, B2L_DARK_LOOK, 0);
	NEED(d.looked && d.tried == 0);
	for (unsigned i = 0; i < 3 * whole; i++) { NEED(!b2l_dark_feed(&d, false, true, &r, &s)); }     /* the display is on: nothing */
	/* with a cable in, all of them but the USB's, the disk's first, each after a stretch of its own */
	for (unsigned m = 0; m < B2L_DARK_USB; m++) {
		/* cut short by the display, and by the cable; what was read of it is not used */
		for (unsigned i = 0; i + 1 < whole; i++) { NEED(!b2l_dark_feed(&d, true, true, &r, &s)); }
		NEED(!b2l_dark_feed(&d, false, true, &r, &s));
		for (unsigned i = 0; i + 1 < whole; i++) { NEED(!b2l_dark_feed(&d, true, true, &r, &s)); }
		NEED(!b2l_dark_feed(&d, true, false, &r, &s) && !b2l_dark_feed(&d, false, true, &r, &s));
		NEED(stretch(&d, true, 700 - m * 20, &s) && s.next == m && s.last == (m == 0 ? B2L_DARK_NONE : m - 1));
		NEED(m != 0 || s.next == B2L_DARK_DISK);
		for (unsigned i = 0; i < 3 * whole; i++) { NEED(!b2l_dark_feed(&d, true, true, &r, &s)); }      /* not before it is in force */
		b2l_dark_done(&d, s.next, 0);
		NEED(d.tried == (2u << m) - 1);
	}
	/* the last one's worth is said, once; then nothing until the cable goes */
	NEED(stretch(&d, true, 200, &s) && s.next == B2L_DARK_NONE && s.last == B2L_DARK_USB - 1);
	for (unsigned i = 0; i < 5 * whole; i++) { NEED(!b2l_dark_feed(&d, true, true, &r, &s)); }
	NEED(stretch(&d, false, 190, &s) && s.next == B2L_DARK_USB && s.last == B2L_DARK_USB - 1);
	b2l_dark_done(&d, s.next, 0);
	NEED(stretch(&d, false, 180, &s) && s.next == B2L_DARK_NONE && s.last == B2L_DARK_USB && d.tried == (1u << B2L_DARK_MEASURES) - 1);
	for (unsigned i = 0; i < 5 * whole; i++) { NEED(!b2l_dark_feed(&d, true, i > whole, &r, &s)); }
	b2l_dark_done(&d, B2L_DARK_DISK, 0);            /* nobody asked */
	NEED(d.last == B2L_DARK_USB && !d.waits);

	/* a later start: what is proven comes at once, one after the other; the disk's with the display on, the others not */
	d = (struct b2l_dark){ 0 };
	NEED(b2l_dark_feed(&d, false, false, &r, &s) && s.next == B2L_DARK_LOOK);
	b2l_dark_done(&d, B2L_DARK_LOOK, 1u << B2L_DARK_DISK | 1u << B2L_DARK_GATES | 1u << B2L_DARK_CORES);
	NEED(b2l_dark_feed(&d, false, false, &r, &s) && s.next == B2L_DARK_DISK && !s.measured);
	NEED(!b2l_dark_feed(&d, false, false, &r, &s));
	b2l_dark_done(&d, s.next, 0);
	for (unsigned i = 0; i < 3; i++) { NEED(!b2l_dark_feed(&d, false, false, &r, &s)); }
	NEED(b2l_dark_feed(&d, true, false, &r, &s) && s.next == B2L_DARK_GATES && !s.measured);
	b2l_dark_done(&d, s.next, 0);
	NEED(d.proven != 0 && stretch(&d, false, 250, &s) && s.next == B2L_DARK_BUS && s.last == B2L_DARK_GATES);       /* this one is not */
	return 0;
}

int main(void)
{
	NEED(!strcmp(b2l_domains[B2L_GATE_IN_DISPLAY].name, "display") && !strcmp(b2l_domains[B2L_GATE_IN_G3D].name, "g3d"));
	NEED(!strcmp(b2l_domains[B2L_GATE_IN_ISPPRE].name, "isppre") && !strcmp(b2l_domains[B2L_GATE_IN_MFC].name, "mfc"));
	if (gates() || dark()) { return 1; }
	puts("dark: ok");
	return 0;
}
"""


def run(changed=None):
    with tempfile.TemporaryDirectory() as d:
        d = Path(d)
        for name in ("b2l_dark.h", "b2l_clock_gates.h", "b2l_domains.h"):
            text = (HERE / name).read_text()
            (d / name).write_text(changed[1] if changed and changed[0] == name else text)
        (d / "t.c").write_text(SRC)
        subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined",
                        "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True)


r = run()
assert r.returncode == 0, r.stdout + r.stderr
BROKEN = [
    ("b2l_clock_gates.h", "a block without power touched", "(on >> g->domain & 1u) == 0) {\n\t\t\tend.dark++;", "(on >> g->domain & 1u) == 7) {\n\t\t\tend.dark++;"),
    ("b2l_clock_gates.h", "a register in the wrong block", "B2L_GATE_BUS(0x18420000u, B2L_GATE_IN_G3D)", "B2L_GATE_BUS(0x18420000u, B2L_GATE_ALWAYS)"),
    ("b2l_clock_gates.h", "other bits lost", "(was & ~g->mask) | g->value", "g->value"),
    ("b2l_clock_gates.h", "written again", "if ((was & g->mask) == g->value) {", "if ((was & g->mask) == g->value && on == 1) {"),
    ("b2l_dark.h", "the settling counted", "d->let_go < B2L_DARK_SETTLE", "d->let_go < 1"),
    ("b2l_dark.h", "the display's readings counted", "\tif (!rest || cable != d->cable) {\n\t\td->cable = cable;\n\t\tb2l_dark_over(d);\n\t}\n", "\td->cable = cable;\n"),
    ("b2l_dark.h", "a stretch with and without a cable", "\tif (!rest || cable != d->cable) {", "\tif (!rest) {"),
    ("b2l_dark.h", "measured while the next one is not in force", "\tif (d->waits) {\n", "\tif (0) {\n"),
    ("b2l_dark.h", "a sum of two stretches", "\td->whole = d->disk = d->phone = 0;\n", ""),
    ("b2l_dark.h", "the USB's tried with a cable in", " && !(m == B2L_DARK_USB && cable)", " && (m < 99 || cable)"),
    ("b2l_dark.h", "a proven one put in force with the display on", "(rest || next == B2L_DARK_DISK)", "(rest || next != B2L_DARK_NONE)"),
    ("b2l_dark.h", "the disk's waits for the dark", "(rest || next == B2L_DARK_DISK)", "rest"),
    ("b2l_dark.h", "said again and again", "if (!rest || (next == B2L_DARK_NONE && d->measured)) {", "if (!rest) {"),
    ("b2l_dark.h", "tried before the marks are read", "\tif (!d->looked) {", "\tif (d->tried == 77) {"),
]
for name, what, old, new in BROKEN:
    text = (HERE / name).read_text()
    assert text.count(old) == 1, what
    assert run((name, text.replace(old, new))).returncode != 0, "not noticed: " + what

# the driver uses both, the first with a mark on the disk before it writes
driver = (HERE / "B2LBattery.cpp").read_text()
assert driver.index("b2l_try_begin(B2L_GATES_MARK_PATH)") < driver.index("b2l_gates_apply(&")
# round 164: the names in the list's own order, each with an argument and (but for the bus) a mark that nobody else has
order = re.findall(r"^\tB2L_DARK_([A-Z]+),  ", (HERE / "b2l_dark.h").read_text(), re.M)
listed = re.findall(r'^\t\{ "[^"]+", "(b2l_\w+)", (\w+) \}', driver[driver.index("darkOf[B2L_DARK_MEASURES] = {"):], re.M)
assert order == ["DISK", "GATES", "BUS", "CORES", "IDLE", "TOUCH", "GPU", "WIFI", "BT", "PANEL", "USB"]
assert [a for a, _ in listed] == ["b2l_ufs_rest", "b2l_gates", "b2l_bus_rest", "b2l_cores", "b2l_idle_down", "b2l_touch_rest", "b2l_gpu_rest",
                                  "b2l_wifi_rest", "b2l_bt_rest", "b2l_panel_rest", "b2l_usb_rest"], listed
marks = [driver.split("#define " + m)[1].split('"')[1] for _, m in listed if m != "NULL"]
assert len(set(marks)) == 10
for m in order:
    assert m == "BUS" or "m == B2L_DARK_%s && b2l_try_begin(" % m in driver, m
assert "python3 tests/test_dark.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
# round 171: what is told again and again comes rarely in a dark that has lasted, whoever tells it, and at once when the display is on again
log = (ROOT / "xnu-overlay/osfmk/arm64/b2l_persistent_log.c").read_text(encoding="utf-8")
assert "&night,__ATOMIC_RELAXED)&&b2l_fb_display_is_off()&&seconds<B2L_NIGHT_APART_S?B2L_NIGHT_APART_S:seconds" in log
assert "if(!b2l_fb_display_is_off()||b2l_dark_drew_lately())lit=up;" in log and "early?1:dark?20:5,NSEC_PER_SEC" in log
for who, how in (("osfmk/arm64/b2l_wifi_diag.c", "b2l_report_apart(60) * 1000u"), ("iokit/Kernel/arm/B2LInput.cpp", "b2l_report_apart(120)*1000000ULL"),
                 ("iokit/Kernel/arm/B2LMali.cpp", "(b2l_report_apart(1) - 1) * 1000000000ull")):
    assert (ROOT / "xnu-overlay" / who).read_text(encoding="utf-8").count(how) == 1, who

print(r.stdout.strip())
