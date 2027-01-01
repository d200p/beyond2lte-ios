#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 151: what the phone measures of itself. The PMICs' power meters (b2l_power_meter.h) against two chips of the test's own,
which only show a mean after they were told to latch it and only through their pointer; the level of heat (b2l_heat.h) on
readings of its own, burst, lost and swinging ones too; the words iOS's thermalmonitord reads. Then broken in each way that matters."""
from pathlib import Path
import re, subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
HERE = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_power_meter.h"
#include "b2l_heat.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)

/* the chips: CTRL1 to DATA, the choice of each channel, the running means, and those latched */
static struct { uint8_t c[3], chosen[16]; uint16_t now[8], held[8]; } chip[2];
static unsigned calls, foreign, silent_at, waited;
static bool latched_soon;
static int reg(void *ctx, uint8_t speedy, uint8_t r, uint8_t value, uint8_t mask, uint8_t *read)
{
	(void)ctx;
	calls++;
	if (silent_at != 0 && calls >= silent_at) { return 1; }
	if (speedy > 1 || r < (speedy ? 0x49 : 0xbf) || r > (speedy ? 0x4c : 0xc2)) { foreign++; return 1; }
	const unsigned k = r - (speedy ? 0x49 : 0xbf), at = chip[speedy].c[2] & 0x3f, sel = speedy ? 0x10 : 0x20, pow = speedy ? 6 : 0x10;
	if (k < 3) {
		if (mask == 0) { *read = chip[speedy].c[k]; return 0; }
		chip[speedy].c[k] = (uint8_t)((chip[speedy].c[k] & ~mask) | (value & mask));
		if (k == 1 && (value & mask & 0x80)) { latched_soon = true; }
		return 0;
	}
	if (mask != 0) { if (at < sel || at >= sel + 8) { foreign++; return 1; } chip[speedy].chosen[at - sel] = value; return 0; }
	if (at < pow || at >= pow + 16u || !(chip[speedy].c[2] & 0x80)) { *read = 0xee; return 0; }
	*read = (uint8_t)(chip[speedy].held[(at - pow) / 2] >> ((at - pow) & 1 ? 8 : 0));
	return 0;
}
static void wait_(void *ctx, uint32_t us)
{
	(void)ctx;
	waited += us;
	if (us >= 2000 && latched_soon) { for (int s = 0; s < 2; s++) { memcpy(chip[s].held, chip[s].now, sizeof(chip[s].now)); chip[s].c[1] &= 0x7f; } latched_soon = false; }
}

int main(void)
{
	/* ---- the meters */
	uint32_t uw[8];
	for (unsigned c = 0; c < 2; c++) {
		const struct b2l_meter_chip *const m = &b2l_meter_chips[c];
		memset(chip, 0xff, sizeof(chip));               /* whatever was left there */
		NEED(b2l_meter_start(c, reg, 0) && foreign == 0);
		NEED(chip[c].c[0] == 0x2b && (chip[c].c[1] & 0x40) && (chip[c].c[2] & 0x80));
		NEED(m->speedy == c && m->rails == (c ? 3 : 8));
		for (unsigned i = 0; i < m->rails; i++) { NEED(chip[c].chosen[i] == m->rail[i].number); chip[c].now[i] = (uint16_t)(256 * (i + 1) + 7 * i); }
		NEED(chip[c].chosen[m->rails] == 0xff);        /* no channel beside its own */
		const unsigned before = waited;
		NEED(b2l_meter_read(c, 8, reg, wait_, 0, uw) && waited - before == 2000 && foreign == 0);
		for (unsigned i = 0; i < m->rails; i++) { NEED(uw[i] == (256u * (i + 1) + 7 * i) * m->rail[i].unit * 1000 / 256); }
		/* a chip that stops answering at any register ends it, and no number is believed */
		for (unsigned n = 1; n < 40; n++) {
			calls = 0; silent_at = n; const bool ok = b2l_meter_read(c, m->rails, reg, wait_, 0, uw); silent_at = 0;
			NEED(ok == (n > 1 + 4u * m->rails));
			calls = 0; silent_at = n; const bool on = b2l_meter_start(c, reg, 0); silent_at = 0;
			NEED(on == (n > 4 + 2u * m->rails));
		}
		/* the door: these four and no other, on either chip */
		for (unsigned r = 0; r < 256; r++) { NEED(b2l_meter_may_write((uint8_t)c, (uint8_t)r) == (r >= (c ? 0x49 : 0xbf) && r <= (c ? 0x4c : 0xc2))); }
	}
	/* round 171: every supply once, as Samsung's meters number them: the bucks from 1, the linear ones from 0x41 and from 0x11 */
	for (unsigned c = 0; c < 2; c++) {
		const unsigned bucks = c ? 3 : 12, all = c ? 15 : 41, rails = b2l_meter_chips[c].rails; uint16_t counts[8]; unsigned seen = 0;
		for (unsigned i = 0; i < 80; i++) { NEED(b2l_meter_number(c, i) == (i < bucks ? i + 1 : i < all ? (c ? 0x11 : 0x41) + i - bucks : 0)); }
		NEED(all <= B2L_METER_EVERY && b2l_meter_number(c, all - 1) == (c ? 0x1c : 0x5d));
		for (unsigned at = 0; at < all; at += rails) {
			memset(chip, 0xff, sizeof(chip)); NEED(b2l_meter_start_at(c, (int)at, reg, 0) && foreign == 0 && (chip[c].c[2] & 0x80));
			for (unsigned i = 0; i < 8; i++) { NEED(chip[c].chosen[i] == (i < rails && at + i < all ? b2l_meter_number(c, at + i) : 0xff)); seen += i < rails && at + i < all; chip[c].now[i] = (uint16_t)(1000 * at + 300 * i); }
			NEED(b2l_meter_counts(c, rails, reg, wait_, 0, counts)); for (unsigned i = 0; i < rails; i++) { NEED(counts[i] == (uint16_t)(1000 * at + 300 * i)); }
		}
		NEED(seen == all && b2l_meter_start(c, reg, 0)); for (unsigned i = 0; i < rails; i++) { NEED(chip[c].chosen[i] == b2l_meter_chips[c].rail[i].number); }
	}
	NEED(!b2l_meter_may_write(2, 0xc0) && !b2l_meter_may_write(255, 0x49));
	NEED(b2l_meter_microwatts(&b2l_meter_chips[1], 0, 180) == 35156 && b2l_meter_microwatts(&b2l_meter_chips[0], 2, 7083) == 691699);     /* the recovery's readings */
	NEED(b2l_meter_microwatts(&b2l_meter_chips[0], 1, 0xffff) == 12799804);
	{
		static struct b2l_meter_sum s; const uint32_t a[3] = { 100000, 250, 0 }, b[3] = { 300000, 750, 0 };
		b2l_meter_add(&s, 1, 3, a, 5000); b2l_meter_add(&s, 1, 3, b, 15000);
		NEED(b2l_meter_mean_tenths(&s, 1, 0) == 2500 && b2l_meter_mean_tenths(&s, 1, 1) == 6 && b2l_meter_mean_tenths(&s, 0, 0) == 0);
		NEED(s.total_nj[1][0] == 100000ull * 5000 + 300000ull * 15000);
		b2l_meter_stretch_ends(&s); NEED(b2l_meter_mean_tenths(&s, 1, 0) == 0 && s.total_nj[1][0] == 5000000000ull);
	}
	NEED(b2l_gpu_percent(2500000000ull, 5000) == 50 && b2l_gpu_percent(1, 0) == 0 && b2l_gpu_percent(6000000000ull, 5000) == 100);

	/* ---- the heat: every temperature seen until now is nothing */
	{ struct b2l_heat h = {0}; for (int i = 0; i < 500; i++) { NEED(b2l_heat_step(&h, true, 2000 + i * 4, 40 + i % 46) == 0); } }
	/* the battery's trips, at once, and what is left again */
	{
		static const int trips[4] = { 4100, 4300, 4500, 4700 };
		for (unsigned i = 0; i < 4; i++) {
			struct b2l_heat h = {0};
			NEED(b2l_heat_step(&h, true, trips[i] - 1, 50) == i * 10 && b2l_heat_step(&h, true, trips[i], 50) == (i + 1) * 10);
			for (int k = 0; k < 100; k++) { NEED(b2l_heat_step(&h, true, trips[i] - 149, 50) == (i + 1) * 10); }        /* not cool enough */
			unsigned was = (i + 1) * 10, down = 0;
			for (int k = 1; k <= 100 && was != 0; k++) { const unsigned l = b2l_heat_step(&h, true, 3000, 50); NEED(l == was || (l == was - 10 && k % 6 == 0)); down += l != was; was = l; }
			NEED(was == 0 && down == i + 1);
		}
		struct b2l_heat h = {0}; NEED(b2l_heat_step(&h, true, 9000, 120) == 40);     /* never the level at which iOS shuts its user out */
	}
	/* the chip: two readings in a row, 20 at most; a burst is nothing */
	{
		struct b2l_heat h = {0};
		for (int k = 0; k < 50; k++) { NEED(b2l_heat_step(&h, true, 3000, k % 2 ? 99 : 80) == 0); }
		NEED(b2l_heat_step(&h, true, 3000, 80) == 0 && b2l_heat_step(&h, true, 3000, 90) == 0 && b2l_heat_step(&h, true, 3000, 90) == 10);
		NEED(b2l_heat_step(&h, true, 3000, 110) == 20 && b2l_heat_step(&h, true, 3000, 110) == 20);
		for (int k = 0; k < 40; k++) { NEED(b2l_heat_step(&h, true, 3000, 89) == 20); }
		for (int k = 0; k < 5; k++) { NEED(b2l_heat_step(&h, true, 3000, 85) == 20); }
		NEED(b2l_heat_step(&h, true, 3000, 85) == 10);
		for (int k = 0; k < 40; k++) { NEED(b2l_heat_step(&h, true, 3000, 83) == 10); }
	}
	/* one sensor is enough, none for long is no word, and none for a moment changes nothing */
	{
		struct b2l_heat h = {0};
		NEED(b2l_heat_step(&h, true, 4400, -1) == 20 && b2l_heat_step(&h, false, 9999, 60) == 20);
		for (int k = 0; k < 23; k++) { NEED(b2l_heat_step(&h, false, 9999, -1) == 20); }
		NEED(b2l_heat_step(&h, false, 9999, -1) == 0 && b2l_heat_step(&h, false, 9999, -1) == 0);
		NEED(b2l_heat_step(&h, false, 9999, 60) == 0);
	}
	NEED(B2L_SMC_LEVEL == 0x6d54504c && b2l_heat_fixed(3650) == 2392064 && b2l_heat_fixed(-1050) == -688128);
	printf("ok\n");
	return 0;
}
"""
driver, mali = (HERE / "B2LSensors.cpp").read_text(encoding="utf-8"), (HERE / "B2LMali.cpp").read_text(encoding="utf-8")
heat, battery = (HERE / "hid/B2LHIDHeat.h").read_text(encoding="utf-8"), (HERE / "B2LBattery.cpp").read_text(encoding="utf-8")
# the service is made before any program runs, by the kernel's own list, and answers nothing that was not measured
patch = (ROOT / "patches/0101-b2l-sensors-and-reports.patch").read_text()
assert "'IOClass'=B2LSensors;'IOProviderClass'=IOResources" in patch and patch.count("optional iokitcpp b2l\n") >= 3
assert driver.index("smc->registerService()") < driver.index("kernel_thread_start(")
assert "args->scalarOutput[0] = 1;" in driver and "heatMode == 2 ? 0 : level" in driver
assert "(v >> 32) != 0 ?" in heat and len(re.findall(r"^\t\{ \"", heat, flags=re.M)) == 10 and "3 + i, chipKnown" in driver
# the last of the names is the one without a reading: nothing can give it one
names = re.findall(r'^\t\{ "([^"]+)"', heat, flags=re.M)
assert names[9] == "Tarc" and "#define B2L_HID_HEATS_READ 9 " in heat and "which < B2L_HID_HEATS_READ ?" in heat and "sensor->fValue = 0;" in heat
# the order of the chip's sensors is the ACPM's, of the thermistors the battery's driver's
assert "enum { B2L_TMU_BIG, B2L_TMU_MID, B2L_TMU_LITTLE, B2L_TMU_G3D, B2L_TMU_ISP, B2L_TMU_COUNT };" in (HERE / "b2l_acpm.h").read_text()
assert "{ B2L_THERM_BATTERY, B2L_THERM_CHARGER, B2L_THERM_USB, B2L_THERM_BOARD }" in battery
# round 181: the storage's is the board's thermistor, which comes after the chip's five; known only when it was read
assert names[8] == "NAND CH0 temp" and "#define B2L_HID_HEATS_NAND 8\n" in heat and "B2L_SMC_LETTERS('T', 'N', '0', 'n')" in heat
assert "b2l_hid_heat(3 + B2L_TMU_COUNT, known[3], centi[3]);" in driver and "if (i == B2L_HID_HEATS_NAND && nand == 0) {" in heat
assert battery.count("int centi[4], bool known[4]") == 3 and "int centi[3]" not in battery + driver and "bool known[3]" not in battery + driver
# the PMICs' door lets nothing else through, and says which chip
assert "!b2l_meter_may_write(speedy, reg)" in mali and "(uint32_t)(speedy & 0xf) << 12" in mali
assert "python3 tests/test_sensors.py" in (ROOT / "scripts/ci/host-tests.sh").read_text()
hub = (HERE / "B2LReports.cpp").read_text(encoding="utf-8")
assert "count > HUB_INTERESTS || size < 8 + (size_t)count * sizeof(hubInterest)" in hub and "Apple Public Source License 2.0" in hub

BROKEN = [
    ("b2l_power_meter.h", "wait(ctx, B2L_METER_LATCH_US);", "wait(ctx, 0);"),
    ("b2l_power_meter.h", "half[1] << 8 | half[0]", "half[0] << 8 | half[1]"),
    ("b2l_power_meter.h", "2 * i + h", "i + h"),
    ("b2l_power_meter.h", "reg <= b2l_meter_chips[speedy].data", "reg <= b2l_meter_chips[speedy].data + 1"),
    ("b2l_power_meter.h", "{ 1, 0x49, 0x4a, 0x4b, 0x4c, 0x10, 0x06, 3, {", "{ 0, 0x49, 0x4a, 0x4b, 0x4c, 0x10, 0x06, 3, {"),
    ("b2l_power_meter.h", "? 0x41 : 0x11", "? 0x40 : 0x11"),
    ("b2l_power_meter.h", "		if (own == 0) {\n			break;\n		}\n", ""),
    ("b2l_heat.h", "h->chip_over >= B2L_HEAT_CHIP_READINGS ? over : 0", "over"),
    ("b2l_heat.h", "++h->calm >= B2L_HEAT_CALM_READINGS", "true"),
    ("b2l_heat.h", "battery_centi > b2l_heat_battery[i] - B2L_HEAT_BATTERY_LESS", "battery_centi > b2l_heat_battery[i]"),
    ("b2l_heat.h", "h->step = 0;", ""),
    ("b2l_heat.h", "chip >= b2l_heat_chip[i] ? i + 1", "chip >= b2l_heat_chip[i] ? i + 3"),
]
with tempfile.TemporaryDirectory() as t:
    t = Path(t)
    def run(name, change=None):
        d = t / name; d.mkdir()
        for h in ("b2l_power_meter.h", "b2l_heat.h"):
            s = (HERE / h).read_text(encoding="utf-8")
            if change and change[0] == h:
                assert s.count(change[1]) == 1, change
                s = s.replace(change[1], change[2])
            (d / h).write_text(s, encoding="utf-8")
        (d / "t.c").write_text(SRC, encoding="utf-8")
        subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-variable", "-Wno-unused-but-set-variable", "-I", str(d), str(d / "t.c"), "-o", str(d / "t")], check=True)
        return subprocess.run([str(d / "t")], capture_output=True, text=True)
    good = run("good")
    assert good.returncode == 0, good.stdout
    for i, b in enumerate(BROKEN):
        assert run("broken%d" % i, b).returncode != 0, b
print("The PMICs' meters, the level of heat and the words iOS reads them in, %d broken variants PASS" % len(BROKEN))
