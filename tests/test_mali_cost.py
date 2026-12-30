#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 176: the sums of what the interface's chains cost (b2l_mali_cost.h): every chain in its place, the line never longer than it may
be and cut at a whole number; and the bits they come by (b2l_mali_uapi.h) beside the others."""
from pathlib import Path
import subprocess, tempfile
ARM = Path(__file__).resolve().parents[1] / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "b2l_mali_cost.h"
#include "b2l_mali_uapi.h"
static struct b2l_mali_cost c;
int main(void)
{
	char text[200];
	b2l_mali_cost_tell(&c, 0, text, sizeof(text)); assert(text[0] == 0);
	for (int i = 0; i < 800; i++) b2l_mali_cost_add(&c, 1, 12, 31000 + (i & 1) * 1000);
	b2l_mali_cost_add(&c, 1, 21, 2500999); b2l_mali_cost_add(&c, 0, 21, 999);
	b2l_mali_cost_tell(&c, 1, text, sizeof(text)); assert(strcmp(text, " 2^12 800x31 2^21 1x2500") == 0);
	b2l_mali_cost_tell(&c, 0, text, sizeof(text)); assert(strcmp(text, " 2^21 1x0") == 0);
	/* everything there is, at its largest: whole pairs only, and never past the end */
	for (unsigned i = 0; i < 32; i++) { c.times[1][i] = 4000000000u; c.ns[1][i] = 0xffffffffffffffffull; }
	for (size_t room = 1; room <= sizeof(text); room++) {
		memset(text, 0x55, sizeof(text)); b2l_mali_cost_tell(&c, 1, text, room);
		const size_t n = strlen(text); assert(n < room); for (size_t i = n + 1; i < sizeof(text); i++) assert(text[i] == 0x55);
		assert(n == 0 || (text[0] == ' ' && text[n - 1] >= '0' && text[n - 1] <= '9'));
	}
	assert((B2L_MALI_REQ_SIZES & (B2L_MALI_REQ_FS | B2L_MALI_REQ_FLUSH | B2L_MALI_REQ_BESIDE | B2L_MALI_REQ_ALONE | B2L_MALI_REQ_HEAPS)) == 0);
	assert((B2L_MALI_REQ_KNOWN & B2L_MALI_REQ_SIZES) == B2L_MALI_REQ_SIZES && B2L_MALI_REQ_SIZE(31) == B2L_MALI_REQ_SIZES && B2L_MALI_REQ_SIZE(1) == 1u << 7);
	puts("what the interface's chains cost: PASS");
	return 0;
}
"""
with tempfile.TemporaryDirectory() as d:
    d = Path(d)
    (d / "t.c").write_text(SRC, encoding="utf-8")
    subprocess.run(["cc", "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", "-I", str(ARM), str(d / "t.c"), "-o", str(d / "t")], check=True)
    subprocess.run([str(d / "t")], check=True)
driver = (ARM / "B2LMali.cpp").read_text(encoding="utf-8")
assert driver.count("b2l_mali_cost_add(&gB2LCost,") == 1 and driver.count("bzero(&gB2LCost, sizeof(gB2LCost));") == 1
