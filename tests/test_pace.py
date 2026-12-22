#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 139: how evenly pictures reach the panel (xnu-overlay/iokit/Kernel/arm/b2l_pace.h)."""
from pathlib import Path
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
SRC = r'''
#include <assert.h>
#include <stdio.h>
#include "b2l_pace.h"
#define REFRESH 16666667ull
int main(void)
{
	/* n refreshes, a third of one early or late: 1 on time, 2 one late, 3 and 4 two or three late, then stuck */
	static const unsigned want[] = { 0, B2L_PACE_ON_TIME, B2L_PACE_ONE_LATE, B2L_PACE_FEW_LATE, B2L_PACE_FEW_LATE, B2L_PACE_STUCK, B2L_PACE_STUCK };
	for (unsigned n = 1; n < 7; n++) {
		assert(b2l_pace_class(n * REFRESH) == want[n]);
		assert(b2l_pace_class(n * REFRESH - REFRESH / 3) == want[n] && b2l_pace_class(n * REFRESH + REFRESH / 3) == want[n]);
	}
	assert(b2l_pace_class(0) == B2L_PACE_ON_TIME);
	assert(b2l_pace_class(B2L_PACE_STILL_NS) == B2L_PACE_STUCK && b2l_pace_class(B2L_PACE_STILL_NS + 1) == B2L_PACE_STILL);
	assert(b2l_pace_class(~0ull) == B2L_PACE_STILL && B2L_PACE_STILL == B2L_PACE_CLASSES);
	assert(b2l_pace_rate10(0, 0) == 0 && b2l_pace_rate10(60, 1000000000ull) == 600 && b2l_pace_rate10(1608, 30000000000ull) == 536);
	assert(b2l_pace_rate10(1800, 30000006000ull) == 600);
	puts("pictures a second while something moves: the classes of the gaps, the rate PASS");
	return 0;
}
'''
with tempfile.TemporaryDirectory() as tmp:
    tmp = Path(tmp)
    (tmp / "t.c").write_text(SRC)
    subprocess.run(["cc", "-std=c11", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "xnu-overlay/iokit/Kernel/arm"),
                    str(tmp / "t.c"), "-o", str(tmp / "t")], check=True)
    print(subprocess.run([str(tmp / "t")], check=True, capture_output=True, text=True).stdout, end="")
fb = (ROOT / "xnu-overlay/iokit/Kernel/arm/B2LFramebuffer.cpp").read_text(encoding="utf-8")
log = (ROOT / "xnu-overlay/osfmk/arm64/b2l_persistent_log.c").read_text(encoding="utf-8")
assert '#include "b2l_pace.h"' in fb and "b2l_fb_pace_snapshot(uint64_t out[6])" in fb and "b2l_fb_pace_snapshot(uint64_t out[6])" in log
