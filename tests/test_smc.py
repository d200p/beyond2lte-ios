#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Round 171: the charge limit iOS writes through AppleSMC (b2l_smc.h), asked the way powerd asks: what the key is, then its value
written; other keys, sizes and questions; then b2l_charge.h given that limit, charged from empty to it and let down again: it stops
at the limit, begins two under it, never holds a low battery nor one whose gauge is silent, and goes on when the limit is taken away."""
from pathlib import Path
import re
import subprocess, tempfile
ROOT = Path(__file__).resolve().parents[1]
ARM = ROOT / "xnu-overlay/iokit/Kernel/arm"
SRC = r"""
#include <stdio.h>
#include <string.h>
#include "b2l_smc.h"
#include "b2l_charge.h"
#define NEED(x) do { if (!(x)) { printf("%d: %s\n", __LINE__, #x); return 1; } } while (0)
static struct b2l_smc_limit limit;
static uint8_t in[B2L_SMC_BYTES], out[B2L_SMC_BYTES];
static bool ask(uint32_t key, uint8_t what, uint32_t size, uint8_t a, uint8_t b)
{
	memset(in, 0, sizeof(in));
	memset(out, 0xee, sizeof(out));
	memcpy(in, &key, 4);
	memcpy(in + 0x1c, &size, 4);
	in[0x2a] = what; in[0x30] = a; in[0x31] = b;
	return b2l_smc_ask(&limit, in, out);
}
/* as powerd does (0x10001d1ac): the size it writes with is the one it was answered */
static int powerd(uint32_t key, uint8_t a, uint8_t b)
{
	uint32_t size;
	if (ask(key, 9, 0, 0, 0) || out[0x28] != 0) { return out[0x28]; }
	memcpy(&size, out + 0x1c, 4);
	if (size != 2) { return -1; }
	return ask(key, 6, size, a, b) ? 0 : 1000 + out[0x28];
}
static bool charges(struct b2l_charge *c, int percent)
{
	struct b2l_charge_seen s;
	memset(&s, 0, sizeof(s));
	s.warmth = true; s.battery_c100 = 2500; s.charger_c100 = 3000; s.socket_c100 = 3000; s.cell_mv = 3900;
	s.percent = percent; s.until = b2l_smc_until(&limit);
	return b2l_charge_want(c, &s).charge;
}
int main(void)
{
	const uint32_t chls = 'C' << 24 | 'H' << 16 | 'L' << 8 | 'S';
	struct b2l_charge c;
	int p;

	NEED(b2l_smc_until(&limit) == 100);
	NEED(powerd(chls, 80, 2) == 0 && limit.percent == 80 && limit.how == 2 && b2l_smc_until(&limit) == 80);
	NEED(!ask(chls, 5, 2, 0, 0) && out[0x28] == 0 && out[0x30] == 80 && out[0x31] == 2);
	NEED(powerd('B' << 24 | 'H' << 16 | 'T' << 8 | 'L', 1, 0) == 0x84 && limit.percent == 80);
	NEED(!ask(chls, 6, 1, 90, 0) && out[0x28] != 0 && limit.percent == 80);
	NEED(!ask(chls, 6, 32, 90, 0) && out[0x28] != 0 && limit.percent == 80);
	for (p = 0; p < 256; p++) {
		if (p != 5 && p != 6 && p != 9) { NEED(!ask(chls, (uint8_t)p, 2, 90, 0) && out[0x28] != 0 && limit.percent == 80); }
	}
	NEED(!ask(chls, 9, 0, 0, 0));
	for (p = 0; p < 80; p++) {      /* nothing of ours that was not written: the answer is whole */
		if (p >= 4 && p != 0x1c) { NEED(out[p] == 0); }
	}

	memset(&c, 0, sizeof(c));
	c.port = B2L_PORT_PC; c.on = c.asked = true; c.most = 1500;
	for (p = 0; p < 80; p++) { NEED(charges(&c, p)); }
	for (p = 80; p <= 100; p++) { NEED(!charges(&c, p)); }
	for (p = 100; p > 78; p--) { NEED(!charges(&c, p)); }
	NEED(charges(&c, 78) && charges(&c, 79) && !charges(&c, 80));
	NEED(charges(&c, -1));          /* the gauge is silent */
	NEED(!charges(&c, 90));
	NEED(powerd(chls, 0, 0) == 0 && charges(&c, 90) && charges(&c, 100));
	NEED(powerd(chls, 100, 0) == 0 && charges(&c, 100));
	NEED(powerd(chls, 5, 1) == 0);  /* nonsense: never under half */
	for (p = 0; p < 50; p++) { NEED(charges(&c, p)); }
	NEED(!charges(&c, 50));
	NEED(powerd(chls, 255, 7) == 0 && charges(&c, 100));
	/* round 174: a group of temperatures left there, as thermalmonitord does it, and asked after */
	{
		static struct b2l_smc_groups g;
		static uint8_t wide[B2L_SMC_WIDE_BYTES], got[B2L_SMC_WIDE_BYTES];
		const uint32_t names[3] = { 'z' << 24 | 'E' << 16 | 'T' << 8 | 'M', 'z' << 24 | 'E' << 16 | 'C' << 8 | 'm', chls };
#define WIDE(name, what, bytes, first) do { const uint32_t n_ = (name), b_ = (bytes); memset(wide, (first), sizeof(wide)); memset(got, 0xee, sizeof(got)); \
	memcpy(wide, &n_, 4); memcpy(wide + 0x1c, &b_, 4); wide[0x2a] = (what); b2l_smc_ask_wide(&g, wide, got); } while (0)
		WIDE(names[0], 5, 0, 0); NEED(got[0x28] == 0x84);
		WIDE(names[0], 6, 104, 7); NEED(got[0x28] == 0);
		WIDE(names[1], 6, 40, 9); NEED(got[0x28] == 0);
		WIDE(names[0], 5, 0, 0); NEED(got[0x28] == 0 && got[0x1c] == 104 && got[0x30] == 7 && got[0x30 + 103] == 7 && got[0x30 + 104] == 0);
		WIDE(names[1], 9, 0, 0); NEED(got[0x28] == 0 && got[0x1c] == 40 && got[0x30] == 0);
		WIDE(names[0], 6, 121, 3); NEED(got[0x28] == 0x87);
		WIDE(names[0], 6, 0, 3); NEED(got[0x28] == 0x87);
		WIDE(names[0], 6, 120, 4); NEED(got[0x28] == 0);
		WIDE(names[0], 5, 0, 0); NEED(got[0x30 + 119] == 4);
		WIDE(names[2], 6, 2, 80); NEED(got[0x28] == 0x84);
		for (p = 0; p < 40; p++) { WIDE((uint32_t)('z' << 24 | p + 1), 6, 8, 1); NEED(got[0x28] == (p < 6 ? 0 : 0x84)); }
		WIDE(names[1], 5, 0, 0); NEED(got[0x30 + 39] == 9 && got[0x30 + 40] == 0);
	}
	printf("ok\n");
	return 0;
}
"""
BROKEN = [
    ("b2l_smc.h", "l->percent < B2L_SMC_LEAST ? B2L_SMC_LEAST : l->percent", "l->percent", "a limit under half"),
    ("b2l_smc.h", "l->percent == 0 || l->percent >= 100 ? 100", "l->percent > 100 ? 100", "no limit taken for one"),
    ("b2l_smc.h", "if (size != two) {", "if (size > 32) {", "a size it does not have"),
    ("b2l_smc.h", "if (key != B2L_SMC_CHLS) {", "if (key == 0) {", "a key there is not"),
    ("b2l_smc.h", "l->how = in[B2L_SMC_AT_VALUE + 1];\n\t\treturn true;", "l->how = in[B2L_SMC_AT_VALUE + 1];\n\t\treturn false;", "written and not told"),
    ("b2l_smc.h", "size == 0 || size > B2L_SMC_WIDE_VALUE", "size == 0", "more than a group holds"),
    ("b2l_smc.h", "i == B2L_SMC_GROUPS || ", "", "one group too many"),
    ("b2l_smc.h", "key >> 24 != 'z' || ", "", "the charge limit written by whoever has the heat"),
    ("b2l_charge.h", "s->until, s->until - 2)", "s->until, s->until)", "one percent up and down for ever"),
    ("b2l_charge.h", "s->until >= 50 && s->until < 100) {", "s->until > 100) {", "a limit nobody keeps"),
]


def run(tmp, texts):
    for name, text in texts.items():
        (tmp / name).write_text(text, encoding="utf-8")
    (tmp / "t.c").write_text(SRC, encoding="utf-8")
    exe = tmp / "t.exe"
    subprocess.run(["clang", "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-fsanitize=undefined", "-fno-sanitize-recover=all", f"-I{tmp}", "-o", str(exe),
                    str(tmp / "t.c")], check=True)
    r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)
    return r.returncode, r.stdout.strip()


texts = {n: (ARM / n).read_text(encoding="utf-8") for n in ("b2l_smc.h", "b2l_charge.h")}
with tempfile.TemporaryDirectory() as d:
    code, said = run(Path(d), texts)
    assert code == 0 and said == "ok", said
for name, old, new, what in BROKEN:
    assert texts[name].count(old) == 1, what
    with tempfile.TemporaryDirectory() as d:
        code, said = run(Path(d), {**texts, name: texts[name].replace(old, new)})
        assert code != 0, f"not noticed: {what}"
# who may leave groups there, and that six of thermalmonitord's and powerexperienced's one have a place
talk = (ARM / "B2LBattery.cpp").read_text(encoding="utf-8")
heat = talk[talk.index("const bool heat = "):talk.index("fHeat = heat;")]
assert re.findall(r'strncmp\(who, "(\w+)"', heat) == ["thermalmonitord", "powerexperienced", "powerd"] and "(!heat && " in heat and "proc_selfppid() != 1" in heat
assert int(re.search(r"#define B2L_SMC_GROUPS +(\d+)u", texts["b2l_smc.h"])[1]) >= 7
print(f"the charge limit: as powerd asks, kept, let go; {len(BROKEN)} faults noticed: PASS")
