#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The line between the S10 and its Bluetooth chip (B2LBluetooth.cpp, lineRate and fasterLine), round 149.

The two functions are taken from the driver and compiled between a pretended UART and four pretended chips: one that
follows to 921600 baud, one that refuses, one that says yes and stays where it was, one that is lost. In no case may
the driver go on with a chip it cannot hear.
"""
import os
import pathlib
import shlex
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[1]
driver = (ROOT / 'xnu-overlay/iokit/Kernel/arm/B2LBluetooth.cpp').read_text(encoding='utf-8')
code = driver[driver.index('void\nB2LBluetooth::lineRate(uint32_t baud)'):driver.index('/* The registry entry "bluetooth"')]
divider = driver[driver.index('static constexpr uint32_t bt_div('):driver.index('static_assert(bt_div(BT_OSCCLK_HZ, 115200)')]
SOURCE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#define U_TRSTAT 0x10u
#define U_ERSTAT 0x14u
#define U_FCON 0x08u
#define U_BRDIV 0x28u
#define U_FRACVAL 0x2Cu
#define UTRSTAT_TXE (1u << 2)
#define BT_LINE_SLOW 115200u
static uint32_t bt_line = BT_LINE_SLOW, boot_speed;
static void PE_parse_boot_argn(const char *, uint32_t *v, unsigned) { if (boot_speed) *v = boot_speed; }
static void b2l_diag_record(const char *, ...) {}
static void IODelay(unsigned) {}
static void IOSleep(unsigned) {}
''' + divider + r'''
enum { FOLLOWS, REFUSES, STAYS, LOST } chip;
static uint32_t chip_baud, brdiv, frac;
struct B2LBluetooth {
	volatile uint8_t *uart;
	uint32_t clockHz;
	static uint32_t rd(volatile uint8_t *, unsigned o) { return o == U_TRSTAT ? UTRSTAT_TXE : 0; }
	static void wrl(const char *, volatile uint8_t *, unsigned o, uint32_t v) { if (o == U_BRDIV) brdiv = v; else if (o == U_FRACVAL) frac = v; else assert(o == U_FCON && v == 7); }
	int cmd(uint16_t op, const uint8_t *p, uint8_t n, unsigned, uint8_t *ev, int *len)
	{
		const uint32_t mine = clockHz / ((brdiv + 1) * 16 + frac);
		const bool heard = chip_baud && mine > chip_baud - chip_baud / 50 && mine < chip_baud + chip_baud / 50;
		if (!heard) return -1;
		if (op == 0xfc18) {
			assert(n == 6 && !p[0] && !p[1]);
			const uint32_t want = p[2] | p[3] << 8 | p[4] << 16 | (uint32_t)p[5] << 24;
			if (chip == REFUSES) return 0x12;
			if (chip == FOLLOWS) chip_baud = want;
			if (chip == LOST) chip_baud = 0;
			*len = 7;
			return 0;
		}
		assert(op == 0x1009 && n == 0);
		memset(ev, 0, 13);
		*len = 13;
		return 0;
	}
	void lineRate(uint32_t);
	int fasterLine(void);
};
''' + code + r'''
static int with(int what, uint32_t asked)
{
	static uint8_t here[1];
	chip = (decltype(chip))what;
	boot_speed = asked;
	chip_baud = 115200;
	brdiv = 13;
	frac = 2;
	bt_line = BT_LINE_SLOW;
	B2LBluetooth b = { here, 26000000 };
	return b.fasterLine();
}
int main()
{
	assert(with(FOLLOWS, 0) == 1 && bt_line == 921600 && brdiv == 0 && frac == 12 && chip_baud == 921600);
	assert(with(FOLLOWS, 1300000) == 1 && bt_line == 1300000 && brdiv == 0 && frac == 4);
	assert(with(REFUSES, 0) == 0 && bt_line == 115200 && brdiv == 13 && frac == 2);
	assert(with(STAYS, 0) == 0 && bt_line == 115200 && brdiv == 13 && frac == 2);
	assert(with(LOST, 0) == -1);
	/* rates the clock cannot make, and the way to leave it as it was: nothing is asked of the chip */
	assert(with(FOLLOWS, 115200) == 0 && chip_baud == 115200 && bt_line == 115200);
	assert(with(FOLLOWS, 3000000) == 0 && chip_baud == 115200 && bt_line == 115200);
	assert(with(FOLLOWS, 1500000) == 0 && chip_baud == 115200);     /* 1529411: 2 % off */
	puts("ok");
	return 0;
}
'''
with tempfile.TemporaryDirectory(prefix='b2l-bt-speed-') as temporary:
    root = pathlib.Path(temporary)
    source, binary = root / 'speed.cpp', root / 'speed-test'
    source.write_text(SOURCE, encoding='utf-8')
    subprocess.run(shlex.split(os.environ.get('CXX', 'clang++')) +
                   ['-std=c++17', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', str(source), '-o', str(binary)], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    assert run.returncode == 0 and run.stdout.strip() == 'ok', run.stdout + run.stderr

# a chip that is lost is switched off and begun again without the faster line; it is the last step of the bring-up
assert 'lineLost = faster && fasterLine() < 0;' in driver and 'running = self->hciTest(rate, false);' in driver
assert driver.index('level >= 4 && setAddress()') < driver.index('lineLost = faster && fasterLine() < 0;')
print('Bluetooth line: 921600 baud when the chip follows, 115200 when it does not')
