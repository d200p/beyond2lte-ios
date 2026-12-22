#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 139: a finger that trembles has not moved (b2l_touch_still.h), and B2LHID.cpp asks before it reports."""
import pathlib, subprocess, tempfile
ROOT = pathlib.Path(__file__).resolve().parents[1]
HID = ROOT / 'xnu-overlay/iokit/Kernel/arm/hid'
PROGRAM = r"""
#include <assert.h>
#include <stdio.h>
#include "b2l_touch_still.h"
#define UM B2L_TOUCH_STILL_UM
static struct b2l_touch_still s;
static bool was;
static int X, Y;
static void report(bool down, int x, int y, int um)
{
	X = x; Y = y;
	b2l_touch_still_report(&s, was, down, um, &X, &Y);
	was = down;
}
int main(void)
{
	/* A tap of boot 142's kind: a few units of tremble, one position to the end. */
	report(true, 2000, 1000, UM); assert(X == 2000 && Y == 1000);
	report(true, 2006, 1003, UM); assert(X == 2000 && Y == 1000);
	report(true, 1992, 997, UM);  assert(X == 2000 && Y == 1000);
	report(false, 1995, 1004, UM); assert(X == 2000 && Y == 1000);
	assert(!s.held);
	/* The next touch starts from its own place. */
	report(true, 100, 4000, UM); assert(X == 100 && Y == 4000);
	/* 0.7 mm: 42 units across (68 mm wide), 18 down (151 mm high). */
	report(true, 142, 4000, UM); assert(X == 100 && Y == 4000);
	report(true, 100, 4018, UM); assert(X == 100 && Y == 4000);
	report(true, 143, 4000, UM); assert(X == 143 && Y == 4000);
	/* Out once, it is the panel's position for the rest, also back at the start. */
	report(true, 101, 4001, UM); assert(X == 101 && Y == 4001);
	report(false, 100, 4000, UM); assert(X == 100 && Y == 4000);
	/* Down the screen the units are longer: 37 thousandths of a millimetre each. */
	report(true, 2000, 2000, UM);
	report(true, 2000, 2020, UM); assert(Y == 2020);
	report(false, 2000, 2020, UM);
	/* A flick whose second report is its last one still ends where it ended. */
	report(true, 2000, 2000, UM);
	report(false, 2000, 2600, UM); assert(Y == 2600 && !s.held);
	/* A slow drag: never held back by more than the zone, and never backwards. */
	report(true, 1000, 1000, UM);
	int last = 1000;
	for (int y = 1000; y < 1200; y++) {
		report(true, 1000, y, UM);
		assert(Y >= last && Y <= y && y - Y <= 19);
		last = Y;
	}
	report(false, 1000, 1199, UM); assert(Y == 1199);
	/* Switched off: the panel's own positions. */
	report(true, 500, 500, 0); assert(X == 500 && Y == 500);
	report(true, 501, 500, 0); assert(X == 501 && Y == 500);
	report(false, 502, 500, 0); assert(X == 502);
	/* The far corners do not overflow. */
	report(true, 0, 0, UM); report(true, 4095, 4095, UM); assert(X == 4095 && Y == 4095);
	puts("Touch: a tap's tremble is no movement; swipes, drags and flicks end where the finger does PASS");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as td:
    d = pathlib.Path(td); (d / 't.c').write_text(PROGRAM)
    subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(HID), str(d / 't.c'), '-o', str(d / 't')], check=True)
    subprocess.run([str(d / 't')], check=True)
src = (HID / 'B2LHID.cpp').read_text()
touch = src[src.index('B2LHIDTouch::touch('):src.index('IOHIDEvent::digitizerEvent(now, 0')]
ask = touch.index('b2l_touch_still_report(&fStill[finger], was, down, fStillUM, &x, &y);')
assert touch.index('bool was = fDown[finger];') < ask < touch.index('IOFixed nx') < touch.index('bool moved')
print('B2LHID.cpp: the position is settled before anything is reported PASS')
