#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""The chips iOS has no use for (iokit/Kernel/arm/b2l_idle_chips.h, round 171): which pins and supplies, and that no other is ever touched."""
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_idle_chips.h"
#include "b2l_s2mpb02_model.h"
int main(void)
{
	for (unsigned i = 0; i < B2L_IDLE_PINS; i++) {
		const struct b2l_idle_pin *p = &b2l_idle_pins[i];
		/* by the bank: the flash light's pin (gpg3-6), the loudspeakers' resets (gph1-1, -2), the iris's (gpg0-6), the camera's bus (gpp4-0, -1) are not here */
		assert(!(p->block == 1 && p->bank == 0x0c0 && p->pin == 6) && !(p->block == 1 && p->bank == 0x100 && p->pin != 0));
		assert(!(p->block == 0 && p->bank == 0x080 && p->pin == 6) && !(p->block == 1 && p->bank == 0 && p->pin < 4) && p->pin < 8);
		const unsigned s = 4 * p->pin;
		assert(b2l_idle_pin_rests(p, (p->out ? 1u : 0) << s, 0, 1u << s));
		assert(!b2l_idle_pin_rests(p, 2u << s, 0, 1u << s) && !b2l_idle_pin_rests(p, (p->out ? 1u : 0) << s, 0, 0));
		assert(b2l_idle_pin_rests(p, (p->out ? 1u : 0) << s, 1u << p->pin, 1u << s) == !p->out);        /* high: an output drives it */
	}
	/* one register of each power chip, off only, and it is no camera's */
	for (unsigned reg = 0; reg < 256; reg++) for (unsigned v = 0; v < 256; v++) {
		assert(b2l_idle_grip_may((uint8_t)reg, (uint8_t)v) == (reg == 0x2e && v < 0x80));
		assert(b2l_idle_card_may(reg, (uint8_t)v) == (reg == 0x61 && v < 0x40));
	}
	assert(!b2l_pb02_ldo_value(B2L_IDLE_GRIP_REG));
	return 0;
}
'''
with tempfile.TemporaryDirectory() as d:
    (Path(d) / "t.c").write_text(SRC, encoding="utf-8")
    subprocess.run(["clang", "-std=c11", "-Wall", "-Wextra", "-Werror", "-fsanitize=address,undefined", "-I" + str(ARM), str(Path(d) / "t.c"), "-o", str(Path(d) / "t")], check=True)
    subprocess.run([str(Path(d) / "t")], check=True)
torch = (ARM / "B2LTorch.cpp").read_text(encoding="utf-8")
part = torch[torch.index("B2LTorch::restIdleChips()\n{"):]
part = part[:part.index("\n}\n")]
# nothing but what is on is written, and nothing at all with b2l_idle_chips=1
assert len(re.findall(r"how >= 2", part)) == 3 and part.count("store(") == 1 and "b2l_idle_grip_may(B2L_IDLE_GRIP_REG, off) && lockBus()" in part
assert "b2l_tp_may_write(reg, v) || b2l_idle_card_may(reg, v);" in (ARM / "B2LMali.cpp").read_text(encoding="utf-8")
print("test_idle_chips: PASS")
